#pragma once

#if !defined(__SSE2__)
#error "HashArray requires SSE2"
#endif

#include <algorithm>
#include <atomic>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include <immintrin.h>

#include <hw/type/TypeInfo.hpp>
#include <hw/utility/HugePageBuffer.hpp>
#include <hw/utility/ThreadSafetyPolicy.hpp>

namespace hw::utility {

namespace detail {

  // copied from https://github.com/aappleby/smhasher/blob/master/src/MurmurHash3.cpp
  inline uint64_t hash64(uint64_t value) noexcept {
    value ^= value >> 33;
    value *= 0xff51afd7ed558ccdULL;
    value ^= value >> 33;
    value *= 0xc4ceb9fe1a85ec53ULL;
    value ^= value >> 33;
    return value;
  }

  constexpr size_t alignUp(size_t value, size_t alignment) noexcept {
    return (value + alignment - 1) & ~(alignment - 1);
  }

  constexpr uint64_t signatureMix(uint64_t seed, uint64_t value) noexcept {
    return seed ^ (value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2));
  }

  constexpr size_t checkedAdd(size_t lhs, size_t rhs) {
    if (rhs > std::numeric_limits<size_t>::max() - lhs) {
      throw std::length_error("HashArray memory-size overflow");
    }
    return lhs + rhs;
  }

  constexpr size_t checkedMultiply(size_t lhs, size_t rhs) {
    if (lhs != 0 && rhs > std::numeric_limits<size_t>::max() / lhs) {
      throw std::length_error("HashArray memory-size overflow");
    }
    return lhs * rhs;
  }

}

inline constexpr size_t SIMD_SIZE = 16;

enum class InsertResult { Success, DuplicateKey, TableFull };
enum class StorageLayout : uint8_t { SoA, AoS };

//
// https://abseil.io
// - No allocations after construction
// - Open addressing with linear probing
// - SIMD-accelerated group probing of 16 control bytes (SSE2)
//
// https://intel.com

template <typename KeyType, typename ValueType,
        ThreadSafetyPolicy ThreadSafety = ThreadSafetyPolicy::Multi,
        StorageLayout Layout = StorageLayout::SoA>
class HashArray {
  static_assert(std::is_trivially_copyable_v<KeyType>);
  static_assert(std::is_trivially_destructible_v<KeyType>);
  static_assert(std::is_trivially_copyable_v<ValueType>);
  static_assert(std::is_trivially_destructible_v<ValueType>);

  static constexpr bool MULTI = ThreadSafety == ThreadSafetyPolicy::Multi;

  using ControlType = std::conditional_t<MULTI, std::atomic<int8_t>, int8_t>;
  using SizeType = std::conditional_t<MULTI, std::atomic<size_t>, size_t>;

  static_assert(!MULTI || sizeof(ControlType) == 1);
  static_assert(!MULTI || alignof(ControlType) == 1);

  static constexpr bool CONTROL_IS_LOCK_FREE = [] {
    if constexpr (MULTI) {
      return ControlType::is_always_lock_free;
    }
    return true;
  }();

  static_assert(CONTROL_IS_LOCK_FREE);

  static constexpr uint32_t LAYOUT_VERSION = 3;

  struct Control {
    static constexpr int8_t Empty = static_cast<int8_t>(0xFF);
    static constexpr int8_t Busy = static_cast<int8_t>(0xFE);
  };

  struct Entry {
    KeyType key{};
    ValueType value{};
  };

  struct Header {
    uint64_t signature;
    uint64_t requiredMemSize;
    uint64_t capacity;
    uint32_t layoutVersion;
    uint8_t storageLayout;
    uint8_t threadSafety;
    uint16_t reserved;
    SizeType size;
  };

  struct MemoryLayout {
    size_t capacity;
    size_t capacityMask;
    size_t ctrlCount;
    size_t ctrlOffset;
    size_t entryOffset;
    size_t keyOffset;
    size_t valueOffset;
    size_t rawMemSize;
    size_t requiredMemSize;
  };

  static constexpr size_t REQUIRED_ALIGNMENT = [] {
    size_t alignment = SIMD_SIZE;
    alignment = std::max(alignment, alignof(Header));
    alignment = std::max(alignment, alignof(ControlType));
    if constexpr (Layout == StorageLayout::AoS) {
      alignment = std::max(alignment, alignof(Entry));
    } else {
      alignment = std::max(alignment, alignof(KeyType));
      alignment = std::max(alignment, alignof(ValueType));
    }
    return alignment;
  }();

public:
  static constexpr uint64_t SIGNATURE = [] {
    uint64_t signature = 0x4841534841525259ULL;
    signature = detail::signatureMix(signature, LAYOUT_VERSION);
    signature = detail::signatureMix(signature, type::TypeInfo<KeyType>::name_hash);
    signature = detail::signatureMix(signature, type::TypeInfo<ValueType>::name_hash);
    signature = detail::signatureMix(signature, sizeof(KeyType));
    signature = detail::signatureMix(signature, alignof(KeyType));
    signature = detail::signatureMix(signature, sizeof(ValueType));
    signature = detail::signatureMix(signature, alignof(ValueType));
    signature = detail::signatureMix(signature, static_cast<uint64_t>(ThreadSafety));
    signature = detail::signatureMix(signature, static_cast<uint64_t>(Layout));
    return signature;
  }();

  static size_t normalizedCapacity(size_t requestedSlotCount) {
    requestedSlotCount = std::max(requestedSlotCount, SIMD_SIZE);
    constexpr size_t MAX_POWER_OF_TWO = size_t{1} << (std::numeric_limits<size_t>::digits - 1);
    if (requestedSlotCount > MAX_POWER_OF_TWO) {
      throw std::length_error("HashArray capacity is too large");
    }
    return std::bit_ceil(requestedSlotCount);
  }

  static size_t requiredMemSize(size_t requestedSlotCount) { return makeLayout(requestedSlotCount).requiredMemSize; }

  explicit HashArray(size_t requestedSlotCount) : _layout(makeLayout(requestedSlotCount)) {
    allocateOwnedMemory();
    bind(_memory, _memoryLength);
    resetMemory();
  }

  HashArray(size_t requestedSlotCount, std::byte *data, size_t dataLen, bool reset = true)
  : _layout(makeLayout(requestedSlotCount)), _memory(data), _memoryLength(dataLen) {
    validateExternalMemory(data, dataLen);
    bind(data, dataLen);
    if (reset) {
      resetMemory();
    } else {
      validateHeader();
    }
  }

  ~HashArray() noexcept = default;

  HashArray(const HashArray &) = delete;
  HashArray &operator=(const HashArray &) = delete;
  HashArray(HashArray &&) = delete;
  HashArray &operator=(HashArray &&) = delete;

  [[nodiscard]] size_t capacity() const noexcept { return _layout.capacity; }

  [[nodiscard]] size_t memorySize() const noexcept { return _layout.requiredMemSize; }

  [[nodiscard]] bool ownsMemory() const noexcept { return _buffer.has_value(); }

  [[nodiscard]] bool usesHugePages() const noexcept { return _buffer && _buffer->hugePages(); }

  // The table has one writer, but size() may be polled by another thread for monitoring.
  // The counter is accessed through relaxed atomic_ref to avoid data race: it compiles to plain load/store.
  // The value read by another thread is approximate , and may lag behind the writer.
  [[nodiscard]] size_t size() const noexcept
  requires(ThreadSafety == ThreadSafetyPolicy::Single) {
    return std::atomic_ref<size_t>(_header->size).load(std::memory_order_relaxed);
  }

  [[nodiscard]] size_t size() const noexcept
  requires(ThreadSafety == ThreadSafetyPolicy::Multi) {
    return _header->size.load(std::memory_order_acquire);
  }

  template <typename... Args>
  std::pair<ValueType *, InsertResult> insert(const KeyType &key, Args && ...args) noexcept
  requires(ThreadSafety == ThreadSafetyPolicy::Single && std::is_nothrow_constructible_v<ValueType, Args ...>) {
    const uint64_t hashValue = key.hash();
    const int8_t tag = static_cast<int8_t>(hashValue & 0x7F);
    const size_t startIdx = (hashValue >> 7) & _layout.capacityMask;

    for (size_t i = 0; i < _layout.capacity; ++i) {
      const size_t idx = (startIdx + i) & _layout.capacityMask;
      const int8_t ctrl = _ctrl[idx];

      if (ctrl == tag && keyAt(idx) == key) {
        return {valuePtr(idx), InsertResult::DuplicateKey};
      }

      if (ctrl == Control::Empty) {
        setKey(idx, key);
        ValueType* value = ::new (static_cast<void*>(valuePtr(idx))) ValueType(std::forward<Args>(args)...);
        _ctrl[idx] = tag;

        if (idx < SIMD_SIZE) {
          _ctrl[_layout.capacity + idx] = tag;
        }

        std::atomic_ref<size_t> sizeRef(_header->size);
        sizeRef.store(sizeRef.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        return {value, InsertResult::Success};
      }
    }

    return {nullptr, InsertResult::TableFull};
  }

  template <typename... Args>
  std::pair<ValueType *, InsertResult> insert(const KeyType & key, Args && ... args) noexcept
  requires(ThreadSafety == ThreadSafetyPolicy::Multi && std::is_nothrow_constructible_v<ValueType, Args...>) {
    const uint64_t hashValue = key.hash();
    const int8_t tag = static_cast<int8_t>(hashValue & 0x7F);
    const size_t startIdx = (hashValue >> 7) & _layout.capacityMask;

    for (size_t i = 0; i < _layout.capacity; ++i) {
      const size_t idx = (startIdx + i) & _layout.capacityMask;
      int8_t ctrl = _ctrl[idx].load(std::memory_order_acquire);

      if (ctrl == tag && keyAt(idx) == key) {
        return {valuePtr(idx), InsertResult::DuplicateKey};
      }

      if (ctrl == Control::Empty) {
        if (_ctrl[idx].compare_exchange_strong( ctrl, Control::Busy, std::memory_order_acq_rel, std::memory_order_acquire)) [[likely]] {
          setKey(idx, key);
          ValueType *value = ::new (static_cast<void*>(valuePtr(idx))) ValueType(std::forward<Args>(args)...);
          _ctrl[idx].store(tag, std::memory_order_release);
          _header->size.fetch_add(1, std::memory_order_relaxed);
          return {value, InsertResult::Success};
        }

        --i;
        continue;
      }

      if (ctrl == Control::Busy) [[unlikely]] {
        _mm_pause();
        --i;
      }
    }

    return {nullptr, InsertResult::TableFull};
  }

  ValueType * find(const KeyType &key) noexcept {
    return const_cast<ValueType *>(std::as_const(*this).find(key));
  }

  const ValueType *find(const KeyType &key) const noexcept
  requires(ThreadSafety == ThreadSafetyPolicy::Single) {
    const uint64_t hashValue = key.hash();
    const int8_t tag = static_cast<int8_t>(hashValue & 0x7F);
    const size_t startIdx = (hashValue >> 7) & _layout.capacityMask;

    for (size_t i = 0; i < _layout.capacity; i += SIMD_SIZE) {
      const size_t groupIdx = (startIdx + i) & _layout.capacityMask;

      // Always safe to load 16 bytes because the first control group is
      // mirrored after the physical end of the single-threaded control array.
      const __m128i group = _mm_loadu_si128(reinterpret_cast<const __m128i *>(&_ctrl[groupIdx]));

      // _mm_cmpeq_epi8 intrinsic performs an element-wise comparison for equality on two 128-bit SIMD registers,
      //   treating them as vectors of 16 signed or unsigned 8-bit integers (bytes).
      // Input: It takes two arguments, both of type __m128i, which are 128-bit integer vectors stored in XMM registers.
      // Operation: It compares each of the 16 bytes in the first input vector with the corresponding byte in the second
      //   input vector simultaneously (in parallel).
      // Output: It returns a new __m128i vector of 16 bytes. For each element:
      //   If the corresponding bytes in the input vectors are equal, the resulting byte is set to 0xFF (all bits are 1).
      //   If the corresponding bytes are not equal, the resulting byte is set to 0x00 (all bits are 0).

      // Compare all 16 control bytes with the tag in parallel.
      // Equal result bytes become 0xFF and non-equal result bytes become 0x00.
      const __m128i matchedBytes = _mm_cmpeq_epi8(group, _mm_set1_epi8(tag));

      // _mm_movemask_epi8 intrinsic is an SSE2 instruction that takes a 128-bit integer vector
      //   containing 16 separate 8-bit elements and produces a 16-bit integer (an int) where each bit is
      //   the most significant bit (MSB) of the corresponding byte in the input vector.
      // The function extracts the most significant bit (the sign bit) from each of the 16 bytes in
      //   the input __m128i register and packs these bits into a single 16-bit integer result.
      // Input: A 128-bit SIMD register (e.g., __m128i) that holds 16 individual 8-bit values (bytes).
      // Process: For each of the 16 bytes, the intrinsic checks the 8th bit (the most significant bit).
      // Output: An int (typically 32-bit on x86-64 platforms, but only the lower 16 bits are used) where:
      //   Bit 0 of the result is the MSB of the first (least significant) byte of the input vector.
      //   Bit 1 of the result is the MSB of the second byte.
      //   ...and so on, up to bit 15, which is the MSB of the sixteenth (most significant) byte.

      // Extract each result byte's most-significant bit into a 16-bit mask.
      // Every set bit identifies a possible full-key match.
      uint32_t matchedBits = static_cast<uint32_t>(_mm_movemask_epi8(matchedBytes));
      while (matchedBits) {
        const int bit = __builtin_ctz(matchedBits); // returns 1st set bit i.e. index of potential match
        const size_t idx = (groupIdx + static_cast<size_t>(bit)) & _layout.capacityMask;
        if (keyAt(idx) == key) [[likely]] {
          return &valueAt(idx);
        }
        matchedBits &= ~(1U << bit); // clears lowest set bit; try next if present
      }

      // early exit if nay byte in the group is Empty
      const uint32_t emptyMask = static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(group, _mm_set1_epi8(Control::Empty))));
      if (emptyMask) [[likely]] {
        return nullptr;
      }
    }

    return nullptr;
  }

  const ValueType *find(const KeyType &key) const noexcept
  requires(ThreadSafety == ThreadSafetyPolicy::Multi) {
    const uint64_t hashValue = key.hash();
    const int8_t tag = static_cast<int8_t>(hashValue & 0x7F);
    const size_t startIdx = (hashValue >> 7) & _layout.capacityMask;

    for (size_t i = 0; i < _layout.capacity; i += SIMD_SIZE) {
      const size_t groupIdx = (startIdx + i) & _layout.capacityMask;
      // x86-specific speculative control scan.
      //
      // This SIMD load is intentionally NOT used for synchronization and is
      // not assumed to provide a coherent 128-bit snapshot.
      // It is only used to identify candidate tag and Empty positions.
      //
      // Every tag candidate is confirmed with an atomic acquire load before key/value access.
      // Every Empty candidate is also atomically confirmed before terminating the probe.
      //
      // Key/value publication is synchronized exclusively by the release
      // store of the final control tag and its confirming acquire load.
      //
      // This relies on the supported x86/compiler implementation permitting
      // the speculative byte-wise observation of the one-byte lock-free atomic control storage.
      //
      if (groupIdx + SIMD_SIZE <= _layout.capacity) {
        const __m128i group = _mm_loadu_si128(reinterpret_cast<const __m128i *>(&_ctrl[groupIdx]));
        const __m128i matchedBytes = _mm_cmpeq_epi8(group, _mm_set1_epi8(tag));

        uint32_t matchedBits = static_cast<uint32_t>(_mm_movemask_epi8(matchedBytes));
        while (matchedBits) {
          const int bit = __builtin_ctz(matchedBits);
          const size_t idx = groupIdx + static_cast<size_t>(bit);

          // confirm match
          if (_ctrl[idx].load(std::memory_order_acquire) == tag && keyAt(idx) == key) [[likely]] {
            return &valueAt(idx);
          }
          matchedBits &= matchedBits - 1; // clears lowest set bit; try next if present
        }

        const __m128i emptyBytes = _mm_cmpeq_epi8(group, _mm_set1_epi8(Control::Empty));
        uint32_t emptyBits = static_cast<uint32_t>(_mm_movemask_epi8(emptyBytes));
        while (emptyBits) {
          // Check all empty candidates with Acquire to confirm they are truly empty
          const int bit = __builtin_ctz(emptyBits);
          const size_t idx = groupIdx + static_cast<size_t>(bit);
          if (_ctrl[idx].load(std::memory_order_acquire) == Control::Empty) {
            return nullptr;
          }
          // If race caused it to not be empty, try next empty bit
          emptyBits &= emptyBits - 1;
        }
      }
      else { // we are close to the end
        // we cannot maintain mirror group atomically
        // check byte by byte for wrap-around
        for (size_t k = 0; k < SIMD_SIZE; ++k) {
          const size_t idx = (groupIdx + k) & _layout.capacityMask;
          const int8_t ctrl = _ctrl[idx].load(std::memory_order_acquire);
          if (ctrl == tag && keyAt(idx) == key) {
            return &valueAt(idx);
          }
          if (ctrl == Control::Empty) {
            return nullptr;
          }
        }
      }
    }

    return nullptr;
  }

  template <typename Function>
  void for_each(Function && callback) const noexcept
  requires(ThreadSafety == ThreadSafetyPolicy::Single) {
    for (size_t i = 0; i < _layout.capacity; ++i) {
      if (_ctrl[i] != Control::Empty) {
        callback(keyAt(i), valueAt(i));
      }
    }
  }

  template <typename Function>
  void for_each(Function && callback) const noexcept
  requires(ThreadSafety == ThreadSafetyPolicy::Multi) {
    for (size_t i = 0; i < _layout.capacity; ++i) {
      const int8_t ctrl = _ctrl[i].load(std::memory_order_acquire);
      if (ctrl != Control::Empty && ctrl != Control::Busy) {
        callback(keyAt(i), valueAt(i));
      }
    }
  }

private:
  static MemoryLayout makeLayout(size_t requestedSlotCount) {
    MemoryLayout layout{};
    layout.capacity = normalizedCapacity(requestedSlotCount);
    layout.capacityMask = layout.capacity - 1;
    layout.ctrlCount = layout.capacity + (MULTI ? 0 : SIMD_SIZE);

    // All layout offsets are relative to already aligned base address
    // Header starts at offset zero
    // arbitrary external-buffer alignment is accounted below, when requiredMemSize is calculated

    // Place control bytes on 16-byte boundary for SSE2 group loads
    layout.ctrlOffset = detail::alignUp(sizeof(Header), SIMD_SIZE);

    const size_t ctrlBytes = detail::checkedMultiply(sizeof(ControlType), layout.ctrlCount);
    const size_t storageOffset = detail::checkedAdd(layout.ctrlOffset, ctrlBytes);

    if constexpr (Layout == StorageLayout::AoS) {
      layout.entryOffset = detail::alignUp(storageOffset, alignof(Entry));
      layout.rawMemSize = detail::checkedAdd(layout.entryOffset, detail::checkedMultiply(sizeof(Entry), layout.capacity));
    }
    else {
      layout.keyOffset = detail::alignUp(storageOffset, alignof(KeyType));
      layout.valueOffset = detail::alignUp (
        detail::checkedAdd(layout.keyOffset, detail::checkedMultiply(sizeof(KeyType), layout.capacity)),
        alignof(ValueType)
      );
      layout.rawMemSize = detail::checkedAdd(layout.valueOffset, detail::checkedMultiply(sizeof(ValueType), layout.capacity));
    }

    // Caller-provided memory may begin at any address.
    // Reserve the maximum possible leading padding needed to align the internal base address.
    layout.requiredMemSize = detail::checkedAdd(layout.rawMemSize, REQUIRED_ALIGNMENT - 1);
    return layout;
  }

  void validateExternalMemory(std::byte * data, size_t dataLen) const {
    if (data == nullptr) {
      throw std::invalid_argument("HashArray external memory is null");
    }
    if (dataLen < _layout.requiredMemSize) {
      throw std::invalid_argument("HashArray external memory is too small");
    }
}

  void allocateOwnedMemory() {
    _buffer.emplace(_layout.requiredMemSize, REQUIRED_ALIGNMENT);
    _memory = reinterpret_cast<std::byte *>(_buffer->data());
    _memoryLength = _buffer->size();
  }

  void bind(std::byte * memory, size_t memoryLength) {
    const uintptr_t rawAddress = reinterpret_cast<uintptr_t>(memory);
    const uintptr_t alignedAddress = detail::alignUp(rawAddress, REQUIRED_ALIGNMENT);
    const size_t leadingPadding = static_cast<size_t>(alignedAddress - rawAddress);

    if (leadingPadding + _layout.rawMemSize > memoryLength) {
      throw std::invalid_argument("HashArray memory cannot satisfy alignment/layout");
    }

    _base = reinterpret_cast<std::byte *>(alignedAddress);
    _header = reinterpret_cast<Header *>(_base);
    _ctrl = reinterpret_cast<ControlType *>(_base + _layout.ctrlOffset);

    if constexpr (Layout == StorageLayout::AoS) {
      _entries = reinterpret_cast<Entry *>(_base + _layout.entryOffset);
    } else {
      _keys = reinterpret_cast<KeyType *>(_base + _layout.keyOffset);
      _values = reinterpret_cast<ValueType *>(_base + _layout.valueOffset);
    }
  }

  void resetMemory() {
    std::memset(_memory, 0, _layout.requiredMemSize);
    bind(_memory, _memoryLength);

    ::new (static_cast<void *>(_header)) Header();
    _header->signature = SIGNATURE;
    _header->requiredMemSize = _layout.requiredMemSize;
    _header->capacity = _layout.capacity;
    _header->layoutVersion = LAYOUT_VERSION;
    _header->storageLayout = static_cast<uint8_t>(Layout);
    _header->threadSafety = static_cast<uint8_t>(ThreadSafety);
    _header->size = 0;
    std::memset(reinterpret_cast<void *>(_ctrl), static_cast<unsigned char>(Control::Empty), _layout.ctrlCount);
  }

  void validateHeader() const {
    const size_t currentSize = size();
    if (_header->signature != SIGNATURE || _header->requiredMemSize != _layout.requiredMemSize ||
      _header->capacity != _layout.capacity || _header->layoutVersion != LAYOUT_VERSION ||
      _header->storageLayout != static_cast<uint8_t>(Layout) ||
      _header->threadSafety != static_cast<uint8_t>(ThreadSafety) || currentSize > _layout.capacity) {
      throw std::runtime_error("HashArray backing memory is incompatible or corrupt");
    }
  }

  const KeyType & keyAt(size_t index) const noexcept {
    if constexpr (Layout == StorageLayout::AoS) {
      return _entries[index].key;
    } else {
      return _keys[index];
    }
  }

  const ValueType & valueAt(size_t index) const noexcept {
      if constexpr (Layout == StorageLayout::AoS) {
          return _entries[index].value;
      } else {
          return _values[index];
      }
  }

  void setKey(size_t index, const KeyType & key) noexcept {
    if constexpr (Layout == StorageLayout::AoS) {
      _entries[index].key = key;
    } else {
      _keys[index] = key;
    }
}

  ValueType * valuePtr(size_t index) noexcept {
    if constexpr (Layout == StorageLayout::AoS) {
      return &_entries[index].value;
    } else {
      return &_values[index];
    }
  }

  MemoryLayout _layout;

  std::byte * _memory = nullptr;
  size_t _memoryLength = 0;
  std::optional<HugePageBuffer> _buffer;
  std::byte * _base = nullptr;
  Header * _header = nullptr;
  ControlType * _ctrl = nullptr;
  Entry * _entries = nullptr;
  KeyType * _keys = nullptr;
  ValueType * _values = nullptr;
};

template <size_t SIZE>
class Key {
public:
  template <typename Type>
  Type * data() noexcept {
    static_assert(sizeof(Type) == SIZE);
    return reinterpret_cast<Type *>(_data);
  }

  template <typename Type>
  const Type * data() const noexcept {
    static_assert(sizeof(Type) == SIZE);
    return reinterpret_cast<const Type *>(_data);
  }

  std::byte * raw() noexcept { return _data; }
  const std::byte * raw() const noexcept { return _data; }

  uint64_t hash() const noexcept {
    // FNV-1a hash
    uint64_t hashValue = 14695981039346656037ULL;
    for (size_t i = 0; i < SIZE; ++i) {
      hashValue ^= static_cast<uint8_t>(_data[i]);
      hashValue *= 1099511628211ULL;
    }
    return hashValue;
  }

  bool operator == (const Key & other) const noexcept {
    return std::memcmp(_data, other._data, SIZE) == 0;
  }

protected:
  alignas(8) std::byte _data[SIZE]{};
};

template <typename Type>
requires(
  (std::integral<std::remove_cv_t<Type>> && !std::same_as<std::remove_cv_t<Type>, bool>) ||
  std::is_pointer_v<std::remove_cv_t<Type>>
)
class IntegralKey {
public:
  using ValueType = std::remove_cv_t<Type>;

  constexpr IntegralKey() noexcept = default;
  constexpr explicit IntegralKey(Type value) noexcept : _value(value) {}

  [[nodiscard]] constexpr ValueType value() const noexcept { return _value; }

  [[nodiscard]] uint64_t hash() const noexcept {
    uint64_t value;
    if constexpr (std::is_pointer_v<ValueType>) {
      value = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(_value));
    } else {
      value = static_cast<uint64_t>(static_cast<std::make_unsigned_t<ValueType>>(_value));
    }
    return detail::hash64(value);
  }

  [[nodiscard]] constexpr bool operator == (const IntegralKey & other) const noexcept = default;

private:
  ValueType _value{};
};

}
