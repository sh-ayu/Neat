// Reads a mob's health from the entity registry of Minecraft Bedrock 1.26.70 (arm64).
// Pure memory parsing with no game calls, so tests/HealthReaderTest.cpp can feed it fake layouts.
// Registry layout adapted from QYCottage/BedrockTools (MIT, commit 4e44324d); the attribute
// layout follows the LeviLamina 26.60 headers. See THIRD_PARTY_NOTICES.md.
#pragma once

#include "Projection.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

namespace neat::android {

template <class T>
T field(void const* base, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<std::byte const*>(base) + offset, sizeof(T));
    return value;
}

// No upper bound: Android heap pointers carry a tag in the top byte.
inline bool plausible(void const* pointer) {
    auto const address = reinterpret_cast<std::uintptr_t>(pointer);
    return address >= 0x10000 && address % alignof(void*) == 0;
}

namespace layout {
constexpr std::size_t ContextRegistry = 0x8, ContextEntity = 0x10;
constexpr std::size_t RegistryBuckets = 0x38, RegistryBucketsEnd = 0x40;
constexpr std::size_t RegistryNodes = 0x50, RegistryNodesEnd = 0x58, NodeSize = 0x20;
constexpr std::size_t NodeNext = 0x0, NodeId = 0x8, NodeStorage = 0x10;
constexpr std::size_t StorageSparse = 0x8, StorageSparseEnd = 0x10;
constexpr std::size_t StoragePayload = 0x50, StoragePayloadEnd = 0x58;
constexpr std::size_t SparsePage = 2048, PackedPage = 128;
constexpr std::uint32_t IndexMask = 0x3FFFF, GenerationMask = 0xFFFC0000, NullEntity = 0xFFFFFFFF;
// Sanity limits for vectors read from game memory; real registries are far smaller.
constexpr std::size_t MaxBuckets = std::size_t{1} << 20, MaxPages = std::size_t{1} << 16;

// AttributesComponent { BaseAttributeMap { brstd::flat_map<uint, AttributeInstance> (keys vector,
// values vector) } }. AttributeInstance is 0x80 bytes with mAttribute at 0, mCurrentMaxValue at
// 0x70 and mCurrentValue at 0x74. Attribute holds its id at 4 and the FNV-1a 64 hash of its name at 8.
constexpr std::size_t MapKeys = 0x0, MapKeysEnd = 0x8, MapValues = 0x18, MapValuesEnd = 0x20;
constexpr std::size_t MapBytes = MapValuesEnd + sizeof(void*); // bytes read from the component
constexpr std::size_t AttributeInstanceSize = 0x80, MaxAttributes = 64;
constexpr std::size_t InstanceAttribute = 0x0, InstanceMax = 0x70, InstanceCurrent = 0x74;
constexpr std::size_t AttributeIdValue = 0x4, AttributeNameHash = 0x8;
} // namespace layout

constexpr std::uint32_t kAttributesComponent = fnv1a32("AttributesComponent");
constexpr std::uint64_t kHealthName          = fnv1a64("minecraft:health");

// sizeof(AttributesComponent) on arm64 is not confirmed. The LeviLamina header gives 80 bytes
// for Windows, where BaseAttributeMap ends with an 8-byte member function pointer; the Itanium
// ABI makes that pointer 16 bytes, so 88 is expected here.
constexpr std::size_t kStrideCandidates[]{0x58, 0x50};
constexpr std::size_t kSmallestStride = 0x50;

// A component's place in its storage: a packed page and the slot index within it.
struct Slot {
    std::byte const* page  = nullptr;
    std::size_t      index = 0;
};

// Every pointer read from the registry is checked before it is followed, so a layout that does
// not match gives an empty slot instead of a crash.
inline Slot componentSlot(void const* context, std::uint32_t id) {
    using namespace layout;
    if (!plausible(context)) return {};
    auto const* registry = field<void const*>(context, ContextRegistry);
    if (!plausible(registry)) return {};
    auto const* buckets    = field<std::size_t const*>(registry, RegistryBuckets);
    auto const* bucketsEnd = field<std::size_t const*>(registry, RegistryBucketsEnd);
    auto const* nodes      = field<std::byte const*>(registry, RegistryNodes);
    auto const* nodesEnd   = field<std::byte const*>(registry, RegistryNodesEnd);
    if (!plausible(buckets) || bucketsEnd <= buckets || !plausible(nodes) || nodesEnd <= nodes) return {};
    auto const bucketCount = static_cast<std::size_t>(bucketsEnd - buckets);
    auto const nodeCount   = static_cast<std::size_t>(nodesEnd - nodes) / NodeSize;
    if (bucketCount > MaxBuckets || (bucketCount & (bucketCount - 1))) return {};
    void const* storage = nullptr;
    auto        index   = buckets[(bucketCount - 1) & id];
    for (auto remaining = nodeCount; remaining && index < nodeCount; --remaining) {
        auto const* node = nodes + index * NodeSize;
        if (field<std::uint32_t>(node, NodeId) == id) {
            storage = field<void const*>(node, NodeStorage);
            break;
        }
        index = field<std::size_t>(node, NodeNext);
    }
    if (!plausible(storage)) return {};

    auto const entity = field<std::uint32_t>(context, ContextEntity);
    if (entity == NullEntity) return {};
    auto const entityIndex = entity & IndexMask;
    auto const page = [&](std::size_t begin, std::size_t end, std::size_t at) -> std::byte const* {
        auto const* first = field<std::byte const* const*>(storage, begin);
        auto const* last  = field<std::byte const* const*>(storage, end);
        if (!plausible(first) || last <= first) return nullptr;
        auto const count = static_cast<std::size_t>(last - first);
        if (count > MaxPages || at >= count) return nullptr;
        auto const* entry = first[at];
        return plausible(entry) ? entry : nullptr;
    };
    auto const* sparse = page(StorageSparse, StorageSparseEnd, entityIndex / SparsePage);
    if (!sparse) return {};
    auto const packed = field<std::uint32_t>(sparse, (entityIndex % SparsePage) * sizeof(std::uint32_t));
    // EnTT's contains(): the stored value must carry the entity's generation.
    if ((packed ^ (entity & GenerationMask)) >= IndexMask) return {};
    auto const packedIndex = packed & IndexMask;
    auto const* payload    = page(StoragePayload, StoragePayloadEnd, packedIndex / PackedPage);
    if (!payload) return {};
    return {payload, packedIndex % PackedPage};
}

struct Health {
    float current, max;
};

enum class MapCheck { Missing, Bad, NoHealth, Found };

inline MapCheck readMap(void const* map, Health& out, std::size_t& keyCount) {
    using namespace layout;
    if (!plausible(map)) return MapCheck::Missing;
    auto const* keys      = field<std::uint32_t const*>(map, MapKeys);
    auto const* keysEnd   = field<std::uint32_t const*>(map, MapKeysEnd);
    auto const* values    = field<std::byte const*>(map, MapValues);
    auto const* valuesEnd = field<std::byte const*>(map, MapValuesEnd);
    if (!plausible(keys) || keysEnd <= keys || !plausible(values) || valuesEnd <= values) return MapCheck::Bad;
    auto const count = static_cast<std::size_t>(keysEnd - keys);
    keyCount = count;
    if (count > MaxAttributes || static_cast<std::size_t>(valuesEnd - values) != count * AttributeInstanceSize)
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

enum class HealthStatus {
    Ok,
    NoComponent,    // no AttributesComponent for this entity, or the registry did not check out
    NoHealth,       // the attribute map has no usable minecraft:health
    Ambiguous,      // the stride is not known yet and this slot cannot tell the candidates apart
    LayoutMismatch, // no candidate stride gives a valid attribute map
};

struct HealthRead {
    HealthStatus status   = HealthStatus::NoComponent;
    Health       health   {};
    std::size_t  keyCount = 0;
    std::size_t  learned  = 0; // stride learned by this call, 0 if none
};

// Reads health through the entity context. `stride` is shared between calls: 0 until one
// candidate has been confirmed, then that candidate only.
//
// While the stride is unknown, a slot is probed with each candidate. Two rules keep the probes
// inside the page and the choice honest:
// - The page holds PackedPage slots of the real stride, so only the bytes below
//   PackedPage * kSmallestStride are certainly inside it. A probe past that is skipped.
// - Where the strides differ, the wrong one can land exactly on another entity's component
//   (slot 10 at 0x58 is slot 11 at 0x50). A stride is learned only when it passes and the other
//   candidate was probed and failed; when both pass the slot is ambiguous and nothing is shown.
inline HealthRead readHealth(void const* context, std::atomic<std::size_t>& stride) {
    using namespace layout;
    HealthRead result;
    auto const slot = componentSlot(context, kAttributesComponent);
    if (!slot.page) return result;

    struct Probe {
        std::size_t stride = 0;
        bool        probed = false;
        MapCheck    check  = MapCheck::Bad;
        Health      health {};
    };
    Probe       probes[std::size(kStrideCandidates)];
    std::size_t count = 0;
    auto const  known = stride.load(std::memory_order_relaxed);
    for (auto const candidate : kStrideCandidates) {
        if (known && candidate != known) continue;
        auto& probe  = probes[count++];
        probe.stride = candidate;
        if (!known && slot.index * candidate + MapBytes > PackedPage * kSmallestStride) continue;
        probe.probed = true;
        probe.check  = readMap(slot.page + slot.index * candidate, probe.health, result.keyCount);
    }
    auto const valid = [](Probe const& probe) {
        return probe.probed && (probe.check == MapCheck::Found || probe.check == MapCheck::NoHealth);
    };

    Probe const* chosen = nullptr;
    if (known) {
        if (valid(probes[0])) chosen = &probes[0];
    } else {
        std::size_t passing = 0;
        for (std::size_t i = 0; i < count; ++i)
            if (valid(probes[i])) {
                ++passing;
                chosen = &probes[i];
            }
        // Slot 0 is at the same address for every stride, so agreement there means nothing.
        if (passing > 1 && slot.index != 0) {
            result.status = HealthStatus::Ambiguous;
            return result;
        }
        bool const othersFailed = std::all_of(probes, probes + count, [&](Probe const& probe) {
            return &probe == chosen || (probe.probed && !valid(probe));
        });
        if (passing == 1 && slot.index != 0 && othersFailed) {
            std::size_t expected = 0;
            if (stride.compare_exchange_strong(expected, chosen->stride)) result.learned = chosen->stride;
        }
    }
    if (!chosen) {
        // A skipped probe leaves the slot undecided rather than proving the layout wrong.
        bool const allProbed = std::all_of(probes, probes + count, [](Probe const& probe) { return probe.probed; });
        result.status        = allProbed ? HealthStatus::LayoutMismatch : HealthStatus::Ambiguous;
        return result;
    }
    auto const& health = chosen->health;
    if (chosen->check != MapCheck::Found || !std::isfinite(health.current) || !std::isfinite(health.max) ||
        health.max <= 0 || health.max > 1e6f) {
        result.status = HealthStatus::NoHealth;
        return result;
    }
    result.status = HealthStatus::Ok;
    result.health = health;
    return result;
}

} // namespace neat::android
