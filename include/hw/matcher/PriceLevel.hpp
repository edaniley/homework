#pragma once
#include <list>
#include <cassert>
#include <hw/matcher/Order.hpp>

namespace hw::matcher {

//
// FIFO queue of resting orders at a single price.
// std::list gives stable iterators, so the book can index orders for O(1) cancel.
//
class PriceLevel {
public:
  using Queue          = std::list<Order>;
  using iterator       = Queue::iterator;
  using const_iterator = Queue::const_iterator;

  explicit PriceLevel(Price price) : _price(price) {}

  Price    price()      const noexcept { return _price; }
  Quantity totalQty()   const noexcept { return _totalQty; }
  size_t   orderCount() const noexcept { return _orders.size(); }
  bool     empty()      const noexcept { return _orders.empty(); }

  Order &       front()       noexcept { assert(!empty()); return _orders.front(); }
  const Order & front() const noexcept { assert(!empty()); return _orders.front(); }

  // appends at the back of the queue (lowest time priority at this price)
  iterator append(const Order & order) {
    assert(order.price == _price && order.remaining() > 0);
    _totalQty += order.remaining();
    return _orders.insert(_orders.end(), order);
  }

  // partial or full fill of a resting order; priority is preserved
  void fill(iterator it, Quantity qty) noexcept {
    it->fill(qty);
    _totalQty -= qty;
  }

  // removes order from the queue; returns the removed order by value
  Order erase(iterator it) {
    Order order = *it;
    _totalQty -= order.remaining();
    _orders.erase(it);
    return order;
  }

  iterator       begin()       noexcept { return _orders.begin(); }
  iterator       end()         noexcept { return _orders.end(); }
  const_iterator begin() const noexcept { return _orders.begin(); }
  const_iterator end()   const noexcept { return _orders.end(); }

private:
  Price    _price;
  Quantity _totalQty = 0;
  Queue    _orders;
};

}
