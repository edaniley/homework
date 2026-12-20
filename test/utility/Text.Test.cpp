#include <boost/test/unit_test.hpp>

#include <hw/utility/Text.hpp>

namespace hw::utility::text
{
    BOOST_AUTO_TEST_CASE(ContainsWhitespace) {
        BOOST_TEST(!containsWhitespace("test"));
        BOOST_TEST(containsWhitespace(" est"));
        BOOST_TEST(containsWhitespace("te st"));
        BOOST_TEST(containsWhitespace("test "));
        BOOST_TEST(!containsWhitespace(""));
        BOOST_TEST(containsWhitespace(" "));
        BOOST_TEST(containsWhitespace("  "));
    }

    BOOST_AUTO_TEST_CASE(SplitStringUsingChar) {
        auto expected = std::vector<std::string>{"12", "456"};
        BOOST_TEST(expected == splitString("12|456", '|'));
        expected = std::vector<std::string>{"1", "3", "5"};
        BOOST_TEST(expected == splitString("1|3|5 ", '|'));

        expected = std::vector<std::string>{"", "23252 "};
        BOOST_TEST(expected == splitString("|23252 ", '|', SplitOptions{false, true}));
        expected = std::vector<std::string>{"", "23252"};
        BOOST_TEST(expected == splitString("|23252", '|', SplitOptions{true, true}));
        expected = std::vector<std::string>{"23252 "};
        BOOST_TEST(expected == splitString("|23252 ", '|', SplitOptions{false, false}));
        expected = std::vector<std::string>{"23252"};
        BOOST_TEST(expected == splitString("|23252 ", '|', SplitOptions{true, false}));

        expected = std::vector<std::string>{"42"};
        BOOST_TEST(expected == splitString("42", ' '));
    }

    BOOST_AUTO_TEST_CASE(IsBlankOrEmpty) {
        BOOST_TEST(!isBlankOrEmpty(" blah"));
        BOOST_TEST(!isBlankOrEmpty("blah "));
        BOOST_TEST(!isBlankOrEmpty(" blah "));
        BOOST_TEST(!isBlankOrEmpty(" 1 "));
        BOOST_TEST(isBlankOrEmpty(" "));
        BOOST_TEST(isBlankOrEmpty("   "));
        BOOST_TEST(isBlankOrEmpty(""));
    }

    BOOST_AUTO_TEST_CASE(LTrim) {
        BOOST_TEST(ltrim(" blah") == "blah");
        BOOST_TEST(ltrim(" blah ") == "blah ");
        BOOST_TEST(ltrim("blah") == "blah");
        BOOST_TEST(ltrim("bl ah") == "bl ah");
    }

    BOOST_AUTO_TEST_CASE(TryFromString) {
        enum class Color : std::uint8_t { Red = 1, Green = 2 };

        static_assert([] { size_t v = 0; return tryFromString("123", v) && v == 123; }());
        static_assert([] { int v = 0; return !tryFromString("12x", v); }());
        static_assert(trim(std::string_view(" \tab c\n")) == "ab c");

        int i = 0;
        BOOST_TEST((tryFromString("-42", i) && i == -42));
        BOOST_TEST(!tryFromString("", i));
        BOOST_TEST(!tryFromString("+1", i));
        BOOST_TEST(!tryFromString("0x10", i));
        BOOST_TEST((tryFromString("0x10", i, true) && i == 16));

        std::uint8_t small = 0;
        BOOST_TEST(!tryFromString("256", small));

        bool b = false;
        BOOST_TEST((tryFromString(" TRUE ", b) && b));
        BOOST_TEST((tryFromString("0", b) && !b));
        BOOST_TEST(!tryFromString("yes", b));

        double d = 0;
        BOOST_TEST((tryFromString("2.5", d) && d == 2.5));
        BOOST_TEST(!tryFromString("2.5x", d));

        Color c{};
        BOOST_TEST((tryFromString("2", c) && c == Color::Green));
        BOOST_TEST(!tryFromString("300", c));
    }

    BOOST_AUTO_TEST_CASE(FromString) {
        BOOST_TEST("test" == fromString<std::string>("test"));

        BOOST_TEST(1 == fromString<int>("1"));
        BOOST_TEST(-1 == fromString<int>("-1"));

        BOOST_TEST(1 == fromString<unsigned int>("1"));
        BOOST_CHECK_THROW(
            fromString<unsigned int>("-1"), std::invalid_argument
        );

        BOOST_TEST(true == fromString<bool>("true"));
        BOOST_TEST(false == fromString<bool>("false"));
        BOOST_TEST(true == fromString<bool>("1"));
        BOOST_TEST(false == fromString<bool>("0"));
        // avoid the 'Norway problem'
        BOOST_CHECK_THROW(
            fromString<unsigned int>("no"), std::invalid_argument
        );

        {
            // making boost with gcc 12 happy
            std::chrono::system_clock::time_point seven_hours_after_epoch{std::chrono::hours(7)};
            bool rc = seven_hours_after_epoch == fromString<std::chrono::system_clock::time_point>("1970-01-01T07:00:00");
            BOOST_TEST(rc);
        }

        auto _100millisAsNanos = std::chrono::nanoseconds(100 * 1000 * 1000).count();
        BOOST_TEST(_100millisAsNanos==fromString<std::chrono::nanoseconds>("100millis").count());
        BOOST_TEST(_100millisAsNanos==fromString<std::chrono::nanoseconds>("100msec").count());
        BOOST_TEST(_100millisAsNanos==fromString<std::chrono::nanoseconds>("100ms").count());
        BOOST_TEST(_100millisAsNanos==fromString<std::chrono::nanoseconds>("100000micros").count());
        BOOST_TEST(_100millisAsNanos==fromString<std::chrono::nanoseconds>("100000usec").count());
        BOOST_TEST(_100millisAsNanos==fromString<std::chrono::nanoseconds>("100000us").count());
    }

    BOOST_AUTO_TEST_CASE(FromStringDurationIsStrict) {
        using ns = std::chrono::nanoseconds;
        BOOST_TEST(5400'000'000'000LL == fromString<ns>("1h30min").count());
        BOOST_TEST(123 == fromString<ns>("123ns").count());
        // spellings used in the libCCE configuration files
        BOOST_TEST(40 * 3600'000'000'000LL == fromString<ns>("40hr").count());
        BOOST_TEST(10 * 86400'000'000'000LL == fromString<ns>("10days").count());
        BOOST_TEST(2 * 3600'000'000'000LL == fromString<ns>("2hours").count());
        // anything that is not a sequence of <digits><unit> terms is rejected, it used to give 0 or a partial value
        for (const char * text : {"", "abc", "5x", "10 ms", "-5s", "1h30", "5mins", "1h xx 2s", " 5s"}) {
            BOOST_CHECK_THROW(fromString<ns>(text), std::invalid_argument);
        }
        // values that do not fit are invalid_argument as well (stoi used to throw out_of_range)
        BOOST_CHECK_THROW(fromString<ns>("3000000000000000000000ms"), std::invalid_argument);
        BOOST_CHECK_THROW(fromString<ns>("9000000000d"), std::invalid_argument);
    }

    BOOST_AUTO_TEST_CASE(DurationToStringRoundTrip) {
        using ns = std::chrono::nanoseconds;
        for (const auto value : {ns(123), ns(1'500), ns(2'000'000), ns(3'000'000'000LL), ns(120'000'000'000LL),
                                 ns(7'200'000'000'000LL), ns(172'800'000'000'000LL), ns(0)}) {
            BOOST_TEST(value.count() == fromString<ns>(toString(value)).count());
        }
        BOOST_TEST("123ns" == toString(ns(123)));
    }

    BOOST_AUTO_TEST_CASE(SplitStringKeepsEmptySegments) {
        using Tokens = std::vector<std::string>;
        const SplitOptions keep{true, true};
        // the char and string delimiter overloads behave the same
        BOOST_TEST((Tokens{"a", "b", ""}) == splitString("a,b,", ',', keep));
        BOOST_TEST((Tokens{"a", "b", ""}) == splitString("a,b,", std::string(","), keep));
        BOOST_TEST((Tokens{""}) == splitString("", ',', keep));
        BOOST_TEST((Tokens{""}) == splitString("", std::string(","), keep));
        BOOST_TEST((Tokens{"a", "", "b"}) == splitString("a, ,b", ',', keep));
        BOOST_TEST((Tokens{"a", "b"}) == splitString("a, ,b,", ',', SplitOptions{true, false}));
        BOOST_TEST((Tokens{"a", "b", "c"}) == splitString("a::b::c", std::string("::")));
    }

    BOOST_AUTO_TEST_CASE(SplitStringEmptyDelimiter) {
        BOOST_CHECK_THROW((void)splitString("a,b", std::string("")), std::invalid_argument);
        BOOST_TEST((std::vector<std::string>{"a", "b"}) == splitString("a,b", std::string(",")));
    }

    BOOST_AUTO_TEST_CASE(ParseListOrRangesEmptyEndpoint) {
        // empty segments inside a range used to be dropped, turning "1::3" into the range 1:3
        BOOST_CHECK_THROW(parseListOrRanges<int>("1::3"), std::invalid_argument);
        BOOST_CHECK_THROW(parseListOrRanges<int>("1: :3"), std::invalid_argument);
        BOOST_TEST((std::vector<int>{1, 2, 3}) == parseListOrRanges<int>("1:3"));
    }

    BOOST_AUTO_TEST_CASE(ToHex) {
        BOOST_TEST("62 6c 61 68   \n" == toHex("blah", 4, 5, false));
        BOOST_TEST("62 6c 61 68\n" == toHex("blah", 4, 4, false));
        BOOST_TEST("62 6c\n61 68\n" == toHex("blah", 4, 2, false));
        BOOST_TEST("62\n6c\n61\n68\n" == toHex("blah", 4, 1, false));

        BOOST_TEST("62 6c 61 68    blah\n" == toHex("blah", 4, 5, true));
        BOOST_TEST("62 6c 61 68 blah\n" == toHex("blah", 4, 4, true));
        BOOST_TEST("62 6c bl\n61 68 ah\n" == toHex("blah", 4, 2, true));
        BOOST_TEST("62 b\n6c l\n61 a\n68 h\n" == toHex("blah", 4, 1, true));
    }

    BOOST_AUTO_TEST_CASE(ToHexNonPrintable) {
        // control characters 0x14, 0x1b and 0x1f, DEL and a byte above 0x7f show as '.'; 0x20 and 0x7e are printable
        const unsigned char data[] = {0x14, 0x1b, 0x1f, 0x20, 0x7e, 0x7f, 0x80, 0xff};
        BOOST_TEST("14 1b 1f 20 7e 7f 80 ff ... ~...\n" == toHex(data, sizeof(data), 8, true));
    }

    BOOST_AUTO_TEST_CASE(ToHexEdgeCases) {
        BOOST_TEST("" == toHex(nullptr, 0));
        BOOST_CHECK_THROW((void)toHex("blah", 4, 0, true), std::invalid_argument);
        BOOST_CHECK_THROW((void)toHex("blah", 4, 0, false), std::invalid_argument);
        // width larger than the default line length
        const std::string wide(100, 'a');
        const std::string expected = [&] {
            std::string line;
            for (int i = 0; i < 100; ++i) line += "61 ";
            return line + wide + "\n";
        }();
        BOOST_TEST(expected == toHex(wide.data(), wide.size(), 100, true));
    }

    BOOST_AUTO_TEST_CASE(RandomString) {
        BOOST_TEST("" == randomString(0));
        BOOST_TEST(5 == randomString(5).size());
        BOOST_TEST(randomString(5) != randomString(6));

        std::string validChars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        std::string s = randomString(1000);
        BOOST_TEST_INFO("Random String: " + s);
        for (char c : s) {
            BOOST_TEST(validChars.find(c) != std::string::npos);
        }
    }

    BOOST_AUTO_TEST_CASE(ParseListOrRanges) {
        using ExpectedValues = std::vector<int>;

        // Empty input.
        BOOST_TEST(parseListOrRanges<int>(nullptr).empty());
        BOOST_TEST(parseListOrRanges<int>("").empty());

        // Individual values are sorted and duplicates are removed.
        BOOST_TEST(
            (ExpectedValues{1, 2, 3, 5}) ==
            parseListOrRanges<int>("5, 1, 3, 2, 3, 1"));

        // Inclusive ranges.
        BOOST_TEST(
            (ExpectedValues{2, 3, 4, 5, 6}) ==
            parseListOrRanges<int>("2:6"));

        // Mixed individual values and ranges.
        BOOST_TEST(
            (ExpectedValues{1, 2, 3, 4, 5, 6, 22, 77}) ==
            parseListOrRanges<int>("1, 77, 4, 2:6, 22:22"));

        // Overlapping ranges and duplicate values.
        BOOST_TEST(
            (ExpectedValues{1, 2, 3, 4, 5}) ==
            parseListOrRanges<int>("1:3, 2:5, 3, 1"));

        // Whitespace is trimmed.
        BOOST_TEST(
            (ExpectedValues{1, 2, 3, 4, 5}) ==
            parseListOrRanges<int>(" 1 , 2:4 , 5 "));

        // Signed values and ranges.
        BOOST_TEST(
            (ExpectedValues{-5, -3, -2, -1, 0, 2}) ==
            parseListOrRanges<int>("-5, -3:0, 2"));

        // A range whose endpoints are equal produces one value.
        BOOST_TEST(
            (ExpectedValues{22}) ==
            parseListOrRanges<int>("22:22"));

        // A custom delimiter can support legacy input.
        BOOST_TEST(
            (ExpectedValues{1, 2, 3, 4, 7}) ==
            parseListOrRanges<int>("1, 2-4, 7", '-'));
    }

    BOOST_AUTO_TEST_CASE(ParseListOrRangesInvalidInput) {
        // Range end is smaller than range start.
        BOOST_CHECK_THROW(parseListOrRanges<int>("10:5"), std::invalid_argument);

        // Missing range start.
        BOOST_CHECK_THROW(parseListOrRanges<int>(":5"), std::invalid_argument);

        // Missing range end.
        BOOST_CHECK_THROW(parseListOrRanges<int>("5:"), std::invalid_argument);

        // Both range endpoints are missing.
        BOOST_CHECK_THROW(parseListOrRanges<int>(":"), std::invalid_argument);

        // More than one range delimiter.
        BOOST_CHECK_THROW(parseListOrRanges<int>("1:2:3"), std::invalid_argument);

        // Invalid numeric values.
        BOOST_CHECK_THROW(parseListOrRanges<int>("one"), std::invalid_argument);

        BOOST_CHECK_THROW(parseListOrRanges<int>("1:two"), std::invalid_argument);

        // A negative value cannot be converted to an unsigned result.
        BOOST_CHECK_THROW(parseListOrRanges<unsigned int>("-1"), std::invalid_argument);
    }
}
