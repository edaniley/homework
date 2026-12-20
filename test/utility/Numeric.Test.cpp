#include <boost/test/unit_test.hpp>
#include <boost/test/data/test_case.hpp>
#include <boost/test/data/monomorphic.hpp>

#include "hw/utility/Numeric.hpp"

namespace hw::utility
{
    namespace bdata = boost::unit_test::data;

    inline static constexpr double TOLERANCE_PCT = 0.000001;
    inline static constexpr int MAX_IMPLIED_DECIMAL_PLACES = 12;

    // fixtures that are set up once for entire suite (global)
    struct TestFixtures
    {
        LongToDoubleConverter<MAX_IMPLIED_DECIMAL_PLACES> _doubleConverter;

        TestFixtures() {
            instance = this;
        }

        inline static TestFixtures* instance = nullptr;
    };

    BOOST_TEST_GLOBAL_FIXTURE(TestFixtures);

    inline TestFixtures& fixtures() {
        if (TestFixtures::instance == nullptr) {
            throw std::runtime_error("TestFixtures::instance == nullptr");
        }
        return *TestFixtures::instance;
    }

    BOOST_AUTO_TEST_SUITE(NumericTestSuite)

        BOOST_DATA_TEST_CASE(DoubleToULongRoundTripTest,
                             bdata::make({
                                 0.0, -0.0, 1.0, -1.0,
                                 std::numeric_limits<double>::infinity(),
                                 -std::numeric_limits<double>::infinity(),
                                 std::numeric_limits<double>::quiet_NaN(),
                                 std::numeric_limits<double>::signaling_NaN(),
                                 std::numeric_limits<double>::max(),
                                 std::numeric_limits<double>::min(),
                                 std::numeric_limits<double>::denorm_min()}), inputDouble) {
            uint64_t longBits = Numeric::doubleToRawULongBits(inputDouble);
            double reconstructed = Numeric::ulongBitsToDouble(longBits);

            BOOST_TEST_MESSAGE("Input double : " << inputDouble);
            BOOST_TEST_MESSAGE("As long bits : " << std::hex << longBits);
            BOOST_TEST_MESSAGE("Reconstructed: " << reconstructed);
            BOOST_TEST_MESSAGE("Reconst. bits: " << std::hex << Numeric::doubleToRawULongBits(reconstructed));

            if (std::isinf(inputDouble)) {
                BOOST_CHECK(std::isinf(reconstructed));
                BOOST_CHECK(std::signbit(inputDouble) == std::signbit(reconstructed));
            } else if (std::isnan(inputDouble)) {
                BOOST_CHECK(std::isnan(reconstructed));
            } else {
                BOOST_CHECK_CLOSE(inputDouble, reconstructed, TOLERANCE_PCT);
            }
        }

        BOOST_DATA_TEST_CASE(LongToDouble_NoImpliedDecimalTest,
                             bdata::make({0,1,100,1000,-1, -10}) ^ bdata::make({0.0, 1.0, 100.0, 1000.0, -1.0, -10.0}),
                             price, expectedDouble) {
            BOOST_CHECK_CLOSE(expectedDouble, fixtures()._doubleConverter.toDouble(price, 0), TOLERANCE_PCT);
        }

        BOOST_DATA_TEST_CASE(LongToDouble_OneImpliedDecimalTest,
                             bdata::make({-1, -10,0,1,10,100,1000}) ^ bdata::make({-0.1, -1.0, 0.0, 0.1, 1.0, 10.0, 100.0}),
                             price, expectedDouble) {
            BOOST_CHECK_CLOSE(expectedDouble, fixtures()._doubleConverter.toDouble(price, 1), TOLERANCE_PCT);
        }

        BOOST_DATA_TEST_CASE(LongToDouble_TwoImpliedDecimalTest,
                             bdata::make({-1, -10,0,1,10,100,1000}) ^ bdata::make({-0.01, -0.1, 0.0, 0.01, 0.1, 1.0, 10.0}),
                             price, expectedDouble) {
            BOOST_CHECK_CLOSE(expectedDouble, fixtures()._doubleConverter.toDouble(price, 2), TOLERANCE_PCT);
        }

        BOOST_DATA_TEST_CASE(LongToDouble_TwoImpliedDecimal_NegativeTest,
                             bdata::make({-1, -10,0,1,10,100,1000}) ^ bdata::make({-100.0, -1000.0, 0.0, 100.0, 1000.0, 10000.0, 100000.0}),
                             price, expectedDouble) {
            BOOST_CHECK_CLOSE(expectedDouble, fixtures()._doubleConverter.toDouble(price, -2), TOLERANCE_PCT);
        }

        BOOST_AUTO_TEST_CASE(LongToDouble_edgecases) {
            BOOST_CHECK_CLOSE(1.0, fixtures()._doubleConverter.toDouble(1000000000000LL, MAX_IMPLIED_DECIMAL_PLACES), TOLERANCE_PCT);
            BOOST_CHECK_CLOSE(1000000000000.0, fixtures()._doubleConverter.toDouble(1, -MAX_IMPLIED_DECIMAL_PLACES), TOLERANCE_PCT);

            // out of range error
            try {
                auto result = fixtures()._doubleConverter.toDouble(1, MAX_IMPLIED_DECIMAL_PLACES + 1);
                BOOST_FAIL("Should not reach here: " << result);
            } catch (std::invalid_argument& e) {
                std::string expected = "impliedDecimals should be within";
                BOOST_CHECK(std::string(e.what()).rfind(expected, 0) == 0);
            }
        }

    BOOST_AUTO_TEST_SUITE_END()
}
