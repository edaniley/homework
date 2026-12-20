#pragma once

#include <random>
#include <type_traits>
#include <limits>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <array>
#include <vector>
#include <ranges>
#include <algorithm>
#include <thread>

namespace hw::utility {

inline std::uint32_t generateSeed() {
  auto now = std::chrono::high_resolution_clock::now().time_since_epoch();
  auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
  auto tid_hash = std::hash<std::thread::id>{}(std::this_thread::get_id());
  return static_cast<std::uint32_t>(nanos ^ tid_hash);
}

template <typename Container>
requires std::random_access_iterator<typename Container::iterator>
void shuffleContainer(Container& container) noexcept {
  // Thread-local engine seeded only once
  thread_local std::mt19937 engine(generateSeed());
  std::shuffle(container.begin(), container.end(), engine);
}

template <typename IntType = int>
class RandomIntGenerator {
  static_assert(std::is_integral_v<IntType>, "IntType must be an integral type");

public:
  RandomIntGenerator( IntType min = std::numeric_limits<IntType>::min(),
                      IntType max = std::numeric_limits<IntType>::max())
    : _engine(generateSeed()), _dist(min, max) {}

  IntType operator()() {
    return _dist(_engine);
  }

private:
  std::mt19937 _engine;
  std::uniform_int_distribution<IntType> _dist;
};

class SizeGenerator {
public:
  SizeGenerator() : _generator(0, _values.size()-1) {
  }

  uint32_t operator()() {
    return _values[_generator()];
  }

private:
  RandomIntGenerator<uint32_t> _generator;
  const std::array<uint32_t, 6> _values = {100, 200, 200, 300, 500, 1000 };
};

class PriceGenerator {
public:
  PriceGenerator() : _generator(0, _values.size()-1) {
  }

  double operator()() {
    return static_cast<double>(_values[_generator()]);
  }

private:
  RandomIntGenerator<uint32_t> _generator;
  const std::array<uint32_t, 6> _values = {10, 50, 100, 150, 200, 300 };
};

template <size_t N>
class RandomSymbolGenerator {
public:
  RandomSymbolGenerator () : _len(1,N), _char(0, 25) {
  }

  std::string operator()() {
    char symbol[N+1];
    std::memset(symbol, 0, N+1);
    const size_t len = _len();
    for (size_t i = 0; i < len; ++i) {
      symbol[i] = _charset[_char()];
    }
    return symbol;
  }

private:
  RandomIntGenerator<uint32_t> _len;
  RandomIntGenerator<uint32_t> _char;
  const std::string _charset = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
};

template <typename FloatType = double>
class RandomFloatGenerator {
  static_assert(std::is_floating_point_v<FloatType>, "IntType must be an floating point type");

public:
  RandomFloatGenerator( FloatType min = std::numeric_limits<FloatType>::min(),
                        FloatType max = std::numeric_limits<FloatType>::max())
    : _engine(generateSeed()), _dist(min, max) {}

  FloatType operator()() {
    return _dist(_engine);
  }

private:
  std::mt19937 _engine;
  std::uniform_real_distribution<FloatType> _dist;
};

template <class Type, class Container = std::vector<Type>>
class RandomChoice {
  static_assert(std::random_access_iterator<typename Container::iterator>,
                "Container must provide random-access iterators");

public:
  explicit RandomChoice(Container options)
      : _options(std::move(options)), _generator(0, _options.empty() ? 0 : _options.size() - 1)
  {
    if (_options.empty()) {
      throw std::invalid_argument("RandomChoice: options must not be empty");
    }
  }

  RandomChoice(std::initializer_list<Type> init) : RandomChoice(Container(init)) {}

  Type generate() {
    return _options[_generator()];
  }

  Type operator()() { return generate(); }

  std::size_t size() const noexcept { return _options.size(); }

private:
  Container _options;
  RandomIntGenerator<std::size_t> _generator;
};

}
