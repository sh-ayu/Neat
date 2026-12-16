// Host tests for HealthReader.hpp and Text.hpp on fake registry layouts (no game needed).
// Build and run: see "Host tests" in NOTES.md.
#include "HealthReader.hpp"
#include "Text.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace neat::android;
namespace L = neat::android::layout;

// Expected values from the LeviLamina 26.60 headers and HashedString::computeHash, spelled out
// here so a wrong constant in the implementation cannot make the fake world agree with it.
namespace TL {
constexpr std::size_t AttributeInstanceSize = 0x88;
constexpr std::size_t InstanceAttribute = 0x8, InstanceMax = 0x78, InstanceCurrent = 0x7C;
constexpr std::uint64_t HealthName = 0xB1A77EE7B920668Eull;
} // namespace TL
static_assert(L::AttributeInstanceSize == TL::AttributeInstanceSize);
static_assert(L::InstanceAttribute == TL::InstanceAttribute);
static_assert(L::InstanceMax == TL::InstanceMax);
static_assert(L::InstanceCurrent == TL::InstanceCurrent);
static_assert(kHealthName == TL::HealthName);

static int failures = 0, checks = 0;
static void check(bool ok, char const* what) {
    ++checks;
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++failures;
    }
}

// A zeroed, 8-byte aligned block of fake game memory that does not move.
struct Block {
    std::unique_ptr<std::uint64_t[]> words;
    explicit Block(std::size_t size) : words(new std::uint64_t[(size + 7) / 8 + 1]()) {}
    std::byte* data() const { return reinterpret_cast<std::byte*>(words.get()); }
    template <class T>
    void put(std::size_t offset, T value) {
        std::memcpy(data() + offset, &value, sizeof(T));
    }
};

// One registry with one AttributesComponent storage whose single packed page uses `stride`.
struct World {
    std::vector<std::unique_ptr<Block>> blocks;
    Block *registry{}, *buckets{}, *nodes{}, *storage{}, *sparsePages{}, *sparse{}, *packedPages{}, *page{};
    Block *healthAttribute{}, *speedAttribute{};
    std::size_t stride;

    Block* make(std::size_t size) { return blocks.emplace_back(std::make_unique<Block>(size)).get(); }

    explicit World(std::size_t stride, std::size_t tail = 0) : stride(stride) {
        healthAttribute = make(16);
        healthAttribute->put<std::uint32_t>(L::AttributeIdValue, 7);
        healthAttribute->put<std::uint64_t>(L::AttributeNameHash, TL::HealthName);
        speedAttribute = make(16);
        speedAttribute->put<std::uint32_t>(L::AttributeIdValue, 3);
        speedAttribute->put<std::uint64_t>(L::AttributeNameHash, hashedString64("minecraft:movement"));

        page        = make(L::PackedPage * stride + tail);
        packedPages = make(8);
        packedPages->put(0, page->data());
        sparse = make(L::SparsePage * 4);
        std::memset(sparse->data(), 0xFF, L::SparsePage * 4); // every entity absent
        sparsePages = make(8);
        sparsePages->put(0, sparse->data());
        storage = make(0x60);
        storage->put(L::StorageSparse, sparsePages->data());
        storage->put(L::StorageSparseEnd, sparsePages->data() + 8);
        storage->put(L::StoragePayload, packedPages->data());
        storage->put(L::StoragePayloadEnd, packedPages->data() + 8);

        buckets = make(4 * sizeof(std::size_t)); // four buckets, all pointing at node 0
        nodes   = make(L::NodeSize);
        nodes->put(L::NodeNext, std::numeric_limits<std::size_t>::max());
        nodes->put(L::NodeId, kAttributesComponent);
        nodes->put(L::NodeStorage, storage->data());
        registry = make(0x60);
        registry->put(L::RegistryBuckets, buckets->data());
        registry->put(L::RegistryBucketsEnd, buckets->data() + 4 * sizeof(std::size_t));
        registry->put(L::RegistryNodes, nodes->data());
        registry->put(L::RegistryNodesEnd, nodes->data() + L::NodeSize);
    }

    struct MapOptions {
        bool        withHealth = true;
        std::uint32_t healthKey = 7; // a key that differs from the attribute's id breaks the map
        std::size_t extraValueBytes = 0;
    };

    // Writes an attribute map (movement speed, then health) at byte `offset` of the page.
    void writeMap(std::size_t offset, float current, float max, MapOptions options = {}) {
        auto* keys = make(8);
        keys->put<std::uint32_t>(0, 3);
        keys->put<std::uint32_t>(4, options.healthKey);
        auto* values = make(2 * TL::AttributeInstanceSize + options.extraValueBytes);
        values->put(TL::InstanceAttribute, speedAttribute->data());
        auto const second = TL::AttributeInstanceSize;
        values->put(second + TL::InstanceAttribute, (options.withHealth ? healthAttribute : speedAttribute)->data());
        values->put(second + TL::InstanceMax, max);
        values->put(second + TL::InstanceCurrent, current);
        if (!options.withHealth) keys->put<std::uint32_t>(4, 3);
        page->put(offset + L::MapKeys, keys->data());
        page->put(offset + L::MapKeysEnd, keys->data() + 8);
        page->put(offset + L::MapValues, values->data());
        page->put(offset + L::MapValuesEnd, values->data() + 2 * TL::AttributeInstanceSize + options.extraValueBytes);
    }

    // Registers `entity` (index below SparsePage) at `slot` of the page and writes its map.
    void addMob(std::uint32_t entity, std::size_t slot, float current, float max, MapOptions options = {}) {
        sparse->put<std::uint32_t>((entity & L::IndexMask) * 4, (entity & L::GenerationMask) | static_cast<std::uint32_t>(slot));
        writeMap(slot * stride, current, max, options);
    }

    // The EntityContext an actor holds: registry pointer and entity id.
    Block* context(std::uint32_t entity) {
        auto* block = make(0x18);
        block->put(L::ContextRegistry, registry->data());
        block->put(L::ContextEntity, entity);
        return block;
    }

    HealthRead read(std::uint32_t entity, std::atomic<std::size_t>& learned) {
        return readHealth(context(entity)->data(), learned);
    }
};

static bool near(float a, float b) { return std::abs(a - b) < 1e-4f; }

static void strideLearning() {
    {
        World                    world(0x58);
        std::atomic<std::size_t> stride{0};
        world.addMob(1, 5, 12, 20);
        auto const read = world.read(1, stride);
        check(read.status == HealthStatus::Ok && near(read.health.current, 12) && near(read.health.max, 20),
              "0x58 layout: health read");
        check(read.learned == 0x58 && stride == 0x58, "0x58 layout: stride learned");
    }
    {
        World                    world(0x50);
        std::atomic<std::size_t> stride{0};
        world.addMob(1, 3, 7, 10);
        auto const read = world.read(1, stride);
        check(read.status == HealthStatus::Ok && near(read.health.current, 7), "0x50 layout: health read");
        check(stride == 0x50, "0x50 layout: stride learned");
    }
    {
        // Slot 0 is the same address for both strides: read it, learn nothing.
        World                    world(0x50);
        std::atomic<std::size_t> stride{0};
        world.addMob(1, 0, 3, 4);
        auto const read = world.read(1, stride);
        check(read.status == HealthStatus::Ok && near(read.health.current, 3), "slot 0: health read");
        check(stride == 0, "slot 0: no stride learned");
    }
    {
        // Neither stride gives a valid map: reported as a layout mismatch, nothing learned.
        World                    world(0x58);
        std::atomic<std::size_t> stride{0};
        world.addMob(1, 2, 5, 10, {.healthKey = 8});
        check(world.read(1, stride).status == HealthStatus::LayoutMismatch && stride == 0, "no valid stride");
    }
}

static void aliasedSlot() {
    // Real stride 0x50: slot 10 probed at 0x58 lands exactly on slot 11, another mob's component.
    // The old reader learned 0x58 here and showed the other mob's health from then on.
    World                    world(0x50);
    std::atomic<std::size_t> stride{0};
    world.addMob(1, 10, 5, 20);
    world.addMob(2, 11, 9, 30);
    world.addMob(3, 3, 7, 10);
    auto first = world.read(1, stride);
    check(first.status == HealthStatus::Ambiguous, "aliased slot is ambiguous before the stride is known");
    check(stride == 0, "aliased slot does not teach a stride");
    auto learn = world.read(3, stride);
    check(learn.status == HealthStatus::Ok && stride == 0x50, "a clear slot teaches 0x50");
    auto again = world.read(1, stride);
    check(again.status == HealthStatus::Ok && near(again.health.current, 5) && near(again.health.max, 20),
          "aliased slot shows its own mob once the stride is known");
}

static void probeStaysInsidePage() {
    // Real stride 0x50, slot 125: a 0x58 probe starts at byte 11000, past the 10240-byte page.
    // A valid-looking map is planted there; the reader must not reach it.
    World                    world(0x50, 2048);
    std::atomic<std::size_t> stride{0};
    world.writeMap(125 * 0x58, 999, 1000);
    world.addMob(1, 125, 4, 8);
    auto const read = world.read(1, stride);
    check(read.status == HealthStatus::Ok && near(read.health.current, 4) && near(read.health.max, 8),
          "last slots are read with the smaller stride only");
    check(stride == 0, "a slot whose other probe was skipped teaches nothing");

    // Same position with a 0x58 layout: the 0x50 probe is mid-component, the 0x58 one is skipped.
    World                    other(0x58);
    std::atomic<std::size_t> otherStride{0};
    other.addMob(1, 125, 4, 8);
    auto const unknown = other.read(1, otherStride);
    check(unknown.status == HealthStatus::Ambiguous, "last slots of a 0x58 page wait for the stride");
    otherStride = 0x58;
    auto const known = other.read(1, otherStride);
    check(known.status == HealthStatus::Ok && near(known.health.current, 4), "last slot read once 0x58 is known");
}

static void brokenRegistry() {
    std::atomic<std::size_t> stride{0x58};
    {
        Block context(0x18);
        context.put(L::ContextRegistry, reinterpret_cast<void*>(0x10));
        check(readHealth(context.data(), stride).status == HealthStatus::NoComponent, "implausible registry");
        check(readHealth(nullptr, stride).status == HealthStatus::NoComponent, "null context");
    }
    {
        World world(0x58);
        world.addMob(1, 2, 1, 2);
        world.registry->put(L::RegistryBuckets, reinterpret_cast<void*>(0x10003));
        check(world.read(1, stride).status == HealthStatus::NoComponent, "misaligned bucket vector");
    }
    {
        World world(0x58);
        world.addMob(1, 2, 1, 2);
        world.registry->put(L::RegistryBucketsEnd, world.buckets->data() + 3 * sizeof(std::size_t));
        check(world.read(1, stride).status == HealthStatus::NoComponent, "bucket count not a power of two");
    }
    {
        World world(0x58);
        world.addMob(1, 2, 1, 2);
        world.nodes->put(L::NodeId, kAttributesComponent + 1);
        world.nodes->put(L::NodeNext, std::size_t{0}); // a node that points at itself
        check(world.read(1, stride).status == HealthStatus::NoComponent, "looping node chain ends");
    }
    {
        World world(0x58);
        world.addMob(1, 2, 1, 2);
        world.sparsePages->put(0, reinterpret_cast<void*>(0x8)); // freed or foreign page pointer
        check(world.read(1, stride).status == HealthStatus::NoComponent, "implausible sparse page");
    }
    {
        World world(0x58);
        world.addMob(1, 2, 1, 2);
        world.packedPages->put(0, reinterpret_cast<void*>(0x20));
        check(world.read(1, stride).status == HealthStatus::NoComponent, "implausible packed page");
    }
    {
        World world(0x58);
        world.addMob(1, 2, 1, 2);
        world.storage->put(L::StorageSparse, reinterpret_cast<void*>(0x30));
        check(world.read(1, stride).status == HealthStatus::NoComponent, "implausible page vector");
    }
    {
        World world(0x58);
        world.addMob(1, 2, 1, 2);
        check(world.read(L::NullEntity, stride).status == HealthStatus::NoComponent, "null entity");
        check(world.read(4, stride).status == HealthStatus::NoComponent, "entity without the component");
        check(world.read(1 | 0x40000, stride).status == HealthStatus::NoComponent, "stale entity generation");
        check(world.read(1, stride).status == HealthStatus::Ok, "the live entity still reads");
    }
}

static void badAttributes() {
    std::atomic<std::size_t> stride{0x58};
    World                    world(0x58);
    world.addMob(1, 1, std::nanf(""), 20);
    check(world.read(1, stride).status == HealthStatus::NoHealth, "NaN health");
    world.addMob(2, 2, 5, 0);
    check(world.read(2, stride).status == HealthStatus::NoHealth, "zero max health");
    world.addMob(3, 3, 5, 2e6f);
    check(world.read(3, stride).status == HealthStatus::NoHealth, "absurd max health");
    world.addMob(4, 4, 5, 10, {.withHealth = false});
    check(world.read(4, stride).status == HealthStatus::NoHealth, "map without health");
    world.addMob(5, 5, 5, 10, {.healthKey = 8});
    check(world.read(5, stride).status == HealthStatus::LayoutMismatch, "key differs from attribute id");
    world.addMob(6, 6, 5, 10, {.extraValueBytes = 8});
    check(world.read(6, stride).status == HealthStatus::LayoutMismatch, "values size does not match keys");
    check(world.read(5, stride).keyCount == 2, "key count reported for the warning");
    check(stride == 0x58, "known stride is kept after bad maps");
}

static void text() {
    std::string line = "a\nb\rc\td\x7F";
    sanitizeLabel(line, 64);
    check(line == "a b c d ", "control characters become spaces");
    std::string japanese = "ab\xE3\x81\x82";
    auto        cut      = japanese;
    sanitizeLabel(cut, 4);
    check(cut == "ab", "a 3-byte character is not split");
    cut = japanese;
    sanitizeLabel(cut, 5);
    check(cut == japanese, "a string that fits is kept");
    std::string emoji = "x\xF0\x9F\x98\x80y";
    sanitizeLabel(emoji, 3);
    check(emoji == "x", "a 4-byte character is not split");
    std::string empty;
    sanitizeLabel(empty, 0);
    check(empty.empty(), "empty label");
    check(usesHeapBuffer(std::string(100, 'x')), "long string uses the heap");
    check(!usesHeapBuffer(std::string("ab")) && !usesHeapBuffer(std::string()), "short string is inline");
}

int main() {
    strideLearning();
    aliasedSlot();
    probeStaysInsidePage();
    brokenRegistry();
    badAttributes();
    text();
    if (failures) {
        std::printf("HealthReaderTest: %d of %d checks failed\n", failures, checks);
        return EXIT_FAILURE;
    }
    std::printf("HealthReaderTest: all %d checks passed\n", checks);
}
