#include <boost/test/unit_test.hpp>
#include <hw/matcher/OrderBook.hpp>
#include "TestHelpers.hpp"

using namespace hw::matcher;

namespace {

Order resting(OrderId id, Side side, Price price, Quantity size, AccountId account = 1) {
  Order o;
  o.id = id;
  o.account = account;
  o.side = side;
  o.price = price;
  o.size = size;
  o.seqno = id;
  return o;
}

}

BOOST_AUTO_TEST_SUITE(OrderTests)

BOOST_AUTO_TEST_CASE(FillUpdatesStatus) {
  Order o = resting(1, Side::Buy, Price(100), 10);
  BOOST_CHECK(o.isOpen());
  BOOST_CHECK_EQUAL(o.remaining(), 10);
  o.fill(4);
  BOOST_CHECK_EQUAL(o.status, OrderStatus::PartiallyFilled);
  BOOST_CHECK_EQUAL(o.remaining(), 6);
  o.fill(6);
  BOOST_CHECK_EQUAL(o.status, OrderStatus::Filled);
  BOOST_CHECK(!o.isOpen());
}

BOOST_AUTO_TEST_CASE(Crosses) {
  Order buy = resting(1, Side::Buy, Price(100), 1);
  BOOST_CHECK(buy.crosses(Price(99)));
  BOOST_CHECK(buy.crosses(Price(100)));
  BOOST_CHECK(buy.crosses(Price(10000, 2)));              // 100.00 == 100
  BOOST_CHECK(!buy.crosses(Price(10001, 2)));
  Order sell = resting(2, Side::Sell, Price(100), 1);
  BOOST_CHECK(sell.crosses(Price(101)));
  BOOST_CHECK(sell.crosses(Price(100)));
  BOOST_CHECK(!sell.crosses(Price(9999, 2)));
  Order mkt = resting(3, Side::Buy, Price(), 1);
  mkt.type = OrderType::Market;
  BOOST_CHECK(mkt.crosses(Price(1000000)));              // market crosses any price
}

BOOST_AUTO_TEST_CASE(Cancel) {
  Order o = resting(1, Side::Sell, Price(100), 5);
  o.fill(2);
  o.cancel();
  BOOST_CHECK_EQUAL(o.status, OrderStatus::Canceled);
  BOOST_CHECK(!o.isOpen());
  BOOST_CHECK_EQUAL(o.filled, 2);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(PriceLevelTests)

BOOST_AUTO_TEST_CASE(FifoAndTotals) {
  PriceLevel level(Price(100));
  BOOST_CHECK(level.empty());
  auto a = level.append(resting(1, Side::Buy, Price(100), 5));
  level.append(resting(2, Side::Buy, Price(100), 3));
  level.append(resting(3, Side::Buy, Price(10000, 2), 2));   // same price, other scale
  BOOST_CHECK_EQUAL(level.orderCount(), 3u);
  BOOST_CHECK_EQUAL(level.totalQty(), 10);
  BOOST_CHECK_EQUAL(level.front().id, 1u);

  level.fill(a, 2);                                            // partial: keeps priority
  BOOST_CHECK_EQUAL(level.totalQty(), 8);
  BOOST_CHECK_EQUAL(level.front().id, 1u);
  BOOST_CHECK_EQUAL(level.front().remaining(), 3);

  Order removed = level.erase(a);
  BOOST_CHECK_EQUAL(removed.id, 1u);
  BOOST_CHECK_EQUAL(removed.filled, 2);
  BOOST_CHECK_EQUAL(level.totalQty(), 5);                    // only remaining qty was subtracted
  BOOST_CHECK_EQUAL(level.front().id, 2u);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(OrderBookTests)

BOOST_AUTO_TEST_CASE(EmptyBook) {
  OrderBook book("BTC");
  BOOST_CHECK_EQUAL(book.symbol(), "BTC");
  BOOST_CHECK_EQUAL(book.orderCount(), 0u);
  BOOST_CHECK(book.empty(Side::Buy) && book.empty(Side::Sell));
  BOOST_CHECK(!book.bestOrder(Side::Buy));
  BOOST_CHECK(!book.bestPrice(Side::Sell));
  BOOST_CHECK(!book.top().bid && !book.top().ask);
  BOOST_CHECK(book.depth().bids.empty() && book.depth().asks.empty());
  BOOST_CHECK(!book.remove(1));
  BOOST_CHECK(!book.find(1));
}

BOOST_AUTO_TEST_CASE(BidsSortedDescendingAsksAscending) {
  OrderBook book("BTC");
  book.add(resting(1, Side::Buy, Price(99), 1));
  book.add(resting(2, Side::Buy, Price(101), 2));
  book.add(resting(3, Side::Buy, Price(100), 3));
  book.add(resting(4, Side::Sell, Price(105), 4));
  book.add(resting(5, Side::Sell, Price(103), 5));
  book.add(resting(6, Side::Sell, Price(104), 6));
  auto d = book.depth();
  BOOST_REQUIRE_EQUAL(d.bids.size(), 3u);
  BOOST_REQUIRE_EQUAL(d.asks.size(), 3u);
  BOOST_CHECK_EQUAL(d.bids[0].price, Price(101));
  BOOST_CHECK_EQUAL(d.bids[1].price, Price(100));
  BOOST_CHECK_EQUAL(d.bids[2].price, Price(99));
  BOOST_CHECK_EQUAL(d.asks[0].price, Price(103));
  BOOST_CHECK_EQUAL(d.asks[1].price, Price(104));
  BOOST_CHECK_EQUAL(d.asks[2].price, Price(105));
  BOOST_CHECK_EQUAL(*book.bestPrice(Side::Buy), Price(101));
  BOOST_CHECK_EQUAL(*book.bestPrice(Side::Sell), Price(103));
  BOOST_CHECK_EQUAL(book.bestOrder(Side::Buy)->id, 2u);
  BOOST_CHECK_EQUAL(book.bestOrder(Side::Sell)->id, 5u);

  auto limited = book.depth(2);
  BOOST_CHECK_EQUAL(limited.bids.size(), 2u);
  BOOST_CHECK_EQUAL(limited.asks.size(), 2u);
  BOOST_CHECK(book.depth(0).bids.empty());
}

BOOST_AUTO_TEST_CASE(LevelAggregation) {
  OrderBook book("BTC");
  book.add(resting(1, Side::Buy, Price(1001, 1), 5));
  book.add(resting(2, Side::Buy, Price(10010, 2), 3));      // same level as #1
  auto top = book.top();
  BOOST_REQUIRE(top.bid);
  BOOST_CHECK_EQUAL(top.bid->qty, 8);
  BOOST_CHECK_EQUAL(top.bid->orderCount, 2u);
  BOOST_CHECK(!top.ask);
  BOOST_CHECK_EQUAL(book.depth().bids.size(), 1u);
}

BOOST_AUTO_TEST_CASE(FillBestPartialThenFull) {
  OrderBook book("BTC");
  book.add(resting(1, Side::Sell, Price(100), 5));
  book.add(resting(2, Side::Sell, Price(100), 5));
  book.add(resting(3, Side::Sell, Price(101), 5));
  book.fillBest(Side::Sell, 2);
  BOOST_CHECK_EQUAL(book.bestOrder(Side::Sell)->id, 1u);     // partial fill keeps priority
  BOOST_CHECK_EQUAL(book.find(1)->remaining(), 3);
  BOOST_CHECK_EQUAL(book.top().ask->qty, 8);
  book.fillBest(Side::Sell, 3);
  BOOST_CHECK(!book.contains(1));
  BOOST_CHECK_EQUAL(book.bestOrder(Side::Sell)->id, 2u);
  book.fillBest(Side::Sell, 5);                              // level 100 emptied
  BOOST_CHECK_EQUAL(*book.bestPrice(Side::Sell), Price(101));
  BOOST_CHECK_EQUAL(book.orderCount(), 1u);
}

BOOST_AUTO_TEST_CASE(RemoveFromMiddleAndLastOfLevel) {
  OrderBook book("BTC");
  book.add(resting(1, Side::Buy, Price(100), 1));
  book.add(resting(2, Side::Buy, Price(100), 2));
  book.add(resting(3, Side::Buy, Price(100), 3));
  book.add(resting(4, Side::Buy, Price(99), 4));
  auto r = book.remove(2);
  BOOST_REQUIRE(r);
  BOOST_CHECK_EQUAL(r->id, 2u);
  BOOST_CHECK_EQUAL(book.top().bid->qty, 4);
  BOOST_CHECK_EQUAL(book.top().bid->orderCount, 2u);
  BOOST_CHECK(!book.remove(2));                              // already removed
  book.remove(1);
  book.remove(3);
  BOOST_CHECK_EQUAL(*book.bestPrice(Side::Buy), Price(99)); // empty level erased
  BOOST_CHECK_EQUAL(book.depth().bids.size(), 1u);
}

BOOST_AUTO_TEST_CASE(FindReturnsCurrentState) {
  OrderBook book("BTC");
  book.add(resting(7, Side::Sell, Price(100), 10));
  book.fillBest(Side::Sell, 4);
  const Order * o = book.find(7);
  BOOST_REQUIRE(o);
  BOOST_CHECK_EQUAL(o->filled, 4);
  BOOST_CHECK_EQUAL(o->status, OrderStatus::PartiallyFilled);
}

BOOST_AUTO_TEST_SUITE_END()
