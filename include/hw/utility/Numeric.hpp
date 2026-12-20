#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <array>
#include <stdexcept>
#include <string>

namespace hw::utility {

  class Numeric {
  public:
    constexpr static int LONG_MAX_DIGITS = 19;
    constexpr static int LONG_MIN_DIGITS = -19;

    // Bit mask to isolate the exponent field of an IEEE754 double.
    constexpr static uint64_t EXPONENT_BIT_MASK = 9218868437227405312ULL;
    // Bit mask to isolate the significand field of an IEEE754 double.
    constexpr static uint64_t MANTISSA_BIT_MASK = 4503599627370495ULL;

    /**
      * Returns a representation of the specified floating-point value
      * according to the IEEE 754 floating-point "double
      * format" bit layout.
      *
      * <p>Bit 63 (the bit that is selected by the mask
      * {@code 0x8000000000000000L}) represents the sign of the
      * floating-point number. Bits
      * 62-52 (the bits that are selected by the mask
      * {@code 0x7ff0000000000000L}) represent the exponent. Bits 51-0
      * (the bits that are selected by the mask
      * {@code 0x000fffffffffffffL}) represent the significand
      * (sometimes called the mantissa) of the floating-point number.
      *
      * <p>If the argument is positive infinity, the result is
      * {@code 0x7ff0000000000000L}.
      *
      * <p>If the argument is negative infinity, the result is
      * {@code 0xfff0000000000000L}.
      *
      * <p>If the argument is NaN, the result is
      * {@code 0x7ff8000000000000L}.
      *
      * <p>In all cases, the result is a {@code unsigned long} integer that, when
      * given to the {@link #longBitsToDouble(unsigned long)} method, will produce a
      * double floating-point value the same as the argument to
      * {@code doubleToLongBits} (except all NaN values are
      * collapsed to a single "canonical" NaN value).
      *
      * @param  value  a {@code double} precision floating-point number.
      * @return the bits that represent the floating-point number as ulong.
      */
    static uint64_t doubleToRawULongBits(double value) {
      uint64_t result;
      std::memcpy(&result, &value, sizeof(result));
      // Collapse NaN range to single canonical value
      if (((result & EXPONENT_BIT_MASK) == EXPONENT_BIT_MASK) && (result & MANTISSA_BIT_MASK) != 0L) [[unlikely]] {
        result = 0x7ff8000000000000L;
      }
      return result;
    }

    static double ulongBitsToDouble(uint64_t value) {
      double result;
      std::memcpy(&result, &value, sizeof(result));
      return result;
    }

    /**
      * @return 0 if d1 is numerically equal to d2;
      * -1 if d1 is numerically less than d2;
      * 1 if d1 is numerically greater than d2.
      */
    static int compare(double d1, double d2) {
      if (d1 < d2)
        return -1; // Neither val is NaN, thisVal is smaller
      if (d1 > d2)
        return 1; // Neither val is NaN, thisVal is larger

      uint64_t thisBits = doubleToRawULongBits(d1);
      uint64_t anotherBits = doubleToRawULongBits(d2);

      return thisBits == anotherBits
        ? 0 // Values are equal
        : (thisBits < anotherBits
            ? -1 // (-0.0, 0.0) or (!NaN, NaN)
            : 1); // (0.0, -0.0) or (NaN, !NaN)
    }

    static uint64_t checksum(const void* mem, size_t memsz) noexcept {
      const uint8_t* p = static_cast<const uint8_t*>(mem);
      uint64_t sum = 0;
      while (memsz >= 8) {
        sum ^= *reinterpret_cast<const uint64_t*>(p);
        p += 8;
        memsz -= 8;
    }
      uint64_t tail = 0;
      for (size_t i = 0; i < memsz; ++i) {
        tail |= static_cast<uint64_t>(p[i]) << (i * 8);
      }
      sum ^= tail;
      sum ^= (sum >> 33);
      sum *= 0xff51afd7ed558ccdULL;
      sum ^= (sum >> 33);
      return sum;
    }
  };

  template <std::size_t MAX_DECIMALS>
  struct LongToDoubleConverter {
  public:
    static constexpr double toDouble(long val, int impliedDecimals) {
        if (std::abs(impliedDecimals) > MAX_DECIMALS) [[unlikely]]
          throw std::invalid_argument("impliedDecimals should be within [-"
              + std::to_string(MAX_DECIMALS) + ".."
              + std::to_string(MAX_DECIMALS) + "] range, is: "
              + std::to_string(impliedDecimals));
        return static_cast<double>(static_cast<long double>(val) * factors[idx(impliedDecimals)]);
    }

  private:
    static constexpr std::array<long double, 2 * MAX_DECIMALS + 1> makeFactors() {
      std::array<long double, 2 * MAX_DECIMALS + 1> factors{};
      constexpr std::size_t zero = MAX_DECIMALS;
      factors[zero] = 1.0L;

      for (std::size_t i = zero + 1; i <= 2 * MAX_DECIMALS; ++i) {
        factors[i] = factors[i - 1] * 0.1L;
      }

      for (std::size_t i = zero; i-- > 0;) {
        factors[i] = factors[i + 1] * 10.0L;
      }

      return factors;
    }

    static constexpr std::array<long double, 2 * MAX_DECIMALS + 1> factors = makeFactors();

    static constexpr std::size_t idx(int impliedDecimals) {
      return static_cast<std::size_t>(MAX_DECIMALS + impliedDecimals);
    }
  };
}
