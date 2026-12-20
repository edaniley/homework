#include <iostream>
#include <fstream>
#include <mutex>
#include <condition_variable>
#include <chrono>

#include <hw/utility/Format.hpp>
#include <hw/utility/CPU.hpp>
#include <hw/assembly/Ether.hpp>
#include <hw/assembly/Assembly.hpp>

#define BOOST_TEST_MODULE Assembly
#include <boost/test/included/unit_test.hpp>

// define assembly: start
namespace hw::test::assembly::timer {

using namespace hw::type;
using namespace hw::assembly;
using namespace std::chrono;
// define message(s)

//
struct SetTimer {
    template <typename Rep, typename Period>
    SetTimer(duration<Rep, Period> wait, int maxcnt)
        : timeout(duration_cast<microseconds>(wait)), maxcnt(maxcnt)
    {
    }
    const microseconds timeout;
    const int maxcnt;
};

// implement component(s)
template <NameTag Name, typename InputMsgList, typename Traits>
class TesterComponent : public ComponentBase<TesterComponent<Name, InputMsgList, Traits>, Name, InputMsgList, Traits> {
    using Base       = ComponentBase<TesterComponent<Name, InputMsgList, Traits>, Name, InputMsgList, Traits>;
    using Dispatcher = typename Traits::Dispatcher;
    using AppContext = typename Dispatcher::AppContextType;

public:
    TesterComponent(Dispatcher & dispatcher, AppContext & context) : Base(dispatcher, context) , _context(context) {
        // demonstrate setting up a timer during initialization
        // simple one-time timer at specified time (TimerType::ONE_TIME used implicitly)
        const auto now = steady_clock::now();
        auto when = now + seconds(1);
        this->setTimer( when, [this, when, now] () {
            // in callback : set condition
            std::cout << frmt::format("{} timer timeout; requested delay:{}\n", system_clock::now(),
                                      duration_cast<milliseconds>(when - now));
            _context.testSingle = true;
            _context.cv.notify_one();
        });
        std::cout << frmt::format("{} timer created for {} from now\n", system_clock::now(),
                                  duration_cast<milliseconds>(when - now));
        // Recurring
        this->setTimer(TimerType::RECURRING, _context.timeout, [this] () {
            // in callback : increment counter; set condition when max value is reached
            if (_context.cnt < _context.maxcnt) {
                std::cout << frmt::format("{} Recurring timeout:() cnt:{}/{}\n",
                                          system_clock::now(), _context.timeout, ++_context.cnt, _context.maxcnt);
                if (_context.cnt == _context.maxcnt) {
                    _context.testRecurring = true;
                    _context.cv.notify_one();
                }
            }
        });
    }

    void processMsg(const SetTimer &msg) {
        // keep setting one-time timer maxcnt times by sending itself SetTimer messages
        // set condition var to true when count reached zero
        // use TimerType::ONE_TIME with timeout period
        std::cout << frmt::format("{} On SetTimer msg timeout:{} remaining cnt:{}\n",
                                  system_clock::now(), msg.timeout, msg.maxcnt);
        if (msg.maxcnt > 1) {
            auto timeout = msg.timeout;
            int maxcnt = msg.maxcnt - 1;
            this->setTimer(TimerType::ONE_TIME, msg.timeout, [this, timeout, maxcnt] () {
                this->commitMsg( this->template allocMsg<SetTimer>(timeout, maxcnt) );
                std::cout << frmt::format("{} New SetTimer msg remaining cnt:{}\n", system_clock::now(), maxcnt);
            });
        }
        else {
            _context.testMultple = true;
            _context.cv.notify_one();
        }
    }

private:
    AppContext & _context;
};

// define full message list for ether message bus
using TestMsgList = type_list<SetTimer>;

struct TestContext; // forward declaration

// define components
struct TimerTesterTraits; // forward declaration
using TimerTesterMsgList = type_list<SetTimer>; // define input message list
using TimerTester = TesterComponent<"TimerTester", TimerTesterMsgList, TimerTesterTraits>;

// define ether
struct EtherTraits : PrivateEther {};
constexpr char EtherName [] = "TestEther";
using TestEther = Ether<EtherName, TestMsgList, EtherTraits>;

// define dispatcher thread(s)
struct TestDispatcherTrait : DispatcherWithTimer {};
using TestComponentList = type_list<TimerTester>;
using TestDispatcher = Dispatcher<"TestDispatcher", TestContext, TestEther, TestComponentList, TestDispatcherTrait>;

// A compartment is a set of one or more dispatchers sharing one ether
// each component has a reference to its ether (via its dispather)
// components can get reference to other compartments' ethers using ether name
using TestCompartment = Compartment<TestContext, TestEther, TestDispatcher>;

// assembly is a combination of application context and one or more compartments
using TestAssembly = Assembly<TestContext, TestCompartment>;

struct TimerTesterTraits {
    using Dispatcher = TestDispatcher;
};

struct TestContext : public Context {
    TestContext() : Context("TestAssembly")
    {
    }
    bool testSingle = false;
    bool testMultple = false;
    bool testRecurring = false;
    // test RECURRING
    int cnt = 0;
    int maxcnt = 10;
    milliseconds timeout = milliseconds(50);

    std::mutex mtx;
    std::condition_variable cv;
};

}
// define assembly: end

BOOST_AUTO_TEST_CASE(AssemblyTimers) {
    using namespace hw::test::assembly::timer;

    std::shared_ptr<TestContext> context = std::make_unique<TestContext>();
    std::unique_ptr<TestAssembly> assembly = std::make_unique<TestAssembly>(*context);
    assembly->initialize();

    std::shared_ptr<TestEther> ether = assembly->getEther<TestEther>();
    std::unique_ptr<TestEther::Cursor> cursor = std::make_unique<TestEther::Cursor>(*ether);

    assembly->start();

    // boostrap testMultple
    cursor->commitMsg ( cursor->allocMsg<SetTimer>(std::chrono::microseconds(200), 10) );

    std::unique_lock<std::mutex> lock(context->mtx);
    auto result = context->cv.wait_for(lock, seconds(5), [context] () {
        bool var = context->testSingle && context->testMultple && context->testRecurring;
        std::cout << "Check : " << std::boolalpha << var << std::endl;
        return context->testSingle && context->testMultple && context->testRecurring;
    });

    BOOST_TEST(result);
}
