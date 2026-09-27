#pragma once
#include <cassert>
#include <hw/matcher/Types.hpp>

namespace hw::matcher {

//
// Order state as tracked by the engine. Plain value type; no heap members.
//
struct Order {
  OrderId     id      = 0;
  AccountId   account = 0;
  Side        side    = Side::Buy;
  OrderType   type    = OrderType::Limit;
  TimeInForce tif     = TimeInForce::GTC;
  Price       price;                        // meaningless for market orders
  Quantity    size    = 0;                  // original size
  Quantity    filled  = 0;                  // cumulative filled quantity
  OrderStatus status  = OrderStatus::New;
  SeqNo       seqno   = 0;                  // assigned on acceptance; time priority

  Quantity remaining() const noexcept { return size - filled; }
  bool isBuy()    const noexcept { return side == Side::Buy; }
  bool isMarket() const noexcept { return type == OrderType::Market; }
  bool isOpen()   const noexcept {
    return status == OrderStatus::New || status == OrderStatus::PartiallyFilled;
  }

  // true if this order is willing to trade against a resting order at 'bookPrice'
  bool crosses(Price bookPrice) const noexcept {
    if (isMarket()) return true;
    return isBuy() ? price >= bookPrice : price <= bookPrice;
  }

  void fill(Quantity qty) noexcept {
    assert(qty > 0 && qty <= remaining());
    filled += qty;
    status = remaining() == 0 ? OrderStatus::Filled : OrderStatus::PartiallyFilled;
  }

  void cancel() noexcept { status = OrderStatus::Canceled; }

  friend bool operator == (const Order &, const Order &) = default;
};

}
