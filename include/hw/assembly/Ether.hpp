#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include <hw/type/NamedType.hpp>
#include <hw/type/TypeList.hpp>
#include <hw/utility/MemoryAlignment.hpp>
#include <hw/assembly/EtherStorage.hpp>

namespace hw::assembly {

struct PrivateEther {};
struct SharedEther {};

// Trait tag (derive the ether traits from it): readMsg() hands the handler a private copy of the slot validated after
// copying (seqlock style), and reports a lap (-1) instead of passing torn data to the handler.
// Producers are not gated by consumers and may lap a slow one. The price is a copy of MsgList::MAX_SIZE bytes
// per message, so use it for rings with small messages only.
struct LapSafeReadEther {};
struct DefaultEtherTraits : SharedEther {};

using namespace boost::mp11;

// The number of message slots is a run-time parameter (rounded up to a power of two).
template <type::NameTag Name, typename MessageList, typename Traits = DefaultEtherTraits>
class Ether : public type::NamedType<Name, Ether<Name, MessageList, Traits>> {
  static_assert(mp_is_list<MessageList>::value, "one or more message types are expected");
  static_assert(!mp_empty<MessageList>::value, "type_list of message types is expected");
  static_assert(mp_is_set<MessageList>::value, "Type list cannot have duplicates");

  // messages are copied into ring slots with memset/placement new and may live in shared memory
  // flat POD only (standard layout is not required: x86/GCC)
  template <typename MsgType>
  using IsFlatMsg = std::bool_constant<
    std::is_trivially_copyable_v<MsgType> && std::is_trivially_destructible_v<MsgType>
  >;
  static_assert(mp_all_of<MessageList, IsFlatMsg>::value, "Ether messages must be flat POD types (trivially copyable and destructible)");

public:
  using MsgList     = MessageList;
  using MsgSelector = mp_transform<std::add_pointer_t, typename MsgList::variant_type>;
  using SeqNo       = int64_t;

  // Padded to 2 cache lines (128B), rather than 1, so that the message array
  // immediately following it in the buffer starts on a 128B boundary (when
  // the buffer itself is >=128B-aligned, true for both the mmap and heap allocation paths).

  struct alignas(2 * ALIGNAS) EtherHdr {
    std::atomic<SeqNo> seqno;
    uint64_t           signature;
    size_t             capacity;
  };

  struct alignas(ALIGNAS) EtherMsg {
    MsgSelector        selector;
    std::atomic<SeqNo> seqno;
    std::atomic<SeqNo> commitno;
    alignas(ALIGNAS)
    uint8_t            data[MsgList::MAX_SIZE];
  };

  static constexpr size_t DATA_OFFSET = offsetof(EtherMsg, data);

  static constexpr bool SHARED_ETHER = std::is_base_of_v<SharedEther, Traits>;
  static constexpr bool LAP_SAFE_READ = std::is_base_of_v<LapSafeReadEther, Traits>;
  static constexpr size_t MIN_CAPACITY = 2;
  static constexpr size_t DEFAULT_CAPACITY = 1 << 12;
  static constexpr size_t MAX_MSG_SIZE = (sizeof(EtherMsg) + ALIGNAS) & ~ALIGNAS;

  static constexpr size_t normalizedCapacity(size_t msgCnt) noexcept {
    return std::bit_ceil(std::max(msgCnt, MIN_CAPACITY));
  }

  static constexpr size_t requiredMemSize(size_t msgCnt) noexcept {
    return normalizedCapacity(msgCnt) * MAX_MSG_SIZE + sizeof(EtherHdr);
  }

  static constexpr size_t MSG_LIST_SIGNATURE = type::TypeListSignature<MsgList>();
  // Buffer alignment required for the EtherHdr/EtherMsg prefetch-pairing layout above to hold
  // Used by the non-shared (heap) allocation path.
  // Shared (mmap) buffers always exceed this (page-aligned).
  static constexpr size_t BUFFER_ALIGNMENT = alignof(EtherHdr);

  explicit Ether(size_t msgCnt = DEFAULT_CAPACITY)
    : _capacity(normalizedCapacity(msgCnt)), _name(Name) {}

  Ether(const Ether&) = delete;
  Ether& operator=(const Ether&) = delete;

  [[nodiscard]] size_t capacity() const noexcept {
    return _capacity;
  }

  [[nodiscard]] size_t requiredMemSize() const noexcept {
    return requiredMemSize(_capacity);
  }

  // Shared ether: maps the file configured in the context (path is required, reset defaults to false).
  template <typename AppContext>
  void initialize(const AppContext& context) {
    static_assert(SHARED_ETHER, "Context based initialisation is only available for shared ethers");
    _storage = std::make_unique<SharedEtherStorage>(context, this->name_tag(), requiredMemSize());
    initialize(_storage->data(), _storage->size(), _storage->reset());
  }

  void initialize(uint8_t* buffer, size_t size, bool reset = false) {
    if (size < requiredMemSize()) {
      throw std::invalid_argument(std::string("Ether buffer too small for required capacity: ") + _name);
    }

    _hdr = reinterpret_cast<EtherHdr*>(buffer);
    _data = reinterpret_cast<EtherMsg*>(buffer + sizeof(EtherHdr));
    if (reset) {
      std::memset(buffer, 0, requiredMemSize());
      _hdr->seqno = 0;
      _hdr->signature = MSG_LIST_SIGNATURE;
      _hdr->capacity = _capacity;
    }
    else if (_hdr->signature != MSG_LIST_SIGNATURE) {
      throw std::invalid_argument(std::string("Ether signature mismatch: ") + _name);
    }
    else if (_hdr->capacity != _capacity) {
      throw std::invalid_argument(std::string("Ether capacity mismatch: ") + _name);
    }
  }

  [[nodiscard]] bool usesHugePages() const noexcept {
    return _storage ? _storage->hugePages() : false;
  }

  class Cursor {
  public:
    Cursor(Ether& ether) : _ether(ether), _mask(ether._capacity - 1), _hdr(*ether._hdr), _data(ether._data) {
      reset(_hdr.seqno.load(std::memory_order_acquire));
    }

    template <typename MsgType, typename... Args>
    MsgType& allocMsg(Args&&... args) noexcept {
      static_assert(mp_contains<MsgList, MsgType>::value);
      const SeqNo seqno = _hdr.seqno.fetch_add(1, std::memory_order_relaxed) + 1;
      Ether::EtherMsg& msg = _data[seqno & _mask];
      msg.commitno.store(0, std::memory_order_relaxed);
      msg.seqno.store(seqno, std::memory_order_release);
      std::memset(msg.data, 0, sizeof(MsgType));
      return *new (msg.data) MsgType(std::forward<Args>(args)...);
    }

    template <typename MsgType>
    bool commitMsg(MsgType& msg) noexcept {
      static_assert(mp_contains<MsgList, MsgType>::value);
      Ether::EtherMsg& emsg = *reinterpret_cast<EtherMsg*>(reinterpret_cast<uint8_t*>(&msg) - DATA_OFFSET);
      emsg.selector = static_cast<MsgType*>(nullptr);
      // release: orders the payload and selector stores before the commit marker (a plain mov on x86)
      emsg.commitno.store(emsg.seqno.load(std::memory_order_relaxed), std::memory_order_release);
      return true;
    }

    int readMsg(std::function<void(EtherMsg&)> handler) noexcept {
      Ether::EtherMsg& msg = _data[_nextSeqno & _mask];
      const SeqNo slotSeqno = msg.seqno.load(std::memory_order_relaxed);
      if (slotSeqno == _nextSeqno) [[likely]] {
        if (slotSeqno == msg.commitno.load(std::memory_order_acquire)) [[likely]] {
          if constexpr (LAP_SAFE_READ) {
            _local.selector = msg.selector;
            std::memcpy(_local.data, msg.data, sizeof(_local.data));
            // a producer that overwrote the slot while it was copied has published the new seqno before the payload
            std::atomic_thread_fence(std::memory_order_acquire);
            if (msg.seqno.load(std::memory_order_relaxed) != _nextSeqno) [[unlikely]] {
              return skipToHead();
            }
            handler(_local);
          } else {
            handler(msg);
          }
          ++_nextSeqno;
          return 1;
        }
        return 0; // allocated but not yet committed
      }
      if (slotSeqno > _nextSeqno) [[unlikely]] {
        return skipToHead(); // for data-lossy dispatcher
      }
      return 0; // not yet produced
    }

    // Pending backlog: how many allocated-but-not-yet-consumed messages exist right now.
    size_t queueLength() const noexcept {
      return _hdr.seqno.load(std::memory_order_relaxed) - _nextSeqno + 1;
    }

  private:
    // lossy by design
    int skipToHead() noexcept {
      _lastSeqno = _hdr.seqno.load(std::memory_order_relaxed);
      _nextSeqno = _lastSeqno + 1;
      return -1;
    }

    void reset(SeqNo lastSeqno) {
      _lastSeqno = lastSeqno;
      _nextSeqno = lastSeqno + 1;
    }

    friend class Ether;
    Cursor(const Cursor&) = delete;
    Cursor& operator=(const Cursor&) = delete;

    Ether&                  _ether;
    const size_t            _mask;
    SeqNo                   _nextSeqno;
    SeqNo                   _lastSeqno;
    Ether::EtherHdr&        _hdr;
    Ether::EtherMsg* const  _data;

    // private copy of the slot being dispatched; empty unless LAP_SAFE_READ
    [[no_unique_address]] std::conditional_t<LAP_SAFE_READ, EtherMsg, std::monostate> _local{};
  };

private:
  friend class Cursor;
  const size_t      _capacity;
  EtherHdr*         _hdr = nullptr;
  EtherMsg*         _data = nullptr;
  const std::string _name;
  std::unique_ptr<SharedEtherStorage> _storage;
};

}
