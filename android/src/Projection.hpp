// Camera math for the Android overlay. Pure functions, no game memory access.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace neat::android {

struct Vec3 {
    float x, y, z;
};

inline Vec3  operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3  operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3  operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3  cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline bool  finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// Camera basis from the player's view rotation in degrees. Yaw 0 looks toward +Z (south) and
// positive pitch looks down, matching the look line of BedrockTools' Hitbox module.
struct CameraBasis {
    Vec3 forward, right, up;
};

inline std::optional<CameraBasis> basisFromRotation(float pitchDegrees, float yawDegrees, bool frontView) {
    if (!std::isfinite(pitchDegrees) || !std::isfinite(yawDegrees)) return std::nullopt;
    constexpr float radians = 3.14159265358979f / 180.0f;
    float const pitch = (frontView ? -pitchDegrees : pitchDegrees) * radians;
    float const yaw   = yawDegrees * radians + (frontView ? 3.14159265358979f : 0.0f);
    float const horizontal = std::cos(pitch);
    Vec3 const forward{-std::sin(yaw) * horizontal, -std::sin(pitch), std::cos(yaw) * horizontal};
    Vec3 right = cross(forward, {0, 1, 0});
    float const length = std::sqrt(dot(right, right));
    if (!(length > 1e-4f)) return std::nullopt; // Looking straight up or down.
    right = right * (1.0f / length);
    return CameraBasis{forward, right, cross(right, forward)};
}

struct ScreenPoint {
    float x, y, depth;
};

// Projects a camera-relative point onto a width x height screen with the given vertical
// field of view. Returns nothing behind the near plane or outside the screen.
inline std::optional<ScreenPoint>
project(Vec3 relative, CameraBasis const& camera, float verticalFovDegrees, float width, float height) {
    if (!finite(relative) || !(width > 0) || !(height > 0) || !(verticalFovDegrees > 1 && verticalFovDegrees < 179))
        return std::nullopt;
    float const depth = dot(relative, camera.forward);
    if (!(depth > 0.10f)) return std::nullopt;
    float const verticalScale   = 1.0f / std::tan(verticalFovDegrees * 3.14159265358979f / 360.0f);
    float const horizontalScale = verticalScale * height / width;
    float const x = dot(relative, camera.right) * horizontalScale / depth;
    float const y = dot(relative, camera.up) * verticalScale / depth;
    if (!(std::abs(x) < 1 && std::abs(y) < 1)) return std::nullopt;
    return ScreenPoint{(1 + x) * width * 0.5f, (1 - y) * height * 0.5f, depth};
}

// Same scale rule as the Windows build: label size follows the projected size of a block.
inline float labelScale(float height, float verticalFovDegrees, float depth) {
    float const verticalScale = 1.0f / std::tan(verticalFovDegrees * 3.14159265358979f / 360.0f);
    return std::clamp(height * verticalScale * 0.021f / depth, 0.62f, 0.94f);
}

// Same colours as the Windows build: green at full health, through yellow, to red.
struct Rgb {
    float r, g, b;
};

inline Rgb healthColor(float fraction) {
    fraction = std::clamp(fraction, 0.0f, 1.0f);
    float const red = std::min(1.0f, 2 * (1 - fraction)), green = std::min(1.0f, 2 * fraction);
    return {0.30f + 0.65f * red, 0.24f + 0.63f * green, 0.22f};
}

constexpr std::uint32_t fnv1a32(std::string_view text) {
    std::uint32_t hash = 0x811C9DC5u;
    for (char c : text) hash = (hash ^ static_cast<unsigned char>(c)) * 0x01000193u;
    return hash;
}

// HashedString::computeHash (LeviLamina HashedString.h): multiply-then-XOR FNV-1, and 0 for empty.
constexpr std::uint64_t hashedString64(std::string_view text) {
    if (text.empty()) return 0;
    std::uint64_t hash = 0xCBF29CE484222325ull;
    for (char c : text) hash = static_cast<unsigned char>(c) ^ (0x100000001B3ull * hash);
    return hash;
}

// BedrockTools' component ids are FNV-1a 32 of the component type name.
static_assert(fnv1a32("ActorEquipmentComponent") == 0xB06141A9u);
static_assert(fnv1a32("MoveInputComponent") == 0x018B1887u);
static_assert(hashedString64("minecraft:health") == 0xB1A77EE7B920668Eull);

} // namespace neat::android
