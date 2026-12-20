#include <boost/test/unit_test.hpp>

#include <array>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <algorithm>

#include <hw/utility/ThreadSafetyPolicy.hpp>
#include <hw/utility/DList.hpp>
#include <hw/utility/HashTable.hpp>

namespace lu = hw::utility;

// -----------------------------------------------------------------------------
// Key type + hasher used by production code style
// -----------------------------------------------------------------------------
static constexpr size_t KEY_SIZE = 8;
using KeyType = std::array<std::byte, KEY_SIZE>;

template <size_t SIZE>
struct KeyHasher {
    size_t operator()(std::array<std::byte, SIZE> const& key) const noexcept {
        size_t seed = SIZE;
        for (std::byte b : key) {
            seed ^= std::hash<uint8_t>{}(std::to_integer<uint8_t>(b))
                    + 0x9e3779b9 + (seed << 6) + (seed >> 2);
        }
        return seed;
    }
};

// Helper: build deterministic byte-array key from integer
static KeyType makeKey(uint64_t v) {
    KeyType key{};
    for (size_t i = 0; i < KEY_SIZE; ++i) {
        key[i] = static_cast<std::byte>((v >> (i * 8)) & 0xFFu);
    }
    return key;
}

// -----------------------------------------------------------------------------
// Test node type
// Same node participates in BOTH:
//   - hash table bucket intrusive list
//   - timer wheel spoke intrusive list
// -----------------------------------------------------------------------------
namespace htab_test {

struct Counter {
    KeyType key{};
    int id{-1};

    lu::DListHook<Counter> bucketHook;
    lu::DListHook<Counter> wheelHook;

    explicit Counter(int v = -1) : id(v) {}

    Counter(const Counter&) = delete;
    Counter& operator=(const Counter&) = delete;
    Counter(Counter&&) = delete;
    Counter& operator=(Counter&&) = delete;
};

}

using namespace htab_test;

// Hash table aliases for Single / Multi
using HashTableSingle = lu::HashTable<
    "HashTableSingle",
    Counter,
    KeyType,
    &Counter::key,
    &Counter::bucketHook,
    lu::ThreadSafetyPolicy::Single,
    KeyHasher<KEY_SIZE>
>;

using HashTableMulti = lu::HashTable<
    "HashTableMulti",
    Counter,
    KeyType,
    &Counter::key,
    &Counter::bucketHook,
    lu::ThreadSafetyPolicy::Multi,
    KeyHasher<KEY_SIZE>
>;

// Separate intrusive list for wheel/spoke demonstration
using SpokeList = lu::DList<Counter, &Counter::wheelHook>;

// -----------------------------------------------------------------------------
// Test-only helpers
// -----------------------------------------------------------------------------
template <typename Table>
static std::vector<int> bucketSnapshot(const typename Table::Bucket& bucket) {
    std::vector<int> out;
    for (Counter* node = bucket.list.front(); node != nullptr; node = node->bucketHook.next) {
        out.push_back(node->id);
    }
    return out;
}

template <typename List>
static std::vector<int> wheelSnapshot(const List& list) {
    std::vector<int> out;
    for (Counter* node = list.front(); node != nullptr; node = node->wheelHook.next) {
        out.push_back(node->id);
    }
    return out;
}

static void expectVecEq(const std::vector<int>& got, std::initializer_list<int> exp) {
    BOOST_TEST(got.size() == exp.size());
    BOOST_TEST(std::equal(got.begin(), got.end(), exp.begin(), exp.end()));
}

// Find a pair of distinct keys that collide into the same bucket index.
template <typename Table>
static std::pair<KeyType, KeyType> findCollisionPair(const Table& table) {
    for (uint64_t a = 1; a < 10000; ++a) {
        KeyType ka = makeKey(a);
        const size_t ia = table.indexOf(ka);
        for (uint64_t b = a + 1; b < 10000; ++b) {
            KeyType kb = makeKey(b);
            if (table.indexOf(kb) == ia) {
                return {ka, kb};
            }
        }
    }

    BOOST_FAIL("Failed to find a collision pair for test");
    return {makeKey(1), makeKey(2)};
}

// -----------------------------------------------------------------------------
// Basic constructor / sizing tests
// -----------------------------------------------------------------------------
BOOST_AUTO_TEST_CASE(HashTable_BucketCount_Helper_Rounds_To_PowerOfTwo)
{
    BOOST_TEST(HashTableSingle::bucketcnt(0) == 1u);
    BOOST_TEST(HashTableSingle::bucketcnt(1) == 1u);
    BOOST_TEST(HashTableSingle::bucketcnt(2) == 2u);
    BOOST_TEST(HashTableSingle::bucketcnt(3) == 4u);
    BOOST_TEST(HashTableSingle::bucketcnt(7) == 8u);
    BOOST_TEST(HashTableSingle::bucketcnt(8) == 8u);
    BOOST_TEST(HashTableSingle::bucketcnt(9) == 16u);
}

BOOST_AUTO_TEST_CASE(HashTable_Construct_Invalid_Args)
{
    using Table = HashTableSingle;

    {
        typename Table::Bucket* buckets = nullptr;
        BOOST_CHECK_THROW(Table(buckets, 8), std::invalid_argument);
    }

    {
        typename Table::Bucket buckets[8];
        BOOST_CHECK_THROW(Table(buckets, 0), std::invalid_argument);
    }

    {
        typename Table::Bucket buckets[8];
        BOOST_CHECK_THROW(Table(buckets, 3), std::invalid_argument); // not power-of-two
    }
}

// -----------------------------------------------------------------------------
// Single policy tests
// -----------------------------------------------------------------------------
BOOST_AUTO_TEST_CASE(HashTableSingle_Find_Empty_ReturnsNull)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);

    KeyType key = makeKey(42);
    BOOST_TEST(table.find(key) == nullptr);
}

BOOST_AUTO_TEST_CASE(HashTableSingle_Add_And_Find)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);

    Counter a{1};
    a.key = makeKey(1001);

    BOOST_TEST(table.add(a) == true);

    Counter* found = table.find(a.key);
    BOOST_TEST(found == &a);
    BOOST_TEST(found->id == 1);
}

BOOST_AUTO_TEST_CASE(HashTableSingle_Add_DuplicateKey_Fails)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);

    Counter a{1};
    Counter b{2};

    KeyType key = makeKey(77);
    a.key = key;
    b.key = key;

    BOOST_TEST(table.add(a) == true);
    BOOST_TEST(table.add(b) == false);

    Counter* found = table.find(key);
    BOOST_TEST(found == &a);
    BOOST_TEST(found->id == 1);
}

BOOST_AUTO_TEST_CASE(HashTableSingle_Remove_ByKey)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);

    Counter a{1};
    a.key = makeKey(123);

    BOOST_TEST(table.add(a) == true);

    Counter* removed = table.remove(a.key);
    BOOST_TEST(removed == &a);

    BOOST_TEST(table.find(a.key) == nullptr);

    // bucket hook must be cleared by DList erase
    BOOST_TEST(a.bucketHook.prev == nullptr);
    BOOST_TEST(a.bucketHook.next == nullptr);
}

BOOST_AUTO_TEST_CASE(HashTableSingle_Remove_MissingKey_ReturnsNull)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);

    Counter a{1};
    a.key = makeKey(123);

    BOOST_TEST(table.remove(a.key) == nullptr);
}

BOOST_AUTO_TEST_CASE(HashTableSingle_RemoveNode)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);

    Counter a{1}, b{2};
    a.key = makeKey(1);
    b.key = makeKey(2);

    BOOST_TEST(table.add(a) == true);
    BOOST_TEST(table.add(b) == true);

    table.removeNode(a);

    BOOST_TEST(table.find(a.key) == nullptr);
    BOOST_TEST(table.find(b.key) == &b);

    BOOST_TEST(a.bucketHook.prev == nullptr);
    BOOST_TEST(a.bucketHook.next == nullptr);
}

BOOST_AUTO_TEST_CASE(HashTableSingle_CollisionChain_BehavesCorrectly)
{
    typename HashTableSingle::Bucket buckets[4];
    HashTableSingle table(buckets, 4);

    auto [k1, k2] = findCollisionPair(table);
    BOOST_TEST(table.indexOf(k1) == table.indexOf(k2));

    Counter a{1}, b{2};
    a.key = k1;
    b.key = k2;

    BOOST_TEST(table.add(a) == true);
    BOOST_TEST(table.add(b) == true);

    const size_t bucketIndex = table.indexOf(k1);
    expectVecEq(bucketSnapshot<HashTableSingle>(buckets[bucketIndex]), {2,1});

    BOOST_TEST(table.find(k1) == &a);
    BOOST_TEST(table.find(k2) == &b);

    // Remove head of collision chain
    Counter* removedA = table.remove(k1);
    BOOST_TEST(removedA == &a);
    expectVecEq(bucketSnapshot<HashTableSingle>(buckets[bucketIndex]), {2});

    // Remove remaining node
    Counter* removedB = table.remove(k2);
    BOOST_TEST(removedB == &b);
    BOOST_TEST(buckets[bucketIndex].list.empty() == true);
}

BOOST_AUTO_TEST_CASE(HashTableSingle_GetOrAdd_ReturnsExisting)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);

    Counter existing{11};
    existing.key = makeKey(555);
    BOOST_TEST(table.add(existing) == true);

    int factoryCalls = 0;
    int initCalls = 0;

    Counter* node = table.getOrAdd(
        existing.key,
        [&]() -> Counter* {
            ++factoryCalls;
            return nullptr;
        },
        [&](Counter&) {
            ++initCalls;
        }
    );

    BOOST_TEST(node == &existing);
    BOOST_TEST(factoryCalls == 0);
    BOOST_TEST(initCalls == 0);
}

BOOST_AUTO_TEST_CASE(HashTableSingle_GetOrAdd_CreatesNewNode)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);

    Counter poolNode{42};
    bool allocated = false;

    KeyType key = makeKey(999);

    Counter* node = table.getOrAdd(
        key,
        [&]() -> Counter* {
            allocated = true;
            return &poolNode;
        },
        [&](Counter& n) {
            n.key = key;
            n.id = 42;
        }
    );

    BOOST_TEST(allocated == true);
    BOOST_TEST(node == &poolNode);
    BOOST_TEST(table.find(key) == &poolNode);
}

BOOST_AUTO_TEST_CASE(HashTableSingle_WithBucket_AllowsDirectBucketWork)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);

    Counter a{1};
    a.key = makeKey(333);

    const size_t idx = table.indexOf(a.key);

    table.executeWithBucket(a.key, [&](auto& bucket) {
        bucket.list.pushBack(a);
    });

    BOOST_TEST(table.find(a.key) == &a);
    expectVecEq(bucketSnapshot<HashTableSingle>(buckets[idx]), {1});
}

// -----------------------------------------------------------------------------
// Multi policy tests
// -----------------------------------------------------------------------------
BOOST_AUTO_TEST_CASE(HashTableMulti_Basic_Add_Find_Remove)
{
    typename HashTableMulti::Bucket buckets[8];
    HashTableMulti table(buckets, 8);

    Counter a{1}, b{2};
    a.key = makeKey(100);
    b.key = makeKey(200);

    BOOST_TEST(table.add(a) == true);
    BOOST_TEST(table.add(b) == true);

    BOOST_TEST(table.find(a.key) == &a);
    BOOST_TEST(table.find(b.key) == &b);

    BOOST_TEST(table.remove(a.key) == &a);
    BOOST_TEST(table.find(a.key) == nullptr);
    BOOST_TEST(table.find(b.key) == &b);
}

BOOST_AUTO_TEST_CASE(HashTableMulti_DuplicateKey_Fails)
{
    typename HashTableMulti::Bucket buckets[8];
    HashTableMulti table(buckets, 8);

    Counter a{1}, b{2};
    KeyType key = makeKey(1234);

    a.key = key;
    b.key = key;

    BOOST_TEST(table.add(a) == true);
    BOOST_TEST(table.add(b) == false);
    BOOST_TEST(table.find(key) == &a);
}

BOOST_AUTO_TEST_CASE(HashTableMulti_CollisionChain_BehavesCorrectly)
{
    typename HashTableMulti::Bucket buckets[4];
    HashTableMulti table(buckets, 4);

    auto [k1, k2] = findCollisionPair(table);

    Counter a{1}, b{2};
    a.key = k1;
    b.key = k2;

    BOOST_TEST(table.add(a) == true);
    BOOST_TEST(table.add(b) == true);

    const size_t idx = table.indexOf(k1);
    expectVecEq(bucketSnapshot<HashTableMulti>(buckets[idx]), {2,1});

    BOOST_TEST(table.find(k1) == &a);
    BOOST_TEST(table.find(k2) == &b);

    BOOST_TEST(table.remove(k2) == &b);
    expectVecEq(bucketSnapshot<HashTableMulti>(buckets[idx]), {1});

    BOOST_TEST(table.remove(k1) == &a);
    BOOST_TEST(buckets[idx].list.empty() == true);
}

BOOST_AUTO_TEST_CASE(HashTableMulti_GetOrAdd_CreatesOnlyOnce)
{
    typename HashTableMulti::Bucket buckets[8];
    HashTableMulti table(buckets, 8);

    Counter poolNode{99};
    int factoryCalls = 0;
    int initCalls = 0;

    KeyType key = makeKey(7000);

    Counter* first = table.getOrAdd(
        key,
        [&]() -> Counter* {
            ++factoryCalls;
            return &poolNode;
        },
        [&](Counter& n) {
            ++initCalls;
            n.key = key;
            n.id = 99;
        }
    );

    Counter* second = table.getOrAdd(
        key,
        [&]() -> Counter* {
            ++factoryCalls;
            return nullptr;
        },
        [&](Counter&) {
            ++initCalls;
        }
    );

    BOOST_TEST(first == &poolNode);
    BOOST_TEST(second == &poolNode);
    BOOST_TEST(factoryCalls == 1);
    BOOST_TEST(initCalls == 1);
}

// -----------------------------------------------------------------------------
// Same node in hash table + timer wheel list at the same time
// -----------------------------------------------------------------------------
BOOST_AUTO_TEST_CASE(HashTable_And_WheelList_Are_Independent)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);
    SpokeList spoke;

    std::array<Counter, 4> nodes = { Counter{1}, Counter{2}, Counter{3}, Counter{4} };

    for (size_t i = 0; i < nodes.size(); ++i) {
        nodes[i].key = makeKey(static_cast<uint64_t>(100 + i));
        BOOST_TEST(table.add(nodes[i]) == true);
    }

    // Link subset into wheel list: [1,3,4]
    spoke.pushBack(nodes[0]);
    spoke.pushBack(nodes[2]);
    spoke.pushBack(nodes[3]);

    expectVecEq(wheelSnapshot(spoke), {1,3,4});

    // Remove node 3 from wheel list only
    spoke.erase(nodes[2]);

    // Hash table must still find node 3
    BOOST_TEST(table.find(nodes[2].key) == &nodes[2]);

    // Wheel hook cleared
    BOOST_TEST(nodes[2].wheelHook.prev == nullptr);
    BOOST_TEST(nodes[2].wheelHook.next == nullptr);

    // Bucket hook remains valid (node still in hash table)
    // We don't know exact neighbors because hashes may distribute, but find() proves linkage is intact.
    BOOST_TEST(table.find(nodes[2].key)->id == 3);

    // Remove node 2 from hash table only
    table.removeNode(nodes[1]);

    // Wheel list must remain unchanged
    expectVecEq(wheelSnapshot(spoke), {1,4});

    // Node 2 no longer in hash table
    BOOST_TEST(table.find(nodes[1].key) == nullptr);
}

BOOST_AUTO_TEST_CASE(HashTable_RemoveNode_DoesNotAffect_WheelHook)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);
    SpokeList spoke;

    Counter a{10};
    a.key = makeKey(10);

    BOOST_TEST(table.add(a) == true);
    spoke.pushBack(a);

    // Remove from hash table only
    table.removeNode(a);

    BOOST_TEST(table.find(a.key) == nullptr);

    // Wheel hook must still remain linked as singleton
    BOOST_TEST(spoke.front() == &a);
    BOOST_TEST(spoke.back() == &a);
    BOOST_TEST(a.wheelHook.prev == nullptr);
    BOOST_TEST(a.wheelHook.next == nullptr);

    // Bucket hook must be cleared
    BOOST_TEST(a.bucketHook.prev == nullptr);
    BOOST_TEST(a.bucketHook.next == nullptr);
}

BOOST_AUTO_TEST_CASE(HashTableSingle_GetOrAdd_Uses_StackAllocated_Node_From_Lambda_Capture)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);

    KeyType key = makeKey(424242);

    // Stack-allocated node (stable address for the duration of the test)
    Counter stackNode{77};

    int factoryCalls = 0;
    int initCalls = 0;

    // First call: key is missing, so getOrAdd() must use factory/init
    Counter* first = table.getOrAdd(
        key,
        [&]() -> Counter* {
            ++factoryCalls;
            return &stackNode; // return pointer to stack object
        },
        [&](Counter& node) {
            ++initCalls;
            node.key = key;
            node.id = 77;
        }
    );

    BOOST_TEST(first == &stackNode);
    BOOST_TEST(factoryCalls == 1);
    BOOST_TEST(initCalls == 1);
    BOOST_TEST(table.find(key) == &stackNode);

    // Second call with same key: should return existing node,
    // and factory/init must NOT be called again.
    Counter* second = table.getOrAdd(
        key,
        [&]() -> Counter* {
            ++factoryCalls;
            return nullptr;
        },
        [&](Counter&) {
            ++initCalls;
        }
    );

    BOOST_TEST(second == &stackNode);
    BOOST_TEST(factoryCalls == 1);
    BOOST_TEST(initCalls == 1);
}

BOOST_AUTO_TEST_CASE(HashTableSingle_GetOrAdd_WithoutInitializer_Uses_DefaultKeyAssignment)
{
    typename HashTableSingle::Bucket buckets[8];
    HashTableSingle table(buckets, 8);

    KeyType key = makeKey(555555);

    // Stack-allocated node used by factory
    Counter stackNode{77};

    int factoryCalls = 0;

    // First call: key is missing, factory should be used,
    // and default getOrAdd overload should assign node.key = key.
    Counter * first = table.getOrAdd(
        key, [&]() {
            ++factoryCalls;
            return &stackNode;
        }
    );

    BOOST_TEST(first == &stackNode);
    BOOST_TEST(factoryCalls == 1);
    BOOST_TEST(first->id == 77);
    BOOST_TEST(first->key == key);
    BOOST_TEST(table.find(key) == &stackNode);

    // Second call with same key: must return existing node,
    // and factory must NOT be called again.
    Counter * second = table.getOrAdd(
        key,
        [&]() -> Counter * {
            ++factoryCalls;
            return nullptr;
        }
    );

    BOOST_TEST(second == &stackNode);
    BOOST_TEST(factoryCalls == 1);
}
