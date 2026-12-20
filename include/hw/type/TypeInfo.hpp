#pragma once

#include <cstdint>
#include <string_view>
#include <type_traits>

#include <hw/type/NamedType.hpp>

namespace hw::type {

// FNV-1a 64-bit hash algorithm
constexpr uint64_t fnv1a_hash(std::string_view text) noexcept {
  uint64_t hash = 14695981039346656037ULL;
  for (const unsigned char c : text) {
    hash ^= static_cast<uint64_t>(c);
    hash *= 1099511628211ULL;
  }
  return hash;
}

template <typename Type>
struct TypeInfo {
  static constexpr std::string_view name() noexcept {
#ifdef __clang__
      constexpr auto prefix = std::string_view{"[Type = "};
      constexpr auto suffix = std::string_view{"]"};
#elif defined(__GNUC__)
      constexpr auto prefix = std::string_view{"with Type = "};
      constexpr auto suffix = std::string_view{"; "};
#endif
      constexpr auto rawname = std::string_view{__PRETTY_FUNCTION__};
      constexpr auto start = rawname.find(prefix) + prefix.size();
      constexpr auto end = rawname.find(suffix, start);
      return rawname.substr(start, end - start);
  }

  static constexpr uint64_t name_hash = fnv1a_hash(name());
};

template <typename Type>
constexpr std::string_view TypeName() noexcept {
  if constexpr (requires { Type::name_tag(); }) {
    return Type::name_tag();
  }
  else {
    return TypeInfo<Type>::name();
  }
}

template <typename Type>
consteval uint64_t TypeHash() noexcept {
    return fnv1a_hash(TypeName<Type>());
}

static_assert(TypeName<int>() == "int");
static_assert(TypeName<NamedType<"Bid", int>>() == "Bid");
static_assert(TypeName<NamedType<"Bid", int>>() != TypeName<NamedType<"Ask", int>>());
static_assert(TypeHash<int>() == fnv1a_hash("int"));
static_assert(TypeHash<NamedType<"Bid", int>>() == fnv1a_hash("Bid"));
static_assert(TypeHash<NamedType<"Bid", int>>() != TypeHash<NamedType<"Ask", int>>());

template <typename, typename = void>
struct HasValueType : std::false_type {};

template <typename Type>
struct HasValueType<Type, std::void_t<typename Type::value_type>> : std::true_type {};

template <typename Type, bool Condition = HasValueType<Type>::value>
struct UndelyingValueType {
  using type = Type;
};

template <typename Type>
struct UndelyingValueType<Type, true> {
  using type = typename Type::value_type;
};

}