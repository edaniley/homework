#include <boost/test/unit_test.hpp>

#include <array>
#include <vector>
#include <algorithm>
#include <cstddef>

#include <hw/utility/DList.hpp>

using hw::utility::DListHook;
using hw::utility::DList;

// -----------------------------------------------------------------------------
// Node type with TWO hooks (two intrusive lists simultaneously):
// - bucketHook: hash table bucket chain
// - wheelHook : timer wheel spoke list
// -----------------------------------------------------------------------------
namespace dlist_test {

struct Counter {
    int id{-1};

    DListHook<Counter> bucketHook;
    DListHook<Counter> wheelHook;

    explicit Counter(int v = -1) : id(v) { }

    // Intrusive nodes must have stable address: forbid moves/copies.
    Counter(const Counter&) = delete;
    Counter& operator=(const Counter&) = delete;
    Counter(Counter&&) = delete;
    Counter& operator=(Counter&&) = delete;
};

}

// Lists specialized by hook member pointer
using namespace dlist_test;
using BucketList = DList<Counter, &Counter::bucketHook>;
using SpokeList  = DList<Counter, &Counter::wheelHook>;

// -----------------------------------------------------------------------------
// Test-only helpers (no iterators in DList by design):
// Walk list forward/backward by following chosen hook's next/prev pointers.
// -----------------------------------------------------------------------------
template <DListHook<Counter> Counter::* HookMember>
static std::vector<int> snapshot_forward(const DList<Counter, HookMember>& list) {
    std::vector<int> out;
    for (Counter* n = list.front(); n != nullptr; n = (n->*HookMember).next) {
        out.push_back(n->id);
    }
    return out;
}

template <DListHook<Counter> Counter::* HookMember>
static std::vector<int> snapshot_backward(const DList<Counter, HookMember>& list) {
    std::vector<int> out;
    for (Counter* n = list.back(); n != nullptr; n = (n->*HookMember).prev) {
        out.push_back(n->id);
    }
    return out;
}

static void expect_vec_eq(const std::vector<int>& got, std::initializer_list<int> exp) {
    BOOST_TEST(got.size() == exp.size());
    BOOST_TEST(std::equal(got.begin(), got.end(), exp.begin(), exp.end()));
}

// -----------------------------------------------------------------------------
// Core edge cases for a single list
// -----------------------------------------------------------------------------
BOOST_AUTO_TEST_SUITE(DListTestSuite)

BOOST_AUTO_TEST_CASE(Empty_List_Basics)
{
    BucketList list;

    BOOST_TEST(list.empty() == true);
    BOOST_TEST(list.front() == nullptr);
    BOOST_TEST(list.back() == nullptr);

    // popping from empty
    BOOST_TEST(list.pop_front() == nullptr);
    BOOST_TEST(list.pop_back() == nullptr);

    // move on empty returns empty
    BucketList local = list.move();
    BOOST_TEST(local.empty() == true);
    BOOST_TEST(list.empty() == true);
}

BOOST_AUTO_TEST_CASE(PushBack_Singleton_Erase_Singleton)
{
    BucketList list;
    Counter a{1};

    list.pushBack(a); // using ref overload
    BOOST_TEST(list.empty() == false);
    BOOST_TEST(list.front() == &a);
    BOOST_TEST(list.back() == &a);

    // singleton links must be null
    BOOST_TEST(a.bucketHook.prev == nullptr);
    BOOST_TEST(a.bucketHook.next == nullptr);

    list.erase(a);
    BOOST_TEST(list.empty() == true);
    BOOST_TEST(list.front() == nullptr);
    BOOST_TEST(list.back() == nullptr);

    // erased node links cleared
    BOOST_TEST(a.bucketHook.prev == nullptr);
    BOOST_TEST(a.bucketHook.next == nullptr);
}

BOOST_AUTO_TEST_CASE(PushFront_And_Order)
{
    BucketList list;
    Counter a{1}, b{2}, c{3};

    list.pushFront(a); // [1]
    list.pushFront(b); // [2,1]
    list.pushFront(c); // [3,2,1]

    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(list), {3,2,1});
    expect_vec_eq(snapshot_backward<&Counter::bucketHook>(list), {1,2,3});

    BOOST_TEST(list.front()->id == 3);
    BOOST_TEST(list.back()->id == 1);
}

BOOST_AUTO_TEST_CASE(Erase_Head_Middle_Tail)
{
    BucketList list;
    Counter a{1}, b{2}, c{3}, d{4};

    // [1,2,3,4]
    list.pushBack(a);
    list.pushBack(b);
    list.pushBack(c);
    list.pushBack(d);

    // erase head -> [2,3,4]
    list.erase(a);
    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(list), {2,3,4});
    BOOST_TEST(list.front() == &b);
    BOOST_TEST(b.bucketHook.prev == nullptr);

    // erase middle (c) -> [2,4]
    list.erase(c);
    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(list), {2,4});
    BOOST_TEST(b.bucketHook.next == &d);
    BOOST_TEST(d.bucketHook.prev == &b);

    // erase tail (d) -> [2]
    list.erase(d);
    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(list), {2});
    BOOST_TEST(list.front() == &b);
    BOOST_TEST(list.back() == &b);

    // erase last remaining -> []
    list.erase(b);
    BOOST_TEST(list.empty() == true);
}

BOOST_AUTO_TEST_CASE(PopFront_PopBack_Semantics)
{
    BucketList list;
    Counter a{1}, b{2}, c{3};

    // [1,2,3]
    list.pushBack(a);
    list.pushBack(b);
    list.pushBack(c);

    Counter* p1 = list.pop_front(); // 1, list [2,3]
    BOOST_TEST(p1 == &a);
    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(list), {2,3});

    Counter* p2 = list.pop_back(); // 3, list [2]
    BOOST_TEST(p2 == &c);
    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(list), {2});

    Counter* p3 = list.pop_back(); // 2, list []
    BOOST_TEST(p3 == &b);
    BOOST_TEST(list.empty() == true);

    // popped nodes must have cleared links
    BOOST_TEST(a.bucketHook.prev == nullptr);
    BOOST_TEST(a.bucketHook.next == nullptr);
    BOOST_TEST(b.bucketHook.prev == nullptr);
    BOOST_TEST(b.bucketHook.next == nullptr);
    BOOST_TEST(c.bucketHook.prev == nullptr);
    BOOST_TEST(c.bucketHook.next == nullptr);
}

BOOST_AUTO_TEST_CASE(TakeAll_Detaches_In_O1)
{
    BucketList list;
    Counter a{1}, b{2}, c{3};

    list.pushBack(a);
    list.pushBack(b);
    list.pushBack(c);

    BucketList local = list.move();

    BOOST_TEST(list.empty() == true);
    BOOST_TEST(local.empty() == false);

    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(local), {1,2,3});
    expect_vec_eq(snapshot_backward<&Counter::bucketHook>(local), {3,2,1});

    // nodes are still linked within 'local'
    BOOST_TEST(a.bucketHook.next == &b);
    BOOST_TEST(b.bucketHook.prev == &a);
    BOOST_TEST(b.bucketHook.next == &c);
    BOOST_TEST(c.bucketHook.prev == &b);
}

BOOST_AUTO_TEST_CASE(SpliceAllTo_Appends_Source_Into_Destination)
{
    BucketList src;
    BucketList dst;

    Counter a{1}, b{2}, c{3}, d{4};

    // src: [1,2]
    src.pushBack(a);
    src.pushBack(b);

    // dst: [3,4]
    dst.pushBack(c);
    dst.pushBack(d);

    src.moveTo(dst);

    BOOST_TEST(src.empty() == true);
    BOOST_TEST(dst.empty() == false);

    // dst should be [3,4,1,2]
    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(dst), {3,4,1,2});
    BOOST_TEST(dst.front() == &c);
    BOOST_TEST(dst.back() == &b);

    // boundary connectivity: d <-> a
    BOOST_TEST(d.bucketHook.next == &a);
    BOOST_TEST(a.bucketHook.prev == &d);
}

BOOST_AUTO_TEST_CASE(SpliceAllTo_Into_Empty_Destination)
{
    BucketList src;
    BucketList dst;

    Counter a{1}, b{2};
    src.pushBack(a);
    src.pushBack(b);

    src.moveTo(dst);

    BOOST_TEST(src.empty() == true);
    BOOST_TEST(dst.empty() == false);

    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(dst), {1,2});
    BOOST_TEST(dst.front() == &a);
    BOOST_TEST(dst.back() == &b);
}

BOOST_AUTO_TEST_CASE(Clear_Unlinks_All_Nodes)
{
    BucketList list;
    Counter a{1}, b{2}, c{3};

    list.pushBack(a);
    list.pushBack(b);
    list.pushBack(c);

    list.clear();
    BOOST_TEST(list.empty() == true);

    BOOST_TEST(a.bucketHook.prev == nullptr);
    BOOST_TEST(a.bucketHook.next == nullptr);
    BOOST_TEST(b.bucketHook.prev == nullptr);
    BOOST_TEST(b.bucketHook.next == nullptr);
    BOOST_TEST(c.bucketHook.prev == nullptr);
    BOOST_TEST(c.bucketHook.next == nullptr);
}

// -----------------------------------------------------------------------------
// Two intrusive lists on the SAME node type
// - Bucket list and spoke list are independent
// - Modifying one must not corrupt the other's hook pointers
// -----------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(Two_Lists_Same_NodeType_Are_Independent)
{
    BucketList bucket;
    SpokeList spoke;

    std::array<Counter, 5> nodes = { Counter{10}, Counter{11}, Counter{12}, Counter{13}, Counter{14} };

    // Put all nodes in bucket list: [10,11,12,13,14]
    for (auto& n : nodes) bucket.pushBack(n);

    // Put subset in spoke list: [10,12,14]
    spoke.pushBack(nodes[0]);
    spoke.pushBack(nodes[2]);
    spoke.pushBack(nodes[4]);

    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(bucket), {10,11,12,13,14});
    expect_vec_eq(snapshot_forward<&Counter::wheelHook>(spoke), {10,12,14});

    // Remove node 12 from SPOKE list only
    spoke.erase(nodes[2]);

    // Spoke becomes [10,14]
    expect_vec_eq(snapshot_forward<&Counter::wheelHook>(spoke), {10,14});

    // Bucket must remain unchanged
    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(bucket), {10,11,12,13,14});

    // Check bucket linkage for node 12 is intact
    BOOST_TEST(nodes[2].bucketHook.prev == &nodes[1]);
    BOOST_TEST(nodes[2].bucketHook.next == &nodes[3]);

    // Check wheel linkage for node 12 was cleared
    BOOST_TEST(nodes[2].wheelHook.prev == nullptr);
    BOOST_TEST(nodes[2].wheelHook.next == nullptr);

    // Now erase node 11 from BUCKET list only
    bucket.erase(nodes[1]);

    // Bucket becomes [10,12,13,14]
    expect_vec_eq(snapshot_forward<&Counter::bucketHook>(bucket), {10,12,13,14});

    // Spoke remains [10,14]
    expect_vec_eq(snapshot_forward<&Counter::wheelHook>(spoke), {10,14});

    // Verify spoke connectivity: 10 <-> 14
    BOOST_TEST(nodes[0].wheelHook.next == &nodes[4]);
    BOOST_TEST(nodes[4].wheelHook.prev == &nodes[0]);
}

BOOST_AUTO_TEST_CASE(TimerWheel_Spokes_Detach_And_Process_With_PopFront)
{
    // This models timer-wheel cleanup:
    // - Under spoke lock: detach list in O(1) using move()
    // - Outside lock: process nodes by pop_front()
    SpokeList spoke;

    std::array<Counter, 4> nodes = { Counter{1}, Counter{2}, Counter{3}, Counter{4} };

    spoke.pushBack(nodes[0]);
    spoke.pushBack(nodes[1]);
    spoke.pushBack(nodes[2]);
    spoke.pushBack(nodes[3]);

    // Detach O(1)
    SpokeList local = spoke.move();

    BOOST_TEST(spoke.empty() == true);
    expect_vec_eq(snapshot_forward<&Counter::wheelHook>(local), {1,2,3,4});

    std::vector<int> processed;
    while (!local.empty()) {
        Counter* n = local.pop_front();
        processed.push_back(n->id);

        // popped nodes should have wheel links cleared
        BOOST_TEST(n->wheelHook.prev == nullptr);
        BOOST_TEST(n->wheelHook.next == nullptr);
    }

    expect_vec_eq(processed, {1,2,3,4});
    BOOST_TEST(local.empty() == true);
}

BOOST_AUTO_TEST_SUITE_END()