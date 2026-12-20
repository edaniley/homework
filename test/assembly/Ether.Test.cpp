// Comparative latency and producer-cost benchmark for:
//   hw::assembly::Ether
//   hw::assembly::Aeron::Ether
//
// Topology:
//   Producer 0 publishes Msg0, Msg1, and Msg2.
//   Producer 1 publishes Msg3, Msg4, and Msg5.
//   Producer 2 publishes Msg6, Msg7, and Msg8.
//   One destructive consumer reads all published message types.
//
// Msg9 widens the selector variant but is not published.

#include <iostream>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <exception>
#include <string>
#include <string_view>
#include <cstring>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <type_traits>
#include <utility>
#include <algorithm>
#include <memory>
#include <new>
#include <stdexcept>
#include <pthread.h>
#include <thread>
#include <variant>
#include <vector>

#include <immintrin.h>
#include <cxxopts/cxxopts.hpp>
#include <hdr/hdr_histogram.h>

#include <hw/type/TypeList.hpp>
#include <hw/utility/CPU.hpp>
#include <hw/utility/Text.hpp>
#include <hw/utility/Format.hpp>
#include <hw/assembly/Ether.hpp>
#include <hw/assembly/aeron/Ether.hpp>

namespace hw::test::assembly::ether_compare
{
using namespace std::chrono;
using namespace hw::type;
using namespace boost::mp11;

static constexpr size_t PRODUCER_COUNT = 3;

struct Options
{
    std::string type;
    size_t etherSize = 0;
    uint64_t testSize = 10'000;
    int64_t msgRate = 1'000;
    bool extendedReport = false;
    std::vector<int> cores;
    std::set<int> availableCores;
};

static Options args;

static int64_t nowNs() noexcept {
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

static uint64_t cycleStart() noexcept {
    _mm_lfence();
    return __rdtsc();
}

static uint64_t cycleEnd() noexcept {
    unsigned int aux = 0;
    const uint64_t cycles = __rdtscp(&aux);
    _mm_lfence();
    return cycles;
}

class FastRandom {
public:
    explicit FastRandom(uint64_t seed) noexcept: _state(seed ? seed : UINT64_C(0x9E3779B97F4A7C15)) {}
    uint64_t next() noexcept {
        _state ^= _state >> 12;
        _state ^= _state << 25;
        _state ^= _state >> 27;
        return _state * UINT64_C(0x2545F4914F6CDD1D);
    }
private:
    uint64_t _state;
};

template <int Id, size_t PayloadLen>
struct PerfMessage {
    static constexpr int MSG_ID = Id;
    static constexpr size_t PAYLOAD_LEN = PayloadLen;

    PerfMessage(int64_t created, uint32_t producer, uint64_t sequence) noexcept
        : createdNs(created), producerId(producer), msgId(Id), seqno(sequence) {
        payload[0] = static_cast<char>('A' + Id);
    }

    int64_t createdNs;
    uint32_t producerId;
    uint32_t msgId;
    uint64_t seqno;
    char payload[PayloadLen];
};

using Msg0 = PerfMessage<0, 48>;
using Msg1 = PerfMessage<1, 64>;
using Msg2 = PerfMessage<2, 32>;
using Msg3 = PerfMessage<3, 40>;
using Msg4 = PerfMessage<4, 48>;
using Msg5 = PerfMessage<5, 64>;
using Msg6 = PerfMessage<6, 32>;
using Msg7 = PerfMessage<7, 40>;
using Msg8 = PerfMessage<8, 48>;
using Msg9 = PerfMessage<9, 64>;

using PerfMsgList = type_list< Msg0, Msg1, Msg2, Msg3, Msg4, Msg5, Msg6, Msg7, Msg8, Msg9>;

static_assert(PerfMsgList::MAX_SIZE == (64+24));
static_assert(std::is_trivially_copyable_v<Msg0>);
static_assert(std::is_trivially_copyable_v<Msg9>);

template <size_t ProducerIdx>
using ProducerMsgList = type_list<
    mp_at_c<PerfMsgList, 3 * ProducerIdx>,
    mp_at_c<PerfMsgList, 3 * ProducerIdx + 1>,
    mp_at_c<PerfMsgList, 3 * ProducerIdx + 2>
>;

class AlignedBuffer {
public:
    explicit AlignedBuffer(size_t size, size_t alignment = 128)
        : _size(size), _alignment(alignment),
          _data(static_cast<uint8_t *>(::operator new(size, std::align_val_t(alignment))))
    {
        std::memset(_data, 0, _size);
    }

    ~AlignedBuffer() {
        ::operator delete(_data, std::align_val_t(_alignment));
    }

    AlignedBuffer(const AlignedBuffer &) = delete;
    AlignedBuffer & operator=(const AlignedBuffer &) = delete;

    uint8_t * data() noexcept { return _data; }
    size_t size() const noexcept { return _size; }

private:
    size_t _size;
    size_t _alignment;
    uint8_t * _data;
};

struct ProducerMeasurements {
    explicit ProducerMeasurements(size_t count) : publishCycles(count, 0)
    {
    }
    std::vector<uint64_t> publishCycles;
    uint64_t commitFailures = 0;
};

struct ConsumerMeasurements {
    explicit ConsumerMeasurements(size_t count)
        : latencyNs{std::vector<int64_t>(count, 0), std::vector<int64_t>(count, 0), std::vector<int64_t>(count, 0)}
    {
    }
    std::array<std::vector<int64_t>, PRODUCER_COUNT> latencyNs;
    std::array<uint64_t, PRODUCER_COUNT> received{};
    uint64_t invalidMessages = 0;
};

struct HistogramDeleter {
    void operator () (hdr_histogram * histogram) const noexcept {
        hdr_close(histogram);
    }
};

using HistogramPtr = std::unique_ptr<hdr_histogram, HistogramDeleter>;

static HistogramPtr makeHistogram(int64_t highest) {
    hdr_histogram * raw = nullptr;
    if (hdr_init(1, highest, 3, &raw) != 0) {
        throw std::runtime_error("hdr_init failed");
    }
    return HistogramPtr(raw);
}

static void recordValues(hdr_histogram * histogram, const std::vector<uint64_t> & values) {
    for (const uint64_t value : values) {
        if (value > 0) {
            hdr_record_value(histogram, static_cast<int64_t>(value));
        }
    }
}

static void recordValues(hdr_histogram * histogram, const std::vector<int64_t> & values, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (values[i] > 0) {
            hdr_record_value(histogram, values[i]);
        }
    }
}

static void printSelectedPercentiles(const hdr_histogram * histogram, double divisor) {
    static constexpr std::array<double, 7> percentiles{25.0, 50.0, 75.0, 99.0, 99.9, 99.99, 99.999};
    std::cout << frmt::format("{:<12} {:>16}\n", "percentile", "value");
    std::cout << std::string(29, '-') << '\n';
    for (const double percentile : percentiles) {
        const double value = static_cast<double>(hdr_value_at_percentile(histogram, percentile)) / divisor;
        std::cout << frmt::format("{:>10.3f}% {:>16.3f}\n", percentile, value);
    }
}

static void printHistogram(const std::string & title, hdr_histogram * histogram, double divisor, bool extended) {
    std::cout << "\n" << title << '\n';
    std::cout << frmt::format(
        "count={} min={:.3f} mean={:.3f} max={:.3f}\n",
        histogram->total_count,
        static_cast<double>(hdr_min(histogram)) / divisor,
        hdr_mean(histogram) / divisor,
        static_cast<double>(hdr_max(histogram)) / divisor);
    if (extended) {
        hdr_percentiles_print(histogram, stdout, 5, divisor, CLASSIC);
    }
    else {
        printSelectedPercentiles(histogram, divisor);
    }
}

template <typename EtherType>
class Harness {
public:
    Harness()
        : _producerCount(args.cores.size() - 1),
          _buffer(EtherType::REQUIRED_MEM_SIZE),
          _producers{
              ProducerMeasurements(args.testSize),
              ProducerMeasurements(args.testSize),
              ProducerMeasurements(args.testSize)},
          _consumer(args.testSize)
    {
        _ether.initialize(_buffer.data(), _buffer.size(), true);
        // std::cout << type::TypeName<ProducerMsgList<0>>() << std::endl;
        // std::cout << type::TypeName<ProducerMsgList<1>>() << std::endl;
        // std::cout << type::TypeName<ProducerMsgList<2>>() << std::endl;
    }

    void run() {
        std::jthread consumer([this] (std::stop_token stopToken) {
            pinCurrentThread(args.cores[0], "consumer");
            consume(stopToken);
        });

        std::vector<std::jthread> producers;
        producers.reserve(_producerCount);
        if (_producerCount >= 1) {
            producers.emplace_back([this] (std::stop_token token) {
                pinCurrentThread(args.cores[1], "producer 0");
                produce<0>(token);
            });
        }
        if (_producerCount >= 2) {
            producers.emplace_back([this] (std::stop_token token) {
                pinCurrentThread(args.cores[2], "producer 1");
                produce<1>(token);
            });
        }
        if (_producerCount >= 3) {
            producers.emplace_back([this] (std::stop_token token) {
                pinCurrentThread(args.cores[3], "producer 2");
                produce<2>(token);
            });
        }

        while (_ready.load(std::memory_order_acquire) != _producerCount + 1) {
            std::this_thread::yield();
        }
        _start.store(true, std::memory_order_release);

        for (auto & producer : producers) {
            producer.join();
        }
        _producersDone.store(true, std::memory_order_release);
        consumer.join();

        report();
    }

private:
    static void pinCurrentThread(int core, const char * threadName) {
        #define MAX_THREAD_NAME_LEN 15
        const std::string name(threadName);
        pthread_setname_np(pthread_self(), name.substr(0, MAX_THREAD_NAME_LEN).c_str());

        if (!args.availableCores.contains(core)) {
            std::cout << frmt::format("{}: CPU core {} is unavailable; continuing without changing affinity\n", threadName, core);
            return;
        }

        if (utility::setCpuAffinity(core) != 0) {
            std::cout << frmt::format("{}: failed to pin to CPU core {}; continuing without changing affinity\n", threadName, core);
        }
    }

    template <size_t ProducerIdx>
    void produce(std::stop_token stopToken) {
        typename EtherType::Cursor cursor(_ether);
        FastRandom random(UINT64_C(0x9E3779B97F4A7C15) + ProducerIdx);

        _ready.fetch_add(1, std::memory_order_release);
        while (!_start.load(std::memory_order_acquire)) {
            if (stopToken.stop_requested()) {
                return;
            }
            std::this_thread::yield();
        }

        const int64_t intervalNs = args.msgRate > 0
            ? std::max<int64_t>(1, 1'000'000'000LL / args.msgRate)
            : 0;
        const int64_t startNs = nowNs();

        for (uint64_t sequence = 0; sequence < args.testSize; ++ sequence) {
            if (intervalNs > 0) {
                const int64_t target = startNs + static_cast<int64_t>(sequence) * intervalNs;
                while (nowNs() < target) {
                    if (stopToken.stop_requested()) {
                        return;
                    }
                    _mm_pause();
                }
            }

            const int64_t createdNs = nowNs();
            const uint64_t startCycles = cycleStart();
            bool committed = false;

            switch (random.next() % 3) {
                case 0:
                    committed = emit<ProducerIdx, mp_at_c<ProducerMsgList<ProducerIdx>, 0>>(cursor, createdNs, sequence);
                    break;
                case 1:
                    committed = emit<ProducerIdx, mp_at_c<ProducerMsgList<ProducerIdx>, 1>>(cursor, createdNs, sequence);
                    break;
                default:
                    committed = emit<ProducerIdx, mp_at_c<ProducerMsgList<ProducerIdx>, 2>>(cursor, createdNs, sequence);
                    break;
            }

            const uint64_t endCycles = cycleEnd();
            _producers[ProducerIdx].publishCycles[sequence] = endCycles - startCycles;

            if (!committed) {
                ++_producers[ProducerIdx].commitFailures;
            }
        }
    }

    template <size_t ProducerIdx, typename MessageType>
    bool emit(typename EtherType::Cursor & cursor, int64_t createdNs, uint64_t sequence) {
        auto & message = cursor.template allocMsg<MessageType>(createdNs, static_cast<uint32_t>(ProducerIdx), sequence);
        return cursor.commitMsg(message);
    }

    void consume(std::stop_token stopToken) {
        typename EtherType::Cursor cursor(_ether);
        _ready.fetch_add(1, std::memory_order_release);
        while (!_start.load(std::memory_order_acquire)) {
            if (stopToken.stop_requested()) {
                return;
            }
            std::this_thread::yield();
        }

        uint64_t idlePollsAfterDone = 0;
        while (!stopToken.stop_requested()) {
            const int count = cursor.readMsg([&](typename EtherType::EtherMsg & envelope) {
                std::visit([&] (auto messagePointer) {
                    using PointerType = decltype(messagePointer);
                    using MessageType = std::remove_pointer_t<PointerType>;
                    const auto & message = *std::launder(
                        reinterpret_cast<const MessageType *>(envelope.data));
                    recordMessage(message);
                }, envelope.selector);
            });

            if (count > 0) {
                idlePollsAfterDone = 0;
                continue;
            }

            if (_producersDone.load(std::memory_order_acquire)) {
                if (++idlePollsAfterDone >= 2) {
                    break;
                }
            }
            else {
                std::this_thread::yield();
            }
        }
    }

    template <typename MessageType>
    void recordMessage(const MessageType & message) {
        if (message.producerId >= PRODUCER_COUNT ||
            message.msgId != static_cast<uint32_t>(MessageType::MSG_ID) ||
            message.seqno >= args.testSize) {
            ++_consumer.invalidMessages;
            return;
        }

        const size_t producer = message.producerId;
        _consumer.latencyNs[producer][message.seqno] =
            nowNs() - message.createdNs;
        ++_consumer.received[producer];
    }

    void report() {
        std::cout << "\n==================== Ether comparison report ====================\n";
        std::cout << frmt::format("type             : {}\n", args.type);
        std::cout << frmt::format("requested size   : {} messages\n", args.etherSize);
        std::cout << frmt::format("effective size   : {} messages\n", EtherType::CAPACITY);
        std::cout << frmt::format("required bytes   : {}\n", EtherType::REQUIRED_MEM_SIZE);
        std::cout << frmt::format("active producers : {}\n", _producerCount);
        std::cout << frmt::format("consumer core    : {}{}\n",
            args.cores[0],
            args.availableCores.contains(args.cores[0])
                ? ""
                : " (unavailable, not pinned)");
        for (size_t producer = 0; producer < _producerCount; ++producer) {
            const int core = args.cores[producer + 1];
            std::cout << frmt::format("producer {} core  : {}{}\n",
                producer,
                core,
                args.availableCores.contains(core)
                    ? ""
                    : " (unavailable, not pinned)");
        }
        std::cout << frmt::format("messages/producer : {}\n", args.testSize);
        std::cout << frmt::format("rate/producer     : {}\n",
            args.msgRate == -1
                ? std::string("unpaced")
                : std::to_string(args.msgRate) + " msg/s");

        auto totalCycles = makeHistogram(INT64_C(100'000'000'000));
        auto totalLatency = makeHistogram(INT64_C(3'600'000'000'000));

        for (size_t producer = 0; producer < _producerCount; ++producer) {
            auto cycles = makeHistogram(INT64_C(100'000'000'000));
            auto latency = makeHistogram(INT64_C(3'600'000'000'000));
            recordValues(cycles.get(), _producers[producer].publishCycles);
            recordValues(totalCycles.get(), _producers[producer].publishCycles);
            recordValues(latency.get(), _consumer.latencyNs[producer], _consumer.received[producer]);
            recordValues(totalLatency.get(), _consumer.latencyNs[producer], _consumer.received[producer]);

            printHistogram(
                frmt::format("producer {} alloc+commit CPU cycles", producer),
                cycles.get(), 1.0, args.extendedReport);
            printHistogram(
                frmt::format("producer {} send-to-consumer latency (ns)", producer),
                latency.get(), 1.0, args.extendedReport);

            std::cout << frmt::format(
                "producer {} committed={} received={} commit-failures={}\n",
                producer,
                args.testSize - _producers[producer].commitFailures,
                _consumer.received[producer],
                _producers[producer].commitFailures);
        }

        printHistogram("ALL PRODUCERS alloc+commit CPU cycles", totalCycles.get(), 1.0, args.extendedReport);
        printHistogram("ALL PRODUCERS send-to-consumer latency (ns)", totalLatency.get(), 1.0, args.extendedReport);

        std::cout << frmt::format("invalid messages : {}\n", _consumer.invalidMessages);
        std::cout << "=================================================================\n";
    }

private:
    const size_t _producerCount;
    EtherType _ether;
    AlignedBuffer _buffer;
    std::array<ProducerMeasurements, PRODUCER_COUNT> _producers;
    ConsumerMeasurements _consumer;
    std::atomic<uint32_t> _ready{0};
    std::atomic<bool> _start{false};
    std::atomic<bool> _producersDone{false};
};

// the slot count is a run-time property of the ether; the wrapper only keeps the size-templated harness shape
template <size_t MessageCount>
struct StandardEther : hw::assembly::Ether<"CompareEther", PerfMsgList, hw::assembly::PrivateEther> {
    using Base = hw::assembly::Ether<"CompareEther", PerfMsgList, hw::assembly::PrivateEther>;
    static constexpr size_t CAPACITY = Base::normalizedCapacity(MessageCount);
    static constexpr size_t REQUIRED_MEM_SIZE = Base::requiredMemSize(MessageCount);
    StandardEther() : Base(MessageCount) {}
};

template <size_t MessageCount>
struct AeronEther : hw::assembly::Aeron::Ether<"CompareEtherAeron", PerfMsgList> {
    using Base = hw::assembly::Aeron::Ether<"CompareEtherAeron", PerfMsgList>;
    static constexpr size_t CAPACITY = MessageCount;
    static constexpr size_t REQUIRED_MEM_SIZE = Base::requiredMemSize(MessageCount);
    AeronEther() : Base(MessageCount) {}
};

template <template <size_t> class EtherTemplate, size_t MessageCount>
void runSized() {
    Harness<EtherTemplate<MessageCount>>().run();
}

template <template <size_t> class EtherTemplate>
void dispatchSize(size_t requestedMessageCount) {
    if (requestedMessageCount == 0) {
        throw std::invalid_argument("--size must be positive");
    }

    constexpr size_t minMessageCount = 64;
    constexpr size_t maxMessageCount = 1'048'576;
    const size_t messageCount = std::max(minMessageCount, std::bit_ceil(requestedMessageCount));
    if (messageCount > maxMessageCount) {
        throw std::invalid_argument("--size rounds above the maximum supported capacity of 1048576");
    }

    switch (messageCount) {
        case 64: return runSized<EtherTemplate, 64>();
        case 128: return runSized<EtherTemplate, 128>();
        case 256: return runSized<EtherTemplate, 256>();
        case 512: return runSized<EtherTemplate, 512>();
        case 1'024: return runSized<EtherTemplate, 1'024>();
        case 2'048: return runSized<EtherTemplate, 2'048>();
        case 4'096: return runSized<EtherTemplate, 4'096>();
        case 8'192: return runSized<EtherTemplate, 8'192>();
        case 16'384: return runSized<EtherTemplate, 16'384>();
        case 32'768: return runSized<EtherTemplate, 32'768>();
        case 65'536: return runSized<EtherTemplate, 65'536>();
        case 131'072: return runSized<EtherTemplate, 131'072>();
        case 262'144: return runSized<EtherTemplate, 262'144>();
        case 524'288: return runSized<EtherTemplate, 524'288>();
        case 1'048'576: return runSized<EtherTemplate, 1'048'576>();
        default:
            throw std::logic_error("unsupported rounded Ether capacity");
    }
}

static void parseArgs(int argc, char ** argv) {
    cxxopts::Options options(
        argv[0], "Compare hw Ether and Aeron Ether implementations");
    options.add_options()
        ("T,type", "Ring implementation: 'default' or 'aeron'",
            cxxopts::value<std::string>(), "TYPE")
        ("s,size", "Requested Ether capacity; rounded up to the next power of two",
            cxxopts::value<size_t>(), "COUNT")
        ("t,test-size", "Messages published by each producer",
            cxxopts::value<uint64_t>()->default_value("10000"), "COUNT")
        ("r,msg-rate", "Messages/second per producer; -1 is unpaced",
            cxxopts::value<int64_t>()->default_value("1000"), "RATE")
        ("x,ext-report", "Print complete HDR percentile distributions",
            cxxopts::value<bool>()->default_value("false")->implicit_value("true"))
        ("C,cores", "Consumer core followed by up to three producer cores",
            cxxopts::value<std::string>()->default_value("1001-1004"), "CORES")
        ("h,help", "Print usage");

    const auto result = options.parse(argc, argv);
    if (result.count("help") > 0) {
        std::cout << options.help() << '\n';
        std::exit(EXIT_SUCCESS);
    }

    if (result.count("type") == 0) {
        throw std::invalid_argument("--type is required: 'default' or 'aeron'");
    }
    if (result.count("size") == 0) {
        throw std::invalid_argument("--size is required");
    }

    args.type = result["type"].as<std::string>();
    args.etherSize = result["size"].as<size_t>();
    args.testSize = result["test-size"].as<uint64_t>();
    args.msgRate = result["msg-rate"].as<int64_t>();
    args.extendedReport = result["ext-report"].as<bool>();
    const std::string coreText = result["cores"].as<std::string>();
    args.cores = utility::text::parseListOrRanges<int>(coreText.c_str(), '-');

    if (args.cores.size() < 2 || args.cores.size() > 4)
    {
        throw std::invalid_argument("--cores must provide 2 to 4 distinct cores: consumer first, then producers");
    }

    args.availableCores = utility::getAvailableCores();

    if (args.type != "default" && args.type != "aeron") {
        throw std::invalid_argument("--type must be default or aeron");
    }
    if (args.testSize == 0) {
        throw std::invalid_argument("--test-size must be positive");
    }
    if (args.msgRate != -1 && args.msgRate <= 0) {
        throw std::invalid_argument("--msg-rate must be positive or -1");
    }

}

}

int main(int argc, char ** argv) {
    using namespace hw::test::assembly::ether_compare;

    try {
        parseArgs(argc, argv);
        if (args.type == "default") {
            dispatchSize<StandardEther>(args.etherSize);
        }
        else {
            dispatchSize<AeronEther>(args.etherSize);
        }
    }
    catch (const std::exception & error) {
        std::cerr << "error: " << error.what() << '\n';
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
