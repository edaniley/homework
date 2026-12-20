#pragma once

#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include <concurrent/AtomicBuffer.h>
#include <concurrent/ringbuffer/ManyToOneRingBuffer.h>
#include <concurrent/ringbuffer/RecordDescriptor.h>
#include <concurrent/ringbuffer/RingBufferDescriptor.h>

#include <hw/type/NamedType.hpp>
#include <hw/type/TypeList.hpp>
#include <hw/assembly/EtherStorage.hpp>

namespace hw::assembly::Aeron {
using namespace boost::mp11;

namespace aeron_concurrent = ::aeron::concurrent;
namespace ringbuffer       = ::aeron::concurrent::ringbuffer;
namespace aeron_util       = ::aeron::util;

using AtomicBuffer = aeron_concurrent::AtomicBuffer;

// Variable-record-length Aeron Ether.
//
// The constructor argument maxMsgCnt is a sizing target: enough data capacity is reserved for
// maxMsgCnt maximum-sized messages.
// Aeron itself stores each committed record using its actual encoded length
// smaller message types do not consume MAX_MESSAGE_SIZE bytes in the ring.
template <type::NameTag Name, typename MessageList>
class Ether : public type::NamedType<Name, Ether<Name, MessageList>> {
  static_assert(mp_is_list<MessageList>::value, "type_list of message types is expected");
  static_assert(!mp_empty<MessageList>::value, "one or more message types are expected");
  static_assert(mp_is_set<MessageList>::value, "message type list cannot contain duplicates");
  // messages are copied into ring slots with memset/placement new and may live in shared memory:
  // flat POD only (standard layout is not required: x86/GCC)
  template <typename MsgType>
  using IsFlatMsg = std::bool_constant<std::is_trivially_copyable_v<MsgType> && std::is_trivially_destructible_v<MsgType>>;
  static_assert(mp_all_of<MessageList, IsFlatMsg>::value, "Ether messages must be flat POD types (trivially copyable and destructible)");

public:
  using MsgList     = MessageList;
  using MsgSelector = mp_transform<std::add_pointer_t, typename MsgList::variant_type>;

  // Header encoded at the beginning of every Aeron record
  // Only DATA_OFFSET + sizeof(actual message type) bytes are present in the Aeron record
  // The MAX_SIZE array defines the maximum safe typed view;
  struct EtherMsg {
    MsgSelector selector{};
    alignas(std::max_align_t) std::uint8_t data[MsgList::MAX_SIZE];

    static constexpr size_t DATA_OFFSET = offsetof(EtherMsg, data);
  };

  // Bytes before data form the per-record framework metadata header.
  static constexpr size_t METADATA_HEADER_SIZE = EtherMsg::DATA_OFFSET;
  static constexpr size_t MAX_PAYLOAD_LENGTH   = EtherMsg::DATA_OFFSET + MsgList::MAX_SIZE;
  static constexpr size_t MIN_MSG_CNT          = 9;
  static constexpr size_t DEFAULT_MSG_CNT      = 1 << 12;

private:
  static constexpr size_t alignUp(size_t value, size_t alignment) noexcept {
    return (value + alignment - 1) & ~(alignment - 1);
  }

  static constexpr size_t MAX_RECORD_LENGTH = alignUp(
    ringbuffer::RecordDescriptor::HEADER_LENGTH + MAX_PAYLOAD_LENGTH,
    ringbuffer::RecordDescriptor::ALIGNMENT
  );

public:
  // Aeron requires the ring data capacity to be a power of two
  static constexpr size_t requiredMemSize(size_t maxMsgCnt) noexcept {
    return std::bit_ceil(maxMsgCnt * MAX_RECORD_LENGTH) + ringbuffer::RingBufferDescriptor::TRAILER_LENGTH;
  }

  static constexpr bool SHARED_ETHER = true;

  explicit Ether(size_t maxMsgCnt = DEFAULT_MSG_CNT) : _maxMsgCnt(maxMsgCnt) {
    if (maxMsgCnt < MIN_MSG_CNT) {
      throw std::invalid_argument("Ether(Aeron): more than eight message slots are required");
    }
  }
  Ether(const Ether &) = delete;
  Ether & operator=(const Ether &) = delete;

  [[nodiscard]] size_t maxMsgCnt() const noexcept { return _maxMsgCnt; }
  [[nodiscard]] size_t requiredMemSize() const noexcept { return requiredMemSize(_maxMsgCnt); }

  // Maps the shared file configured in the context (path is required, reset defaults to false).
  template <typename AppContext>
  void initialize(const AppContext & context) {
    _storage = std::make_unique<SharedEtherStorage>(context, this->name_tag(), requiredMemSize());
    initialize(_storage->data(), _storage->size(), _storage->reset());
  }

  void initialize(std::uint8_t *buffer, size_t size, bool reset = false) {
    if (!buffer) {
      throw std::invalid_argument("Ether(Aeron): buffer must not be null");
    }
    if (size < requiredMemSize()) {
      throw std::invalid_argument("Ether(Aeron): buffer too small for required capacity");
    }

    if (reset) {
      std::memset(buffer, 0, requiredMemSize());
    }

    _buffer  = std::make_unique<AtomicBuffer>(buffer, requiredMemSize());
    _rbuffer = std::make_unique<ringbuffer::ManyToOneRingBuffer>(*_buffer);
  }

  [[nodiscard]] bool usesHugePages() const noexcept { return _storage ? _storage->hugePages() : false; }

  class Cursor {
  public:
    explicit Cursor(Ether &ether) noexcept : _ether(ether) {}

    Cursor(const Cursor &) = delete;
    Cursor & operator=(const Cursor &) = delete;

    template <typename MsgType, typename ... Args>
    MsgType & allocMsg(Args && ... args) noexcept(std::is_nothrow_constructible_v<MsgType, Args...>) {
      static_assert(mp_contains<MsgList, MsgType>::value, "message type is not present in Ether message list");
      static_assert(sizeof(MsgType) <= MsgList::MAX_SIZE, "message type exceeds Ether maximum message size");
      static_assert(std::is_nothrow_constructible_v<MsgType, Args...>, "Ether messages must be nothrow constructible");
      _msg.selector = static_cast<MsgType *>(nullptr);
      return *::new (static_cast<void *>(_msg.data)) MsgType(std::forward<Args>(args)...);
    }

    template <typename MsgType>
    bool commitMsg(MsgType &msg) noexcept {
      static_assert(mp_contains<MsgList, MsgType>::value, "message type is not present in Ether message list");
      assert(std::addressof(msg) == reinterpret_cast<MsgType *>(_msg.data));

      constexpr int32_t typeId = static_cast<int32_t>(mp_find<MsgList, MsgType>::value + 1);
      constexpr auto encodedLength = static_cast<aeron_util::index_t>(EtherMsg::DATA_OFFSET + sizeof(MsgType));
      AtomicBuffer source(
        reinterpret_cast<std::uint8_t *>(&_msg),
        static_cast<aeron_util::index_t>(encodedLength)
      );
      return _ether._rbuffer->write(typeId, source, 0, encodedLength);
    }

    int readMsg(std::function<void(EtherMsg &)> handler) noexcept {
      auto readOne = [&] () noexcept {
        return _ether._rbuffer->read(
          [&] (int32_t typeId, AtomicBuffer & source, aeron_util::index_t offset, aeron_util::index_t length) {
            if (typeId <= 0 || static_cast<size_t>(typeId) > mp_size<MsgList>::value ||
                length < static_cast<aeron_util::index_t>( EtherMsg::DATA_OFFSET ) ||
                length > static_cast<aeron_util::index_t>( MAX_PAYLOAD_LENGTH )) [[unlikely]]
            {
              return;
            }

            auto & msg = *reinterpret_cast<EtherMsg *>(source.buffer() + offset);
            handler(msg);
          },
          1
        );
      };

      int count = readOne();
      if (count == 0) {
          count = readOne();
      }
      return count;
    }

    size_t queueLength() const noexcept {
        // Aeron reports occupied bytes, not a message count.
        return static_cast<size_t>(_ether._rbuffer->size());
    }

  private:
    Ether & _ether;
    EtherMsg _msg{};
  };

private:
  friend class Cursor;
  size_t _maxMsgCnt;
  std::unique_ptr<SharedEtherStorage> _storage; // declared first: must outlive the buffers over it
  std::unique_ptr<AtomicBuffer> _buffer;
  std::unique_ptr<ringbuffer::ManyToOneRingBuffer> _rbuffer;
};

}
