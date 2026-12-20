// Neat health bars for Minecraft Bedrock 1.26.71.1 (arm64-v8a) on LeviLauncher Android.
// ABI, offsets and the entity-registry lookup are adapted from QYCottage/BedrockTools
// (MIT, Copyright (c) 2026 RadiantByte, commit 4e44324d). See THIRD_PARTY_NOTICES.md.
// The attribute layout follows the LeviLamina 26.60 headers and is checked at run time.
#include "CameraCapture.hpp"
#include "EnableFlag.hpp"
#include "HealthReader.hpp"
#include "Projection.hpp"
#include "Signatures.hpp"
#include "Text.hpp"

#include <android/log.h>
#include <dlfcn.h>
#include <NeatModApi.hpp>
#include <pl/memory/Hook.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace neat::android {
namespace {

using Id    = SignatureId;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr char const* kTag = "Neat";
#define NEAT_LOG(level, ...) __android_log_print(level, kTag, __VA_ARGS__)

// ---------------------------------------------------------------------------------------------
// Layout of Minecraft 1.26.71.1 arm64 objects (BedrockTools 4e44324d unless noted).
namespace offsets {
constexpr std::size_t ActorEntityContext   = 0x8;
constexpr std::size_t ActorDimension       = 0x1E0;
constexpr std::size_t ActorCategories      = 0x228;
constexpr std::size_t ActorStateVector     = 0x230; // StateVectorComponent*: mPos, mPosPrev, mPosDelta
constexpr std::size_t ActorAABBShape       = 0x238; // AABBShapeComponent*: AABB at 0
constexpr std::size_t ActorRotation        = 0x240; // ActorRotationComponent*: pitch, yaw
constexpr std::size_t PlayerName           = 0xB40;
constexpr std::size_t DimensionBlockSource = 208;
constexpr std::size_t LevelRendererPlayer  = 0x440;
constexpr std::size_t CameraPosition       = 0x61C;
} // namespace offsets

constexpr int           kMobActorType        = 0x100;
constexpr std::uint32_t kMobCategory         = 2;
constexpr auto          kSnapshotLifetime    = 250ms;
constexpr std::size_t   kMaxVisibilityChecks = 64;
constexpr std::size_t   kMaxLabels           = 24;
constexpr std::size_t   kMaxNameBytes        = 64;
constexpr std::size_t   kMaxNearbyEntries    = 4096;
constexpr std::size_t   kMaxNameTagBytes     = 4096;
// libc++ keeps strings up to 22 bytes inline. Keeping labels inside that buffer avoids passing a
// heap buffer allocated by this library's statically linked libc++ to the game's allocator.
constexpr std::size_t   kMaxInlineLabelBytes = 22;

// ---------------------------------------------------------------------------------------------
// Game functions and hooks.
struct NearbyEntry {
    void* actor;
    float distanceSquared; // part of the game's element layout (16 bytes); not read here
};
struct NearbyVector {
    NearbyEntry *begin, *end, *capacity;
};
struct Area {
    float left, right, top, bottom;
};
struct Color {
    float r, g, b, a;
};
struct Measure {
    float   scale, padding;
    bool    shadow, colorCodes, hideHyphen;
    int32_t alignment;
};
static_assert(sizeof(Measure) == 16);
struct Caret {
    int  position;
    bool visible;
};
struct BlockPos {
    int x, y, z;
};

using FetchNearbyFn  = NearbyVector (*)(void*, Vec3 const&, int);
using ActorTestFn    = bool (*)(void*);
using GetNameTagFn   = std::string (*)(void*);
using IsSolidFn      = bool (*)(void*, BlockPos const&);
using LineLengthFn   = int (*)(void*, void*, std::string const&, float, bool);
using FillFn         = void (*)(void*, Area const&, Color const&, float);
using FlushFn        = void (*)(void*, float, std::optional<float>);
using ClipFn         = Area (*)(void*);
using DrawTextFn     = void (*)(void*, void*, Area const&, std::string&&, Color const&, float, std::int32_t,
                                Measure const&, Caret const&);
using DrawTextViewFn = void (*)(void*, void*, Area const&, std::string_view, Color const&, float, std::int32_t,
                                Measure const&, Caret const&);
using TickFn         = void (*)(void*);
using RenderLevelFn  = void (*)(void*, void*, void*);
using FovFn          = float (*)(void*, float, bool); // LevelRendererPlayer::getFov(float, bool enableVariableFOV)
using PerspectiveFn  = int (*)(void*);
using FinishFn       = void (*)(void*);

TickFn        tickOriginal{};
RenderLevelFn renderOriginal{};
FovFn         fovOriginal{};
PerspectiveFn perspectiveOriginal{};
DrawTextFn    drawOriginal{};
DrawTextViewFn drawViewOriginal{};
FinishFn      finishOriginal{};
// libminecraftpe.so's own operator delete, for memory the game allocated (as BedrockTools does).
void (*gameDelete)(void*){};

template <class T>
T function(Id id) {
    auto const address = resolve(id);
    return address ? reinterpret_cast<T>(address) : nullptr;
}

// ---------------------------------------------------------------------------------------------
// State shared between the game tick, the world pass and the UI pass.
struct Settings {
    float maxDistance = 24;
    bool  showPlayers = false;
};

struct Label {
    Vec3        previousAnchor, anchor;
    std::string text;
    std::optional<float> fraction;
};

struct Snapshot {
    Clock::time_point  captured;
    std::vector<Label> labels;
    // Tick interval this snapshot completes (seconds); render() divides by it so anchor
    // interpolation uses the same measured span as the camera rotation lerp.
    float interval{0.05f};
};

struct Camera {
    std::optional<RenderView> matrices;
    std::optional<CameraBasis> renderBasis;
    Vec3              position{};
    float             pitch = 0, yaw = 0, fov = 0;
    int               perspective = 0;
    std::uint64_t     frame = 0;
    Clock::time_point captured{};
};

std::atomic_bool         active{}, layoutWarned{};
std::atomic_uint         inFlight{};
std::mutex               stateLock;
Settings                 settings;
Camera                   camera;
// The player object is only touched on the tick thread. Rotation values are copied there, and the
// render pass reads only those copied floats while the tick is recent, never the player pointer.
float                    playerPitch = 0, playerYaw = 0;
bool                     hasRotation{};
Clock::time_point        rotationTicked{};
// Previous tick sample, kept so the render pass can interpolate the 20 Hz rotation up to frame
// rate instead of stepping once per tick while the camera turns.
float                    prevPlayerPitch = 0, prevPlayerYaw = 0;
Clock::time_point        prevRotationTicked{};
std::shared_ptr<Snapshot const> snapshot;
std::uint64_t            drawnFrame = 0;
thread_local void*       fontContext{};
thread_local void*       currentFont{};
thread_local bool        drawing{};
thread_local int         hookDepth = 0;

struct Guard {
    Guard() {
        ++inFlight;
        ++hookDepth;
    }
    ~Guard() {
        --hookDepth;
        --inFlight;
    }
};

// ---------------------------------------------------------------------------------------------
// Entity components (parsing in HealthReader.hpp).
std::atomic<std::size_t> componentStride{0};

std::optional<Health> actorHealth(void* actor) {
    auto const* context = static_cast<std::byte const*>(actor) + offsets::ActorEntityContext;
    auto const  read    = readHealth(context, componentStride);
    if (read.learned) NEAT_LOG(ANDROID_LOG_INFO, "AttributesComponent stride 0x%zx", read.learned);
    if (read.status == HealthStatus::LayoutMismatch && !layoutWarned.exchange(true))
        NEAT_LOG(ANDROID_LOG_WARN, "Attribute layout check failed (%zu keys); health bars are hidden", read.keyCount);
    if (read.status != HealthStatus::Ok) return std::nullopt;
    return read.health;
}

// ---------------------------------------------------------------------------------------------
// Occlusion: walk the voxels between the camera and a point and stop at a solid block.
bool blocked(void* blockSource, Vec3 from, Vec3 to) {
    static auto const isSolid = function<IsSolidFn>(Id::BlockSourceIsSolidBlockingBlock);
    if (!isSolid) return false;
    Vec3 const  delta  = to - from;
    float const length = std::sqrt(dot(delta, delta));
    if (!(length > 0)) return false;
    // Half-block steps halve the loop cost on mobile while still visiting every block the line
    // crosses (duplicates are skipped below). Capped to bound a long diagonal ray.
    int const steps = std::min(128, static_cast<int>(std::ceil(length * 2)));
    BlockPos  last{INT32_MIN, INT32_MIN, INT32_MIN};
    // Skip the first and the last half block: the camera and the mob may stand inside them.
    for (int step = 1; step < steps - 1; ++step) {
        Vec3 const point = from + delta * (static_cast<float>(step) / steps);
        BlockPos const pos{static_cast<int>(std::floor(point.x)), static_cast<int>(std::floor(point.y)),
                           static_cast<int>(std::floor(point.z))};
        if (pos.x == last.x && pos.y == last.y && pos.z == last.z) continue;
        last = pos;
        if (isSolid(blockSource, pos)) return true;
    }
    return false;
}

// Actor::getNameTag builds its result with the game's allocator, while this library carries
// its own libc++ (linked statically). The game constructs the string straight into `storage`;
// it is copied, and a heap buffer goes back to the game's operator delete rather than being
// freed by this library's libc++, the same way the nearby-actor list is released.
std::string nameTag(void* actor) {
    static auto const getNameTag = function<GetNameTagFn>(Id::ActorGetNameTag);
    if (!getNameTag) return {};
    alignas(std::string) std::byte storage[sizeof(std::string)];
    auto* const raw = ::new (static_cast<void*>(storage)) std::string(getNameTag(actor));
    std::string copy;
    auto const  size = raw->size();
    bool const  heap = usesHeapBuffer(*raw);
    auto const* data = raw->data();
    // A different libc++ layout or a bad return value shows up as an implausible size or pointer:
    // treat it as an empty name instead of reading or freeing it.
    if (size <= kMaxNameTagBytes && (!heap || plausible(data))) copy.assign(data, size);
    if (heap && gameDelete && plausible(data)) gameDelete(const_cast<char*>(data));
    // raw is not destroyed: its buffer, if any, has just been released.
    return copy;
}

std::string displayName(void* actor, bool player) {
    std::string name;
    if (player) {
        // The player name is only copied; the game keeps ownership of the original.
        auto const* raw  = reinterpret_cast<std::string const*>(static_cast<std::byte const*>(actor) + offsets::PlayerName);
        auto const  size = raw->size();
        bool const  heap = usesHeapBuffer(*raw);
        auto const* data = raw->data();
        if (size <= kMaxNameTagBytes && (!heap || plausible(data))) name.assign(data, size);
    } else {
        name = nameTag(actor);
    }
    sanitizeLabel(name, kMaxNameBytes);
    return name;
}

std::string formatNumber(float value) {
    // Same as the Windows build, which shows whole hit points. A living mob with a tiny positive
    // value is shown as at least 1, never 0.
    return std::to_string(std::max(1, static_cast<int>(std::ceil(value - 0.001f))));
}

void collect(void* player) {
    using namespace offsets;
    static auto const fetchNearby = function<FetchNearbyFn>(Id::ActorFetchNearbyActorsSorted);
    static auto const isPlayer    = function<ActorTestFn>(Id::ActorIsPlayer);
    static auto const isInvisible = function<ActorTestFn>(Id::ActorIsInvisible);
    if (!fetchNearby) return;

    auto const  now = Clock::now();
    bool        haveRotation = false;
    float       pitch = 0, yaw = 0;
    // Read the rotation component here, on the tick thread, and share only the two floats.
    if (plausible(player)) {
        auto const* rotation = field<void const*>(player, ActorRotation);
        if (plausible(rotation)) {
            pitch = field<float>(rotation, 0);
            yaw   = field<float>(rotation, 4);
            haveRotation = std::isfinite(pitch) && std::isfinite(yaw);
        }

    }
    Camera   view;
    Settings config;
    {
        std::lock_guard lock(stateLock);
        if (haveRotation && hasRotation) {
            prevPlayerPitch    = playerPitch;
            prevPlayerYaw      = playerYaw;
            prevRotationTicked = rotationTicked;
        } else {
            prevPlayerPitch    = pitch;
            prevPlayerYaw      = yaw;
            prevRotationTicked = now;
        }
        playerPitch    = pitch;
        playerYaw      = yaw;
        hasRotation    = haveRotation;
        rotationTicked = now;
        view           = camera;
        config         = settings;
    }
    void* dimension = field<void*>(player, ActorDimension);
    if (!plausible(dimension) || view.captured == Clock::time_point{} || now - view.captured > kSnapshotLifetime) {
        std::lock_guard lock(stateLock);
        snapshot.reset();
        return;
    }
    void* blockSource = field<void*>(dimension, DimensionBlockSource);

    auto result = fetchNearby(player, Vec3{config.maxDistance, config.maxDistance, config.maxDistance}, kMobActorType);
    struct Release {
        NearbyVector& vector;
        ~Release() {
            if (vector.begin && gameDelete) gameDelete(vector.begin);
        }
    } release{result};
    auto const beginAddress = reinterpret_cast<std::uintptr_t>(result.begin);
    auto const endAddress   = reinterpret_cast<std::uintptr_t>(result.end);
    auto const entryBytes   = endAddress >= beginAddress ? endAddress - beginAddress : 0;
    if (!beginAddress || entryBytes % sizeof(NearbyEntry) != 0 ||
        entryBytes / sizeof(NearbyEntry) > kMaxNearbyEntries) {
        std::lock_guard lock(stateLock);
        snapshot.reset();
        return;
    }
    auto const  entryCount = entryBytes / sizeof(NearbyEntry);

    auto next = std::make_shared<Snapshot>(Snapshot{now, {}});
    if (prevRotationTicked < rotationTicked) {
        float const span = std::chrono::duration<float>(rotationTicked - prevRotationTicked).count();
        if (span >= 0.01f && span <= 0.25f) next->interval = span;
    }
    float const limitSquared = config.maxDistance * config.maxDistance;
    // Count every entry examined, not just the ones that got as far as health/occlusion, so the
    // bound also limits work on a dense actor list.
    auto const examined = std::min(entryCount, kMaxVisibilityChecks);
    for (std::size_t index = 0; index < examined; ++index) {
        void* actor = result.begin[index].actor;
        if (!plausible(actor) || actor == player || field<void*>(actor, ActorDimension) != dimension) continue;
        bool const playerActor = isPlayer ? isPlayer(actor) : false;
        if (playerActor ? !config.showPlayers : !(field<std::uint32_t>(actor, ActorCategories) & kMobCategory))
            continue;
        if (isInvisible && isInvisible(actor)) continue;
        auto const* state = field<std::byte const*>(actor, ActorStateVector);
        auto const* shape = field<std::byte const*>(actor, ActorAABBShape);
        // Both components hold only floats, so pool entries are 4-byte aligned (seen on 1.26.71.1).
        if (!plausible(state, alignof(float)) || !plausible(shape, alignof(float))) continue;
        Vec3 const min = field<Vec3>(shape, 0), max = field<Vec3>(shape, 12);
        if (!finite(min) || !finite(max) || !(max.x - min.x > 0.01f && max.y - min.y > 0.01f && max.z - min.z > 0.01f))
            continue;
        Vec3 const anchor{(min.x + max.x) * 0.5f, max.y + 0.14f, (min.z + max.z) * 0.5f};
        Vec3 const offset = anchor - view.position;
        if (!(dot(offset, offset) <= limitSquared)) continue;

        auto health = actorHealth(actor);
        if (!health && !playerActor) continue;
        auto const sample = [&](float height) {
            return Vec3{anchor.x, min.y + (max.y - min.y) * height, anchor.z};
        };
        if (plausible(blockSource) && blocked(blockSource, view.position, sample(0.85f)) &&
            blocked(blockSource, view.position, sample(0.50f)))
            continue;

        std::optional<float> fraction;
        std::string          numbers = "HP ?";
        if (health) {
            float const current = std::clamp(health->current, 0.0f, health->max);
            if (current <= 0) continue;
            fraction = current / health->max;
            numbers  = formatNumber(current) + "/" + formatNumber(health->max);
        }
        auto name = displayName(actor, playerActor);
        if (!name.empty()) {
            // Reserve room for "  " and the health numbers, then keep the whole label inline.
            auto const reserved = numbers.size() + 2;
            if (reserved < kMaxInlineLabelBytes) sanitizeLabel(name, kMaxInlineLabelBytes - reserved);
            else name.clear();
        }
        auto text = name.empty() ? numbers : name + "  " + numbers;
        if (text.size() > kMaxInlineLabelBytes) sanitizeLabel(text, kMaxInlineLabelBytes);

        Vec3 const position = field<Vec3>(state, 0), previous = field<Vec3>(state, 12);
        Vec3 const motion   = finite(position) && finite(previous) ? position - previous : Vec3{0, 0, 0};
        next->labels.push_back({anchor - motion, anchor, std::move(text), fraction});
        if (next->labels.size() == kMaxLabels) break;
    }

    std::lock_guard lock(stateLock);
    if (active) snapshot = next->labels.empty() ? nullptr : std::move(next);
}

// ---------------------------------------------------------------------------------------------
// Hooks.
void tick(void* player) {
    Guard guard;
    tickOriginal(player);
    if (!active || !plausible(player)) return;
    collect(player);
}

void renderLevel(void* renderer, void* context, void* view) {
    Guard guard;
    renderOriginal(renderer, context, view);
    if (!active || !plausible(renderer)) return;
    auto const* levelRendererPlayer = field<std::byte const*>(renderer, offsets::LevelRendererPlayer);
    if (!plausible(levelRendererPlayer)) return;
    Vec3 const position = field<Vec3>(levelRendererPlayer, offsets::CameraPosition);
    if (!finite(position)) return;
    static bool const compatible = cameraLayoutMatches(resolve(Id::RenderLevel));
    auto matrices = compatible ? captureView(reinterpret_cast<uintptr_t>(levelRendererPlayer)) : std::nullopt;
    // World camera is embedded, so this path needs no external stack pointers or syscalls.
    auto const live = !matrices && verifiedWorldCamera()
        ? inverseBasis(field<Matrix>(levelRendererPlayer, 0x708 + 0xd8)) : std::nullopt;

    auto const      now = Clock::now();
    std::lock_guard lock(stateLock);
    // No recent tick (the world was left, or a new one has not ticked yet): the copied rotation
    // may belong to a previous player, so drop it and wait for a fresh tick.
    if (!hasRotation || now - rotationTicked > kSnapshotLifetime) {
        hasRotation = false;
        return;
    }
    camera.position = position;
    camera.matrices = matrices;
    camera.renderBasis = live;
    static unsigned reportedModes = 0; // protected by stateLock
    unsigned const mode = matrices ? 1u : live ? 2u : 4u;
    if (!(reportedModes & mode)) {
        reportedModes |= mode;
        NEAT_LOG(ANDROID_LOG_INFO, "Camera source=%s, layout=%d, stack=%d",
                 matrices ? "matrices" : live ? "inverse-view" : "tick",
                 int(verifiedWorldCamera()), int(compatible));
    }
    if (matrices || live) {
        camera.captured = now;
        ++camera.frame;
        return;
    }
    // Rotation is copied on the tick thread (20 Hz); camera position updates per frame. Replay the
    // previous tick interval like the engine does with mRotPrev->mRot: render prev->current over
    // the interval after the current sample, so a turning camera moves continuously (lagging the
    // newest sample by at most one tick) instead of stepping at each tick.
    float pitchNow = playerPitch, yawNow = playerYaw;
    if (prevRotationTicked < rotationTicked) {
        float const span = std::chrono::duration<float>(rotationTicked - prevRotationTicked).count();
        if (span > 0) {
            float const s = std::clamp(std::chrono::duration<float>(now - rotationTicked).count() / span, 0.0f, 1.0f);
            pitchNow = prevPlayerPitch + (playerPitch - prevPlayerPitch) * s;
            float yawDelta = playerYaw - prevPlayerYaw;
            while (yawDelta > 180.0f) yawDelta -= 360.0f;
            while (yawDelta < -180.0f) yawDelta += 360.0f;
            yawNow = prevPlayerYaw + yawDelta * s;
        }
    }
    camera.pitch    = pitchNow;
    camera.yaw      = yawNow;
    camera.captured = now;
    ++camera.frame;
}

float fov(void* self, float delta, bool enableVariableFOV) {
    Guard guard;
    float const value = fovOriginal(self, delta, enableVariableFOV);
    if (active && std::isfinite(value) && value > 1 && value < 179) {
        std::lock_guard lock(stateLock);
        camera.fov = value;
    }
    return value;
}

int perspective(void* self) {
    Guard guard;
    int const value = perspectiveOriginal(self);
    if (active) {
        std::lock_guard lock(stateLock);
        camera.perspective = value;
    }
    return value;
}

void drawText(void* ctx, void* font, Area const& area, std::string&& text, Color const& color, float alpha,
              std::int32_t alignment, Measure const& measure, Caret const& caret) {
    Guard guard;
    if (active && !drawing) {
        fontContext = ctx;
        currentFont = font;
    }
    drawOriginal(ctx, font, area, std::move(text), color, alpha, alignment, measure, caret);
}

void drawTextView(void* ctx, void* font, Area const& area, std::string_view text, Color const& color, float alpha,
                  std::int32_t alignment, Measure const& measure, Caret const& caret) {
    Guard guard;
    if (active && !drawing) {
        fontContext = ctx;
        currentFont = font;
    }
    drawViewOriginal(ctx, font, area, text, color, alpha, alignment, measure, caret);
}

void render(void* ctx, void* font) {
    static auto const clipping   = function<ClipFn>(Id::MinecraftUIRenderContextGetFullClippingRectangle);
    static auto const lineLength = function<LineLengthFn>(Id::MinecraftUIRenderContextGetLineLength);
    static auto const fill       = function<FillFn>(Id::MinecraftUIRenderContextFillRectangle);
    static auto const flush      = function<FlushFn>(Id::MinecraftUIRenderContextFlushText);
    if (!clipping || !lineLength || !fill || !flush) return;

    Camera                          view;
    std::shared_ptr<Snapshot const> labels;
    {
        std::lock_guard lock(stateLock);
        if (camera.frame == drawnFrame) return; // Once per world frame, in the first full-screen pass.
        view   = camera;
        labels = snapshot;
    }
    auto const now = Clock::now();
    if (!labels || labels->labels.empty() || (!view.matrices && view.fov <= 0) || now - view.captured > kSnapshotLifetime ||
        now - labels->captured > kSnapshotLifetime)
        return;
    auto const clip = clipping(ctx);
    if (!(clip.left == 0 && clip.top == 0 && clip.right >= 160 && clip.bottom >= 100 && clip.right <= 16384 &&
          clip.bottom <= 16384))
        return;
    {
        std::lock_guard lock(stateLock);
        drawnFrame = view.frame;
    }
    // Perspective 2 is the front-facing third-person view (unverified on 1.26.71.1).
    auto basis = view.renderBasis;
    if (!view.matrices && !basis)
        basis = basisFromRotation(view.pitch, view.yaw, view.perspective == 2);
    if (!view.matrices && !basis) return;

    float const width = clip.right, height = clip.bottom;
    float const interval = labels->interval >= 0.01f && labels->interval <= 0.25f ? labels->interval : 0.05f;
    float const alpha = std::clamp(std::chrono::duration<float>(now - labels->captured).count() / interval, 0.0f, 1.0f);
    struct Projected {
        Label const* label;
        ScreenPoint  point;
    };
    std::vector<Projected> projected;
    projected.reserve(labels->labels.size());
    for (auto const& label : labels->labels) {
        Vec3 const anchor = label.previousAnchor + (label.anchor - label.previousAnchor) * alpha;
        auto const point = view.matrices ? view.matrices->screen(anchor - view.position, width, height)
                                         : project(anchor - view.position, *basis, view.fov, width, height);
        if (point)
            projected.push_back({&label, *point});
    }
    // Far labels first so near ones end up on top.
    std::sort(projected.begin(), projected.end(),
              [](auto const& a, auto const& b) { return a.point.depth > b.point.depth; });
    for (auto const& [label, point] : projected) {
        float const scale = view.matrices
            ? std::clamp(height * view.matrices->projection[5] * 0.021f / point.depth, 0.62f, 0.94f)
            : labelScale(height, view.fov, point.depth);
        int const   measured  = lineLength(ctx, font, label->text, scale, false);
        float const textWidth = measured > 0 ? static_cast<float>(measured) : 0.0f;
        float const halfWidth = std::max(25 * scale, textWidth * 0.5f + 3);
        float const x0 = point.x - halfWidth, x1 = point.x + halfWidth;
        float const y1 = point.y, y0 = y1 - 14 * scale;
        if (x0 < 0 || x1 > width || y0 < 0 || y1 > height) continue;

        fill(ctx, {x0, x1, y0, y1}, {12 / 255.f, 15 / 255.f, 18 / 255.f, 1}, 0.85f);
        float const trackLeft = x0 + 2, trackRight = x1 - 2, trackTop = y1 - 4 * scale, trackBottom = y1 - scale;
        float split = trackLeft;
        if (label->fraction) {
            auto const color = healthColor(*label->fraction);
            split = trackLeft + (trackRight - trackLeft) * std::clamp(*label->fraction, 0.0f, 1.0f);
            if (split > trackLeft) fill(ctx, {trackLeft, split, trackTop, trackBottom}, {color.r, color.g, color.b, 1}, 1);
        }
        if (split < trackRight)
            fill(ctx, {split, trackRight, trackTop, trackBottom}, {59 / 255.f, 62 / 255.f, 66 / 255.f, 1}, 1);
        // label->text is capped to kMaxInlineLabelBytes, so this temporary stays in libc++'s SSO
        // buffer: the game never has to free a heap buffer owned by this library's allocator.
        if (drawViewOriginal)
            drawViewOriginal(ctx, font, {x0, x1, y0 + scale, trackTop}, label->text, {1, 1, 1, 1}, 1, 2,
                             Measure{scale, 0, true, false, false, 2}, Caret{0, false});
        else
            drawOriginal(ctx, font, {x0, x1, y0 + scale, trackTop}, std::string(label->text), {1, 1, 1, 1}, 1, 2,
                         Measure{scale, 0, true, false, false, 2}, Caret{0, false});
        // Flush per label so a nearer label's background covers farther text.
        flush(ctx, 0.016f, std::nullopt);
    }
}

void finish(void* ctx) {
    Guard guard;
    if (active && !drawing && ctx && ctx == fontContext && currentFont) {
        drawing = true;
        render(ctx, currentFont);
        drawing = false;
    }
    if (ctx == fontContext) fontContext = currentFont = nullptr;
    finishOriginal(ctx);
}

struct Hook {
    Id    id;
    void* callback;
    void** original;
    bool  installed{};
};
template <class T>
Hook binding(Id id, T callback, T& original) {
    return {id, reinterpret_cast<void*>(callback), reinterpret_cast<void**>(&original)};
}
Hook hooks[]{
    binding(Id::NormalTick, tick, tickOriginal),
    binding(Id::RenderLevel, renderLevel, renderOriginal),
    binding(Id::GetFov, fov, fovOriginal),
    binding(Id::GetPerspective, perspective, perspectiveOriginal),
    binding(Id::MinecraftUIRenderContextDrawText, drawText, drawOriginal),
    binding(Id::MinecraftUIRenderContextDrawTextView, drawTextView, drawViewOriginal),
    binding(Id::MinecraftUIRenderContextFinish, finish, finishOriginal),
};

void resetState() {
    std::lock_guard lock(stateLock);
    snapshot.reset();
    camera         = {};
    playerPitch    = 0;
    playerYaw      = 0;
    hasRotation    = false;
    rotationTicked = {};
    prevPlayerPitch    = 0;
    prevPlayerYaw      = 0;
    prevRotationTicked = {};
    drawnFrame     = 0;
}

// preloader's unhook() rewrites the target's prologue without suspending other threads, so a
// detour must never be removed while the game could enter it. LeviLauncher keeps loaded mod
// libraries mapped and preloader never dlclose()s them, so disable/unload leaves the detours in
// place and only turns the callbacks into pass-through by clearing `active`. This also removes
// the unhook-vs-execution race.
bool stop() {
    active = false;
    // disable/unload from inside this mod's own hook: cannot wait for ourselves, and the detours
    // stay installed, so leave the state alone (the callbacks are pass-through while inactive).
    if (hookDepth > 0) return true;
    auto const deadline = Clock::now() + 500ms;
    while (inFlight.load(std::memory_order_acquire) && Clock::now() < deadline) std::this_thread::yield();
    if (inFlight.load(std::memory_order_acquire)) {
        NEAT_LOG(ANDROID_LOG_WARN, "Disable deferred: hook callbacks still running");
        return true;
    }
    resetState();
    return true;
}

// Minimal reader for the flat config.json this mod writes.
std::optional<std::string> jsonValue(std::string const& json, std::string_view key) {
    auto const quoted = "\"" + std::string(key) + "\"";
    auto       at     = json.find(quoted);
    if (at == std::string::npos) return std::nullopt;
    at = json.find(':', at + quoted.size());
    if (at == std::string::npos) return std::nullopt;
    auto const begin = json.find_first_not_of(" \t\r\n", at + 1);
    if (begin == std::string::npos || begin >= json.size() || json[begin] == ',' || json[begin] == '}')
        return std::nullopt;
    auto const end = json.find_first_of(",}\r\n", begin);
    auto value = json.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.pop_back();
    if (value.empty()) return std::nullopt;
    return value;
}

Settings loadSettings(std::filesystem::path const& directory) {
    Settings        result;
    auto const      path = directory / "config.json";
    std::error_code error;
    if (!std::filesystem::exists(path, error))
        std::ofstream(path) << "{\n  \"maxDistance\": 24,\n  \"showPlayers\": false\n}\n";
    std::ifstream     input(path);
    std::string const json{std::istreambuf_iterator<char>{input}, {}};
    if (auto value = jsonValue(json, "showPlayers")) result.showPlayers = *value == "true";
    if (auto value = jsonValue(json, "maxDistance")) {
        char* end = nullptr;
        float const distance = std::strtof(value->c_str(), &end);
        while (end && *end && std::isspace(static_cast<unsigned char>(*end))) ++end;
        if (end != value->c_str() && end && *end == '\0' && std::isfinite(distance))
            result.maxDistance = std::clamp(distance, 4.0f, 48.0f);
    }
    return result;
}

} // namespace

class Mod {
public:
    static Mod& instance() {
        static Mod mod;
        return mod;
    }
    bool load(pl::mod::ModContext&) { return true; }
    bool enable(pl::mod::ModContext& context) {
        if (active) return true;
        auto const directory = context.modRootPath() / "config";
        auto const flag = directory / "enable-1.26.71.1.txt";
        if (!enabledForVersion(flag)) {
            NEAT_LOG(ANDROID_LOG_INFO, "Disabled: %s", flag.c_str());
            return true;
        }
        auto const loaded = loadSettings(directory);

        if (!resolveAll()) {
            for (std::size_t i = 0; i < SignatureCount; ++i) {
                auto const id = static_cast<Id>(i);
                if (!resolve(id)) { auto const name = signatureName(id); NEAT_LOG(ANDROID_LOG_ERROR, "Unresolved %.*s", static_cast<int>(name.size()), name.data()); }
            }
            return false;
        }
        if (void* library = dlopen("libminecraftpe.so", RTLD_NOW | RTLD_NOLOAD)) {
            // Free the actor list and name tags with the game's allocator, as BedrockTools does.
            gameDelete = reinterpret_cast<void (*)(void*)>(dlsym(library, "_ZdlPv"));
            dlclose(library);
        }
        if (!gameDelete) {
            NEAT_LOG(ANDROID_LOG_ERROR, "operator delete not found in libminecraftpe.so");
            return false;
        }
        resetState();
        {
            std::lock_guard lock(stateLock);
            settings = loaded;
        }
        // Detours left installed by an earlier disable are reused; only install missing ones.
        // `active` stays false until all hooks are in place, so callbacks are pass-through.
        for (auto& hook : hooks) {
            if (hook.installed) continue;
            if (pl::memory::hook(reinterpret_cast<void*>(resolve(hook.id)), hook.callback, hook.original,
                                 pl::memory::HookPriority::Normal)
                != 0) {
                auto const name = signatureName(hook.id);
                NEAT_LOG(ANDROID_LOG_ERROR, "Hook failed %.*s", static_cast<int>(name.size()), name.data());
                return false;
            }
            hook.installed = true;
        }
        layoutWarned = false;
        active = true;
        NEAT_LOG(ANDROID_LOG_INFO, "Health bars enabled (max distance %.0f)", loaded.maxDistance);
        return true;
    }
    bool disable(pl::mod::ModContext&) { return stop(); }
    bool unload(pl::mod::ModContext&) { return stop(); }
};

} // namespace neat::android

// Export the loader's registration ABI directly. Keep lifecycle callbacks in Neat.
extern "C" PL_EXPORT pl::mod::ModRegistration* PLGetModRegistration() {
    using Mod = neat::android::Mod;
    using Context = pl::mod::ModContext;
    static pl::mod::ModRegistration registration{
        &Mod::instance(),
        [](void* self, Context& ctx) { return static_cast<Mod*>(self)->load(ctx); },
        [](void* self, Context& ctx) { return static_cast<Mod*>(self)->enable(ctx); },
        [](void* self, Context& ctx) { return static_cast<Mod*>(self)->disable(ctx); },
        [](void* self, Context& ctx) { return static_cast<Mod*>(self)->unload(ctx); },
    };
    return &registration;
}
