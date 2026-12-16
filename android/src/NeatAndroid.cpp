// Neat health bars for Minecraft Bedrock 1.26.70 (arm64-v8a) on LeviLauncher Android.
// ABI, offsets and the entity-registry lookup are adapted from QYCottage/BedrockTools
// (MIT, Copyright (c) 2026 RadiantByte, commit 4e44324d). See THIRD_PARTY_NOTICES.md.
// The attribute layout follows the LeviLamina 26.60 headers and is checked at run time.
#include "Projection.hpp"
#include "Signatures.hpp"

#include <android/log.h>
#include <dlfcn.h>
#include <pl/Mod.hpp>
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
// Layout of Minecraft 1.26.70 arm64 objects (BedrockTools 4e44324d unless noted).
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

constexpr std::size_t ContextRegistry = 0x8, ContextEntity = 0x10;
constexpr std::size_t RegistryBuckets = 0x38, RegistryBucketsEnd = 0x40;
constexpr std::size_t RegistryNodes = 0x50, RegistryNodesEnd = 0x58;
constexpr std::size_t StorageSparse = 0x8, StorageSparseEnd = 0x10;
constexpr std::size_t StoragePayload = 0x50, StoragePayloadEnd = 0x58;
constexpr std::size_t SparsePage = 2048, PackedPage = 128;
constexpr std::uint32_t IndexMask = 0x3FFFF, GenerationMask = 0xFFFC0000;

// LeviLamina 26.60 headers: AttributesComponent { BaseAttributeMap { brstd::flat_map<uint,
// AttributeInstance> (keys vector, values vector) } }. AttributeInstance is 0x80 bytes with
// mAttribute at 0, mCurrentMaxValue at 0x70 and mCurrentValue at 0x74. Attribute holds its
// id at 4 and the FNV-1a 64 hash of its name at 8 (HashedString::mStrHash).
constexpr std::size_t MapKeys = 0x0, MapKeysEnd = 0x8, MapValues = 0x18, MapValuesEnd = 0x20;
constexpr std::size_t AttributeInstanceSize = 0x80;
constexpr std::size_t InstanceAttribute = 0x0, InstanceMax = 0x70, InstanceCurrent = 0x74;
constexpr std::size_t AttributeIdValue = 0x4, AttributeNameHash = 0x8;
} // namespace offsets

constexpr std::uint32_t kAttributesComponent = fnv1a32("AttributesComponent");
constexpr std::uint64_t kHealthName          = fnv1a64("minecraft:health");
constexpr int           kMobActorType        = 0x100;
constexpr std::uint32_t kMobCategory         = 2;
constexpr auto          kSnapshotLifetime    = 250ms;
constexpr std::size_t   kMaxVisibilityChecks = 64;
constexpr std::size_t   kMaxLabels           = 24;

template <class T>
T field(void const* base, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<std::byte const*>(base) + offset, sizeof(T));
    return value;
}

bool plausible(void const* pointer) {
    auto const address = reinterpret_cast<std::uintptr_t>(pointer);
    return address >= 0x10000 && address % alignof(void*) == 0;
}

// ---------------------------------------------------------------------------------------------
// Game functions and hooks.
struct NearbyEntry {
    void* actor;
    float distanceSquared;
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
using LineLengthFn   = float (*)(void*, void*, std::string const&, float, bool);
using FillFn         = void (*)(void*, Area const&, Color const&, float);
using FlushFn        = void (*)(void*, float, std::optional<float>);
using ClipFn         = Area (*)(void*);
using DrawTextFn     = void (*)(void*, void*, Area const&, std::string&&, Color const&, float, std::uint8_t,
                                Measure const&, Caret const&);
using TickFn         = void (*)(void*);
using RenderLevelFn  = void (*)(void*, void*, void*);
using FovFn          = float (*)(void*, float, int);
using PerspectiveFn  = int (*)(void*);
using FinishFn       = void (*)(void*);

TickFn        tickOriginal{};
RenderLevelFn renderOriginal{};
FovFn         fovOriginal{};
PerspectiveFn perspectiveOriginal{};
DrawTextFn    drawOriginal{};
FinishFn      finishOriginal{};
void (*releaseNearby)(void*){};

template <class T>
T function(Id id) {
    return reinterpret_cast<T>(resolve(id));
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
    void*              dimension;
    Clock::time_point  captured;
    std::vector<Label> labels;
};

struct Camera {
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
void*                    localPlayer{};
std::shared_ptr<Snapshot const> snapshot;
std::uint64_t            drawnFrame = 0;
thread_local void*       fontContext{};
thread_local void*       currentFont{};
thread_local bool        drawing{};

struct Guard {
    Guard() { ++inFlight; }
    ~Guard() { --inFlight; }
};

// ---------------------------------------------------------------------------------------------
// Entity components.
void const* component(void const* context, std::uint32_t id, std::size_t stride) {
    using namespace offsets;
    auto const* registry = field<void const*>(context, ContextRegistry);
    if (!plausible(registry)) return nullptr;
    auto const* buckets    = field<std::size_t const*>(registry, RegistryBuckets);
    auto const* bucketsEnd = field<std::size_t const*>(registry, RegistryBucketsEnd);
    auto const* nodes      = field<std::byte const*>(registry, RegistryNodes);
    auto const* nodesEnd   = field<std::byte const*>(registry, RegistryNodesEnd);
    if (!buckets || bucketsEnd <= buckets || !nodes || nodesEnd <= nodes) return nullptr;
    auto const bucketCount = static_cast<std::size_t>(bucketsEnd - buckets);
    auto const nodeCount   = static_cast<std::size_t>(nodesEnd - nodes) / 0x20;
    if (bucketCount & (bucketCount - 1)) return nullptr;
    void const* storage = nullptr;
    auto        index   = buckets[(bucketCount - 1) & id];
    for (auto remaining = nodeCount; remaining && index < nodeCount; --remaining) {
        auto const* node = nodes + index * 0x20;
        if (field<std::uint32_t>(node, 0x8) == id) {
            storage = field<void const*>(node, 0x10);
            break;
        }
        index = field<std::size_t>(node, 0x0);
    }
    if (!plausible(storage)) return nullptr;

    auto const entity      = field<std::uint32_t>(context, ContextEntity);
    auto const entityIndex = entity & IndexMask;
    auto const page = [&](std::size_t begin, std::size_t end, std::size_t at) -> std::byte const* {
        auto const* first = field<std::byte const* const*>(storage, begin);
        auto const* last  = field<std::byte const* const*>(storage, end);
        return first && last > first && at < static_cast<std::size_t>(last - first) ? first[at] : nullptr;
    };
    auto const* sparse = page(StorageSparse, StorageSparseEnd, entityIndex / SparsePage);
    if (!sparse) return nullptr;
    auto const packed = field<std::uint32_t>(sparse, (entityIndex % SparsePage) * sizeof(std::uint32_t));
    if ((packed ^ (entity & GenerationMask)) >= IndexMask) return nullptr;
    auto const packedIndex = packed & IndexMask;
    auto const* payload = page(StoragePayload, StoragePayloadEnd, packedIndex / PackedPage);
    return payload ? payload + (packedIndex % PackedPage) * stride : nullptr;
}

struct Health {
    float current, max;
};

enum class MapCheck { Missing, Bad, NoHealth, Found };

MapCheck readMap(void const* map, Health& out, std::size_t& keyCount) {
    using namespace offsets;
    if (!plausible(map)) return MapCheck::Missing;
    auto const* keys      = field<std::uint32_t const*>(map, MapKeys);
    auto const* keysEnd   = field<std::uint32_t const*>(map, MapKeysEnd);
    auto const* values    = field<std::byte const*>(map, MapValues);
    auto const* valuesEnd = field<std::byte const*>(map, MapValuesEnd);
    if (!plausible(keys) || keysEnd <= keys || !plausible(values) || valuesEnd <= values) return MapCheck::Bad;
    auto const count = static_cast<std::size_t>(keysEnd - keys);
    keyCount = count;
    if (count > 64 || static_cast<std::size_t>(valuesEnd - values) != count * AttributeInstanceSize)
        return MapCheck::Bad;
    for (std::size_t i = 0; i < count; ++i) {
        auto const* instance  = values + i * AttributeInstanceSize;
        auto const* attribute = field<std::byte const*>(instance, InstanceAttribute);
        if (!plausible(attribute) || field<std::uint32_t>(attribute, AttributeIdValue) != keys[i]) return MapCheck::Bad;
        if (field<std::uint64_t>(attribute, AttributeNameHash) != kHealthName) continue;
        out = {field<float>(instance, InstanceCurrent), field<float>(instance, InstanceMax)};
        return MapCheck::Found;
    }
    return MapCheck::NoHealth;
}

// sizeof(AttributesComponent) on arm64. The LeviLamina header gives 80 bytes for Windows,
// where BaseAttributeMap ends with an 8-byte member function pointer; the Itanium ABI makes
// that pointer 16 bytes, so 88 is expected here. Both are tried and the first one whose
// attribute map passes the checks above is kept.
constexpr std::size_t kStrideCandidates[]{0x58, 0x50};
std::atomic<std::size_t> componentStride{0};

std::optional<Health> readHealth(void* actor) {
    auto const* context = static_cast<std::byte const*>(actor) + offsets::ActorEntityContext;
    auto const  known   = componentStride.load();
    std::size_t keyCount = 0;
    // The first slot of a page is at the same address for every stride, so it cannot tell them apart.
    bool const decisive = !known && component(context, kAttributesComponent, kStrideCandidates[0]) !=
                                        component(context, kAttributesComponent, kStrideCandidates[1]);
    for (auto const stride : kStrideCandidates) {
        if (known && stride != known) continue;
        Health      health{};
        auto const  result = readMap(component(context, kAttributesComponent, stride), health, keyCount);
        if (result == MapCheck::Missing) return std::nullopt;
        if (result == MapCheck::Bad) continue;
        if (decisive && componentStride.exchange(stride) == 0)
            NEAT_LOG(ANDROID_LOG_INFO, "AttributesComponent stride 0x%zx", stride);
        if (result != MapCheck::Found || !std::isfinite(health.current) || !std::isfinite(health.max) ||
            health.max <= 0 || health.max > 1e6f)
            return std::nullopt;
        return health;
    }
    if (!layoutWarned.exchange(true))
        NEAT_LOG(ANDROID_LOG_WARN, "Attribute layout check failed (%zu keys); health bars are hidden", keyCount);
    return std::nullopt;
}

// ---------------------------------------------------------------------------------------------
// Occlusion: walk the voxels between the camera and a point and stop at a solid block.
bool blocked(void* blockSource, Vec3 from, Vec3 to) {
    static auto const isSolid = function<IsSolidFn>(Id::BlockSourceIsSolidBlockingBlock);
    Vec3 const  delta  = to - from;
    float const length = std::sqrt(dot(delta, delta));
    if (!(length > 0)) return false;
    int const steps = std::min(256, static_cast<int>(std::ceil(length * 4)));
    BlockPos  last{INT32_MIN, INT32_MIN, INT32_MIN};
    // Skip the first and the last half block: the camera and the mob may stand inside them.
    for (int step = 2; step < steps - 1; ++step) {
        Vec3 const point = from + delta * (static_cast<float>(step) / steps);
        BlockPos const pos{static_cast<int>(std::floor(point.x)), static_cast<int>(std::floor(point.y)),
                           static_cast<int>(std::floor(point.z))};
        if (pos.x == last.x && pos.y == last.y && pos.z == last.z) continue;
        last = pos;
        if (isSolid(blockSource, pos)) return true;
    }
    return false;
}

std::string displayName(void* actor, bool player) {
    std::string name;
    if (player) {
        name = *reinterpret_cast<std::string const*>(static_cast<std::byte const*>(actor) + offsets::PlayerName);
    } else {
        static auto const getNameTag = function<GetNameTagFn>(Id::ActorGetNameTag);
        name = getNameTag(actor);
    }
    std::replace(name.begin(), name.end(), '\n', ' ');
    std::replace(name.begin(), name.end(), '\r', ' ');
    if (name.size() > 64) name.resize(64);
    return name;
}

std::string formatNumber(float value) {
    // Same as the Windows build, which shows whole hit points.
    return std::to_string(static_cast<int>(std::ceil(value - 0.001f)));
}

void collect(void* player) {
    using namespace offsets;
    static auto const fetchNearby = function<FetchNearbyFn>(Id::ActorFetchNearbyActorsSorted);
    static auto const isPlayer    = function<ActorTestFn>(Id::ActorIsPlayer);
    static auto const isInvisible = function<ActorTestFn>(Id::ActorIsInvisible);

    Camera   view;
    Settings config;
    {
        std::lock_guard lock(stateLock);
        localPlayer = player;
        view        = camera;
        config      = settings;
    }
    auto const now = Clock::now();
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
            if (vector.begin) releaseNearby(vector.begin);
        }
    } release{result};
    if (!result.begin || result.end < result.begin) {
        std::lock_guard lock(stateLock);
        snapshot.reset();
        return;
    }

    auto next = std::make_shared<Snapshot>(Snapshot{dimension, now, {}});
    float const limitSquared = config.maxDistance * config.maxDistance;
    std::size_t checks = 0;
    for (auto const* entry = result.begin; entry != result.end && checks < kMaxVisibilityChecks; ++entry) {
        void* actor = entry->actor;
        if (!plausible(actor) || actor == player || field<void*>(actor, ActorDimension) != dimension) continue;
        bool const playerActor = isPlayer(actor);
        if (playerActor ? !config.showPlayers : !(field<std::uint32_t>(actor, ActorCategories) & kMobCategory))
            continue;
        if (isInvisible(actor)) continue;
        auto const* state = field<std::byte const*>(actor, ActorStateVector);
        auto const* shape = field<std::byte const*>(actor, ActorAABBShape);
        if (!plausible(state) || !plausible(shape)) continue;
        Vec3 const min = field<Vec3>(shape, 0), max = field<Vec3>(shape, 12);
        if (!finite(min) || !finite(max) || !(max.x - min.x > 0.01f && max.y - min.y > 0.01f && max.z - min.z > 0.01f))
            continue;
        Vec3 const anchor{(min.x + max.x) * 0.5f, max.y + 0.14f, (min.z + max.z) * 0.5f};
        Vec3 const offset = anchor - view.position;
        if (!(dot(offset, offset) <= limitSquared)) continue;

        auto health = readHealth(actor);
        if (!health && !playerActor) continue;
        ++checks;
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
        auto text = name.empty() ? numbers : name + "  " + numbers;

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
    std::lock_guard lock(stateLock);
    if (!plausible(localPlayer)) return;
    auto const* rotation = field<std::byte const*>(localPlayer, offsets::ActorRotation);
    if (!plausible(rotation)) return;
    camera.position = position;
    camera.pitch    = field<float>(rotation, 0);
    camera.yaw      = field<float>(rotation, 4);
    camera.captured = Clock::now();
    ++camera.frame;
}

float fov(void* self, float delta, int world) {
    Guard guard;
    float const value = fovOriginal(self, delta, world);
    if (active && world && std::isfinite(value) && value > 1 && value < 179) {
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
              std::uint8_t alignment, Measure const& measure, Caret const& caret) {
    Guard guard;
    if (active && !drawing) {
        fontContext = ctx;
        currentFont = font;
    }
    drawOriginal(ctx, font, area, std::move(text), color, alpha, alignment, measure, caret);
}

void render(void* ctx, void* font) {
    static auto const clipping   = function<ClipFn>(Id::MinecraftUIRenderContextGetFullClippingRectangle);
    static auto const lineLength = function<LineLengthFn>(Id::MinecraftUIRenderContextGetLineLength);
    static auto const fill       = function<FillFn>(Id::MinecraftUIRenderContextFillRectangle);
    static auto const flush      = function<FlushFn>(Id::MinecraftUIRenderContextFlushText);

    Camera                          view;
    std::shared_ptr<Snapshot const> labels;
    {
        std::lock_guard lock(stateLock);
        if (camera.frame == drawnFrame) return; // Once per world frame, in the first full-screen pass.
        view   = camera;
        labels = snapshot;
    }
    auto const now = Clock::now();
    if (!labels || labels->labels.empty() || view.fov <= 0 || now - view.captured > kSnapshotLifetime ||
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
    // Perspective 2 is the front-facing third-person view (unverified on 1.26.70).
    auto const basis = basisFromRotation(view.pitch, view.yaw, view.perspective == 2);
    if (!basis) return;

    float const width = clip.right, height = clip.bottom;
    float const alpha = std::clamp(std::chrono::duration<float>(now - labels->captured).count() / 0.05f, 0.0f, 1.0f);
    struct Projected {
        Label const* label;
        ScreenPoint  point;
    };
    std::vector<Projected> projected;
    projected.reserve(labels->labels.size());
    for (auto const& label : labels->labels) {
        Vec3 const anchor = label.previousAnchor + (label.anchor - label.previousAnchor) * alpha;
        if (auto point = project(anchor - view.position, *basis, view.fov, width, height))
            projected.push_back({&label, *point});
    }
    // Far labels first so near ones end up on top.
    std::sort(projected.begin(), projected.end(),
              [](auto const& a, auto const& b) { return a.point.depth > b.point.depth; });
    for (auto const& [label, point] : projected) {
        float const scale     = labelScale(height, view.fov, point.depth);
        float const textWidth = lineLength(ctx, font, label->text, scale, false);
        float const halfWidth = std::max(25 * scale, (std::isfinite(textWidth) ? textWidth : 0) * 0.5f + 3);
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
    binding(Id::MinecraftUIRenderContextFinish, finish, finishOriginal),
};

bool stop() {
    active = false;
    while (inFlight.load()) std::this_thread::yield();
    bool ok = true;
    for (auto& hook : hooks) {
        if (!hook.installed) continue;
        if (pl::memory::unhook(reinterpret_cast<void*>(resolve(hook.id)), hook.callback)) hook.installed = false;
        else ok = false;
    }
    while (inFlight.load()) std::this_thread::yield();
    std::lock_guard lock(stateLock);
    snapshot.reset();
    camera      = {};
    localPlayer = nullptr;
    drawnFrame  = 0;
    return ok;
}

// Minimal reader for the flat config.json this mod writes.
std::optional<std::string> jsonValue(std::string const& json, std::string_view key) {
    auto const quoted = "\"" + std::string(key) + "\"";
    auto       at     = json.find(quoted);
    if (at == std::string::npos) return std::nullopt;
    at = json.find(':', at + quoted.size());
    if (at == std::string::npos) return std::nullopt;
    auto const begin = json.find_first_not_of(" \t\r\n", at + 1);
    auto const end   = json.find_first_of(",}\r\n", begin);
    if (begin == std::string::npos) return std::nullopt;
    auto value = json.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.pop_back();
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
        if (end != value->c_str() && std::isfinite(distance)) result.maxDistance = std::clamp(distance, 4.0f, 48.0f);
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
        for (auto& hook : hooks)
            if (hook.installed) return false;
        auto const      directory = context.configDir();
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        // The switch is tied to the game version: a new version starts disabled.
        auto const flag = directory / "enable-1.26.70.txt";
        if (!std::filesystem::exists(flag, error)) std::ofstream(flag) << "off\n";
        std::string value;
        std::ifstream(flag) >> value;
        if (value != "on") {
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
            // Free the actor list with the game's allocator, as BedrockTools does.
            releaseNearby = reinterpret_cast<void (*)(void*)>(dlsym(library, "_ZdlPv"));
            dlclose(library);
        }
        if (!releaseNearby) {
            NEAT_LOG(ANDROID_LOG_ERROR, "operator delete not found in libminecraftpe.so");
            return false;
        }
        {
            std::lock_guard lock(stateLock);
            settings = loaded;
        }
        active = true;
        for (auto& hook : hooks) {
            if (pl::memory::hook(reinterpret_cast<void*>(resolve(hook.id)), hook.callback, hook.original,
                                 pl::memory::HookPriority::Normal)
                != 0) {
                auto const name = signatureName(hook.id);
                NEAT_LOG(ANDROID_LOG_ERROR, "Hook failed %.*s", static_cast<int>(name.size()), name.data());
                stop();
                return false;
            }
            hook.installed = true;
        }
        NEAT_LOG(ANDROID_LOG_INFO, "Health bars enabled (max distance %.0f)", loaded.maxDistance);
        return true;
    }
    bool disable(pl::mod::ModContext&) { return stop(); }
    bool unload(pl::mod::ModContext&) { return stop(); }
};

} // namespace neat::android

using NeatMod = neat::android::Mod;
PL_REGISTER_MOD(NeatMod, NeatMod::instance())
