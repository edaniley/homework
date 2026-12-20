#pragma once

#include <cstddef>
#include <new>

inline constexpr size_t ALIGNAS = 64;

namespace hw::utility {

static constexpr size_t roundup(size_t value, size_t multiple) noexcept {
  if (multiple == 0) return value;
  if ((multiple & (multiple - 1)) == 0) {
    const size_t mask = multiple - 1;
    return (value + mask) & ~mask;
  }
  const size_t r = (value + multiple - 1) / multiple;
  return r * multiple;
}

template <class Type>
static constexpr size_t memAlignUp(size_t value) noexcept {
  return roundup(value, alignof(Type));
}

static constexpr size_t memAlignUpTo(size_t value, size_t alignment) noexcept {
  return roundup(value, alignment);
}

}
