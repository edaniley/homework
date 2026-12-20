#include <boost/test/unit_test.hpp>

#include <hw/utility/Price.hpp>
#include <cstdint>

BOOST_AUTO_TEST_SUITE(PriceTestSuite)

using hw::utility::Price;

BOOST_AUTO_TEST_CASE(no_scaling)
{
    BOOST_TEST(Price::rescalePrice(0, 6, 6) == 0);
    BOOST_TEST(Price::rescalePrice(123456, 6, 6) == 123456);
    BOOST_TEST(Price::rescalePrice(-987654, 8, 8) == -987654);
}

BOOST_AUTO_TEST_CASE(scale_up_6_to_8)
{
    // 123.456789 -> 123.45678900
    BOOST_TEST(Price::rescalePrice(123456789, 6, 8) == 12345678900LL);

    // negative
    BOOST_TEST(Price::rescalePrice(-123456789, 6, 8) == -12345678900LL);
}

BOOST_AUTO_TEST_CASE(scale_up_general)
{
    // 1.23 (N=2) -> 1.23000 (K=5)
    BOOST_TEST(Price::rescalePrice(123, 2, 5) == 123000LL);

    // 9 (N=0) -> 9.000 (K=3)
    BOOST_TEST(Price::rescalePrice(9, 0, 3) == 9000LL);
}

BOOST_AUTO_TEST_CASE(scale_down_nearest_even)
{
    BOOST_TEST(Price::rescalePrice(15051, 1, 0) == 1505LL); // 1505.1 -> 1505

    BOOST_TEST(Price::rescalePrice(15055, 1, 0) == 1506LL); // 1505.5 tie -> even -> 1506
    BOOST_TEST(Price::rescalePrice(15045, 1, 0) == 1504LL); // 1504.5 tie -> even -> 1504

    BOOST_TEST(Price::rescalePrice(-15055, 1, 0) == -1506LL); // -1505.5 tie -> -1506 (even)
    BOOST_TEST(Price::rescalePrice(-15045, 1, 0) == -1504LL); // -1504.5 tie -> -1504 (even)
}

BOOST_AUTO_TEST_CASE(scale_down_nearest_even_negatives)
{
    // below half: -1505.1 -> -1505
    BOOST_TEST(Price::rescalePrice(-15051, 1, 0) == -1505LL);

    // above half: -1505.6 -> -1506
    BOOST_TEST(Price::rescalePrice(-15056, 1, 0) == -1506LL);

    // ties (.5) -> nearest even
    BOOST_TEST(Price::rescalePrice(-15055, 1, 0) == -1506LL); // -1505.5 tie -> even -> -1506 (1506 even)
    BOOST_TEST(Price::rescalePrice(-15045, 1, 0) == -1504LL); // -1504.5 tie -> even -> -1504 (1504 even)
    BOOST_TEST(Price::rescalePrice(-15035, 1, 0) == -1504LL); // -1503.5 tie -> even -> -1504
}

BOOST_AUTO_TEST_CASE(original_java_unit_tests)
{
    BOOST_TEST(Price::rescalePrice(0, 0, 0) == 0);
    BOOST_TEST(Price::rescalePrice(10, 0, 0) == 10);
    BOOST_TEST(Price::rescalePrice(-10, 0, 0) == -10);
    BOOST_TEST(Price::rescalePrice(-100, 1, 1) == -100);
    BOOST_TEST(Price::rescalePrice(1, 0, 3) == 1000);
    BOOST_TEST(Price::rescalePrice(1000, 3, 0) == 1);
    BOOST_TEST(Price::rescalePrice(1549000000, 8, 6) == 15490000);
    BOOST_TEST(Price::rescalePrice(1000, 0, 11) == Price::INVALID_PRICE);
    BOOST_TEST(Price::rescalePrice(1000, 11, 0) == Price::INVALID_PRICE);
    BOOST_TEST(Price::rescalePrice(Price::MARKET_BID_PRICE, 0, 1) == Price::INVALID_PRICE);
    BOOST_TEST(Price::rescalePrice(Price::MARKET_ASK_PRICE, 0, 1) == Price::INVALID_PRICE);
}

// isPriceOnMPV
// Helpers for readability in tests
static constexpr std::int64_t i64max = std::numeric_limits<std::int64_t>::max();
static constexpr std::int64_t i64min = std::numeric_limits<std::int64_t>::min();

//
// Tests
//

BOOST_AUTO_TEST_CASE(FastBranch_PennyTick_ValidAndInvalid)
{
    // priceDecimals == mpvDecimals => still "fast branch"
    // $10.05 (D=2) with MPV $0.01 (R=2) => valid
    BOOST_TEST(Price::isPriceOnMPV(1005, 2, 1, 2) == true);

    // $10.055 (D=3) with MPV $0.01 (R=2) => invalid
    // Here mpvDecimals < priceDecimals => slow branch; still invalid
    BOOST_TEST(Price::isPriceOnMPV(10055, 3, 1, 2) == false);

    // $10.00 => valid
    BOOST_TEST(Price::isPriceOnMPV(1000, 2, 1, 2) == true);
}

BOOST_AUTO_TEST_CASE(FastBranch_TypicalCase_D6_R8)
{
    // Typical case you mentioned: D=6, R=8 -> fast branch with exponent 2
    // MPV = 0.00010000 => mpv=10000, mpvDecimals=8

    // price = 1.234500 => price=1234500 (D=6). This is multiple of 0.0001 => valid
    BOOST_TEST(Price::isPriceOnMPV(1'234'500, 6, 10'000, 8) == true);

    // price = 1.234567 => price=1234567 (D=6). Not multiple of 0.0001 => invalid
    BOOST_TEST(Price::isPriceOnMPV(1'234'567, 6, 10'000, 8) == false);

    // price = 0 -> always multiple -> valid (if mpv>0)
    BOOST_TEST(Price::isPriceOnMPV(0, 6, 10'000, 8) == true);
}

BOOST_AUTO_TEST_CASE(SlowBranch_MPVDecimalsLessThanPriceDecimals)
{
    // priceDecimals=4, mpvDecimals=2 => slow branch exponent=2
    // MPV = 0.01 => mpv=1, mpvDecimals=2
    // normalizedMPV = 1 * 10^(4-2) = 100 => price must be divisible by 100

    // 12.3400 => 123400 => divisible by 100 => valid
    BOOST_TEST(Price::isPriceOnMPV(123'400, 4, 1, 2) == true);

    // 12.3401 => 123401 => not divisible by 100 => invalid
    BOOST_TEST(Price::isPriceOnMPV(123'401, 4, 1, 2) == false);
}

BOOST_AUTO_TEST_CASE(HalfPennyTick_005)
{
    // MPV = 0.005 (R=3, mpv=5)
    // price = 10.015 (D=3, price=10015) => 10015 % 5 == 0 -> valid
    BOOST_TEST(Price::isPriceOnMPV(10'015, 3, 5, 3) == true);

    // price = 10.014 => 10014 % 5 == 4 -> invalid
    BOOST_TEST(Price::isPriceOnMPV(10'014, 3, 5, 3) == false);
}

BOOST_AUTO_TEST_CASE(SubDollarTick_00001)
{
    // For < $1 NMS stock typical MPV is 0.0001
    // Example: MPV = 0.0001 => mpv=1, R=4
    // price = 0.1234 => price=1234 (D=4) -> valid
    BOOST_TEST(Price::isPriceOnMPV(1234, 4, 1, 4) == true);

    // price = 0.12345 (D=5) vs mpv 0.0001 (R=4) -> slow branch; invalid (extra digit)
    BOOST_TEST(Price::isPriceOnMPV(12'345, 5, 1, 4) == false);
}

BOOST_AUTO_TEST_CASE(NegativePrices_AreHandledMathematically)
{
    // Mathematically, negative prices still obey modulus in C++ (remainder sign follows dividend),
    // but the divisibility property still holds.
    // -10.00 (D=2 -> -1000) with mpv 0.01 (R=2 -> 1) => valid
    BOOST_TEST(Price::isPriceOnMPV(-1000, 2, 1, 2) == true);

    // -10.005 (D=3 -> -10005) with mpv 0.01 => invalid
    BOOST_TEST(Price::isPriceOnMPV(-10005, 3, 1, 2) == false);
}

BOOST_AUTO_TEST_CASE(InvalidInputs_ReturnFalse)
{
    // mpv must be > 0
    BOOST_TEST(Price::isPriceOnMPV(1000, 2, 0, 2) == false);
    BOOST_TEST(Price::isPriceOnMPV(1000, 2, -1, 2) == false);

    // decimals must be non-negative
    BOOST_TEST(Price::isPriceOnMPV(1000, -1, 1, 2) == false);
    BOOST_TEST(Price::isPriceOnMPV(1000, 2, 1, -1) == false);
}

BOOST_AUTO_TEST_CASE(ExponentTooLarge_ReturnFalse)
{
    // Our pow10 table supports exponent up to 18. Anything larger should return false.
    BOOST_TEST(Price::isPriceOnMPV(1, 0, 1, 50) == false); // mpvDecimals-priceDecimals too large
    BOOST_TEST(Price::isPriceOnMPV(1, 50, 1, 0) == false); // priceDecimals-mpvDecimals too large
}

BOOST_AUTO_TEST_CASE(DoubleToDecimal)
{
    BOOST_TEST(hw::utility::Price::doubleToDecimal(0.0, 0) == 0);
    BOOST_TEST(hw::utility::Price::doubleToDecimal(1.0, 0) == 1);
    BOOST_TEST(hw::utility::Price::doubleToDecimal(-1.0, 0) == -1);

    // Scaling
    BOOST_TEST(hw::utility::Price::doubleToDecimal(12.345678, 8) == 1234567800);

    // Ties-to-even checks (exact halves)
    BOOST_TEST(hw::utility::Price::doubleToDecimal(2.5, 0) == 2); // 2 is even
    BOOST_TEST(hw::utility::Price::doubleToDecimal(3.5, 0) == 4); // 4 is even

    // With implied decimals: 0.125 * 10 = 1.25 -> rounds to 1 (since < .5)
    BOOST_TEST(hw::utility::Price::doubleToDecimal(0.125, 1) == 1);

    // Half at scaled boundary: 0.15 * 10 = 1.5 -> ties-to-even => 2
    BOOST_TEST(hw::utility::Price::doubleToDecimal(0.15, 1) == 2);

    // Invalid decimals
    BOOST_TEST(hw::utility::Price::doubleToDecimal(1.0, 100) ==
               hw::utility::Price::INVALID_PRICE);
}

BOOST_AUTO_TEST_SUITE_END()
