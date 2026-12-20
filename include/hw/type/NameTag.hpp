#pragma once

#include <cstddef>
#include <algorithm>
#include <string_view>
#include <ostream>
#include <compare>
#include <utility>

namespace hw::type {

template <size_t N>
class NameTag {
public:
    static constexpr auto tag_size = N - 1;

  constexpr NameTag(const char (&str)[N]) noexcept {
    std::copy_n(str, tag_size, _nametag);
  }

  constexpr size_t size() const noexcept {
    return tag_size;
  }

  constexpr std::string_view toString() const noexcept {
    return {_nametag, tag_size};
  }

  constexpr operator std::string_view () const noexcept {
    return toString();
  }

  constexpr auto operator <=> (const NameTag & other) const noexcept {
    return toString() <=> other.toString();
  }

  constexpr bool operator == (const NameTag & other) const noexcept {
    return toString() == other.toString();
  }

  char _nametag[tag_size];
};

template <size_t N>
NameTag(const char (&)[N]) -> NameTag<N>;

template <const std::string_view & Tag>
consteval auto MakeNameTag() {
  return []<size_t ... Index>(std::index_sequence<Index ...>) {
    constexpr char text[] = {Tag[Index]..., '\0'};
    return NameTag{text};
  } (std::make_index_sequence<Tag.size()>{});
}

template <size_t N>
std::ostream & operator << (std::ostream & os, const NameTag<N> & tag) {
    return os << tag.toString();
}

static_assert(NameTag("ping") == NameTag("ping"));
static_assert(NameTag("ping") < NameTag("pong"));
static_assert(NameTag("pong") > NameTag("ping"));

}
