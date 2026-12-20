#pragma once

#include <cassert>
#include <cstddef>
#include <utility>

namespace hw::utility {

// simple not thread-safe intrusive doubly linked list
// example:
//
//   struct Counter {
//       ...
//       DListHook<Counter> bucketHook; // for hash table bucket chain
//       DListHook<Counter> wheelHook;  // for timer wheel spoke list
//       ...
//   };
//   using BucketList = DList<Counter, &Counter::bucketHook>;
//   using SpokeList  = DList<Counter, &Counter::wheelHook>;

template <typename Type>
struct DListHook {
  Type * prev = nullptr;
  Type * next = nullptr;

  DListHook() = default;
  DListHook(const DListHook &) = delete;
  DListHook & operator = (const DListHook &) = delete;
  DListHook(DListHook &&) = delete;
  DListHook & operator = (DListHook &&) = delete;
};

template <typename Type, DListHook<Type> Type::* HookMember>
class DList {
public:
  using ValueType = Type;
  using HookType = DListHook<Type>;

  DList() = default;
  DList(const DList &) = delete;
  DList& operator = (const DList&) = delete;
  DList(DList && other) noexcept { *this = std::move(other); }

  DList & operator = (DList&& other) noexcept {
    if (this != &other) {
      _head = other._head;
      _tail = other._tail;
      other._head = nullptr;
      other._tail = nullptr;
    }
    return *this;
  }

  [[nodiscard]] bool empty() const noexcept { return _head == nullptr; }
  [[nodiscard]] Type * front() const noexcept { return _head; }
  [[nodiscard]] Type * back() const noexcept { return _tail; }

  void pushBack(Type * node) noexcept {
    assert(node != nullptr);
    link(_tail, node, nullptr);
}

  void pushBack(Type & node) noexcept { pushBack(&node); }

  void pushFront(Type * node) noexcept {
    assert(node != nullptr);
    link(nullptr, node, _head);
  }

  void pushFront(Type& node) noexcept { pushFront(&node); }

  void erase(Type * node) noexcept {
    assert(node != nullptr);

    Type * const prevNode = hook(*node).prev;
    Type * const nextNode = hook(*node).next;

    if (prevNode) {
      hook(*prevNode).next = nextNode;
    }
    else {
      _head = nextNode; // removing head
    }

    if (nextNode) {
      hook(*nextNode).prev = prevNode;
    }
    else {
      _tail = prevNode; // removing tail
    }

    hook(*node).prev = nullptr;
    hook(*node).next = nullptr;
  }

  void erase(Type & node) noexcept { erase(&node); }

  Type * pop_front() noexcept {
    Type * n = _head;
    if (!n) return nullptr;
    erase(n);
    return n;
  }

  Type * pop_back() noexcept {
    Type * n = _tail;
    if (!n) return nullptr;
    erase(n);
    return n;
  }

  [[nodiscard]] DList move() noexcept {
    DList out;
    out._head = _head;
    out._tail = _tail;
    _head = nullptr;
    _tail = nullptr;
    return out;
  }

  // append all nodes from *this to dst
  // *this becomes empty.
  void moveTo(DList & dst) noexcept {
    if (empty()) return;

    if (dst.empty()) {
      dst._head = _head;
      dst._tail = _tail;
      _head = nullptr;
      _tail = nullptr;
      return;
    }

    hook(*dst._tail).next = _head;
    hook(*_head).prev = dst._tail;
    dst._tail = _tail;
    _head = nullptr;
    _tail = nullptr;
  }

  void clear() noexcept {
    Type * n = _head;
    while (n) {
      Type * next = hook(*n).next;
      hook(*n).prev = nullptr;
      hook(*n).next = nullptr;
      n = next;
    }
    _head = nullptr;
    _tail = nullptr;
  }

private:
  static HookType & hook(Type & node) noexcept {
    return node.*HookMember;
  }

  void link(Type *prevNode, Type * node, Type * nextNode) noexcept {
    hook(*node).prev = prevNode;
    hook(*node).next = nextNode;

    if (prevNode) {
      hook(*prevNode).next = node;
    }
    else {
      _head = node;
    }

    if (nextNode) {
      hook(*nextNode).prev = node;
    }
    else {
      _tail = node;
    }
  }

  Type * _head = nullptr;
  Type * _tail = nullptr;
};

}
