#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <concepts>
#include <sstream>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <charconv>
#include <stdexcept>
#include <type_traits>
#include <regex>
#include <vector>
#include <cstring>
#include <random>

#include <boost/container/flat_set.hpp>
#include <boost/multiprecision/cpp_int.hpp>

namespace hw::utility::text
{
  [[nodiscard]] inline constexpr bool containsWhitespace(const std::string& str) {
    return std::any_of(str.begin(), str.end(), isspace);
  }

  [[nodiscard]] inline bool isBlankOrEmpty(const std::string& str) {
    if (str.empty()) {
      return true;
    }
    for (char ch : str) {
      if (!std::isspace(static_cast<unsigned char>(ch))) {
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] inline std::string ltrim(const std::string& str) {
    auto it = std::find_if(str.begin(), str.end(), [](unsigned char ch) {
      return !std::isspace(ch);
    });
    return {it, str.end()};
  }

  inline std::string trim(const std::string& s) {
    auto start = s.find_first_not_of(" \t\n\r");
    auto end = s.find_last_not_of(" \t\n\r");
    if (start == std::string::npos) return "";
    return s.substr(start, end - start + 1);
  }

  // non-allocating variant; the result is a view into the argument
  [[nodiscard]] constexpr std::string_view trim(std::string_view s) noexcept {
    const size_t first = s.find_first_not_of(" \t\n\r");
    if (first == std::string_view::npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\n\r") - first + 1);
  }

  // Non-throwing conversion of the whole text to bool, enum, integral or floating point value.
  // The text must be consumed entirely; on failure the value is unspecified.
  // - bool: "true"/"false"/"1"/"0", case insensitive, surrounding whitespace ignored
  // - enum: converted via its underlying integral type
  // - integral: allowHexPrefix accepts "0x"/"0X" prefix and parses the rest as base 16
  // - constexpr for all but floating point types (std::from_chars for floating point is not constexpr)
  template <typename T>
  requires (std::is_same_v<T, bool> || std::is_enum_v<T> || std::is_integral_v<T> || std::is_floating_point_v<T>)
  [[nodiscard]] constexpr bool tryFromString(std::string_view text, T& value, bool allowHexPrefix = false) noexcept {
    if constexpr (std::is_same_v<T, bool>) {
      text = trim(text);
      auto equals = [text](std::string_view word) constexpr {
        if (text.size() != word.size()) return false;
        for (size_t i = 0; i < word.size(); ++i) {
          if ((text[i] | 0x20) != word[i]) return false;
        }
        return true;
    };
      if (equals("true") || text == "1") { value = true; return true; }
      if (equals("false") || text == "0") { value = false; return true; }
      return false;
    } else if constexpr (std::is_enum_v<T>) {
      std::underlying_type_t<T> underlying{};
      if (!tryFromString(text, underlying, allowHexPrefix)) return false;
      value = static_cast<T>(underlying);
      return true;
    } else if constexpr (std::is_integral_v<T>) {
      int base = 10;
      if (allowHexPrefix && text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        text.remove_prefix(2);
      }
      const char* end = text.data() + text.size();
      const auto [ptr, ec] = std::from_chars(text.data(), end, value, base);
      return ec == std::errc{} && ptr == end;
    } else {
      const char* end = text.data() + text.size();
      const auto [ptr, ec] = std::from_chars(text.data(), end, value);
      return ec == std::errc{} && ptr == end;
    }
  }

  struct SplitOptions {
    bool trim_tokens = true;
    bool include_empty = false;
  };

  namespace detail {
    inline std::vector<std::string> splitImpl(std::string_view s, std::string_view delimiter, SplitOptions split_opts) {
      if (delimiter.empty()) {
        throw std::invalid_argument("splitString: delimiter must not be empty");
      }
      std::vector<std::string> tokens;
      size_t start = 0;
      while (true) {
        const size_t end = s.find(delimiter, start);
        std::string_view token = s.substr(start, end == std::string_view::npos ? end : end - start);
        if (split_opts.trim_tokens) {
          token = trim(token);
        }
        if (!token.empty() || split_opts.include_empty) {
          tokens.emplace_back(token);
        }
        if (end == std::string_view::npos) {
          break;
        }
        start = end + delimiter.size();
      }
      return tokens;
    }
  }

  // With include_empty an empty segment is kept, so "a,b," gives {"a", "b", ""} and "" gives {""}.
  [[nodiscard]] inline std::vector<std::string> splitString(const std::string& s, char delimiter,
                                                            SplitOptions split_opts = SplitOptions()) {
    return detail::splitImpl(s, std::string_view(&delimiter, 1), split_opts);
  }

  // The delimiter must not be empty (std::invalid_argument).
  [[nodiscard]] inline std::vector<std::string> splitString(const std::string& s, const std::string& delimiter,
                                                            SplitOptions split_opts = SplitOptions()) {
    return detail::splitImpl(s, delimiter, split_opts);
  }

  inline std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),[] (unsigned char c) { return std::tolower(c); });
    return s;
  }

  template <typename T>
  T fromString(const std::string& str) {
    if constexpr (std::is_same_v<T, std::string>) {
      return str;
    } else if constexpr (std::is_same_v<T, bool> || std::is_enum_v<T> || std::is_integral_v<T> || std::is_floating_point_v<T>) {
      T value{};
      if (!tryFromString(str, value, true)) {
        if constexpr (std::is_same_v<T, bool>) {
            throw std::invalid_argument("Invalid boolean value: '" + str + "'. Accepted values: true/false, 1/0");
        } else if constexpr (std::is_floating_point_v<T>) {
            throw std::invalid_argument("Invalid numeric conversion for: " + str);
        } else {
            throw std::invalid_argument("Invalid integral conversion for: " + str);
        }
      }
      return value;
    } else if constexpr (std::is_same_v<T, std::chrono::system_clock::time_point>) {
      std::tm tm = {};
      std::istringstream iss(str);
      iss >> std::get_time(&tm, "%Y-%m-%dT%H:%M:%S");
      if (iss.fail()) {
        throw std::invalid_argument("Invalid time point format (expected ISO 8601), but got: " + str);
      }
      // use UTC instead local time (std::mktime)
      std::time_t t = timegm(&tm);
      return std::chrono::system_clock::from_time_t(t);
    } else if constexpr (std::is_convertible_v<T, std::chrono::nanoseconds>) {
      // One or more <digits><unit> terms, e.g. "1h30min"; nothing else is accepted.
      static const std::regex term_regex(R"((\d+)(hours|hour|hrs|hr|h|millis|msec|micros|min|ms|m|sec|s|usec|us|ns|days|day|d))");
      struct Unit { const char * name; int64_t nanos; };
      static constexpr Unit units[] = {
          {"days", 86'400'000'000'000LL}, {"day", 86'400'000'000'000LL}, {"d", 86'400'000'000'000LL},
          {"hours", 3'600'000'000'000LL}, {"hour", 3'600'000'000'000LL}, {"hrs", 3'600'000'000'000LL},
          {"hr", 3'600'000'000'000LL}, {"h", 3'600'000'000'000LL},
          {"min", 60'000'000'000LL}, {"m", 60'000'000'000LL},
          {"sec", 1'000'000'000LL}, {"s", 1'000'000'000LL},
          {"millis", 1'000'000LL}, {"msec", 1'000'000LL}, {"ms", 1'000'000LL},
          {"micros", 1'000LL}, {"usec", 1'000LL}, {"us", 1'000LL},
          {"ns", 1LL}
      };

      std::sregex_iterator it(str.begin(), str.end(), term_regex);
      const std::sregex_iterator end;
      int64_t total = 0;
      size_t consumed = 0;

      for (; it != end; ++it) {
        // terms must be adjacent: anything between or around them is an error
        if (it->prefix().length() != 0) {
          throw std::invalid_argument("Invalid duration format: '" + str + "'");
        }
        consumed += static_cast<size_t>(it->length());

        int64_t value = 0;
        const std::string number = (*it)[1].str();
        if (std::from_chars(number.data(), number.data() + number.size(), value).ec != std::errc{}) {
          throw std::invalid_argument("Duration value out of range: '" + str + "'");
        }
        const std::string unitName = (*it)[2].str();
        const auto unit = std::find_if(std::begin(units), std::end(units),
                                        [&](const Unit & u) { return unitName == u.name; });
        int64_t nanos = 0;
        if (unit == std::end(units) ||
          __builtin_mul_overflow(value, unit->nanos, &nanos) ||
          __builtin_add_overflow(total, nanos, &total)) {
          throw std::invalid_argument("Duration out of range or bad unit: '" + str + "'");
        }
      }

      if (consumed != str.size() || consumed == 0) {
          throw std::invalid_argument("Invalid duration format: '" + str + "'");
      }

      return std::chrono::duration_cast<T>(std::chrono::nanoseconds(total));
    } else {
      static_assert(sizeof(T) == 0, "Unsupported type for conversion");
      return 0; // never reached but satisfies compiler warning: not all paths return a value
    }
  }

  template <typename T>
  std::string toString(const T& value) {
    if constexpr (std::is_same_v<T, std::string>) {
        return value;
    } else if constexpr (std::is_same_v<T, bool>) {
        return value ? "true" : "false";
    } else if constexpr (std::is_enum_v<T>) {
        return toString(static_cast<std::underlying_type_t<T>>(value));
    } else if constexpr (std::is_same_v<T, char>) {
        return std::string(1, value);
    } else if constexpr (std::is_same_v<T, signed char> || std::is_same_v<T, unsigned char>) {
        return std::to_string(static_cast<int>(value));
    } else if constexpr (std::is_same_v<std::remove_cv_t<T>, __int128_t> ||
                         std::is_same_v<std::remove_cv_t<T>, __uint128_t>) {
        using PrintType = std::conditional_t<
            std::is_same_v<std::remove_cv_t<T>, __int128_t>,
            boost::multiprecision::int128_t,
            boost::multiprecision::uint128_t
        >;
        return PrintType(value).str();
    } else if constexpr (std::floating_point<T>) {
        std::ostringstream stream;
        stream << value;
        return stream.str();
    } else if constexpr (std::integral<T>) {
        return std::to_string(value);
    } else if constexpr (std::is_same_v<T, std::chrono::system_clock::time_point>) {
        const std::time_t time = std::chrono::system_clock::to_time_t(value);
        std::tm tm;
        gmtime_r(&time, &tm);
        char buffer[32];
        std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S", &tm);
        return buffer;
    } else if constexpr (requires { typename T::rep; typename T::period; }) {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(value);
        if (ns % std::chrono::days{1} == std::chrono::nanoseconds{0}) {
            return std::to_string(std::chrono::duration_cast<std::chrono::days>(ns).count()) + "d";
        }
        if (ns % std::chrono::hours{1} == std::chrono::nanoseconds{0}) {
            return std::to_string(std::chrono::duration_cast<std::chrono::hours>(ns).count()) + "h";
        }
        if (ns % std::chrono::minutes{1} == std::chrono::nanoseconds{0}) {
            return std::to_string(std::chrono::duration_cast<std::chrono::minutes>(ns).count()) + "min";
        }
        if (ns % std::chrono::seconds{1} == std::chrono::nanoseconds{0}) {
            return std::to_string(std::chrono::duration_cast<std::chrono::seconds>(ns).count()) + "sec";
        }
        if (ns % std::chrono::milliseconds{1} == std::chrono::nanoseconds{0}) {
            return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(ns).count()) + "ms";
        }
        if (ns % std::chrono::microseconds{1} == std::chrono::nanoseconds{0}) {
            return std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(ns).count()) + "us";
        }
        return std::to_string(ns.count()) + "ns";
    } else {
      static_assert(sizeof(T) == 0, "Unsupported type for conversion");
    }
  }

    // Hex dump, `width` bytes per line, optionally followed by the printable characters.
    [[nodiscard]] inline std::string toHex(const void* mem, size_t memsz, size_t width = 32, bool addtext = true) {
        if (width == 0) {
          throw std::invalid_argument("toHex: width must be positive");
      }
      static constexpr char digits[] = "0123456789abcdef";
      const auto* bytes = static_cast<const unsigned char*>(mem);
      std::string out;
      out.reserve((memsz / width + 1) * (width * 4 + 1));
      while (memsz) {
        const size_t len = std::min(width, memsz);
        for (size_t col = 0; col < len; ++col) {
          out += digits[bytes[col] >> 4];
          out += digits[bytes[col] & 0x0f];
          out += ' ';
        }
        out.append(3 * (width - len), ' ');
        if (addtext) {
          for (size_t col = 0; col < len; ++col) {
            out += (bytes[col] >= 32 && bytes[col] <= 126) ? static_cast<char>(bytes[col]) : '.';
          }
        } else {
          out.pop_back();
        }
        out += '\n';
        memsz -= len;
        bytes += len;
      }
      return out;
    }

  inline std::string randomString(size_t length) {
    static constexpr char chars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    constexpr int charsSize = sizeof(chars) - 1;
    thread_local std::mt19937 gen(std::random_device{}());
    std::uniform_int_distribution<> dist(0, charsSize - 1);
    std::string s(length, '\0');
    std::generate_n(s.begin(), length, [&]() {
      return chars[dist(gen)];
    });
    return s;
  }

  inline uint8_t toNibble(char in) {
    char out;
    if ('0' <= in && in <= '9') out = in - '0';
    else if ('a' <= in && in <= 'f') out = in - 'a' + 10;
    else if ('A' <= in && in <= 'F') out = in - 'A' + 10;
    else {
      throw std::invalid_argument("Invalid hex character");
    }
    return (uint8_t)out;
  }

  // from https://stackoverflow.com/questions/16388510/evaluate-a-string-with-a-switch-in-c
  constexpr unsigned int str2int(const std::string& str, int h = 0) {
    return !str[h] ? 5381 : (str2int(str, h+1) * 33) ^ str[h];
  }

  namespace {
    //  https://stackoverflow.com/questions/38955940/how-to-concatenate-static-strings-at-compile-time
    template <std::string_view const&... Strs>
    struct join
    {
      // Join all strings into a single std::array of chars
      static constexpr auto impl() noexcept
      {
        constexpr std::size_t len = (Strs.size() + ... + 0);
        std::array<char, len + 1> arr{};
        auto append = [i = 0, &arr](auto const& s) mutable {
          for (auto c : s) arr[i++] = c;
        };
        (append(Strs), ...);
        arr[len] = 0;
        return arr;
      }
      // Give the joined string static storage
      static constexpr auto arr = impl();
      // View as a std::string_view
      static constexpr std::string_view value {arr.data(), arr.size() - 1};
    };
  }

  template <std::string_view const&... Strs>
  static constexpr auto JoinStrings = join<Strs...>::value;

  // Parses a comma-separated list of individual values and inclusive ranges.
  // Intended use case: processing configuration data during process initialization phase
  // Examples:
  //   "1,77,4,2:6,22:22" -> {1, 2, 3, 4, 5, 6, 22, 77}
  //   "-3:-1,5"          -> {-3, -2, -1, 5}
  //
  // The returned values are sorted and duplicates are removed.
  // The range delimiter defaults to ':', but another delimiter can be supplied.
  template <typename ValueType>
  requires(std::is_integral_v<ValueType> && !std::is_same_v<ValueType, bool>)
  inline std::vector<ValueType> parseListOrRanges(const char* csv, char rangeDelimiter = ':') {
    if (csv == nullptr || *csv == '\0') return {};

    boost::container::flat_set<ValueType> out;

    for (auto token : splitString(csv, ',')) { // trims by default
      if (token.empty()) continue;

      if (token.front() == rangeDelimiter || token.back() == rangeDelimiter) {
        throw std::invalid_argument("Invalid range (missing endpoint): " + token);
      }

      const auto parts = splitString(token, rangeDelimiter, SplitOptions{true, true});
      if (parts.size() == 1) {
        out.insert(fromString<ValueType>(parts[0]));
        continue;
      }

      if (parts.size() != 2) {
        throw std::invalid_argument("Invalid token (too many range delimiters): " + token);
      }

      if (parts[0].empty() || parts[1].empty()) {
        throw std::invalid_argument("Invalid range (missing endpoint): " + token);
      }

      const ValueType first = fromString<ValueType>(parts[0]);
      const ValueType last = fromString<ValueType>(parts[1]);
      if (last < first) {
        throw std::invalid_argument("Invalid range (end < start): " + token);
      }

      for (ValueType value = first; ; ++value) {
        out.insert(value);

        if (value == last) break;

        if (value == std::numeric_limits<ValueType>::max()) {
          throw std::out_of_range("Range expansion overflow: " + token);
        }
      }
    }

    return {out.begin(), out.end()};
  }
}
