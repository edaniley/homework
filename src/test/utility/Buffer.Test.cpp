#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <iostream>
#include <memory>
#include <vector>
#include <utility>

#include <hw/utility/Format.hpp>
#include <hw/utility/Buffer.hpp>

#include <boost/test/unit_test.hpp>

using TestBuffer = hw::utility::BoundedBuffer<4096>;
#define MAX_MSG_SIZE 512
#define TEST_SIZE 100000

enum OPT {READ, WRITE};

BOOST_AUTO_TEST_SUITE(BufferTestSuite)

BOOST_AUTO_TEST_CASE(test_CBuffer) {
    using Size = uint16_t;
    std::vector<std::pair<Size, char>> messages;
    messages.reserve(TEST_SIZE);

    for (size_t i = 0; i < TEST_SIZE; ++i) {
        Size msgsize = static_cast<Size>(std::rand() % MAX_MSG_SIZE);
        char charval = 'A' + std::rand() % 26;
        messages.emplace_back(std::make_pair(msgsize, charval));
    }

    static bool opts[] = {READ, READ, WRITE, WRITE, WRITE};
    TestBuffer buffer("/xxx");
    char cmp[MAX_MSG_SIZE+sizeof(Size)];

    size_t writeCnt = 0;
    size_t readCnt = 0;

    while (writeCnt < TEST_SIZE || readCnt < TEST_SIZE) {
        const auto opt = opts[std::rand() % (sizeof(opts)/sizeof(opts[0]))];
        if (opt == WRITE && writeCnt < TEST_SIZE) {
            size_t available = buffer.available();
            auto [msgsize, charval] = messages[writeCnt];
            if ((msgsize + sizeof(Size)) <= available) {
                char *ptr = buffer.beginWrite();
                Size *sz = (Size*)ptr;
                *sz = (Size)msgsize;
                memset(ptr + sizeof(Size), charval, msgsize);
                buffer.commitWrite(sizeof(Size)+msgsize);
                writeCnt ++;
            }
        }
        else if (readCnt < TEST_SIZE) {
            if (size_t size = buffer.size(); size >= sizeof(Size) ) {
                const char *ptr = buffer.beginRead();
                Size sz = *(Size*)ptr;
                auto [msgsize, charval] = messages[readCnt];
                if (msgsize != sz) {
                    break;
                }
                if (msgsize > 0) {
                    memset(cmp, charval, msgsize);
                    if (memcmp(ptr + sizeof(Size), cmp, msgsize))
                        break;
                }
                buffer.commitRead(sizeof(Size)+msgsize);
                readCnt ++;
            }
        }
    }

    BOOST_TEST(readCnt == TEST_SIZE);
}

BOOST_AUTO_TEST_SUITE_END()