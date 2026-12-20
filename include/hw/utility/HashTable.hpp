#pragma once

#include <bit>
#include <cstdint>
#include <cstddef>
#include <functional>
#include <stdexcept>
#include <utility>
#include <iostream>

#include <hw/utility/ThreadSafetyPolicy.hpp>
#include <hw/utility/Spinlock.hpp>
#include <hw/utility/DList.hpp>
#include <hw/type/TypeInfo.hpp>

namespace hw::utility {

// fixed-bucket intrusive hash table
//
// node requirements:
//   struct Node {
//       KeyType key;
//       DListHook<Node> bucketHook;
//       ...
//   };
//
// example:
//   using Table = HashTable<
//       Counter,
//       KeyType,
//       &Counter::key,
//       &Counter::bucketHook,
//       ThreadSafetyPolicy::Multi,
//       KeyHasher<KEY_SIZE>,
//       std::equal_to<KeyType>
//   >;

struct NoLock {
  inline void lock() noexcept {}
  inline void unlock() noexcept {}
};

template <
  type::NameTag Name,
  typename ValueType,
  typename KeyType,
  KeyType ValueType::* KeyMember,
  DListHook<ValueType> ValueType::* HookMember,
  ThreadSafetyPolicy ThreadSafety = ThreadSafetyPolicy::Multi,
  typename Hasher = std::hash<KeyType>,
  typename Equal = std::equal_to<KeyType>
>
class HashTable {
public:
  using LockType = std::conditional_t<ThreadSafety == ThreadSafetyPolicy::Multi, Spinlock, NoLock >;

struct Bucket {
    mutable LockType lock;
    DList<ValueType, HookMember> list;
  };

  static size_t bucketcnt(size_t requested) noexcept {
    return std::bit_ceil(requested ? requested : size_t{1});
  }

  HashTable(Bucket * buckets, size_t bucketCount, Hasher hasher = Hasher{}, Equal equal = Equal{})
    : _buckets(buckets),
      _bucketCount(bucketCount),
      _bucketMask(bucketCount ? (bucketCount - 1) : 0),
      _hasher(std::move(hasher)),
      _equal(std::move(equal))
  {
    // std::cout << "HashTable:" << Name << " KeyType:" << type::TypeName<KeyType>()
    //           << " Hasher:" << type::TypeName<Hasher>() << std::endl;
    if (!_buckets) {
      throw std::invalid_argument("HashTable: buckets pointer must not be null");
    }
    if (_bucketCount == 0 || !std::has_single_bit(_bucketCount)) {
      throw std::invalid_argument("HashTable: bucketCount must be power-of-two and non-zero");
    }
  }
  ~HashTable() = default;

  HashTable(const HashTable &) = delete;
  HashTable & operator = (const HashTable &) = delete;

  [[nodiscard]] size_t bucketCount() const noexcept {
    return _bucketCount;
  }

  [[nodiscard]] size_t indexOf(const KeyType & key) const noexcept {
    return static_cast<size_t>(_hasher(key)) & _bucketMask;
  }

  // finds node by key; returns nullptr if not found.
  ValueType * find(const KeyType & key) noexcept {
    Bucket & bucket = _buckets[indexOf(key)];
    BucketGuard guard(bucket);
    return findInBucket(bucket, key);
  }

  const ValueType * find(const KeyType & key) const noexcept {
    const Bucket & bucket = _buckets[indexOf(key)];
    BucketGuard guard(bucket);
    return findInBucket(bucket, key);
  }

  // adds node if key is not already present.
  // returns true if inserted, false if duplicate key exists.
  //
  bool add(ValueType & node) noexcept {
    const KeyType & key = node.*KeyMember;
    Bucket & bucket = _buckets[indexOf(key)];
    BucketGuard guard(bucket);

    if (findInBucket(bucket, key)) {
      return false;
    }

    bucket.list.pushFront(node);
    return true;
  }

  // returns existing node, or newly inserted node, or nullptr if creator failed.
  // creator/initializer executed under bucket lock
  //
  // Creator:
  //   ValueType * creator();
  //
  // Initializer:
  //   void initializer(ValueType & node);
  //
  template <typename Creator, typename Initializer>
  ValueType * getOrAdd(const KeyType & key, Creator && creator, Initializer && initializer) {
    Bucket & bucket = _buckets[indexOf(key)];
    BucketGuard guard(bucket);

    if (ValueType * existing = findInBucket(bucket, key)) {
      return existing;
    }

    ValueType * fresh = creator();
    if (!fresh) {
      return nullptr;
    }

    initializer(*fresh);
    bucket.list.pushFront(*fresh);
    return fresh;
  }

  template <typename Creator>
  ValueType * getOrAdd(const KeyType & key, Creator && creator) {
    return getOrAdd(
      key,
      std::forward<Creator>(creator),
      [&](ValueType & node) {
        node.*KeyMember = key;
      }
    );
  }

  ValueType * remove(const KeyType & key) noexcept {
    Bucket & bucket = _buckets[indexOf(key)];
    BucketGuard guard(bucket);

    ValueType * node = findInBucket(bucket, key);
    if (!node) {
      return nullptr;
    }

    bucket.list.erase(*node);
    return node;
  }

  void removeNode(ValueType & node) noexcept {
    const KeyType & key = node.*KeyMember;
    Bucket & bucket = _buckets[indexOf(key)];
    BucketGuard guard(bucket);
    bucket.list.erase(node);
  }

  // executes user code under the appropriate bucket lock.
  template <typename Fn>
  decltype(auto) executeWithBucket(const KeyType & key, Fn && fn) {
    Bucket & bucket = _buckets[indexOf(key)];
    BucketGuard guard(bucket);
    return fn(bucket);
  }

  // executes user code under the appropriate bucket lock with an existing node.
  // callback receives:
  //   ValueType * node   // nullptr if key not found
  //
  template <typename Fn>
  decltype(auto) executeWithNode(const KeyType & key, Fn && fn) {
    Bucket & bucket = _buckets[indexOf(key)];
    BucketGuard guard(bucket);
    return fn(findInBucket(bucket, key));
  }

  // executes user code under the appropriate bucket lock with existing node,
  // or create/insert new one if missing.
  //
  // callback receives:
  //   ValueType * node
  //
  // node is:
  //   existing node if already present
  //   newly created+inserted node if creator succeeded
  //   nullptr if creator failed
  //
  template <typename Creator, typename Initializer, typename Fn>
  decltype(auto) executeWithNode(const KeyType & key, Creator && creator, Initializer && initializer, Fn && fn) {
    Bucket & bucket = _buckets[indexOf(key)];
    BucketGuard guard(bucket);

    ValueType * node = findInBucket(bucket, key);
    if (!node) {
      node = creator();
      if (node) {
        initializer(*node);
        bucket.list.pushFront(*node);
      }
    }

    return fn(node);
  }

  template <typename Creator, typename Fn>
  decltype(auto) executeWithNode(const KeyType & key, Creator && creator, Fn && fn) {
    return executeWithNode(
      key,
      std::forward<Creator>(creator),
      [&](ValueType & node) {
        node.*KeyMember = key;
      },
      std::forward<Fn>(fn)
    );
  }

  Bucket * buckets() noexcept { return _buckets; }
  const Bucket * buckets() const noexcept { return _buckets; }

private:
  class BucketGuard {
  public:
    explicit BucketGuard(Bucket & bucket) noexcept : _bucket(bucket) {
      if constexpr (ThreadSafety == ThreadSafetyPolicy::Multi) {
        _bucket.lock.lock();
      }
    }

    explicit BucketGuard(const Bucket & bucket) noexcept : _bucket(const_cast<Bucket &>(bucket)) {
      if constexpr (ThreadSafety == ThreadSafetyPolicy::Multi) {
        _bucket.lock.lock();
      }
    }

    ~BucketGuard() noexcept {
      if constexpr (ThreadSafety == ThreadSafetyPolicy::Multi) {
        _bucket.lock.unlock();
      }
    }

    BucketGuard(const BucketGuard &) = delete;
    BucketGuard & operator = (const BucketGuard &) = delete;
    BucketGuard(BucketGuard&&) = delete;
    BucketGuard& operator=(BucketGuard&&) = delete;

  private:
    Bucket & _bucket;
  };

  static DListHook<ValueType> & hook(ValueType & node) noexcept {
    return node.*HookMember;
  }

  static const DListHook<ValueType> & hook(const ValueType & node) noexcept {
    return node.*HookMember;
  }

  ValueType * findInBucket(Bucket & bucket, const KeyType & key) noexcept {
    for (ValueType * node = bucket.list.front(); node != nullptr; node = hook(*node).next) {
      if (_equal(node->*KeyMember, key)) {
        return node;
      }
    }
    return nullptr;
  }

  const ValueType * findInBucket(const Bucket & bucket, const KeyType & key) const noexcept {
    for (const ValueType * node = bucket.list.front(); node != nullptr; node = hook(*node).next) {
      if (_equal(node->*KeyMember, key)) {
        return node;
      }
  }
    return nullptr;
  }

private:
  Bucket * _buckets = nullptr;
  size_t   _bucketCount = 0;
  size_t   _bucketMask = 0;
  Hasher   _hasher;
  Equal    _equal;
};

}
