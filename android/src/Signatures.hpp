// Signature scanning for libminecraftpe.so (Minecraft Bedrock 1.26.71.1, arm64-v8a).
// The scanner and the byte patterns are adapted from BedrockTools (MIT, Copyright (c) 2026
// RadiantByte, https://github.com/QYCottage/BedrockTools, commit 4e44324d). See THIRD_PARTY_NOTICES.md.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace neat::android {

enum class SignatureId : std::uint16_t {
    NormalTick,
    ActorFetchNearbyActorsSorted,
    ActorIsPlayer,
    ActorIsInvisible,
    ActorGetNameTag,
    RenderLevel,
    GetFov,
    GetPerspective,
    BlockSourceIsSolidBlockingBlock,
    MinecraftUIRenderContextDrawText,
    MinecraftUIRenderContextGetLineLength,
    MinecraftUIRenderContextFlushText,
    MinecraftUIRenderContextFillRectangle,
    MinecraftUIRenderContextGetFullClippingRectangle,
    MinecraftUIRenderContextFinish,
    MinecraftUIRenderContextDrawTextView,
    Count
};

inline constexpr std::size_t SignatureCount = static_cast<std::size_t>(SignatureId::Count);

// Scans the executable segments of `libraryName`. Returns true when every signature resolved
// to exactly one address.
bool verifiedWorldCamera() noexcept;
bool resolveAll(std::string_view libraryName = "libminecraftpe.so");

// 0 when the signature was not found or matched more than once.
std::uintptr_t resolve(SignatureId id) noexcept;

std::string_view signatureName(SignatureId id) noexcept;

} // namespace neat::android
