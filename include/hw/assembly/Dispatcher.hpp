#pragma once
#include <thread>
#include <pthread.h>
#include <unistd.h>
#include <stdexcept>
#include <immintrin.h>
#include <string_view>
#include <chrono>
#include <iostream>
#include <algorithm>
#include <hw/utility/CPU.hpp>
#include <hw/assembly/EtherRegistry.hpp>
#include <hw/utility/Buffer.hpp>
#include <hw/utility/EPoller.hpp>
#include <hw/utility/Format.hpp>
#ifdef DISPATCHER_WITH_AERON
#include <hw/utility/AeronClient.hpp>
#endif
#include <hw/type/NamedType.hpp>
#include <hw/type/TypeList.hpp>
#include <hw/assembly/Attributes.hpp>
#include <hw/assembly/Timer.hpp>

namespace hw::assembly
{

using namespace boost::mp11;

// PERF_TEST only (temporary): keep message polling and per-message dispatch as separate,
// non-inlined functions so that perf can tell idle spinning apart from message processing.
// Regular builds keep the fully flattened hot path.
#ifdef PERF_TEST
#define DISPATCH_ATTR __attribute__((noinline))
#define POLL_ATTR __attribute__((noinline))
#else
#define DISPATCH_ATTR
#define POLL_ATTR __attribute__((flatten))
#endif

// Placeholder ether used by dispatchers that do not consume messages from an Ether ring.
// It satisfies the Dispatcher/Ether interface at compile time but
// owns no storage, has no message list, and performs no initialization.
struct EtherPlaceholder {
  static constexpr std::string_view name_tag() noexcept { return "EtherPlaceholder"; }
  static constexpr bool SHARED_ETHER = false;
  EtherPlaceholder() = default;
  explicit EtherPlaceholder(size_t) {}
  size_t requiredMemSize() const noexcept { return 0; }
  using MsgList = type::type_list<>;
  struct EtherMsg {};
  struct Cursor {
    Cursor(EtherPlaceholder &) {}
  };
  void initialize(uint8_t *, size_t , bool ) {}
};

// Enables dispatcher-local timers. Components may schedule one-shot or
// recurring callbacks; the dispatcher polls the timer queue each loop cycle.
struct DispatcherWithTimer {};

// Enables dispatcher-owned epoll support. The dispatcher creates an EPoller
// and polls file descriptor events each loop cycle.
struct DispatcherWithEpoll {};

// Enables end-of-batch callbacks. The dispatcher calls processBatchEnd() on
// all components after each polling loop iteration.
struct DispatcherWithBatchEnd {};

// Marks the dispatcher as non-latency-critical. When idle, the dispatcher
// sleeps for the configured duration instead of spinning with _mm_pause().
struct DispatcherNonCritical {};

// Allows the dispatcher to continue after ring-buffer data loss. On overflow,
// the cursor skips ahead and processing continues instead of fatal exit.
struct DispatcherDataLossy {};

// Enables optional Aeron client integration when DISPATCHER_WITH_AERON is
// defined. The dispatcher initializes and polls an AeronClient if configured.
struct DispatcherWithAeron {};

// Default dispatcher behavior: invoke processBatchEnd() on all components at the end of each loop iteration.
struct DefaultDispatcherTraits : DispatcherWithBatchEnd {};

template<type::NameTag Name, typename AppContext, typename Ether, typename ComponentList, typename Traits = DefaultDispatcherTraits>
class Dispatcher : public type::NamedType< Name, Dispatcher<Name, AppContext, Ether, ComponentList, Traits> > {
  static_assert(!mp_empty<ComponentList>::value, "One or more components are expected");
  static_assert(mp_is_set<ComponentList>::value, "Component list cannot have duplicates");

public:
  using Self           = Dispatcher<Name, AppContext, Ether, ComponentList, Traits>;
  using AppContextType = AppContext;
  using EtherType      = Ether;
  using EtherMsg       = Ether::EtherMsg;
  using EtherMsgList   = Ether::MsgList;
  using ComponentSet   = mp_transform<type::make_unique_ptr_t, typename ComponentList::tuple_type>;
  using EPoller        = utility::EPoller;

  static constexpr size_t COMPONENT_CNT   = mp_size<ComponentList>::value;
  static constexpr bool USING_ETHER     = false == std::is_same_v<EtherType, EtherPlaceholder>;
  static constexpr bool USING_TIMER     = std::is_base_of_v<DispatcherWithTimer, Traits>;
  static constexpr bool USING_EPOLL     = std::is_base_of_v<DispatcherWithEpoll, Traits>;
  static constexpr bool USING_BATCH_END = std::is_base_of_v<DispatcherWithBatchEnd, Traits>;
  static constexpr bool USING_SLEEP     = std::is_base_of_v<DispatcherNonCritical, Traits>;
  static constexpr bool USING_LOSSYDATA = std::is_base_of_v<DispatcherDataLossy, Traits>;
  static constexpr bool USING_AERON     = std::is_base_of_v<DispatcherWithAeron, Traits>;

  Dispatcher(EtherRegistry & registry, AppContext & context, EtherType & ether, int core = -1)
    : _registry(registry), _context(context), _ether(ether), _cursor(ether), _core(core), _name(Name)
  {
    if (USING_SLEEP) {
      _sleeptime = utility::text::fromString<decltype(_sleeptime)>(
        _context.template getAttribute<std::string>(_name, attribute::DISPATCHER_SLEEP_TIME, attribute::DEFAULT_DISPATCHER_SLEEP_TIME)
      );
#ifdef DEBUG
        std::cout << frmt::format("Dispatcher '{}' sleep time is set to {}", _name, _sleeptime) << std::endl;
#endif
    }

    if (USING_EPOLL) {
      _epoller = std::make_unique<EPoller>();
    }

    if (USING_AERON) {
      initializeAeron();
    }

    mp_for_each<mp_iota_c<COMPONENT_CNT>>( [this] (auto idx) {
      using ComponentType = mp_at_c<ComponentList, idx>;
      std::get<idx>(_components).reset(new ComponentType(*this, _context));
      _enabled = _enabled || std::get<idx>(_components)->isEnabled();
    });

#ifdef DEBUG
    if (USING_ETHER) {
        std::cout << frmt::format("{}: USING_ETHER=true", _name) << std::endl;
    }
    if (USING_BATCH_END) {
      std::cout << frmt::format("{}: USING_BATCH_END=true", _name) << std::endl;
    }
    if (USING_EPOLL) {
      std::cout << frmt::format("{}: USING_EPOLL=true", _name) << std::endl;
    }
    if (USING_TIMER) {
      std::cout << frmt::format("{}: USING_TIMER=true", _name) << std::endl;
    }
    if (USING_SLEEP) {
      std::cout << frmt::format("{}: USING_SLEEP=true", _name) << std::endl;
    }
    if (USING_LOSSYDATA) {
      std::cout << frmt::format("{}: USING_LOSSYDATA=true", _name) << std::endl;
    }
    if (USING_AERON) {
      std::cout << frmt::format("{}: USING_AERON=true", _name) << std::endl;
    }
#endif
  }

  Dispatcher(const Dispatcher &) = delete;
  Dispatcher & operator = (const Dispatcher &) = delete;

  template <typename EtherType>
  std::shared_ptr<EtherType> getEther() {
    return _registry.template get<EtherType>();
  }

  template<typename MsgType, typename ... Args>
  MsgType & allocMsg(Args &&... args) noexcept {
    return _cursor.template allocMsg<MsgType>(std::forward<Args>(args)...);
  }

  template<typename MsgType>
  bool commitMsg(MsgType & msg) noexcept {
    return _cursor.template commitMsg(msg);
  }

  void setTimer(std::chrono::steady_clock::time_point when, std::function<void()> callback) {
    if(!_timers.scheduleAt(when, std::move(callback))) {
      fatalExit("Failed to schedule timer: queue full");
    }
  }

  template <typename Rep, typename Period>
  void setTimer(TimerType type, std::chrono::duration<Rep, Period> wait, std::function<void()> callback) {
    if(!_timers.scheduleAfter(type, wait, std::move(callback))) {
      fatalExit("Failed to schedule timer: queue full");
    }
  }

  void run(int core) {
    // The thread name length is restricted to 16 characters, including the terminating null byte ('\u005c0').
    #define MAX_THREAD_NAME_LEN 15
    pthread_setname_np(pthread_self(), _name.substr(0, MAX_THREAD_NAME_LEN).c_str());

    if (core >= 0) {
      if (utility::setCpuAffinity(core) != 0) {
        fatalExit(frmt::format("Dispatcher {} : failed to set cpu-affinity to core:{}; errno:{}", _name, core, errno));
      }
#ifdef DEBUG
      std::cout << frmt::format("Dispatcher '{}' cpu-affinity is set to core {}", _name, core) << std::endl;
#endif
    }

    // 1024 for Epoll/BatchEnd (prioritize latency).
    // 2048 for Timer (moderate latency).
    // 65536 otherwise (prioritize throughput).
    constexpr size_t MAX_BATCH_LIMIT = USING_EPOLL || USING_AERON || USING_BATCH_END ? 1024
                                      : USING_TIMER ? 2048 : 65536;

    size_t batchSize = 64;
    size_t maxBatchSize = MAX_BATCH_LIMIT;
    const size_t initialBatchSize = batchSize;

    try {
      processBegin();

      int msgRead = 0;

      while (!_stop) {
        msgRead = 0;
        bool dataLost = false;

        if constexpr (USING_ETHER) {
          msgRead = poll(batchSize);
          if (msgRead < 0) [[unlikely]] {
            if constexpr (USING_LOSSYDATA) {
              msgRead = 0;
              dataLost = true;
              batchSize = std::min(maxBatchSize, batchSize << 1);
            } else {
              // fatal
              break;
            }
          }

          if constexpr (!USING_LOSSYDATA) {
            if (_cursor.queueLength() > (batchSize << 3)) [[unlikely]] {
              batchSize = std::min(maxBatchSize, batchSize << 1);
            }
            else if ((size_t)msgRead < batchSize && batchSize > initialBatchSize) [[unlikely]] {
              batchSize = std::max(initialBatchSize, batchSize >> 1);
            }
          }
        }

#ifdef DISPATCHER_WITH_AERON
        if constexpr (USING_AERON) {
          if (_aeronEnabled)
              msgRead += _aeron->poll();
        }
#endif
        if constexpr (USING_EPOLL) {
          _epoller->poll();
        }
        if constexpr (USING_TIMER) {
          _timers.poll();
        }

        if constexpr (USING_BATCH_END) {
          processBatchEnd();
        }
        if (msgRead == 0 && !dataLost) {
          if constexpr (USING_SLEEP) {
            std::this_thread::sleep_for(_sleeptime);
          }
          else {
            _mm_pause();
          }
        }
      }

      if constexpr (USING_ETHER && !USING_LOSSYDATA) {
          if (msgRead < 0) [[unlikely]] {
              fatalExit(frmt::format("ring buffer overflow; cursor.queueLength={}, batchSize={}",
                                      _cursor.queueLength(), batchSize));
          }
      }

      processEnd();
    }
    catch (const std::exception & ex) {
        fatalExit(ex.what());
    }
  }

  // true if at least one component is enabled, otherwise start() does not create the thread
  bool isEnabled() const noexcept {
    return _enabled;
  }

  void start() {
    if (!_enabled) {
      std::cout << frmt::format("Dispatcher '{}' has no enabled components, thread is not started", _name) << std::endl;
      return;
    }
    if constexpr (USING_ETHER) {
      // an Ether with a consumer side (e.g. Aeron) subscribes before any producer is started
      if constexpr (requires { _cursor.attach(); }) {
          _cursor.attach();
      }
    }
    _thread = std::thread(&Self::run, this, _core);
}

  void stop() {
    if (!_stop) {
      _stop = true;
      if (_thread.joinable()) {
        _thread.join();
      }
      if constexpr (USING_ETHER) {
        // a stopped consumer must not hold the producers back
        if constexpr (requires { _cursor.detach(); }) {
          _cursor.detach();
        }
      }
    }
  }

  EPoller & epoller() requires (USING_EPOLL) {
    return *_epoller;
  }

#ifdef DISPATCHER_WITH_AERON
  utility::AeronClient & aeron() requires (USING_AERON) {
    return *_aeron;
  }
#endif

private:
  void initializeAeron() {
#ifdef DISPATCHER_WITH_AERON
    _aeronEnabled = utility::text::fromString<bool>(
        _context.template getAttribute<std::string>(_name, attribute::DISPATCHER_AERON_ENABLED, "true")
    );
    if (_aeronEnabled) {
      utility::AeronClient::Config config;
      config.clientName = frmt::format("{}.{}", _name, static_cast<int>(::getpid()));
      config.aeronDir = _context.template getAttribute<std::string>(_name, attribute::DISPATCHER_AERON_DIR, config.aeronDir);
      config.mediaDriverTimeout = utility::text::fromString<std::chrono::milliseconds>(
        _context.template getAttribute<std::string>(
          _name,
          attribute::DISPATCHER_AERON_MD_TIMEOUT,
          frmt::format("{}ms", utility::AeronClient::MEDIA_DRIVER_TIMEOUT_MS)
        )
      ).count();

      _aeron = std::make_unique<utility::AeronClient>(config);
      _aeron->start();
    }
#endif
  }

  template <typename MsgType>
  DISPATCH_ATTR void dispatchMsg(const MsgType &msg) noexcept {
    mp_for_each<mp_iota_c<COMPONENT_CNT>>( [this, &msg] (auto idx) {
      using ComponentType = mp_at_c<ComponentList, idx>;
      ComponentType &component = *std::get<idx>(_components);
      if constexpr (ComponentType::template ToCall<MsgType>::value) {
        if (component.isEnabled()) {
          component.template forwardMsg(msg);
        }
      }
    });
  }

  int readMsg() noexcept {
    return _cursor.readMsg([this] (EtherMsg &msg) {
      std::visit([this, &msg](auto && var) {
        using MsgType = std::remove_pointer_t<std::decay_t<decltype(var)>>;
        dispatchMsg(*reinterpret_cast<const MsgType*>(msg.data));
      }, msg.selector);
    });
  }

  POLL_ATTR int poll(size_t maxcnt = 100'000) noexcept {
    size_t cnt = 0;
    while (cnt < maxcnt) [[likely]]{
      const int rc = readMsg();
      if (rc < 0) [[unlikely]] {
        return rc;
      }
      else if(rc == 0)
        break;
      ++cnt;
    }
    return cnt;
  }

  // to-do : make generic , if possible
  void processBegin () {
    mp_for_each<mp_iota_c<COMPONENT_CNT>>( [this] (auto idx) {
      using ComponentType = mp_at_c<ComponentList, idx>;
      ComponentType &component = *std::get<idx>(_components);
      if (component.isEnabled()) component.processBegin();
    });
  }

  void processEnd () {
    mp_for_each<mp_iota_c<COMPONENT_CNT>>( [this] (auto idx) {
      using ComponentType = mp_at_c<ComponentList, idx>;
      ComponentType &component = *std::get<idx>(_components);
      if (component.isEnabled()) component.processEnd();
    });
  }

  void processBatchEnd () {
    mp_for_each<mp_iota_c<COMPONENT_CNT>>( [this] (auto idx) {
      using ComponentType = mp_at_c<ComponentList, idx>;
      ComponentType &component = *std::get<idx>(_components);
      if (component.isEnabled()) component.processBatchEnd();
    });
  }

  void fatalExit(const std::string & errmsg) {
    std::cerr << frmt::format("Dispatcher '{}' fatal error '{}'", _name, errmsg) << std::endl;
    exit(1);
  }

  EtherRegistry &                     _registry;
  AppContext &                        _context;
  EtherType &                         _ether;
  typename Ether::Cursor              _cursor;
  ComponentSet                        _components;
  bool                                _enabled = false;
  bool                                _stop = false;
  std::thread                         _thread;
  const int                           _core;
  std::string                         _name;
  TimerQueue<1<<10>                   _timers;
  std::unique_ptr<EPoller>            _epoller;
  std::chrono::nanoseconds            _sleeptime;
#ifdef DISPATCHER_WITH_AERON
  bool _aeronEnabled = false;
  std::unique_ptr<utility::AeronClient> _aeron;
#endif
};

}
