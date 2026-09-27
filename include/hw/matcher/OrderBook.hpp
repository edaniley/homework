#pragma once
#include <map>
#include <string>
#include <vector>
#include <limits>
#include <optional>
#include <cassert>
#include <functional>
#include <unordered_map>
#include <hw/matcher/Order.hpp>
#include <hw/matcher/PriceLevel.hpp>

namespace hw::matcher {

// Aggregated view of one price level
struct LevelInfo {
  Price    price;
  Quantity qty        = 0;
  size_t   orderCount = 0;
};

struct TopOfBook {
  std::optional<LevelInfo> bid;
  std::optional<LevelInfo> ask;
};

struct BookSnapshot {
  std::vector<LevelInfo> bids;   // best (highest) first
  std::vector<LevelInfo> asks;   // best (lowest) first
};

//
// Resting orders for a single market; price-time priority.
// - Price levels in ordered maps: bids descending, asks ascending, so begin() is the best level.
// - Order index (id -> level iterator) for O(1) lookup / cancel.
// The book holds no matching logic; the engine drives it. Not thread safe.
// Iteration order of the unordered index is never exposed, keeping outputs deterministic.
//
class OrderBook {
  using Bids = std::map<Price, PriceLevel, std::greater<Price>>;
  using Asks = std::map<Price, PriceLevel, std::less<Price>>;

  struct Locator {
    Side                 side;
    Price                price;
    PriceLevel::iterator it;
  };

  // invokes fn with the map for 'side'; bids and asks differ in type (comparator)
  template <typename Fn>
  decltype(auto) withSide(Side side, Fn && fn) {
    return side == Side::Buy ? fn(_bids) : fn(_asks);
  }

  template <typename Fn>
  decltype(auto) withSide(Side side, Fn && fn) const {
    return side == Side::Buy ? fn(_bids) : fn(_asks);
  }

public:
  explicit OrderBook(std::string symbol) : _symbol(std::move(symbol)) {}

  OrderBook(const OrderBook &) = delete;
  OrderBook & operator = (const OrderBook &) = delete;

  const std::string & symbol() const noexcept { return _symbol; }

  size_t orderCount()        const noexcept { return _index.size(); }
  bool   empty(Side side)    const noexcept { return withSide(side, [](auto & levels) { return levels.empty(); }); }
  bool   contains(OrderId id) const noexcept { return _index.contains(id); }

  const Order * find(OrderId id) const noexcept {
    auto it = _index.find(id);
    return it == _index.end() ? nullptr : &*it->second.it;
  }

  // rests a limit order at the back of its price level
  void add(const Order & order) {
    assert(order.type == OrderType::Limit && order.remaining() > 0 && !contains(order.id));
    withSide(order.side, [&](auto & levels) {
      auto [lvl, _] = levels.try_emplace(order.price, order.price);
      auto it = lvl->second.append(order);
      _index.emplace(order.id, Locator{order.side, order.price, it});
    });
  }

  // removes a resting order (cancel); returns it, or nullopt if not resting
  std::optional<Order> remove(OrderId id) {
    auto idx = _index.find(id);
    if (idx == _index.end()) return std::nullopt;
    const Locator loc = idx->second;
    _index.erase(idx);
    return withSide(loc.side, [&](auto & levels) {
      auto lvl = levels.find(loc.price);
      assert(lvl != levels.end());
      Order order = lvl->second.erase(loc.it);
      if (lvl->second.empty()) levels.erase(lvl);
      return std::optional<Order>(order);
    });
  }

  // oldest order at the best price on 'side', or nullptr if the side is empty
  const Order * bestOrder(Side side) const noexcept {
    return withSide(side, [](auto & levels) -> const Order * {
      return levels.empty() ? nullptr : &levels.begin()->second.front();
    });
  }

  // fills the best order on 'side'; removes it (and its level) once fully filled
  void fillBest(Side side, Quantity qty) {
    withSide(side, [&](auto & levels) {
      assert(!levels.empty());
      auto lvl = levels.begin();
      PriceLevel & level = lvl->second;
      auto it = level.begin();
      level.fill(it, qty);
      if (it->remaining() == 0) {
        _index.erase(it->id);
        level.erase(it);
        if (level.empty()) levels.erase(lvl);
      }
    });
  }

  std::optional<Price> bestPrice(Side side) const noexcept {
    return withSide(side, [](auto & levels) -> std::optional<Price> {
      if (levels.empty()) return std::nullopt;
      return levels.begin()->first;
    });
  }

  TopOfBook top() const {
    return TopOfBook{ bestLevel(Side::Buy), bestLevel(Side::Sell) };
  }

  BookSnapshot depth(size_t maxLevels = std::numeric_limits<size_t>::max()) const {
    return BookSnapshot{ levels(Side::Buy, maxLevels), levels(Side::Sell, maxLevels) };
  }

private:
  static LevelInfo info(const PriceLevel & level) noexcept {
    return LevelInfo{ level.price(), level.totalQty(), level.orderCount() };
  }

  std::optional<LevelInfo> bestLevel(Side side) const {
    return withSide(side, [](auto & levels) -> std::optional<LevelInfo> {
      if (levels.empty()) return std::nullopt;
      return info(levels.begin()->second);
    });
  }

  std::vector<LevelInfo> levels(Side side, size_t maxLevels) const {
    return withSide(side, [&](auto & levels) {
      std::vector<LevelInfo> result;
      for (auto & [_, level] : levels) {
        if (result.size() >= maxLevels) break;
        result.push_back(info(level));
      }
      return result;
    });
  }

  std::string                          _symbol;
  Bids                                 _bids;
  Asks                                 _asks;
  std::unordered_map<OrderId, Locator> _index;
};

}
