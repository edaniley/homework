#include <boost/test/unit_test.hpp>

#include <array>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <atomic>
#include <memory>
#include <numeric>
#include <set>
#include <string>
#include <thread>

#include <cxxopts/cxxopts.hpp>

#include <hw/utility/CPU.hpp>
#include <hw/utility/Text.hpp>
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

BOOST_AUTO_TEST_SUITE(HashTableTestSuite)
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

// -----------------------------------------------------------------------------
// Multi-threaded tests (ThreadSafetyPolicy::Multi)
//
// Command line (arguments after "--" are passed to the test program):
//   UtilityTest --run_test='HashTableMT_*' -- -C 3-5,9
//   -C, --cores   list of cores to pin worker threads to, e.g. "3-5,9,10"
//
// With a valid core list: one thread per core, each thread pinned to its core.
// Without it, or if the list is invalid / not permitted: 3 unpinned threads.
// A list shorter than 3 cores still runs 3 threads (cores are shared round robin).
// -----------------------------------------------------------------------------

// ./UtilityTest --run_test='HashTableMT_*' --log_level=message -- --cores 3-5,9   # shows the thread plan

namespace htab_mt {

constexpr size_t MIN_THREADS  = 3;
constexpr size_t KEY_COUNT    = 2000;
constexpr size_t BUCKET_COUNT = 4; // few buckets: threads constantly collide on the same bucket lock

struct ThreadPlan {
    size_t threads = MIN_THREADS;
    std::vector<int> cores;   // empty: no pinning
};

// Returns an empty vector (and explains why via 'why') if the list cannot be used for pinning.
std::vector<int> validateCores(const std::string& text, std::string& why) {
    std::vector<int> cores;
    try {
        cores = lu::text::parseListOrRanges<int>(text.c_str(), '-');
    } catch (const std::exception& e) {
        why = std::string("cannot parse core list: ") + e.what();
        return {};
    }
    if (cores.empty()) {
        why = "core list is empty";
        return {};
    }

    const std::set<int> available = lu::getAvailableCores();
    const std::set<int> allowed   = lu::getCpuAffinity();
    for (int core : cores) {
        if (!available.contains(core) || !allowed.contains(core)) {
            why = "core " + std::to_string(core) + " is not available for affinity";
            return {};
        }
    }
    return cores;
}

const ThreadPlan& threadPlan() {
    static const ThreadPlan plan = [] {
        ThreadPlan p;
        auto& suite = boost::unit_test::framework::master_test_suite();
        std::string coresText;
        try {
            cxxopts::Options options("HashTableTest", "HashTable multi-threaded tests");
            options.allow_unrecognised_options();
            options.add_options()
                ("C,cores", "cores to pin worker threads to, e.g. 3-5,9,10", cxxopts::value<std::string>());
            const auto result = options.parse(suite.argc, suite.argv);
            if (result.count("cores")) coresText = result["cores"].as<std::string>();
        } catch (const std::exception& e) {
            BOOST_TEST_MESSAGE("HashTableMT: bad command line (" << e.what() << "), running unpinned");
            coresText.clear();
        }
        // if (coresText.empty()) {
        //     coresText = "2-4,10";
        // }
        if (!coresText.empty()) {
            std::string why;
            p.cores = validateCores(coresText, why);
            if (p.cores.empty()) {
                BOOST_TEST_MESSAGE("HashTableMT: ignoring --cores '" << coresText << "': " << why << "; running unpinned");
            }
        }
        p.threads = std::max(MIN_THREADS, p.cores.size());
        BOOST_TEST_MESSAGE("HashTableMT: " << p.threads << " threads, "
                           << (p.cores.empty() ? "not pinned" : "pinned to " + std::to_string(p.cores.size()) + " core(s)"));
        return p;
    }();
    return plan;
}

// Runs fn(threadIndex) on every worker thread, released simultaneously.
// Returns the number of threads whose pinning failed.
template <typename Fn>
int runConcurrently(Fn&& fn) {
    const ThreadPlan& plan = threadPlan();
    std::atomic<size_t> ready{0};
    std::atomic<bool> go{false};
    std::atomic<int> pinFailures{0};

    std::vector<std::thread> workers;
    workers.reserve(plan.threads);
    for (size_t t = 0; t < plan.threads; ++t) {
        workers.emplace_back([&, t] {
            if (!plan.cores.empty() && lu::setCpuAffinity(plan.cores[t % plan.cores.size()]) != 0) {
                pinFailures.fetch_add(1);
            }
            ready.fetch_add(1);
            while (!go.load(std::memory_order_acquire)) { std::this_thread::yield(); }
            fn(t);
        });
    }
    while (ready.load() != plan.threads) { std::this_thread::yield(); }
    go.store(true, std::memory_order_release);
    for (auto& w : workers) w.join();
    return pinFailures.load();
}

template <typename Table>
size_t countNodes(Table& table, size_t bucketCount) {
    size_t n = 0;
    for (size_t b = 0; b < bucketCount; ++b) {
        n += bucketSnapshot<Table>(table.buckets()[b]).size();
    }
    return n;
}

} // namespace htab_mt

using namespace htab_mt;

BOOST_AUTO_TEST_CASE(HashTableMT_ValidateCores)
{
    std::string why;
    const std::set<int> available = lu::getAvailableCores();
    const std::set<int> allowed   = lu::getCpuAffinity();

    BOOST_TEST(validateCores("", why).empty());
    BOOST_TEST(validateCores("abc", why).empty());
    BOOST_TEST(validateCores("3-", why).empty());
    BOOST_TEST(validateCores("5-3", why).empty());
    BOOST_TEST(validateCores("100000", why).empty());
    BOOST_TEST(why.find("not available") != std::string::npos);

    for (int core : allowed) {
        if (!available.contains(core)) continue;
        BOOST_TEST(validateCores(std::to_string(core), why) == std::vector<int>{core});
        break;
    }
}

BOOST_AUTO_TEST_CASE(HashTableMT_Add_SameKey_ExactlyOneWinner)
{
    const size_t T = threadPlan().threads;
    HashTableMulti::Bucket buckets[BUCKET_COUNT];
    HashTableMulti table(buckets, BUCKET_COUNT);

    // every thread owns one node per key; all threads race to insert the same keys
    std::vector<std::unique_ptr<Counter[]>> nodes;
    for (size_t t = 0; t < T; ++t) {
        nodes.push_back(std::make_unique<Counter[]>(KEY_COUNT));
        for (size_t k = 0; k < KEY_COUNT; ++k) {
            nodes[t][k].key = makeKey(k);
            nodes[t][k].id  = static_cast<int>(t);
        }
    }

    std::atomic<size_t> wins{0};
    std::vector<size_t> perThreadWins(T, 0);

    const int pinFailures = runConcurrently([&](size_t t) {
        for (size_t k = 0; k < KEY_COUNT; ++k) {
            if (table.add(nodes[t][k])) ++perThreadWins[t];
        }
        wins.fetch_add(perThreadWins[t]);
    });

    BOOST_TEST(pinFailures == 0);
    BOOST_TEST(wins.load() == KEY_COUNT);
    BOOST_TEST(countNodes(table, BUCKET_COUNT) == KEY_COUNT);
    for (size_t k = 0; k < KEY_COUNT; ++k) {
        Counter* found = table.find(makeKey(k));
        BOOST_REQUIRE(found != nullptr);
        BOOST_TEST(found->key == makeKey(k));
        BOOST_TEST(nodes[static_cast<size_t>(found->id)][k].id == found->id);
        BOOST_TEST(found == &nodes[static_cast<size_t>(found->id)][k]);
    }
}

BOOST_AUTO_TEST_CASE(HashTableMT_GetOrAdd_CreatesOncePerKey)
{
    const size_t T = threadPlan().threads;
    HashTableMulti::Bucket buckets[BUCKET_COUNT];
    HashTableMulti table(buckets, BUCKET_COUNT);

    auto pool = std::make_unique<Counter[]>(T * KEY_COUNT);
    std::atomic<size_t> poolNext{0};
    std::atomic<size_t> creatorCalls{0};
    std::vector<std::vector<Counter*>> results(T, std::vector<Counter*>(KEY_COUNT, nullptr));

    const int pinFailures = runConcurrently([&](size_t t) {
        for (size_t k = 0; k < KEY_COUNT; ++k) {
            results[t][k] = table.getOrAdd(makeKey(k), [&]() -> Counter* {
                creatorCalls.fetch_add(1);
                return &pool[poolNext.fetch_add(1)];
            });
        }
    });

    BOOST_TEST(pinFailures == 0);
    BOOST_TEST(creatorCalls.load() == KEY_COUNT);
    BOOST_TEST(countNodes(table, BUCKET_COUNT) == KEY_COUNT);
    for (size_t k = 0; k < KEY_COUNT; ++k) {
        BOOST_REQUIRE(results[0][k] != nullptr);
        BOOST_TEST(results[0][k]->key == makeKey(k));
        for (size_t t = 1; t < T; ++t) {
            BOOST_TEST(results[t][k] == results[0][k]);
        }
    }
}

BOOST_AUTO_TEST_CASE(HashTableMT_ExecuteWithNode_UpdatesAreSerialized)
{
    const size_t T = threadPlan().threads;
    HashTableMulti::Bucket buckets[BUCKET_COUNT];
    HashTableMulti table(buckets, BUCKET_COUNT);

    auto pool = std::make_unique<Counter[]>(KEY_COUNT);
    std::atomic<size_t> poolNext{0};
    std::atomic<size_t> creatorCalls{0};
    constexpr int ROUNDS = 10;

    // plain (non atomic) increments: lost updates would show up
    // unless the bucket lock serializes callbacks
    const int pinFailures = runConcurrently([&](size_t) {
        for (int r = 0; r < ROUNDS; ++r) {
            for (size_t k = 0; k < KEY_COUNT; ++k) {
                table.executeWithNode(
                    makeKey(k),
                    [&]() -> Counter* {
                        creatorCalls.fetch_add(1);
                        Counter* node = &pool[poolNext.fetch_add(1)];
                        node->id = 0;
                        return node;
                    },
                    [](Counter* node) { ++node->id; });
            }
        }
    });

    BOOST_TEST(pinFailures == 0);
    BOOST_TEST(creatorCalls.load() == KEY_COUNT);
    BOOST_TEST(countNodes(table, BUCKET_COUNT) == KEY_COUNT);
    for (size_t k = 0; k < KEY_COUNT; ++k) {
        Counter* node = table.find(makeKey(k));
        BOOST_REQUIRE(node != nullptr);
        BOOST_TEST(node->id == static_cast<int>(T) * ROUNDS);
    }
}

BOOST_AUTO_TEST_CASE(HashTableMT_ExecuteWithBucket_RunsUnderLock)
{
    const size_t T = threadPlan().threads;
    HashTableMulti::Bucket buckets[BUCKET_COUNT];
    HashTableMulti table(buckets, BUCKET_COUNT);
    constexpr size_t ITERATIONS = 20000;

    // one plain counter per bucket, only touched inside executeWithBucket
    std::array<size_t, BUCKET_COUNT> perBucket{};

    const int pinFailures = runConcurrently([&](size_t t) {
        for (size_t i = 0; i < ITERATIONS; ++i) {
            const KeyType key = makeKey(i + t);
            const size_t idx  = table.indexOf(key);
            table.executeWithBucket(key, [&](HashTableMulti::Bucket&) { ++perBucket[idx]; });
        }
    });

    BOOST_TEST(pinFailures == 0);
    BOOST_TEST(std::accumulate(perBucket.begin(), perBucket.end(), size_t{0}) == T * ITERATIONS);
}

BOOST_AUTO_TEST_CASE(HashTableMT_Remove_SameKey_ExactlyOneWinner)
{
    const size_t T = threadPlan().threads;
    HashTableMulti::Bucket buckets[BUCKET_COUNT];
    HashTableMulti table(buckets, BUCKET_COUNT);

    auto nodes = std::make_unique<Counter[]>(KEY_COUNT);
    for (size_t k = 0; k < KEY_COUNT; ++k) {
        nodes[k].key = makeKey(k);
        nodes[k].id  = static_cast<int>(k);
        BOOST_REQUIRE(table.add(nodes[k]));
    }

    std::vector<std::vector<Counter*>> removed(T, std::vector<Counter*>(KEY_COUNT, nullptr));
    const int pinFailures = runConcurrently([&](size_t t) {
        for (size_t k = 0; k < KEY_COUNT; ++k) {
            removed[t][k] = table.remove(makeKey(k));
        }
    });

    BOOST_TEST(pinFailures == 0);
    BOOST_TEST(countNodes(table, BUCKET_COUNT) == 0u);
    for (size_t k = 0; k < KEY_COUNT; ++k) {
        size_t winners = 0;
        for (size_t t = 0; t < T; ++t) {
            if (removed[t][k] == &nodes[k]) ++winners;
            else BOOST_TEST(removed[t][k] == nullptr);
        }
        BOOST_TEST(winners == 1u);
    }
}

BOOST_AUTO_TEST_CASE(HashTableMT_RemoveNode_Concurrent_DisjointNodes)
{
    const size_t T = threadPlan().threads;
    HashTableMulti::Bucket buckets[BUCKET_COUNT];
    HashTableMulti table(buckets, BUCKET_COUNT);

    // thread t owns keys t*KEY_COUNT .. (t+1)*KEY_COUNT-1; they all share the same few buckets
    auto nodes = std::make_unique<Counter[]>(T * KEY_COUNT);
    for (size_t i = 0; i < T * KEY_COUNT; ++i) {
        nodes[i].key = makeKey(i);
        nodes[i].id  = static_cast<int>(i);
        BOOST_REQUIRE(table.add(nodes[i]));
    }

    const int pinFailures = runConcurrently([&](size_t t) {
        for (size_t k = 0; k < KEY_COUNT; ++k) {
            table.removeNode(nodes[t * KEY_COUNT + k]);
        }
    });

    BOOST_TEST(pinFailures == 0);
    BOOST_TEST(countNodes(table, BUCKET_COUNT) == 0u);
    for (size_t i = 0; i < T * KEY_COUNT; ++i) {
        BOOST_TEST(table.find(makeKey(i)) == nullptr);
    }
}

BOOST_AUTO_TEST_CASE(HashTableMT_Churn_AddRemoveFind_KeepsChainsIntact)
{
    const size_t T = threadPlan().threads;
    HashTableMulti::Bucket buckets[BUCKET_COUNT];
    HashTableMulti table(buckets, BUCKET_COUNT);
    const HashTableMulti& readOnly = table;
    constexpr int ROUNDS = 20;
    constexpr size_t OWN_KEYS = 200;

    auto nodes = std::make_unique<Counter[]>(T * OWN_KEYS);
    std::atomic<size_t> ownershipErrors{0};
    std::atomic<size_t> foundForeign{0};

    const int pinFailures = runConcurrently([&](size_t t) {
        Counter* own = &nodes[t * OWN_KEYS];
        for (size_t k = 0; k < OWN_KEYS; ++k) {
            own[k].key = makeKey(t * OWN_KEYS + k);
            own[k].id  = static_cast<int>(t * OWN_KEYS + k);
        }
        for (int r = 0; r < ROUNDS; ++r) {
            for (size_t k = 0; k < OWN_KEYS; ++k) {
                if (!table.add(own[k])) ownershipErrors.fetch_add(1);
                if (table.find(own[k].key) != &own[k]) ownershipErrors.fetch_add(1);
                // lookups of keys that other threads are adding and removing at this very moment
                const size_t other = ((t + 1) % T) * OWN_KEYS + k;
                if (const Counter* c = readOnly.find(makeKey(other))) {
                    if (c != &nodes[other]) ownershipErrors.fetch_add(1);
                    else foundForeign.fetch_add(1);
                }
            }
            for (size_t k = 0; k < OWN_KEYS; ++k) {
                if (r % 2 == 0) {
                    if (table.remove(own[k].key) != &own[k]) ownershipErrors.fetch_add(1);
                } else {
                    table.removeNode(own[k]);
                }
                if (table.find(own[k].key) != nullptr) ownershipErrors.fetch_add(1);
            }
        }
    });

    BOOST_TEST(pinFailures == 0);
    BOOST_TEST(ownershipErrors.load() == 0u);
    BOOST_TEST(countNodes(table, BUCKET_COUNT) == 0u);
    BOOST_TEST_MESSAGE("HashTableMT churn: " << foundForeign.load() << " lookups hit a node owned by another thread");
}

BOOST_AUTO_TEST_SUITE_END()