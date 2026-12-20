// Assembly framework performance / latency test.
//
// Topology (single compartment, single Ether):
//
//   ProdDisp0 [Producer0 -> Msg0,Msg1,Msg2] |
//   ProdDisp1 [Producer1 -> Msg3,Msg4,Msg5] +-- PerfEther --> ConsDisp0 [Cons_d0_c0..c2]
//   ProdDisp2 [Producer2 -> Msg6,Msg7,Msg8] |                 ConsDisp1 [Cons_d1_c0..c2]
//                                                             ConsDisp2 [Cons_d2_c0..c2]
//
// Producer i publishes only message types 3i..3i+2; consumer component ci
// subscribes to exactly those, so every published message is consumed by one
// component on every consumer dispatcher. Msg9 exists only to make the Ether
// message list 10 types wide (it exercises the std::visit jump table width
// without adding traffic).
//
// The number of active producer/consumer threads is a runtime argument, but
// an Assembly is a compile-time composition. Rather than instantiating unused
// dispatchers and leaving them spinning on the Ether (which would pollute the
// measurement), all 9 (producers x consumers) topologies are instantiated at
// compile time and one is selected at startup.
//
// -----------------------------------------------------------------------------
// DESIGN NOTES
// -----------------------------------------------------------------------------
//
// What is measured
//   Latency = time from the message constructor (just before commit) on the
//   producer to the start of processMsg() on a consumer component, both read
//   from steady_clock. It covers commit, ring transfer and dispatch.
//
// Load model: windowed vs. saturated (--window)
//   Producers have no natural rate limit, and a producer that outruns its
//   consumers measures queueing delay in the ring, not the framework's service
//   time. Three load shapes are therefore supported:
//     * windowed (default, --window N): a producer never has more than N of its
//       own messages not yet processed by *every* consumer dispatcher. The
//       window is closed-loop flow control driven by per-consumer progress
//       counters, so latency stays close to the pipeline's service time and
//       the ring can never overrun (N x producers must fit in half the ring).
//     * paced (--msg-rate R): open-loop load at R msg/s per producer; the
//       window, if non-zero, still applies as a safety limit.
//     * saturated (--window 0, no rate): the producer free-runs. This shows
//       peak publish throughput and lossy-consumer behaviour; latencies then
//       include queueing and, once the ring overruns, torn reads.
//
// Progress counters (no shared hot-path atomics)
//   Each consumer component owns one cache-line-aligned counter with a single
//   writer (itself, plain release store, no read-modify-write). Producers read
//   them only when their window is exhausted, and the main thread reads them
//   for quiescence and delivery accounting. Everything else on the consumer
//   path (invalid-message and sample counts) is component-local and summed
//   after the dispatcher threads are joined. The earlier design used global
//   fetch_add counters, which made every consumer contend on one cache line.
//
// Warm-up (--warmup-cnt W)
//   Each producer first publishes W messages that consumers receive and
//   process normally but do not record (identified by seqno < W). This brings
//   ring slots, instruction and data caches, branch predictors and the
//   std::visit dispatch into steady state. In unpaced modes the producer then
//   waits until every consumer has processed all warm-up messages (quiesce)
//   before the measured phase starts, so no warm-up backlog leaks into the
//   measured samples. Publish-throughput timing starts at the measured phase.
//   (Seqnos advance on commit failures too, so with failures the boundary is
//   approximate; failures are reported.) The idle-batch delay before
//   publishing remains, to let all dispatcher threads reach their loops.
//
// Accounting and validation
//   Every delivery is checked for producer id, message id and strictly
//   increasing sequence number. Expected deliveries = published x consumer
//   threads; the report shows received, undelivered, invalid and torn counts.
//   Samples live in per-component vectors sized exactly to the measured
//   message count, so recording is one store. Percentiles use HdrHistogram.
//
// Cores
//   Cores are consumed in dispatcher creation order: producers, then consumers.

#include <immintrin.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <bit>

#include <cxxopts/cxxopts.hpp>
#include <hdr/hdr_histogram.h>

#include <hw/utility/CPU.hpp>
#include <hw/utility/Format.hpp>
#include <hw/utility/MemoryAlignment.hpp>
#include <hw/utility/Random.hpp>
#include <hw/utility/Text.hpp>
#include <hw/assembly/Ether.hpp>
#include <hw/assembly/Assembly.hpp>

namespace hw::test::assembly::perf {

using namespace hw::type;
using namespace hw::assembly;
using namespace std::chrono;

// -----------------------------------------------------------------------------
// runtime options and global state
// -----------------------------------------------------------------------------

static constexpr size_t MAX_PRODUCERS = 3;
static constexpr size_t MAX_CONSUMERS = 3;

// 65536 slots x 128B/slot == 8MiB. Sized well above any plausible consumer
// batch so that drops indicate a genuinely overrun consumer, not ring jitter.
static constexpr size_t ETHER_MSG_CNT = std::bit_ceil<size_t>(1 << 16);

struct PerfOptions {
    int64_t          msgCnt    = 100'000;
    int64_t          msgRate   = -1;
    int              producers = 1;
    int              consumers = 1;
    int64_t          window    = 128;
    int64_t          warmupCnt = 20'000;
    std::vector<int> cores;
};

static PerfOptions           g_opts;
static std::atomic<uint32_t> g_producersDone{0};
static std::atomic<bool>     g_running{true};

// Set once by the first producer to publish, and advanced by each producer as
// it finishes, so the report can derive wall-clock publish throughput.
static std::atomic<int64_t>  g_publishStartNs{0};
static std::atomic<int64_t>  g_publishEndNs{0};

static inline int64_t nowNs() noexcept {
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

// Latency sink owned by a single consumer component (single-threaded access on
// the hot path). Storage is allocated once up front so recording is a plain
// store with no allocation and no branching beyond the capacity guard.
struct LatencyRecorder {
    LatencyRecorder(std::string label, size_t capacity)
        : label(std::move(label)), samples(capacity, 0) {}

    inline void record(int64_t ns) noexcept {
        if (count < samples.size()) [[likely]] {
            samples[count++] = ns;
        }
        else {
            ++overflow;
        }
    }

    // Single writer (the owning component), own cache line: producers and the
    // main thread only read it.
    alignas(64) std::atomic<uint64_t> progress{0};

    alignas(64) std::string label;
    std::vector<int64_t> samples;
    size_t               count    = 0;
    size_t               overflow = 0;
    size_t               invalid  = 0;
};

// [consumer dispatcher][producer] -> progress counter of the component of that
// dispatcher that handles the producer's messages. Filled during assembly
// construction, read-only afterwards.
static const std::atomic<uint64_t> * g_progress[3][3] = {};

static std::mutex                                    g_recorderMtx;
static std::vector<std::unique_ptr<LatencyRecorder>> g_recorders;

// Producers register their local publish counters here at construction. The
// report sums them after the dispatcher threads are joined, which keeps the
// published total accurate even when the run is cut short by a signal, without
// paying for an atomic increment per message on the publish path.
static std::vector<const int64_t *>                  g_sentCounters;
static std::vector<const int64_t *>                  g_commitFailureCounters;

// Called from component constructors (assembly construction, single-threaded),
// never from the hot path.
static LatencyRecorder * makeRecorder(std::string label, size_t capacity) {
    auto recorder = std::make_unique<LatencyRecorder>(std::move(label), capacity);
    auto * result = recorder.get();
    std::lock_guard<std::mutex> lock(g_recorderMtx);
    g_recorders.push_back(std::move(recorder));
    return result;
}

static void registerProducerCounters(const int64_t * sent,
                                     const int64_t * commitFailures) {
    std::lock_guard<std::mutex> lock(g_recorderMtx);
    g_sentCounters.push_back(sent);
    g_commitFailureCounters.push_back(commitFailures);
}

// Valid only once every producer thread has been joined.
static int64_t sumCounters(const std::vector<const int64_t *> & counters) {
    int64_t total = 0;
    for (const int64_t * counter : counters) {
        total += *counter;
    }
    return total;
}
static int64_t totalPublished() { return sumCounters(g_sentCounters); }
static int64_t totalCommitFailures() { return sumCounters(g_commitFailureCounters); }

// Messages fully processed by all consumer components; valid after construction.
static int64_t totalDelivered() {
    int64_t total = 0;
    for (const auto & recorder : g_recorders) {
        total += static_cast<int64_t>(recorder->progress.load(std::memory_order_relaxed));
    }
    return total;
}

// xorshift64*: a few cycles per draw. A mt19937 draw would be a meaningful
// fraction of the publish cost being measured, which would bias the result.
class FastRandom {
public:
    explicit FastRandom(uint64_t seed) noexcept : _state(seed ? seed : 0x9E3779B97F4A7C15ull) {}

    inline uint64_t next() noexcept {
        _state ^= _state >> 12;
        _state ^= _state << 25;
        _state ^= _state >> 27;
        return _state * 0x2545F4914F6CDD1Dull;
    }

private:
    uint64_t _state;
};

// -----------------------------------------------------------------------------
// messages
// -----------------------------------------------------------------------------

// Payload sizes are kept so that the largest message is 64B: EtherMsg then
// occupies exactly 2 cache lines (64B control + 64B data), which is the layout
// the Ether header padding is tuned for.
template <int Id, size_t PayloadLen>
struct PerfMessage {
    static constexpr int    MSG_ID      = Id;
    static constexpr size_t PAYLOAD_LEN = PayloadLen;

    PerfMessage(uint32_t producer, uint64_t sequence) noexcept
        : createdNs(nowNs()), producerId(producer), msgId(Id), seqno(sequence) {
        payload[0] = static_cast<char>('A' + Id);
    }

    int64_t  createdNs;
    uint32_t producerId;
    uint32_t msgId;
    uint64_t seqno;
    char     payload[PayloadLen];
};

using Msg0 = PerfMessage<0, 16>;
using Msg1 = PerfMessage<1, 24>;
using Msg2 = PerfMessage<2, 32>;
using Msg3 = PerfMessage<3, 40>;
using Msg4 = PerfMessage<4, 16>;
using Msg5 = PerfMessage<5, 24>;
using Msg6 = PerfMessage<6, 32>;
using Msg7 = PerfMessage<7, 40>;
using Msg8 = PerfMessage<8, 16>;
using Msg9 = PerfMessage<9, 24>;

using PerfMsgList = type_list<Msg0, Msg1, Msg2, Msg3, Msg4, Msg5, Msg6, Msg7, Msg8, Msg9>;

static_assert(PerfMsgList::MAX_SIZE == 64, "message payloads must keep EtherMsg at 2 cache lines");

// Message types owned by producer/consumer pair Idx.
template <size_t Idx>
using GroupMsgList = type_list<mp_at_c<PerfMsgList, 3 * Idx>,
                               mp_at_c<PerfMsgList, 3 * Idx + 1>,
                               mp_at_c<PerfMsgList, 3 * Idx + 2>>;

// -----------------------------------------------------------------------------
// ether
// -----------------------------------------------------------------------------

struct PerfEtherTraits : PrivateEther {};
using PerfEther = Ether<"PerfEther", PerfMsgList, PerfEtherTraits>;

// -----------------------------------------------------------------------------
// compile-time name generation
// -----------------------------------------------------------------------------
// NameTag is a structural type, so names can be computed rather than spelled
// out; every generated name is the same length so a single NameTag<N> covers
// the whole family.
// -----------------------------------------------------------------------------

template <size_t Idx>
constexpr auto producerName() noexcept {
    char buf[10] = "Producer0";
    buf[8] = static_cast<char>('0' + Idx);
    return NameTag<10>(buf);
}

template <size_t Idx>
constexpr auto producerDispatcherName() noexcept {
    char buf[10] = "ProdDisp0";
    buf[8] = static_cast<char>('0' + Idx);
    return NameTag<10>(buf);
}

template <size_t Disp, size_t Idx>
constexpr auto consumerName() noexcept {
    char buf[11] = "Cons_d0_c0";
    buf[6] = static_cast<char>('0' + Disp);
    buf[9] = static_cast<char>('0' + Idx);
    return NameTag<11>(buf);
}

template <size_t Disp>
constexpr auto consumerDispatcherName() noexcept {
    char buf[10] = "ConsDisp0";
    buf[8] = static_cast<char>('0' + Disp);
    return NameTag<10>(buf);
}

// Runtime twins of the above, used to push per-dispatcher core attributes into
// the Config before the Assembly reads them.
static std::string producerDispatcherNameOf(size_t idx) {
    return "ProdDisp" + std::to_string(idx);
}

static std::string consumerDispatcherNameOf(size_t idx) {
    return "ConsDisp" + std::to_string(idx);
}

// -----------------------------------------------------------------------------
// producer component
// -----------------------------------------------------------------------------
// Publishes only; its input message list is empty so the dispatcher never
// forwards anything to it.
// -----------------------------------------------------------------------------

template <NameTag Name, size_t ProducerIdx, typename OutMsgList, typename Traits>
class ProducerComponent
    : public ComponentBase<ProducerComponent<Name, ProducerIdx, OutMsgList, Traits>, Name, type_list<>, Traits> {

    using Base       = ComponentBase<ProducerComponent<Name, ProducerIdx, OutMsgList, Traits>, Name, type_list<>, Traits>;
    using Dispatcher = typename Traits::Dispatcher;
    using AppContext = typename Dispatcher::AppContextType;

    static_assert(mp_size<OutMsgList>::value == 3, "each producer publishes exactly 3 message types");

    // Number of dispatcher loop iterations to let the consumers warm up before
    // the unpaced burst starts.
    static constexpr uint64_t WARMUP_BATCHES = 10'000;

public:
    ProducerComponent(Dispatcher & dispatcher, AppContext & context)
        : Base(dispatcher, context), _rng(utility::generateSeed() + ProducerIdx) {
        registerProducerCounters(&_sent, &_commitFailures);
    }

    void processBegin() {
        _warmup = g_opts.warmupCnt;
        _total  = g_opts.warmupCnt + g_opts.msgCnt;
        _window = static_cast<uint64_t>(g_opts.window);

        if (g_opts.msgRate > 0) {
            // Paced mode: nothing is published until the rate timer starts, after a
            // short delay that gives the consumer dispatchers time to reach steady
            // state so the first samples are not startup artifacts.
            _intervalNs = std::max<int64_t>(1'000, 1'000'000'000LL / g_opts.msgRate);
            this->setTimer(TimerType::ONE_TIME, milliseconds(200), [this] () {
                _startNs = nowNs();
                if (_warmup == 0) {
                    _measuring = true;
                    publishStarted(_startNs);
                }
                this->setTimer(TimerType::RECURRING, nanoseconds(_intervalNs), [this] () { onRateTimer(); });
            });
        }
    }

    // Unpaced mode. Publishing is driven from the batch-end callback so that the
    // burst starts from inside the dispatcher's own loop, on its own core.
    void processBatchEnd() {
        if (_done || g_opts.msgRate > 0) {
            return;
        }
        if (++_batchCnt < WARMUP_BATCHES) {
            return;
        }
        if (_warmup > 0) {
            publishUpTo(_warmup, true);
            // Let consumers finish all warm-up messages so none of that backlog is
            // charged to the measured samples.
            while (g_running.load(std::memory_order_relaxed) && minProgress() < static_cast<uint64_t>(_sent)) {
                _mm_pause();
            }
        }
        _measuring = true;
        publishStarted(nowNs());
        publishUpTo(_total, true);
        finish();
    }

private:
    void onRateTimer() {
        if (_done) {
            return;
        }
        // Derive the backlog from elapsed time rather than publishing exactly one
        // message per tick: timer resolution is coarser than the inter-message
        // interval at high rates, and this keeps the long-run rate accurate.
        const int64_t elapsedNs = nowNs() - _startNs;
        int64_t target = static_cast<int64_t>((static_cast<__int128>(elapsedNs) * g_opts.msgRate) / 1'000'000'000LL);
        if (target > _total) {
            target = _total;
        }
        // A closed window defers the backlog to the next tick instead of blocking
        // the timer thread.
        publishUpTo(target, false);
        if (!_measuring && _sent >= _warmup) {
            _measuring = true;
            publishStarted(nowNs());
        }
        if (_sent >= _total) {
            finish();
        }
    }

    // Lowest progress among all consumer dispatchers for this producer's messages.
    static uint64_t minProgress() noexcept {
        uint64_t lowest = UINT64_MAX;
        for (int d = 0; d < g_opts.consumers; ++d) {
            lowest = std::min(lowest, g_progress[d][ProducerIdx]->load(std::memory_order_acquire));
        }
        return lowest;
    }

    inline bool windowOpen() noexcept {
        if (_window == 0 || static_cast<uint64_t>(_sent) - _acked < _window) [[likely]] {
            return true;
        }
        _acked = minProgress();
        return static_cast<uint64_t>(_sent) - _acked < _window;
    }

    // Publishes until _sent reaches target. When the window is closed it either
    // spins (block) or gives up for now.
    inline void publishUpTo(int64_t target, bool block) noexcept {
        while (_sent < target) {
            if (!windowOpen()) {
                if (!block || !g_running.load(std::memory_order_relaxed)) {
                    return;
                }
                _mm_pause();
                continue;
            }
            publishOne();
        }
    }

    inline void publishOne() noexcept {
        switch (_rng.next() % 3) {
            case 0: emit<mp_at_c<OutMsgList, 0>>(); break;
            case 1: emit<mp_at_c<OutMsgList, 1>>(); break;
            default: emit<mp_at_c<OutMsgList, 2>>(); break;
        }
    }

    template <typename MsgType>
    inline void emit() noexcept {
        auto & msg = this->template allocMsg<MsgType>(
            static_cast<uint32_t>(ProducerIdx), static_cast<uint64_t>(_attempted));
        ++_attempted;
        if (this->commitMsg(msg)) [[likely]] {
            ++_sent;
        }
        else {
            ++_commitFailures;
        }
    }

    static void publishStarted(int64_t when) noexcept {
        int64_t expected = 0;
        g_publishStartNs.compare_exchange_strong(expected, when, std::memory_order_relaxed);
    }

    void finish() noexcept {
        _done = true;
        const int64_t end = nowNs();
        int64_t prev = g_publishEndNs.load(std::memory_order_relaxed);
        while (end > prev && !g_publishEndNs.compare_exchange_weak(prev, end, std::memory_order_relaxed)) {
        }
        g_producersDone.fetch_add(1, std::memory_order_release);
    }

    FastRandom _rng;
    int64_t    _sent           = 0;
    int64_t    _attempted      = 0;
    int64_t    _commitFailures = 0;
    int64_t    _startNs        = 0;
    int64_t    _intervalNs     = 0;
    int64_t    _warmup         = 0;
    int64_t    _total          = 0;
    uint64_t   _window         = 0;
    uint64_t   _acked          = 0;
    uint64_t   _batchCnt       = 0;
    bool       _measuring      = false;
    bool       _done           = false;
};

// -----------------------------------------------------------------------------
// consumer component
// -----------------------------------------------------------------------------

template <NameTag Name, size_t DispatcherIdx, size_t ConsumerIdx, typename InMsgList, typename Traits>
class ConsumerComponent
    : public ComponentBase<ConsumerComponent<Name, DispatcherIdx, ConsumerIdx, InMsgList, Traits>,
                           Name, InMsgList, Traits> {

    using Base       = ComponentBase<ConsumerComponent<Name, DispatcherIdx, ConsumerIdx, InMsgList, Traits>,
                                     Name, InMsgList, Traits>;
    using Dispatcher = typename Traits::Dispatcher;
    using AppContext = typename Dispatcher::AppContextType;

    static_assert(mp_size<InMsgList>::value == 3, "each consumer subscribes to exactly 3 message types");

public:
    ConsumerComponent(Dispatcher & dispatcher, AppContext & context)
        : Base(dispatcher, context) {
        // Only producer ConsumerIdx publishes this component's message types, so
        // the exact sample count is known: msgCnt, or zero when that producer is
        // not part of the selected topology.
        const size_t capacity = (ConsumerIdx < static_cast<size_t>(g_opts.producers))
            ? static_cast<size_t>(g_opts.msgCnt)
            : 0;
        _recorder = makeRecorder(frmt::format("{}/{}",
                                              consumerDispatcherNameOf(DispatcherIdx),
                                              std::string(Name.toString())),
                                 capacity);
        _warmup = static_cast<uint64_t>(g_opts.warmupCnt);
        g_progress[DispatcherIdx][ConsumerIdx] = &_recorder->progress;
    }

    template <typename MsgType>
    inline void processMsg(const MsgType & msg) noexcept {
        if (msg.producerId != ConsumerIdx ||
            msg.msgId != static_cast<uint32_t>(MsgType::MSG_ID) ||
            (_haveSeqno && msg.seqno <= _lastSeqno)) [[unlikely]] {
            ++_recorder->invalid;
        }
        else {
            _lastSeqno = msg.seqno;
            _haveSeqno = true;
            if (msg.seqno >= _warmup) [[likely]] {
                _recorder->record(nowNs() - msg.createdNs);
            }
        }
        // Published last: a producer seeing this count knows the sample is stored.
        _recorder->progress.store(++_delivered, std::memory_order_release);
    }

private:
    LatencyRecorder * _recorder  = nullptr;
    uint64_t          _lastSeqno = 0;
    uint64_t          _delivered = 0;
    uint64_t          _warmup    = 0;
    bool              _haveSeqno = false;
};

// -----------------------------------------------------------------------------
// dispatcher traits
// -----------------------------------------------------------------------------

// Producers need batch-end (unpaced mode) and timers (paced mode). They share
// the compartment's Ether, so their dispatchers also poll it; DataLossy keeps a
// producer that falls behind its own ring from aborting the run.
struct ProducerDispatcherTraits : DispatcherWithBatchEnd, DispatcherWithTimer, DispatcherDataLossy {};

// Consumers are latency critical: no sleep, no batch-end, no timers, which also
// gives them the largest poll batch limit.
struct ConsumerDispatcherTraits : DispatcherDataLossy {};

// -----------------------------------------------------------------------------
// topology
// -----------------------------------------------------------------------------

template <size_t P, size_t C> struct PerfContext;
template <size_t P, size_t C, size_t Idx> struct ProducerTraits;
template <size_t P, size_t C, size_t D, size_t Idx> struct ConsumerTraits;

template <size_t P, size_t C, size_t Idx>
using Producer = ProducerComponent<producerName<Idx>(), Idx, GroupMsgList<Idx>, ProducerTraits<P, C, Idx>>;

template <size_t P, size_t C, size_t D, size_t Idx>
using Consumer = ConsumerComponent<consumerName<D, Idx>(), D, Idx, GroupMsgList<Idx>, ConsumerTraits<P, C, D, Idx>>;

template <size_t P, size_t C, size_t Idx>
using ProducerDispatcher = Dispatcher<producerDispatcherName<Idx>(),
                                      PerfContext<P, C>,
                                      PerfEther,
                                      type_list<Producer<P, C, Idx>>,
                                      ProducerDispatcherTraits>;

// Every consumer dispatcher carries all three consumer components.
template <size_t P, size_t C, size_t D>
using ConsumerDispatcher = Dispatcher<consumerDispatcherName<D>(),
                                      PerfContext<P, C>,
                                      PerfEther,
                                      type_list<Consumer<P, C, D, 0>, Consumer<P, C, D, 1>, Consumer<P, C, D, 2>>,
                                      ConsumerDispatcherTraits>;

template <size_t P, size_t C, size_t... Pi, size_t... Ci>
auto deduceCompartment(std::index_sequence<Pi...>, std::index_sequence<Ci...>)
    -> Compartment<PerfContext<P, C>,
                   PerfEther,
                   ProducerDispatcher<P, C, Pi>...,
                   ConsumerDispatcher<P, C, Ci>...>;

template <size_t P, size_t C>
using PerfCompartment = decltype(deduceCompartment<P, C>(std::make_index_sequence<P>{},
                                                         std::make_index_sequence<C>{}));

template <size_t P, size_t C>
using PerfAssembly = Assembly<PerfContext<P, C>, PerfCompartment<P, C>>;

template <size_t P, size_t C>
struct PerfContext : public Context {
    PerfContext() : Context("AssemblyPerf") {}
};

template <size_t P, size_t C, size_t Idx>
struct ProducerTraits {
    using Dispatcher = ProducerDispatcher<P, C, Idx>;
};

template <size_t P, size_t C, size_t D, size_t Idx>
struct ConsumerTraits {
    using Dispatcher = ConsumerDispatcher<P, C, D>;
};

// -----------------------------------------------------------------------------
// reporting
// -----------------------------------------------------------------------------

struct HistogramDeleter {
    void operator()(hdr_histogram * h) const noexcept { hdr_close(h); }
};
using HistogramPtr = std::unique_ptr<hdr_histogram, HistogramDeleter>;

static HistogramPtr makeHistogram() {
    hdr_histogram * raw = nullptr;
    // 1ns .. 1h, 3 significant figures.
    if (hdr_init(1, INT64_C(3'600'000'000'000), 3, &raw) != 0) {
        throw std::runtime_error("hdr_init failed");
    }
    return HistogramPtr(raw);
}

// A non-positive latency means the slot was overwritten by the producer while
// the (DataLossy) consumer was reading it, so createdNs is garbage. Such
// samples are counted but kept out of the distribution rather than clamped,
// which would quietly bias the low percentiles.
static int64_t g_tornSamples = 0;

static void recordSample(int64_t ns, std::initializer_list<hdr_histogram *> targets) {
    if (ns <= 0) {
        ++g_tornSamples;
        return;
    }
    for (hdr_histogram * h : targets) {
        hdr_record_value(h, ns);
    }
}

static void printRow(const std::string & label, const hdr_histogram * h, size_t overflow) {
    if (h->total_count == 0) {
        std::cout << frmt::format("{:<24} {:>12}\n", label, 0);
        return;
    }
    std::cout << frmt::format("{:<24} {:>12} {:>9} {:>9} {:>9} {:>9} {:>9} {:>9}",
                              label,
                              h->total_count,
                              hdr_min(h),
                              static_cast<int64_t>(hdr_mean(h)),
                              hdr_value_at_percentile(h, 50.0),
                              hdr_value_at_percentile(h, 99.0),
                              hdr_value_at_percentile(h, 99.9),
                              hdr_max(h));
    if (overflow) {
        std::cout << frmt::format("  (+{} unrecorded)", overflow);
    }
    std::cout << std::endl;
}

static void report() {
    const int64_t produced       = totalPublished();
    const int64_t commitFailures = totalCommitFailures();
    const int64_t startNs        = g_publishStartNs.load(std::memory_order_relaxed);
    const int64_t endNs          = g_publishEndNs.load(std::memory_order_relaxed);
    const int64_t spanNs         = (endNs > startNs && startNs > 0) ? (endNs - startNs) : 0;

    std::string coreText = "not pinned";
    if (!g_opts.cores.empty()) {
        coreText.clear();
        for (size_t i = 0; i < g_opts.cores.size(); ++i) {
            coreText += (i ? "," : "") + std::to_string(g_opts.cores[i]);
        }
    }

    const int64_t warmupTotal = g_opts.warmupCnt * g_opts.producers;
    const int64_t measured    = std::max<int64_t>(0, produced - warmupTotal);

    std::cout << "\n==================== assembly performance report ====================\n";
    std::cout << frmt::format("producers         : {}\n", g_opts.producers);
    std::cout << frmt::format("consumers         : {}\n", g_opts.consumers);
    std::cout << frmt::format("messages/producer : {} measured + {} warm-up{}\n",
                              g_opts.msgCnt, g_opts.warmupCnt,
                              produced < (g_opts.msgCnt + g_opts.warmupCnt) * g_opts.producers
                                  ? " (run interrupted)" : "");
    std::cout << frmt::format("load model        : {}\n",
                              g_opts.msgRate > 0
                                  ? frmt::format("paced {} msg/s per producer", g_opts.msgRate)
                                  : std::string(g_opts.window > 0 ? "closed-loop" : "saturated (unbounded)"));
    std::cout << frmt::format("window            : {}\n",
                              g_opts.window > 0 ? std::to_string(g_opts.window) + " in-flight msgs/producer"
                                                : std::string("none"));
    std::cout << frmt::format("ether capacity    : {} slots ({} bytes)\n",
                              ETHER_MSG_CNT, PerfEther::requiredMemSize(ETHER_MSG_CNT));
    std::cout << frmt::format("cores             : {}\n", coreText);
    std::cout << frmt::format("published         : {} ({} measured)\n", produced, measured);
    std::cout << frmt::format("commit failures   : {}\n", commitFailures);
    if (spanNs > 0) {
        std::cout << frmt::format("measured wall time: {:.3f} ms\n", static_cast<double>(spanNs) / 1e6);
        std::cout << frmt::format("publish rate      : {:.0f} msg/s (measured phase)\n",
                                  static_cast<double>(measured) * 1e9 / static_cast<double>(spanNs));
    }

    std::cout << "\nend-to-end latency, nanoseconds (producer ctor timestamp -> consumer handler)\n\n";
    std::cout << frmt::format("{:<24} {:>12} {:>9} {:>9} {:>9} {:>9} {:>9} {:>9}\n",
                              "component", "count", "min", "mean", "p50", "p99", "p99.9", "max");
    std::cout << std::string(96, '-') << std::endl;

    // Per consumer dispatcher, then a single aggregate across everything.
    HistogramPtr total = makeHistogram();
    size_t totalInvalid = 0;

    for (size_t d = 0; d < MAX_CONSUMERS; ++d) {
        const std::string prefix = consumerDispatcherNameOf(d) + "/";
        HistogramPtr perDispatcher = makeHistogram();
        size_t perDispatcherOverflow = 0;
        bool any = false;

        for (const auto & recorder : g_recorders) {
            if (!recorder->label.starts_with(prefix) || recorder->count == 0) {
                continue;
            }
            any = true;
            HistogramPtr perComponent = makeHistogram();
            for (size_t i = 0; i < recorder->count; ++i) {
                recordSample(recorder->samples[i], {perComponent.get(), perDispatcher.get(), total.get()});
            }
            perDispatcherOverflow += recorder->overflow;
            totalInvalid += recorder->invalid;
            printRow("  " + recorder->label.substr(prefix.size()), perComponent.get(), recorder->overflow);
        }

        if (any) {
            printRow(consumerDispatcherNameOf(d) + " (all)", perDispatcher.get(), perDispatcherOverflow);
            std::cout << std::endl;
        }
    }

    std::cout << std::string(96, '-') << std::endl;
    printRow("ALL CONSUMERS", total.get(), 0);

    const int64_t expected      = produced * g_opts.consumers;
    const int64_t totalReceived = totalDelivered();
    const int64_t dropped       = expected - totalReceived;
    const int64_t invalid       = static_cast<int64_t>(totalInvalid);
    std::cout << frmt::format("\nexpected deliveries : {} ({} published x {} consumer threads)\n",
                              expected, produced, g_opts.consumers);
    std::cout << frmt::format("received            : {}\n", totalReceived);
    std::cout << frmt::format("undelivered/unaccounted: {} ({:.4f}%)\n",
                              dropped,
                              expected ? 100.0 * static_cast<double>(dropped) / static_cast<double>(expected) : 0.0);
    if (invalid) {
        std::cout << frmt::format("invalid type/sequence : {}\n", invalid);
    }
    if (g_tornSamples) {
        // A consumer that skipped ahead after an overrun can read a slot the
        // producer is concurrently rewriting; the timestamp is then meaningless.
        // These are excluded from the distribution above.
        std::cout << frmt::format("torn reads (excluded) : {} ({:.4f}%)\n",
                                  g_tornSamples,
                                  totalReceived ? 100.0 * static_cast<double>(g_tornSamples)
                                                        / static_cast<double>(totalReceived)
                                                : 0.0);
    }
    if (dropped > 0) {
        std::cout << "\nWARNING: the ring overran, so consumers ran in lossy catch-up mode. Only\n"
                     "         non-positive torn samples can be identified and removed; a torn read\n"
                     "         that happens to yield a small positive value is indistinguishable from\n"
                     "         a real one, so the low end of this distribution is not trustworthy.\n"
                     "         Re-run with --msg-rate to stay inside the ring for a clean measurement."
                  << std::endl;
    }

    std::cout << "\naggregate percentile distribution (microseconds)\n";
    hdr_percentiles_print(total.get(), stdout, 5, 1000.0, CLASSIC);
    std::cout << "=====================================================================" << std::endl;
}

// -----------------------------------------------------------------------------
// run
// -----------------------------------------------------------------------------

template <size_t P, size_t C>
static void run() {
    using ContextType  = PerfContext<P, C>;
    using AssemblyType = PerfAssembly<P, C>;

    ContextType context;

    context.setAttribute(std::string(hw::type::TypeName<PerfEther>()), attribute::ETHER_CAPACITY,
                         std::to_string(ETHER_MSG_CNT));
    // Cores are consumed in the same order the compartment creates dispatchers:
    // producers first, then consumers.
    if (!g_opts.cores.empty()) {
        size_t next = 0;
        for (size_t i = 0; i < P; ++i) {
            context.setAttribute(producerDispatcherNameOf(i), attribute::DISPATCHER_CORE,
                                 std::to_string(g_opts.cores[next++]));
        }
        for (size_t i = 0; i < C; ++i) {
            context.setAttribute(consumerDispatcherNameOf(i), attribute::DISPATCHER_CORE,
                                 std::to_string(g_opts.cores[next++]));
        }
    }

    auto assembly = std::make_unique<AssemblyType>(context);
    assembly->initialize();
    assembly->start();

    while (g_running.load(std::memory_order_relaxed)) {
        if (g_producersDone.load(std::memory_order_acquire) == P) {
            const auto deadline = steady_clock::now() + seconds(5);
            auto lastProgress = steady_clock::now();
            int64_t previous = totalDelivered();
            while (steady_clock::now() < deadline) {
                std::this_thread::sleep_for(milliseconds(1));
                const int64_t current = totalDelivered();
                if (current != previous) {
                    previous = current;
                    lastProgress = steady_clock::now();
                }
                else if (steady_clock::now() - lastProgress >= milliseconds(100)) {
                    break;
                }
            }
            break;
        }
        std::this_thread::sleep_for(milliseconds(100));
    }

    assembly->stop();

    // An interrupted run has no producer-reported end time; bound the publish
    // window with the shutdown instant so the throughput line stays meaningful.
    int64_t expectedEnd = 0;
    g_publishEndNs.compare_exchange_strong(expectedEnd, nowNs(), std::memory_order_relaxed);

    report();
    assembly.reset();
}

static void runSelected() {
    const int p = g_opts.producers;
    const int c = g_opts.consumers;

    switch (p * 10 + c) {
        case 11: return run<1, 1>();
        case 12: return run<1, 2>();
        case 13: return run<1, 3>();
        case 21: return run<2, 1>();
        case 22: return run<2, 2>();
        case 23: return run<2, 3>();
        case 31: return run<3, 1>();
        case 32: return run<3, 2>();
        case 33: return run<3, 3>();
        default: throw std::invalid_argument("unsupported producer/consumer combination");
    }
}

// -----------------------------------------------------------------------------
// command line
// -----------------------------------------------------------------------------

static void parseArgs(int argc, char ** argv) {
    cxxopts::Options options(argv[0], "hw assembly framework performance test");

    options.add_options()
        ("m,msg-cnt",    "Number of messages each producer writes",
                         cxxopts::value<int64_t>()->default_value("100000"), "COUNT")
        ("r,msg-rate",   "Messages per second per producer; -1 publishes as fast as possible",
                         cxxopts::value<int64_t>()->default_value("-1"), "RATE")
        ("p,producers",  "Number of producer threads (1-3)",
                         cxxopts::value<int>()->default_value("1"), "N")
        ("c,consumers",  "Number of consumer threads (1-3)",
                         cxxopts::value<int>()->default_value("1"), "N")
        ("C,core-list",  "CPU cores to pin dispatchers to, e.g. \"2-4,6\"; unpinned when omitted",
                         cxxopts::value<std::string>()->default_value(""), "CORES")
        ("w,window",     "Max in-flight messages per producer (closed-loop flow control); 0 = unbounded",
                         cxxopts::value<int64_t>()->default_value("128"), "N")
        ("W,warmup-cnt", "Warm-up messages per producer, processed but not measured",
                         cxxopts::value<int64_t>()->default_value("20000"), "COUNT")
        ("h,help",       "Print usage");

    const auto result = options.parse(argc, argv);

    if (result.count("help") > 0) {
        std::cout << options.help() << std::endl;
        std::exit(EXIT_SUCCESS);
    }

    g_opts.msgCnt    = result["msg-cnt"].as<int64_t>();
    g_opts.msgRate   = result["msg-rate"].as<int64_t>();
    g_opts.producers = result["producers"].as<int>();
    g_opts.consumers = result["consumers"].as<int>();
    g_opts.window    = result["window"].as<int64_t>();
    g_opts.warmupCnt = result["warmup-cnt"].as<int64_t>();

    if (g_opts.window < 0) {
        throw std::invalid_argument("--window must be >= 0");
    }
    if (g_opts.warmupCnt < 0) {
        throw std::invalid_argument("--warmup-cnt must be >= 0");
    }
    if (g_opts.window * g_opts.producers > static_cast<int64_t>(ETHER_MSG_CNT / 2)) {
        throw std::invalid_argument("--window x producers must not exceed half the ether capacity");
    }
    if (g_opts.msgCnt <= 0) {
        throw std::invalid_argument("--msg-cnt must be positive");
    }
    if (g_opts.msgRate != -1 && g_opts.msgRate <= 0) {
        throw std::invalid_argument("--msg-rate must be positive, or -1 for unpaced");
    }
    if (g_opts.producers < 1 || g_opts.producers > static_cast<int>(MAX_PRODUCERS)) {
        throw std::invalid_argument("--producers must be between 1 and 3");
    }
    if (g_opts.consumers < 1 || g_opts.consumers > static_cast<int>(MAX_CONSUMERS)) {
        throw std::invalid_argument("--consumers must be between 1 and 3");
    }

    // "2-4,6" uses '-' as the range delimiter rather than the parser default.
    const std::string coreList = result["core-list"].as<std::string>();
    g_opts.cores = utility::text::parseListOrRanges<int>(coreList.c_str(), '-');

    if (!g_opts.cores.empty()) {
        const size_t required = static_cast<size_t>(g_opts.producers + g_opts.consumers);
        if (g_opts.cores.size() != required) {
            throw std::invalid_argument(
                frmt::format("--core-list supplies {} core(s) but {} producer(s) + {} consumer(s) require {}",
                             g_opts.cores.size(), g_opts.producers, g_opts.consumers, required));
        }
        const std::set<int> available = utility::getAvailableCores();
        for (const int core : g_opts.cores) {
            if (!available.contains(core)) {
                throw std::invalid_argument(frmt::format("core {} is not available to this process", core));
            }
        }
    }
}

static void onSignal(int) {
    g_running.store(false, std::memory_order_relaxed);
}

}

int main(int argc, char ** argv) {
    using namespace hw::test::assembly::perf;

    try {
        parseArgs(argc, argv);
    }
    catch (const std::exception & ex) {
        std::cerr << "error: " << ex.what() << std::endl;
        return EXIT_FAILURE;
    }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    try {
        runSelected();
    }
    catch (const std::exception & ex) {
        std::cerr << "error: " << ex.what() << std::endl;
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
