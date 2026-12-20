#include <boost/test/unit_test.hpp>
#include <boost/thread/barrier.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include <hw/utility/HashArray.hpp>

namespace lut = hw::utility;

namespace {

struct ThreadReport {
    std::atomic<bool> failed{false};
    std::mutex mutex;
    std::vector<std::string> messages;

    void require(bool condition, const char *message) {
        if (!condition) {
            failed.store(true, std::memory_order_relaxed);
            std::lock_guard<std::mutex> guard(mutex);
            messages.emplace_back(message);
        }
    }
};

template <std::size_t Size>
struct TestKey {
    alignas(8) std::byte bytes[Size]{};
    uint64_t hashValue = 0;

    static TestKey make(uint64_t id, uint64_t hash) noexcept {
        TestKey key;
        key.hashValue = hash;
        for (std::size_t i = 0; i < Size; ++i) {
            key.bytes[i] = static_cast<std::byte>(
                static_cast<unsigned char>(((id * 1315423911ULL + i * 2654435761ULL) >> ((i & 7U) * 8U))));
        }
        return key;
    }

    uint64_t hash() const noexcept { return hashValue; }

    bool operator==(const TestKey &other) const noexcept { return std::memcmp(bytes, other.bytes, Size) == 0; }
};

struct Payload {
    uint64_t value = 0;
    constexpr bool operator==(const Payload &) const noexcept = default;
};

static_assert(std::is_trivially_copyable_v<Payload>);
static_assert(std::is_trivially_destructible_v<Payload>);

struct ConstructedPayload {
    uint64_t first;
    uint32_t second;

    ConstructedPayload() = delete;
    constexpr ConstructedPayload(uint64_t firstValue, uint32_t secondValue) noexcept
        : first(firstValue), second(secondValue) {}
};

static_assert(std::is_trivially_copyable_v<ConstructedPayload>);
static_assert(std::is_trivially_destructible_v<ConstructedPayload>);
static_assert(std::is_nothrow_constructible_v<ConstructedPayload, uint64_t, uint32_t>);

struct CountingPayload {
    inline static std::atomic<uint64_t> constructions{0};

    uint64_t value;

    CountingPayload() = delete;
    explicit CountingPayload(uint64_t initialValue) noexcept : value(initialValue) {
        constructions.fetch_add(1, std::memory_order_relaxed);
    }
};

struct PublicationGate {
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    std::atomic<bool> timedOut{false};
};

struct PublicationPayload {
    uint64_t words[16];

    explicit PublicationPayload(uint64_t id, PublicationGate *gate = nullptr) noexcept {
        words[0] = id;
        if (gate) {
            gate->entered.store(true, std::memory_order_release);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!gate->release.load(std::memory_order_acquire)) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    gate->timedOut.store(true, std::memory_order_relaxed);
                    break;
                }
                std::this_thread::yield();
            }
        }
        for (size_t i = 1; i < std::size(words); ++i) {
            words[i] = id ^ (0x9e3779b97f4a7c15ULL * i);
        }
    }

    bool valid(uint64_t id) const noexcept {
        for (size_t i = 0; i < std::size(words); ++i) {
            if (words[i] != (id ^ (0x9e3779b97f4a7c15ULL * i))) {
                return false;
            }
        }
        return true;
    }
};

static_assert(std::is_trivially_copyable_v<PublicationPayload>);
static_assert(std::is_trivially_destructible_v<PublicationPayload>);

static_assert(std::is_trivially_copyable_v<CountingPayload>);
static_assert(std::is_trivially_destructible_v<CountingPayload>);

inline uint64_t makeHash(uint64_t startIndex, uint8_t tag) { return (startIndex << 7) | (tag & 0x7FU); }

template <typename Map>
void checkBasicValueSemantics(std::size_t requestedCapacity) {
    using Key = TestKey<32>;

    Map map(requestedCapacity);
    const Key key = Key::make(1, makeHash(17, 11));

    BOOST_REQUIRE_GE(map.capacity(), requestedCapacity);
    BOOST_CHECK(std::has_single_bit(map.capacity()));
    BOOST_REQUIRE_EQUAL(map.size(), 0U);

    BOOST_REQUIRE(map.insert(key, Payload{123}).second == lut::InsertResult::Success);
    BOOST_REQUIRE_EQUAL(map.size(), 1U);

    Payload *value = map.find(key);
    BOOST_REQUIRE(value != nullptr);
    BOOST_CHECK_EQUAL(value->value, 123U);

    const Map &constMap = map;
    const Payload *constValue = constMap.find(key);
    BOOST_REQUIRE(constValue != nullptr);
    BOOST_CHECK_EQUAL(constValue->value, 123U);

    BOOST_CHECK(map.find(Key::make(2, makeHash(17, 12))) == nullptr);
}

} // namespace

BOOST_AUTO_TEST_SUITE(HashArrayTestSuite)

BOOST_AUTO_TEST_CASE(capacity_is_normalized_to_minimum_and_power_of_two) {
    using Map = lut::HashArray<lut::IntegralKey<long>, Payload>;

    BOOST_CHECK_EQUAL(Map::normalizedCapacity(0), lut::SIMD_SIZE);
    BOOST_CHECK_EQUAL(Map::normalizedCapacity(1), lut::SIMD_SIZE);
    BOOST_CHECK_EQUAL(Map::normalizedCapacity(15), lut::SIMD_SIZE);
    BOOST_CHECK_EQUAL(Map::normalizedCapacity(16), 16U);
    BOOST_CHECK_EQUAL(Map::normalizedCapacity(17), 32U);
    BOOST_CHECK_EQUAL(Map::normalizedCapacity(1000), 1024U);
    BOOST_CHECK_EQUAL(Map::normalizedCapacity(1024), 1024U);
    BOOST_CHECK_EQUAL(Map::normalizedCapacity(1025), 2048U);
}

BOOST_AUTO_TEST_CASE(capacity_rejects_values_above_largest_power_of_two) {
    using Map = lut::HashArray<lut::IntegralKey<long>, Payload>;
    constexpr size_t largestPowerOfTwo = size_t(1) << (std::numeric_limits<size_t>::digits - 1);

    BOOST_CHECK_THROW(Map::normalizedCapacity(largestPowerOfTwo + 1), std::length_error);
}

BOOST_AUTO_TEST_CASE(required_memory_size_uses_normalized_capacity) {
    using Map = lut::HashArray<lut::IntegralKey<long>, Payload, lut::ThreadSafetyPolicy::Multi, lut::StorageLayout::AoS>;

    BOOST_CHECK_EQUAL(Map::requiredMemSize(1000), Map::requiredMemSize(1024));
    BOOST_CHECK_LT(Map::requiredMemSize(1024), Map::requiredMemSize(1025));
}

BOOST_AUTO_TEST_CASE(single_soa_basic_insert_find) {
    using Map = lut::HashArray<TestKey<32>, Payload, lut::ThreadSafetyPolicy::Single, lut::StorageLayout::SoA>;
    checkBasicValueSemantics<Map>(1000);
}

BOOST_AUTO_TEST_CASE(single_aos_basic_insert_find) {
    using Map = lut::HashArray<TestKey<32>, Payload, lut::ThreadSafetyPolicy::Single, lut::StorageLayout::AoS>;
    checkBasicValueSemantics<Map>(1000);
}

BOOST_AUTO_TEST_CASE(multi_soa_basic_insert_find) {
    using Map = lut::HashArray<TestKey<32>, Payload, lut::ThreadSafetyPolicy::Multi, lut::StorageLayout::SoA>;
    checkBasicValueSemantics<Map>(1000);
}

BOOST_AUTO_TEST_CASE(multi_aos_basic_insert_find) {
    using Map = lut::HashArray<TestKey<32>, Payload, lut::ThreadSafetyPolicy::Multi, lut::StorageLayout::AoS>;
    checkBasicValueSemantics<Map>(1000);
}

BOOST_AUTO_TEST_CASE(value_is_copied_into_table) {
    using Key = TestKey<16>;
    using Map = lut::HashArray<Key, Payload, lut::ThreadSafetyPolicy::Single>;

    Map map(256);
    Payload source{10};
    const Key key = Key::make(5, makeHash(9, 3));

    BOOST_REQUIRE(map.insert(key, source).second == lut::InsertResult::Success);
    source.value = 999;

    const Payload *stored = map.find(key);
    BOOST_REQUIRE(stored != nullptr);
    BOOST_CHECK_EQUAL(stored->value, 10U);
}

BOOST_AUTO_TEST_CASE(pointer_value_type_is_supported) {
    using Key = TestKey<16>;
    using Map = lut::HashArray<Key, Payload *, lut::ThreadSafetyPolicy::Single, lut::StorageLayout::AoS>;

    Map map(256);
    Payload payload{77};
    const Key key = Key::make(7, makeHash(10, 4));

    BOOST_REQUIRE(map.insert(key, &payload).second == lut::InsertResult::Success);
    Payload **stored = map.find(key);
    BOOST_REQUIRE(stored != nullptr);
    BOOST_CHECK(*stored == &payload);
    BOOST_CHECK_EQUAL((*stored)->value, 77U);
}

BOOST_AUTO_TEST_CASE(insert_constructs_value_in_place_and_returns_pointer) {
    using Key = TestKey<16>;
    using Map = lut::HashArray<Key, ConstructedPayload, lut::ThreadSafetyPolicy::Single, lut::StorageLayout::AoS>;

    Map map(256);
    const Key key = Key::make(88, makeHash(12, 5));

    auto [inserted, insertResult] = map.insert(key, uint64_t{1234}, uint32_t{56});
    BOOST_REQUIRE(insertResult == lut::InsertResult::Success);
    BOOST_REQUIRE(inserted != nullptr);
    BOOST_CHECK_EQUAL(inserted->first, 1234U);
    BOOST_CHECK_EQUAL(inserted->second, 56U);
    BOOST_CHECK(inserted == map.find(key));

    auto [existing, duplicateResult] = map.insert(key, uint64_t{9999}, uint32_t{99});
    BOOST_REQUIRE(duplicateResult == lut::InsertResult::DuplicateKey);
    BOOST_CHECK(existing == inserted);
    BOOST_CHECK_EQUAL(existing->first, 1234U);
    BOOST_CHECK_EQUAL(existing->second, 56U);
}

BOOST_AUTO_TEST_CASE(duplicate_and_full_table_do_not_construct_value) {
    using Key = TestKey<16>;
    using Map = lut::HashArray<Key, CountingPayload, lut::ThreadSafetyPolicy::Single, lut::StorageLayout::SoA>;

    CountingPayload::constructions.store(0, std::memory_order_relaxed);
    Map map(16);
    const Key firstKey = Key::make(1, makeHash(0, 1));

    auto [inserted, insertResult] = map.insert(firstKey, uint64_t{10});
    BOOST_REQUIRE(insertResult == lut::InsertResult::Success);
    BOOST_REQUIRE(inserted != nullptr);
    BOOST_CHECK_EQUAL(CountingPayload::constructions.load(), 1U);

    auto [existing, duplicateResult] = map.insert(firstKey, uint64_t{20});
    BOOST_REQUIRE(duplicateResult == lut::InsertResult::DuplicateKey);
    BOOST_CHECK(existing == inserted);
    BOOST_CHECK_EQUAL(existing->value, 10U);
    BOOST_CHECK_EQUAL(CountingPayload::constructions.load(), 1U);

    for (uint64_t i = 2; i <= map.capacity(); ++i) {
        BOOST_REQUIRE(map.insert(Key::make(i, makeHash(0, static_cast<uint8_t>((i % 127) + 1))), i).second ==
                      lut::InsertResult::Success);
    }

    const uint64_t constructionsBeforeFull = CountingPayload::constructions.load();
    auto [noValue, fullResult] = map.insert(Key::make(999, makeHash(0, 9)), uint64_t{999});
    BOOST_CHECK(noValue == nullptr);
    BOOST_CHECK(fullResult == lut::InsertResult::TableFull);
    BOOST_CHECK_EQUAL(CountingPayload::constructions.load(), constructionsBeforeFull);
}

BOOST_AUTO_TEST_CASE(duplicate_does_not_replace_value) {
    using Key = TestKey<32>;
    using Map = lut::HashArray<Key, Payload, lut::ThreadSafetyPolicy::Multi>;

    Map map(256);
    const Key key = Key::make(42, makeHash(5, 7));

    BOOST_REQUIRE(map.insert(key, Payload{1}).second == lut::InsertResult::Success);
    BOOST_REQUIRE(map.insert(key, Payload{2}).second == lut::InsertResult::DuplicateKey);
    BOOST_CHECK_EQUAL(map.size(), 1U);

    const Payload *value = map.find(key);
    BOOST_REQUIRE(value != nullptr);
    BOOST_CHECK_EQUAL(value->value, 1U);
}

BOOST_AUTO_TEST_CASE(single_find_wraparound_uses_mirrored_tail) {
    using Key = TestKey<32>;
    using Map = lut::HashArray<Key, Payload, lut::ThreadSafetyPolicy::Single>;

    constexpr size_t requestedCapacity = 32;
    Map map(requestedCapacity);
    const auto key = Key::make(123, makeHash(map.capacity() - 8, 33));
    const auto miss = Key::make(124, makeHash(map.capacity() - 8, 33));

    BOOST_REQUIRE(map.insert(key, Payload{777}).second == lut::InsertResult::Success);
    BOOST_REQUIRE(map.find(key) != nullptr);
    BOOST_CHECK_EQUAL(map.find(key)->value, 777U);
    BOOST_CHECK(map.find(miss) == nullptr);
}

BOOST_AUTO_TEST_CASE(multi_find_wraparound_uses_scalar_path) {
    using Key = TestKey<32>;
    using Map = lut::HashArray<Key, Payload, lut::ThreadSafetyPolicy::Multi>;

    Map map(32);
    const auto key = Key::make(123, makeHash(map.capacity() - 8, 33));
    const auto miss = Key::make(124, makeHash(map.capacity() - 8, 33));

    BOOST_REQUIRE(map.insert(key, Payload{777}).second == lut::InsertResult::Success);
    BOOST_REQUIRE(map.find(key) != nullptr);
    BOOST_CHECK_EQUAL(map.find(key)->value, 777U);
    BOOST_CHECK(map.find(miss) == nullptr);
}

BOOST_AUTO_TEST_CASE(table_full_single_and_multi) {
    auto run = []<lut::ThreadSafetyPolicy Safety>() {
        using Key = TestKey<16>;
        using Map = lut::HashArray<Key, Payload, Safety>;

        Map map(64);
        const size_t capacity = map.capacity();
        const uint64_t start = 3;

        for (size_t i = 0; i < capacity; ++i) {
            const auto key = Key::make(i + 1, makeHash(start, static_cast<uint8_t>((i % 127) + 1)));
            BOOST_REQUIRE(map.insert(key, Payload{i}).second == lut::InsertResult::Success);
        }

        BOOST_CHECK_EQUAL(map.size(), capacity);
        const auto [fullValue, fullResult] = map.insert(Key::make(9999, makeHash(start, 42)), Payload{999});
        BOOST_CHECK(fullValue == nullptr);
        BOOST_CHECK(fullResult == lut::InsertResult::TableFull);
    };

    run.template operator()<lut::ThreadSafetyPolicy::Single>();
    run.template operator()<lut::ThreadSafetyPolicy::Multi>();
}

BOOST_AUTO_TEST_CASE(foreach_visits_each_value_once_aos_and_soa) {
    auto run = []<lut::StorageLayout Layout>() {
        using Key = TestKey<16>;
        using Map = lut::HashArray<Key, Payload, lut::ThreadSafetyPolicy::Single, Layout>;

        Map map(256);
        for (uint64_t i = 0; i < 100; ++i) {
            BOOST_REQUIRE(
                map.insert(Key::make(i + 1, makeHash(i, static_cast<uint8_t>((i % 100) + 1))), Payload{i + 1000}).second ==
                lut::InsertResult::Success);
        }

        size_t count = 0;
        uint64_t sum = 0;
        map.for_each([&](const Key &, const Payload &value) {
            ++count;
            sum += value.value;
        });

        BOOST_CHECK_EQUAL(count, 100U);
        BOOST_CHECK_EQUAL(sum, 1000ULL * 100ULL + (99ULL * 100ULL) / 2ULL);
    };

    run.template operator()<lut::StorageLayout::AoS>();
    run.template operator()<lut::StorageLayout::SoA>();
}

BOOST_AUTO_TEST_CASE(integral_key_insert_find) {
    using Map = lut::HashArray<lut::IntegralKey<long>, Payload, lut::ThreadSafetyPolicy::Single, lut::StorageLayout::AoS>;

    Map map(500);
    BOOST_CHECK_EQUAL(map.capacity(), 512U);

    for (long i = 1; i <= 500; ++i) {
        BOOST_REQUIRE(map.insert(lut::IntegralKey<long>{i}, Payload{static_cast<uint64_t>(i * 10)}).second ==
                      lut::InsertResult::Success);
    }

    for (long i = 1; i <= 500; ++i) {
        const Payload *value = map.find(lut::IntegralKey<long>{i});
        BOOST_REQUIRE(value != nullptr);
        BOOST_CHECK_EQUAL(value->value, static_cast<uint64_t>(i * 10));
    }

    BOOST_CHECK(map.find(lut::IntegralKey<long>{999999}) == nullptr);
}

BOOST_AUTO_TEST_CASE(external_memory_reset_and_attach_preserves_contents) {
    using Map = lut::HashArray<lut::IntegralKey<long>, Payload, lut::ThreadSafetyPolicy::Multi, lut::StorageLayout::AoS>;

    constexpr size_t requestedCapacity = 1000;
    const size_t bytes = Map::requiredMemSize(requestedCapacity);
    std::vector<std::byte> memory(bytes);

    Map creator(requestedCapacity, memory.data(), memory.size(), true);
    BOOST_CHECK_EQUAL(creator.capacity(), 1024U);
    BOOST_REQUIRE(creator.insert(lut::IntegralKey<long>{11}, Payload{111}).second == lut::InsertResult::Success);
    BOOST_CHECK_EQUAL(creator.size(), 1U);

    Map attached(requestedCapacity, memory.data(), memory.size(), false);
    BOOST_CHECK_EQUAL(attached.capacity(), 1024U);
    BOOST_CHECK_EQUAL(attached.size(), 1U);

    const Payload *value = attached.find(lut::IntegralKey<long>{11});
    BOOST_REQUIRE(value != nullptr);
    BOOST_CHECK_EQUAL(value->value, 111U);
}

BOOST_AUTO_TEST_CASE(external_memory_reset_clears_existing_table) {
    using Map = lut::HashArray<lut::IntegralKey<long>, Payload, lut::ThreadSafetyPolicy::Single, lut::StorageLayout::SoA>;

    constexpr size_t requestedCapacity = 256;
    std::vector<std::byte> memory(Map::requiredMemSize(requestedCapacity));

    {
        Map first(requestedCapacity, memory.data(), memory.size(), true);
        BOOST_REQUIRE(first.insert(lut::IntegralKey<long>{1}, Payload{1}).second == lut::InsertResult::Success);
    }

    Map reset(requestedCapacity, memory.data(), memory.size(), true);
    BOOST_CHECK_EQUAL(reset.size(), 0U);
    BOOST_CHECK(reset.find(lut::IntegralKey<long>{1}) == nullptr);
}

BOOST_AUTO_TEST_CASE(external_memory_rejects_null_and_too_small_buffers) {
    using Map = lut::HashArray<lut::IntegralKey<long>, Payload>;

    constexpr size_t requestedCapacity = 256;
    const size_t bytes = Map::requiredMemSize(requestedCapacity);

    BOOST_CHECK_THROW(Map(requestedCapacity, nullptr, bytes, true), std::invalid_argument);

    std::vector<std::byte> tooSmall(bytes - 1);
    BOOST_CHECK_THROW(Map(requestedCapacity, tooSmall.data(), tooSmall.size(), true), std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(external_attach_rejects_uninitialized_memory) {
    using Map = lut::HashArray<lut::IntegralKey<long>, Payload>;

    constexpr size_t requestedCapacity = 256;
    std::vector<std::byte> memory(Map::requiredMemSize(requestedCapacity), std::byte{0});

    BOOST_CHECK_THROW(Map(requestedCapacity, memory.data(), memory.size(), false), std::runtime_error);
}

BOOST_AUTO_TEST_CASE(external_attach_rejects_incompatible_layout) {
    using SoA = lut::HashArray<lut::IntegralKey<long>, Payload, lut::ThreadSafetyPolicy::Multi, lut::StorageLayout::SoA>;
    using AoS = lut::HashArray<lut::IntegralKey<long>, Payload, lut::ThreadSafetyPolicy::Multi, lut::StorageLayout::AoS>;

    constexpr size_t requestedCapacity = 256;
    const size_t bytes = std::max(SoA::requiredMemSize(requestedCapacity), AoS::requiredMemSize(requestedCapacity));
    std::vector<std::byte> memory(bytes);

    SoA creator(requestedCapacity, memory.data(), memory.size(), true);
    BOOST_CHECK_THROW(AoS(requestedCapacity, memory.data(), memory.size(), false), std::runtime_error);
}

BOOST_AUTO_TEST_CASE(external_attach_rejects_different_capacity) {
    using Map = lut::HashArray<lut::IntegralKey<long>, Payload, lut::ThreadSafetyPolicy::Multi, lut::StorageLayout::AoS>;

    constexpr size_t createCapacity = 1000; // normalized to 1024
    constexpr size_t attachCapacity = 2000; // normalized to 2048
    const size_t bytes = std::max(Map::requiredMemSize(createCapacity), Map::requiredMemSize(attachCapacity));
    std::vector<std::byte> memory(bytes);

    Map creator(createCapacity, memory.data(), memory.size(), true);
    BOOST_CHECK_THROW(Map(attachCapacity, memory.data(), memory.size(), false), std::runtime_error);
}

BOOST_AUTO_TEST_CASE(external_attach_accepts_requested_counts_with_same_normalized_capacity) {
    using Map = lut::HashArray<lut::IntegralKey<long>, Payload, lut::ThreadSafetyPolicy::Multi, lut::StorageLayout::AoS>;

    constexpr size_t createCapacity = 1000;
    constexpr size_t attachCapacity = 1024;
    std::vector<std::byte> memory(Map::requiredMemSize(createCapacity));

    Map creator(createCapacity, memory.data(), memory.size(), true);
    BOOST_REQUIRE(creator.insert(lut::IntegralKey<long>{51}, Payload{510}).second == lut::InsertResult::Success);

    Map attached(attachCapacity, memory.data(), memory.size(), false);
    BOOST_CHECK_EQUAL(attached.capacity(), 1024U);
    BOOST_REQUIRE(attached.find(lut::IntegralKey<long>{51}) != nullptr);
    BOOST_CHECK_EQUAL(attached.find(lut::IntegralKey<long>{51})->value, 510U);
}

BOOST_AUTO_TEST_CASE(required_memory_accepts_unaligned_external_base) {
    using Map = lut::HashArray<lut::IntegralKey<long>, Payload, lut::ThreadSafetyPolicy::Single, lut::StorageLayout::AoS>;

    constexpr size_t requestedCapacity = 256;
    const size_t bytes = Map::requiredMemSize(requestedCapacity);
    std::vector<std::byte> memory(bytes + 1);

    Map map(requestedCapacity, memory.data() + 1, bytes, true);
    BOOST_REQUIRE(map.insert(lut::IntegralKey<long>{9}, Payload{99}).second == lut::InsertResult::Success);
    BOOST_REQUIRE(map.find(lut::IntegralKey<long>{9}) != nullptr);
    BOOST_CHECK_EQUAL(map.find(lut::IntegralKey<long>{9})->value, 99U);
}

BOOST_AUTO_TEST_CASE(mt_concurrent_duplicate_same_key_16_threads) {
    using Key = TestKey<512>;
    using Map = lut::HashArray<Key, Payload, lut::ThreadSafetyPolicy::Multi, lut::StorageLayout::AoS>;

    Map map(2048);
    const Key key = Key::make(1, makeHash(123, 55));
    constexpr int threadCount = 16;
    boost::barrier startBarrier(threadCount);
    ThreadReport report;
    std::atomic<int> success{0};
    std::atomic<int> duplicate{0};
    std::atomic<int> full{0};
    std::vector<std::thread> threads;

    for (int thread = 0; thread < threadCount; ++thread) {
        threads.emplace_back([&] {
            startBarrier.wait();
            const auto result = map.insert(key, Payload{424242});

            if (result.second == lut::InsertResult::Success)
                ++success;
            else if (result.second == lut::InsertResult::DuplicateKey)
                ++duplicate;
            else
                ++full;

            report.require(result.first != nullptr && result.first->value == 424242,
                           "concurrent insert returned an incorrect value pointer");
            const Payload *value = map.find(key);
            report.require(value != nullptr && value->value == 424242,
                           "concurrent duplicate lookup returned incorrect value");
        });
    }

    for (auto &thread : threads)
        thread.join();

    BOOST_REQUIRE(!report.failed.load());
    BOOST_CHECK_EQUAL(success.load(), 1);
    BOOST_CHECK_EQUAL(duplicate.load(), threadCount - 1);
    BOOST_CHECK_EQUAL(full.load(), 0);
    BOOST_CHECK_EQUAL(map.size(), 1U);
}

BOOST_AUTO_TEST_CASE(mt_concurrent_unique_insert_and_find) {
    constexpr size_t keyCount = 3000;
    using Key = TestKey<128>;
    using Map = lut::HashArray<Key, Payload, lut::ThreadSafetyPolicy::Multi, lut::StorageLayout::SoA>;

    Map map(4000); // normalized to 4096
    BOOST_CHECK_EQUAL(map.capacity(), 4096U);

    std::vector<Key> keys(keyCount);
    for (size_t i = 0; i < keyCount; ++i) {
        keys[i] = Key::make(i + 1, makeHash(777, static_cast<uint8_t>((i % 7) + 1)));
    }

    constexpr int insertThreads = 4;
    constexpr int findThreads = 4;
    boost::barrier startBarrier(insertThreads + findThreads);
    std::vector<std::atomic<bool>> inserted(keyCount);
    for (auto &flag : inserted)
        flag.store(false, std::memory_order_relaxed);

    ThreadReport report;
    std::vector<std::thread> threads;

    for (int threadId = 0; threadId < insertThreads; ++threadId) {
        threads.emplace_back([&, threadId] {
            startBarrier.wait();
            for (size_t i = threadId; i < keyCount; i += insertThreads) {
                const auto result = map.insert(keys[i], Payload{static_cast<uint64_t>(i)});
                report.require(result.second == lut::InsertResult::Success, "unique concurrent insert failed");
                inserted[i].store(true, std::memory_order_release);
            }
        });
    }

    for (int threadId = 0; threadId < findThreads; ++threadId) {
        threads.emplace_back([&, threadId] {
            startBarrier.wait();
            std::mt19937_64 rng(0x12340000ULL + static_cast<uint64_t>(threadId));
            std::uniform_int_distribution<size_t> distribution(0, keyCount - 1);

            for (int iteration = 0; iteration < 30000; ++iteration) {
                const size_t index = distribution(rng);
                const Payload *value = map.find(keys[index]);

                if (value != nullptr) {
                    report.require(value->value == index, "lookup returned incorrect concurrently published value");
                }

                if (inserted[index].load(std::memory_order_acquire)) {
                    value = map.find(keys[index]);
                    report.require(value != nullptr && value->value == index, "published value was not visible to reader");
                }
            }
        });
    }

    for (auto &thread : threads)
        thread.join();

    BOOST_REQUIRE(!report.failed.load());
    BOOST_CHECK_EQUAL(map.size(), keyCount);

    for (size_t i = 0; i < keyCount; ++i) {
        const Payload *value = map.find(keys[i]);
        BOOST_REQUIRE(value != nullptr);
        BOOST_CHECK_EQUAL(value->value, i);
    }
}

BOOST_AUTO_TEST_CASE(mt_concurrent_table_full) {
    using Key = TestKey<64>;
    using Map = lut::HashArray<Key, Payload, lut::ThreadSafetyPolicy::Multi>;

    Map map(500); // normalized to 512
    const size_t capacity = map.capacity();
    BOOST_CHECK_EQUAL(capacity, 512U);

    constexpr int threadCount = 8;
    constexpr size_t attemptsPerThread = 300;
    boost::barrier startBarrier(threadCount);
    std::atomic<int> success{0};
    std::atomic<int> duplicate{0};
    std::atomic<int> full{0};
    std::vector<std::thread> threads;

    for (int threadId = 0; threadId < threadCount; ++threadId) {
        threads.emplace_back([&, threadId] {
            startBarrier.wait();
            for (size_t i = 0; i < attemptsPerThread; ++i) {
                const uint64_t id = static_cast<uint64_t>(threadId) * attemptsPerThread + i + 1;
                const Key key = Key::make(id, makeHash(11, static_cast<uint8_t>((id % 7) + 1)));
                const auto result = map.insert(key, Payload{id});

                if (result.second == lut::InsertResult::Success)
                    ++success;
                else if (result.second == lut::InsertResult::DuplicateKey)
                    ++duplicate;
                else
                    ++full;
            }
        });
    }

    for (auto &thread : threads)
        thread.join();

    BOOST_CHECK_EQUAL(duplicate.load(), 0);
    BOOST_CHECK_EQUAL(success.load(), static_cast<int>(capacity));
    BOOST_CHECK_GT(full.load(), 0);
    BOOST_CHECK_EQUAL(map.size(), capacity);
}

//
// Busy never exposes partially constructed data
BOOST_AUTO_TEST_CASE(mt_busy_slot_is_not_published_or_visited) {
    // PublicationPayload deliberately pauses inside its constructor:
    auto run = []<lut::StorageLayout Layout>() {
        using Key = TestKey<32>;
        using Map = lut::HashArray<Key, PublicationPayload, lut::ThreadSafetyPolicy::Multi, Layout>;

        for (const size_t start : {size_t{0}, size_t{63}}) {
            Map map(64);
            const Key key = Key::make(1, makeHash(start, 0));
            PublicationGate gate;
            ThreadReport report;
            std::thread writer([&] {
                const auto result = map.insert(key, uint64_t{1}, &gate);
                report.require(result.second == lut::InsertResult::Success, "gated insert failed");
            });

            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!gate.entered.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
            }
            const bool entered = gate.entered.load(std::memory_order_acquire);
            std::atomic<bool> contenderStarted{false};
            std::atomic<bool> contenderFinished{false};
            std::thread contender([&] {
                contenderStarted.store(true, std::memory_order_release);
                const auto duplicate = map.insert(key, uint64_t{999});
                report.require(duplicate.second == lut::InsertResult::DuplicateKey,
                               "busy-slot contender inserted a duplicate");
                report.require(duplicate.first && duplicate.first->valid(1),
                               "busy-slot contender observed partial or replacement payload");
                contenderFinished.store(true, std::memory_order_release);
            });
            bool hidden = true;
            size_t visits = 0;
            if (entered) {
                for (int i = 0; i < 1000; ++i) {
                    hidden &= map.find(key) == nullptr;
                    map.for_each([&](const Key &, const PublicationPayload &) { ++visits; });
                }
            }
            while (!contenderStarted.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
            }
            const bool finishedBeforeRelease = contenderFinished.load(std::memory_order_acquire);
            gate.release.store(true, std::memory_order_release);
            writer.join();
            contender.join();

            BOOST_REQUIRE(entered);
            BOOST_CHECK(!gate.timedOut.load());
            BOOST_CHECK(hidden);
            BOOST_CHECK(!finishedBeforeRelease);
            BOOST_CHECK_EQUAL(visits, 0U);
            BOOST_CHECK(!report.failed.load());
            BOOST_CHECK_EQUAL(map.size(), 1U);
            const auto *value = map.find(key);
            BOOST_REQUIRE(value != nullptr);
            BOOST_CHECK(value->valid(1));
            map.for_each([&](const Key &, const PublicationPayload &payload) {
                ++visits;
                BOOST_CHECK(payload.valid(1));
            });
            BOOST_CHECK_EQUAL(visits, 1U);
        }
    };
    run.template operator()<lut::StorageLayout::SoA>();
    run.template operator()<lut::StorageLayout::AoS>();
}

//
// Concurrent writers/readers and separate shared-memory handles remain coherent under severe collisions
// Proves that two separate HashArray objects attached to the same backing memory behave as one concurrent table
//
BOOST_AUTO_TEST_CASE(mt_shared_handles_contend_on_wrapping_duplicate_chain) {
    auto run = []<lut::StorageLayout Layout>() {
        using Key = TestKey<32>;
        using Map = lut::HashArray<Key, PublicationPayload, lut::ThreadSafetyPolicy::Multi, Layout>;
        constexpr size_t keyCount = 48;
        constexpr int writerCount = 4;
        constexpr int readerCount = 3;
        std::vector<std::byte> memory(Map::requiredMemSize(64));
        Map creator(64, memory.data(), memory.size(), true);
        Map attached(64, memory.data(), memory.size(), false);
        std::vector<Key> keys;
        for (size_t i = 0; i < keyCount; ++i) {
            // Same starting slot, identical tags within each half, and wrap at slot 63.
            keys.push_back(Key::make(i + 1, makeHash(63, i % 2 ? 127 : 0)));
        }
        boost::barrier barrier(writerCount + readerCount);
        ThreadReport report;
        std::atomic<size_t> successes{0};
        std::atomic<size_t> duplicates{0};
        std::vector<std::thread> threads;
        for (int w = 0; w < writerCount; ++w) {
            threads.emplace_back([&, w] {
                Map &map = w % 2 ? attached : creator;
                barrier.wait();
                for (size_t i = 0; i < keyCount; ++i) {
                    const auto result = map.insert(keys[i], uint64_t{i + 1});
                    if (result.second == lut::InsertResult::Success) {
                        successes.fetch_add(1, std::memory_order_relaxed);
                    } else if (result.second == lut::InsertResult::DuplicateKey) {
                        duplicates.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        report.require(false, "collision chain incorrectly reported full");
                    }
                    report.require(result.first && result.first->valid(i + 1),
                                   "insert/duplicate returned incompletely published payload");
                }
            });
        }
        for (int r = 0; r < readerCount; ++r) {
            threads.emplace_back([&, r] {
                Map &map = r % 2 ? attached : creator;
                std::vector<bool> observed(keyCount, false);
                barrier.wait();
                for (size_t iteration = 0; iteration < 10000; ++iteration) {
                    const size_t i = (iteration + r) % keyCount;
                    const auto *value = map.find(keys[i]);
                    report.require(!observed[i] || value != nullptr, "previously observed key disappeared");
                    if (value) {
                        observed[i] = true;
                        report.require(value->valid(i + 1), "reader observed partially initialized payload");
                    }
                    const Key missing = Key::make(999, makeHash(63, i % 2 ? 127 : 0));
                    report.require(map.find(missing) == nullptr, "absent colliding key matched");
                    map.for_each([&](const Key &, const PublicationPayload &payload) {
                        report.require(payload.valid(payload.words[0]), "foreach observed partial publication");
                    });
                }
            });
        }
        for (auto &thread : threads) {
            thread.join();
        }
        for (const auto &message : report.messages) {
            BOOST_CHECK_MESSAGE(false, message);
        }
        BOOST_CHECK_EQUAL(successes.load(), keyCount);
        BOOST_CHECK_EQUAL(duplicates.load(), keyCount * (writerCount - 1));
        BOOST_CHECK_EQUAL(creator.size(), keyCount);
        BOOST_CHECK_EQUAL(attached.size(), keyCount);
        size_t visited = 0;
        attached.for_each([&](const Key &key, const PublicationPayload &value) {
            ++visited;
            BOOST_CHECK(value.valid(value.words[0]));
            BOOST_CHECK(attached.find(key) == &value);
        });
        BOOST_CHECK_EQUAL(visited, keyCount);
        for (size_t i = 0; i < keyCount; ++i) {
            const auto *value = creator.find(keys[i]);
            BOOST_REQUIRE(value != nullptr);
            BOOST_CHECK(value->valid(i + 1));
            BOOST_CHECK(value == attached.find(keys[i]));
        }
    };
    run.template operator()<lut::StorageLayout::SoA>();
    run.template operator()<lut::StorageLayout::AoS>();
}

// Extreme saturation test
// Full circular probe chains correctly distinguish existing keys from genuinely absent keys
BOOST_AUTO_TEST_CASE(mt_full_wrapping_chain_retains_all_values) {
    auto run = []<lut::StorageLayout Layout>() {
        using Key = TestKey<32>;
        using Map = lut::HashArray<Key, Payload, lut::ThreadSafetyPolicy::Multi, Layout>;
        Map map(32);
        boost::barrier barrier(4);
        ThreadReport report;
        std::vector<std::thread> threads;
        for (size_t w = 0; w < 4; ++w) {
            threads.emplace_back([&, w] {
                barrier.wait();
                for (size_t i = w; i < 32; i += 4) {
                    const auto result = map.insert(Key::make(i + 1, makeHash(31, 127)), Payload{i});
                    report.require(result.second == lut::InsertResult::Success, "full-chain insert failed");
                }
            });
        }
        for (auto &thread : threads) {
            thread.join();
        }
        for (const auto &message : report.messages) {
            BOOST_CHECK_MESSAGE(false, message);
        }
        BOOST_CHECK_EQUAL(map.size(), 32U);
        for (size_t i = 0; i < 32; ++i) {
            const Key key = Key::make(i + 1, makeHash(31, 127));
            const auto *value = map.find(key);
            BOOST_REQUIRE(value != nullptr);
            BOOST_CHECK_EQUAL(value->value, i);
            const auto result = map.insert(key, Payload{999});
            BOOST_CHECK(result.second == lut::InsertResult::DuplicateKey);
            BOOST_CHECK(result.first == value);
            BOOST_CHECK_EQUAL(value->value, i);
        }
        const Key missing = Key::make(999, makeHash(31, 127));
        BOOST_CHECK(map.find(missing) == nullptr);
        const auto result = map.insert(missing, Payload{999});
        BOOST_CHECK(result.second == lut::InsertResult::TableFull);
        BOOST_CHECK(result.first == nullptr);
    };
    run.template operator()<lut::StorageLayout::SoA>();
    run.template operator()<lut::StorageLayout::AoS>();
}

BOOST_AUTO_TEST_SUITE_END()
