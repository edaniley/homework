#pragma once

#include <cstdint>
#include <cmath>
#include <limits>
#include <numeric>

namespace hw::utility {

  class Price {
  private:
    Price() = default;

  public:
    constexpr static int64_t INVALID_PRICE = std::numeric_limits<int64_t>::min();

    constexpr static double POSITIVE_INF = std::numeric_limits<double>::infinity();
    constexpr static double NEGATIVE_INF = -std::numeric_limits<double>::infinity();

    constexpr static int64_t MARKET_BID_PRICE = std::numeric_limits<int64_t>::max();
    constexpr static int64_t MARKET_ASK_PRICE = std::numeric_limits<int64_t>::min();

    // The number is capped to maximum number of bits in a Mantissa to avoid the
    // Compute Overflow / Underflow errors when converting Longs<->Doubles and vice-versa.
    // this value is equal to (1L << 53) - 1, i.e. 9007199254740992 - 1
    constexpr static double NOTIONAL_MAX_VALUE = 9007199254740991;

    // Default Implied Decimals to convert all Prices from Long.
    constexpr static int8_t DEFAULT_PRICE_IMPLIED_DECIMALS = 8;

    // 10^e for e = 0..18 fits in int64_t.
    static constexpr int64_t pow10[] = {
        1LL,
        10LL,
        100LL,
        1'000LL,
        10'000LL,
        100'000LL,
        1'000'000LL,
        10'000'000LL,
        100'000'000LL,
        1'000'000'000LL,
        10'000'000'000LL,
        100'000'000'000LL,
        1'000'000'000'000LL,
        10'000'000'000'000LL,
        100'000'000'000'000LL,
        1'000'000'000'000'000LL,
        10'000'000'000'000'000LL,
        100'000'000'000'000'000LL,
        1'000'000'000'000'000'000LL
    };
    static constexpr int MAX_IMPLIED_DECIMALS = static_cast<int>(sizeof(pow10) / sizeof(pow10[0])) - 1;

    static constexpr bool isFinite(double x) noexcept {
      return std::isfinite(x);
    }

    static constexpr bool validNotional(double x) noexcept {
      return isFinite(x) && x >= 0.0 && x <= NOTIONAL_MAX_VALUE;
    }

    static constexpr int64_t rescalePrice(int64_t price, int8_t sourceDecimals, int8_t targetDecimals) noexcept {
      // 10^e for e = 0..10
      static constexpr int MAX_DECIMALS_DIFF = 11;

      if (price == MARKET_ASK_PRICE || price == MARKET_BID_PRICE) [[unlikely]] {
        return INVALID_PRICE;
      }
      const int scaleDiff = targetDecimals - sourceDecimals;
      if (scaleDiff == 0) {
        return price;
      }
      if (scaleDiff >= MAX_DECIMALS_DIFF || scaleDiff <= -MAX_DECIMALS_DIFF) [[unlikely]] {
        return INVALID_PRICE;
      }

      // scale up: add implied decimals
      if (targetDecimals > sourceDecimals) {
        const int64_t scaleMultiplier = pow10[scaleDiff];
        if (price > std::numeric_limits<int64_t>::max() / scaleMultiplier ||
          price < std::numeric_limits<int64_t>::min() / scaleMultiplier) [[unlikely]] {
          return INVALID_PRICE;
        }
        return price * scaleMultiplier;
      }

      // scale down: remove implied decimals with Math.rint semantics:
      // round-to-nearest, ties-to-even.
      const int64_t scaleDivisor = pow10[-scaleDiff];

      const int64_t sign = (price < 0) ? -1 : 1;
      const int64_t absPrice = (price < 0) ? -price : price;
      const int64_t quotient = absPrice / scaleDivisor;
      const int64_t remainder = absPrice % scaleDivisor;
      const int64_t remainderTimes2 = remainder * 2;

      int64_t roundedAbs = quotient;
      if (remainderTimes2 > scaleDivisor) {
        // strictly above half -> round up
        roundedAbs = quotient + 1;
      } else if (remainderTimes2 == scaleDivisor) {
      // exactly half -> ties to even
      if (quotient & 1) { // quotient is odd
        roundedAbs = quotient + 1;
      }
      } // else strictly below half -> keep quotient

      return sign * roundedAbs;
    }

    // Validates that a price is an exact multiple of the Minimum Price Variation (MPV),
    // i.e. the smallest permitted price increment (tick size).
    //
    // Both `price` and `mpv` are represented as integers with implied decimal scales:
    //   - `price` uses `priceDecimals` implied decimal places
    //   - `mpv`   uses `mpvDecimals` implied decimal places
    //
    // The function verifies divisibility using integer arithmetic only, without
    // scaling down or rounding.
    //
    // Algorithm:
    //   Case 1 (mpvDecimals >= priceDecimals):
    //     The condition
    //         (price * 10^(mpvDecimals - priceDecimals)) % mpv == 0
    //     is evaluated via an equivalent reduced divisibility test:
    //         price % (mpv / gcd(mpv, 10^(mpvDecimals - priceDecimals))) == 0
    //
    //   Case 2 (mpvDecimals < priceDecimals):
    //     Normalize MPV to the price scale:
    //         normalizedMPV = mpv * 10^(priceDecimals - mpvDecimals)
    //     Then verify:
    //         price % normalizedMPV == 0
    //     Overflow is checked before performing the multiplication.
    //
    // Notes:
    //   - Pure integer arithmetic (exact, no floating point).
    //   - No rounding or truncation of values.
    //   - Returns false for invalid inputs (negative decimals, non-positive MPV).

    static constexpr bool isPriceOnMPV(int64_t price,
                                        int priceDecimals,
                                        int64_t mpv,
                                        int mpvDecimals) noexcept
    {
      if (mpv <= 0) [[unlikely]] return false;
      if (priceDecimals < 0 || mpvDecimals < 0) [[unlikely]] return false;

      // ---- Fast branch: MPV decimals >= price decimals ----
      if (mpvDecimals >= priceDecimals) [[likely]] {
        const int exponent = mpvDecimals - priceDecimals;
        if (exponent > MAX_IMPLIED_DECIMALS) return false;

        const int64_t multiplier = pow10[exponent];
        const int64_t divisor = mpv / std::gcd(mpv, multiplier);
        return (price % divisor) == 0;
      }

      // ---- Slow branch: MPV decimals < price decimals ----
      // Equivalent: price % (mpv * 10^(priceDecimals - mpvDecimals)) == 0
      const int exponent = priceDecimals - mpvDecimals;
      if (exponent > MAX_IMPLIED_DECIMALS) return false;

      const int64_t multiplier = pow10[exponent];

      // overflow check for mpv * multiplier
      if (mpv > std::numeric_limits<int64_t>::max() / multiplier) {
        return false;
      }

      const int64_t normalizedMPV = mpv * multiplier; // now in priceDecimals scale
      return (price % normalizedMPV) == 0;
    }

    static constexpr double decimalToDouble(int64_t priceInDecimal, int8_t impliedDecimals) noexcept {
      if (impliedDecimals <= 0) {
        return static_cast<double>(priceInDecimal);
      }

      if (impliedDecimals > MAX_IMPLIED_DECIMALS) {
        return std::numeric_limits<double>::quiet_NaN();
      }

      const int64_t scale = pow10[static_cast<int>(impliedDecimals)];
      return static_cast<double>(priceInDecimal) / static_cast<double>(scale);
    }

    static int64_t doubleToDecimal(double price, int8_t impliedDecimals) noexcept {
      if (!std::isfinite(price)) return INVALID_PRICE;
      if (impliedDecimals < 0 || impliedDecimals > MAX_IMPLIED_DECIMALS) return INVALID_PRICE;

      const int64_t scale = pow10[static_cast<int>(impliedDecimals)];
      const double scaled = price * static_cast<double>(scale);
      if (!std::isfinite(scaled)) return INVALID_PRICE;
      const double rounded = std::nearbyint(scaled);
      if (rounded > static_cast<double>(std::numeric_limits<int64_t>::max()) ||
        rounded < static_cast<double>(std::numeric_limits<int64_t>::min())) {
        return INVALID_PRICE;
      }

      return static_cast<int64_t>(rounded);
    }


    static constexpr bool almostEqual(double lhs, double rhs, double tolerance = std::numeric_limits<double>::epsilon()) noexcept {
      return (lhs > rhs ? lhs - rhs : rhs - lhs) <= tolerance;
    }
  };

  static_assert(Price::MAX_IMPLIED_DECIMALS == 18);
  static_assert(Price::pow10[0] == 1LL);
  static_assert(Price::pow10[8] == 100'000'000LL);
  static_assert(Price::pow10[18] == 1'000'000'000'000'000'000LL);

  static_assert(Price::almostEqual(Price::decimalToDouble(1'234'567'800, 8), 12.345678));
  static_assert(Price::almostEqual(Price::decimalToDouble(12'345'678, 0), 12'345'678.0));
  static_assert(Price::almostEqual(Price::decimalToDouble(-1'234'567'800, 8), -12.345678));

  static_assert(Price::rescalePrice(1234, 2, 4) == 123400);
  static_assert(Price::rescalePrice(123400, 4, 2) == 1234);
  static_assert(Price::rescalePrice(125, 2, 1) == 12);
  static_assert(Price::rescalePrice(135, 2, 1) == 14);
  static_assert(Price::rescalePrice(-125, 2, 1) == -12);
  static_assert(Price::rescalePrice(-135, 2, 1) == -14);

  static_assert(Price::isPriceOnMPV(12345, 4, 5, 4));
  static_assert(!Price::isPriceOnMPV(12346, 4, 5, 4));
  static_assert(Price::isPriceOnMPV(12500, 4, 25, 2));
  static_assert(Price::isPriceOnMPV(125, 2, 25, 4));
  static_assert(!Price::isPriceOnMPV(12500, 4, 0, 2));
  static_assert(!Price::isPriceOnMPV(12500, -1, 25, 2));
  static_assert(!Price::isPriceOnMPV(12500, 4, 25, -1));
}
