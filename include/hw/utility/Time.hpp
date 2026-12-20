#pragma once

#include <cstdint>
#include <ctime>
#include <chrono>
#include <type_traits>
#include <thread>
#include <x86intrin.h>
#include <sstream>
#include <iomanip>

#include <hw/utility/Format.hpp>

namespace hw::utility {

  using namespace std::chrono;

  using Timepoint = system_clock::time_point;
  using Timestamp = int64_t;

  template <typename T>
  struct DurationType : std::false_type {};

  template <typename Rep, typename Period>
  struct DurationType<std::chrono::duration<Rep, Period>> : std::true_type {};

  template <typename T>
  inline constexpr bool IsDuration = DurationType<T>::value;

  template <typename Duration>
  constexpr Timepoint RoundTimepoint(const Timepoint& timepoint, const Duration& duration) {
    const auto bucketCnt = std::chrono::duration_cast<Duration>(timepoint.time_since_epoch());
    return Timepoint(bucketCnt - (bucketCnt % duration));
  }

  static_assert(RoundTimepoint(Timepoint(std::chrono::seconds(17)), std::chrono::seconds(15)) == Timepoint(std::chrono::seconds(15)));

  template <typename Duration>
  constexpr Duration DurationFromNanoseconds(int64_t nanoseconds) {
    return std::chrono::duration_cast<Duration>(std::chrono::nanoseconds(nanoseconds));
  }

  template <typename Timepoint>
  constexpr int64_t TimepointToNanoseconds(const Timepoint& timepoint) {
    return static_cast<int64_t>
    (
      std::chrono::time_point_cast<std::chrono::nanoseconds>(timepoint).time_since_epoch().count()
    );
  }

  constexpr Timepoint TimepointFromNanoseconds(int64_t nanoseconds) {
    return Timepoint(std::chrono::nanoseconds(nanoseconds));
  }

  static_assert(TimepointToNanoseconds(TimepointFromNanoseconds(1748908800000000000)) == 1748908800000000000);

  template <typename Duration>
  constexpr int64_t DurationToNanoseconds(const Duration duration) {
    return static_cast<int64_t>
    (
      std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count()
    );
  }

  static_assert(DurationToNanoseconds(std::chrono::seconds(42)) == 42'000'000'000);
  static_assert(DurationToNanoseconds(std::chrono::nanoseconds(42)) == 42);

  inline Timepoint TimepointFromString(const char* str, const char* format = "%Y-%m-%d %H:%M:%S") {
    std::tm t{};
    std::istringstream ss(str);
    ss >> std::get_time(&t, format);
    if (ss.fail()) {
      throw std::runtime_error("failed to parse time string");
    }
    std::time_t time = mktime(&t);
    if (time == -1) {
      throw std::runtime_error("mktime failed");
    }
    return std::chrono::system_clock::from_time_t(time);
  }

  inline std::string TimestampToUtcString(Timestamp timestampNanos) {
    std::time_t seconds = static_cast<std::time_t>(timestampNanos / 1000000000ULL);
    std::uint64_t remainingNanos = timestampNanos % 1000000000ULL;
    std::tm tm_struct;
    gmtime_r(&seconds, &tm_struct);
    char buffer[80];
    std::strftime(buffer, sizeof(buffer), "%F %T", &tm_struct);
    std::ostringstream oss;
    oss << buffer << "." << std::setw(9) << std::setfill('0') << remainingNanos << " UTC";
    return oss.str();
  }

  inline std::string TimepointToUtcString(Timepoint timepointNanos) {
    return TimestampToUtcString(TimepointToNanoseconds(timepointNanos));
  }

  inline std::string TimestampToLocalString(Timestamp timestampNanos) {
    std::time_t seconds = static_cast<std::time_t>(timestampNanos / 1000000000ULL);
    std::uint64_t remainingNanos = timestampNanos % 1000000000ULL;
    std::tm tm_struct;
    localtime_r(&seconds, &tm_struct);
    char buffer[80];
    std::strftime(buffer, sizeof(buffer), "%F %T", &tm_struct);
    std::ostringstream oss;
    oss << buffer << "." << std::setw(9) << std::setfill('0') << remainingNanos;
    return oss.str();
  }

  inline std::string TimepointToLocalString(Timepoint timepointNanos) {
    return TimestampToLocalString(TimepointToNanoseconds(timepointNanos));
  }

  [[nodiscard]] inline long currentEpochNanos() {
    return std::chrono::duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count();
  }

  [[nodiscard]] inline std::string epochNanosToStringUtc(std::int64_t epochNanos) {
    return TimestampToUtcString(epochNanos);
  }

}
