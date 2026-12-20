#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <array>
#include <tuple>
#include <algorithm>
#include <string_view>
#include <type_traits>
#include <initializer_list>

#include <hw/type/NameTag.hpp>
#include <hw/type/TypeList.hpp>
#include <hw/utility/Text.hpp>

namespace hw::utility {

// field definition
template <type::NameTag Name, typename Inserter>
struct KeyAttribute {
  static constexpr auto name = Name;
  static constexpr size_t size = Inserter::SIZE;
  using inserter_type = Inserter;
};

template <typename Type, typename AccessorList>
class KeyBuilder;

template <typename Type, typename... Fields>
class KeyBuilder<Type, type::type_list<Fields...>> {
public:
  // total size of all fields, i.e. the key size of the schema before alignment padding
  static constexpr size_t SIZE = (Fields::size + ... + 0);

private:
  template <type::NameTag Name, typename Tuple>
  struct FindField;

  template <type::NameTag Name>
  struct FindField<Name, std::tuple<>> {
    using type = void; // not found
  };

  template <type::NameTag Name, typename Head, typename... Tail>
  struct FindField<Name, std::tuple<Head, Tail...>> {
    using type = std::conditional_t<
      (Head::name.toString() == Name.toString()),
      Head,
      typename FindField<Name, std::tuple<Tail...>>::type
    >;
};

  // helper to detect default_byte member
  template <typename Attr, typename = void>
  struct GetDefaultByte {
    static constexpr std::byte value{0};
  };

  template <typename Attr>
  struct GetDefaultByte<Attr, std::void_t<decltype(Attr::default_byte)>> {
    static constexpr std::byte value = Attr::default_byte;
  };

  // use case : for using run-time configuration for
  // selecting key builder from list of precompiled key builder templates
  // The order matters: the list must name the same fields in the same order as Tags
  template <type::NameTag... Tags>
  static constexpr bool matchTagList(std::string_view list) noexcept {
    constexpr std::array<std::string_view, sizeof...(Tags)> expected{Tags.toString()...};
    std::string_view remaining = list;
    size_t found_count = 0;

    while (!remaining.empty()) {
      size_t pos = remaining.find(',');
      std::string_view token = (pos == std::string_view::npos) ? remaining : remaining.substr(0, pos);
      token = text::trim(token);
      if (!token.empty()) {
        if (found_count >= expected.size() || token != expected[found_count]) return false;
        found_count++;
      }

      if (pos == std::string_view::npos)
        break;

      remaining.remove_prefix(pos + 1);
    }
    return found_count == sizeof...(Tags);
  }

  // Same as matchTagList, but the order of the list is irrelevant: it must name each of Tags exactly once.
  // use case : PaddedBuilder, whose key layout follows the field definition order, not the selection order.
  template <type::NameTag... Tags>
  static constexpr bool matchTagSet(std::string_view list) noexcept {
      constexpr std::array<std::string_view, sizeof...(Tags)> expected{Tags.toString()...};
      std::array<bool, sizeof...(Tags) + 1> seen{};
      std::string_view remaining = list;
      size_t found_count = 0;

      while (!remaining.empty()) {
        const size_t pos = remaining.find(',');
        const std::string_view token = text::trim(pos == std::string_view::npos ? remaining : remaining.substr(0, pos));

        if (!token.empty()) {
          size_t index = 0;
          while (index < expected.size() && expected[index] != token) ++index;
          if (index == expected.size() || seen[index]) return false;
          seen[index] = true;
          ++found_count;
        }

        if (pos == std::string_view::npos)
          break;

        remaining.remove_prefix(pos + 1);
      }
      return found_count == sizeof...(Tags);
  }

public:
  // Matches the field layout (names, sizes and order) against a run-time description
  // "Name:size, Name:size, ...", e.g. a schema read from the cache.
  // Use case : verify that precompiled key layout is valid for the configured schema.
  static constexpr bool matchSchema(std::string_view signature) noexcept {
    std::string_view remaining = signature;
    size_t count = 0;
    bool ok = true;

    auto check = [&](std::string_view name, size_t size) constexpr {
      const size_t pos = remaining.find(',');
      std::string_view token = text::trim(pos == std::string_view::npos ? remaining : remaining.substr(0, pos));
      remaining = pos == std::string_view::npos ? std::string_view{} : remaining.substr(pos + 1);
      const size_t colon = token.find(':');
      size_t parsed = 0;
      if (colon == std::string_view::npos || text::trim(token.substr(0, colon)) != name ||
        !text::tryFromString(text::trim(token.substr(colon + 1)), parsed) || parsed != size) {
        ok = false;
      }
      ++count;
    };
    (check(Fields::name.toString(), Fields::size), ...);
    return ok && count == sizeof...(Fields) && remaining.empty();
  }

  //
  // Builder: constructs key using ONLY selected fields, in specified order.
  //
  template <type::NameTag... SelectedFields>
  class Builder {
    using AllFieldsTuple = std::tuple<Fields...>;

    template <type::NameTag Name>
    using ResolvedField = typename FindField<Name, AllFieldsTuple>::type;

    static_assert((!std::is_void_v<ResolvedField<SelectedFields>> && ...),
                  "One or more requested fields were not found in the AccessorList.");

    static constexpr size_t RAW_SIZE = (ResolvedField<SelectedFields>::size + ... + 0);

    static consteval auto makeFieldNameCsvString() {
      constexpr size_t textSize =
          (SelectedFields.toString().size() + ... + 0) +
          (sizeof...(SelectedFields) > 0 ? sizeof...(SelectedFields) - 1 : 0);

      std::array<char, textSize + 1> result{};
      size_t offset = 0;
      size_t fieldIndex = 0;

      auto append = [&](std::string_view field) constexpr {
        if (fieldIndex++ != 0) {
          result[offset++] = ',';
        }
        for (char c : field) {
          result[offset++] = c;
        }
      };

      (append(SelectedFields.toString()), ...);
      result[offset] = '\0';
      return result;
    }

    inline static constexpr auto FieldNameCsvString = makeFieldNameCsvString();

public:
    inline static constexpr std::string_view FieldNameCsvList{
      FieldNameCsvString.data(), FieldNameCsvString.size() - 1
    };

    static constexpr std::string_view name_tag() noexcept {
      return FieldNameCsvList;
    }

    static constexpr size_t SIZE = (RAW_SIZE + 7) & ~7;

    explicit Builder(const Type & source) : _source(source) {}

    void make(std::byte* destination) const noexcept {
      std::byte* current = destination;
      // using FieldList = mp_list<ResolvedField<SelectedFields>...>;
      ([&]() {
        using Field = ResolvedField<SelectedFields>;
        // call field accessor e.g. CopyFromType<EvaluateRequest, &EvaluateRequest::getInstrumentId>
        typename Field::inserter_type()(this->_source, current);
        current += Field::size;
      }(), ...);

      size_t bytes_written = current - destination;
      if (bytes_written < SIZE) {
        std::memset(current, 0, SIZE - bytes_written);
      }
    }

    static constexpr bool matchList(std::string_view list) noexcept {
      return KeyBuilder::matchTagList<SelectedFields...>(list);
    }

  private:
    const Type & _source;
  };

  //
  // PaddedBuilder: constructs key using ALL fields, in TypeList definition order.
  // selected fields are copied; unselected fields are padded.
  //
  template <type::NameTag... SelectedFields>
  class PaddedBuilder {
    // identify which fields are selected
    template <type::NameTag FieldName>
    static constexpr bool IsSelected = ((FieldName.toString() == SelectedFields.toString()) || ...);

    // calculate total size from the definition list
    static constexpr size_t RAW_SIZE = KeyBuilder::SIZE;

    template <type::NameTag FieldName>
    static constexpr bool IsDefined = ((FieldName.toString() == Fields::name.toString()) || ...);

    static_assert((IsDefined<SelectedFields> && ...),"One or more requested fields were not found in the AccessorList.");

  public:
    static constexpr size_t SIZE = (RAW_SIZE + 7) & ~7;

    explicit PaddedBuilder(const Type& source) : _source(source) {}

    void make(std::byte * destination) const noexcept {
      std::byte * current = destination;

      // iterate over ALL fields in definition order
      ([&]() {
        using F = Fields;
        if constexpr (IsSelected<F::name>) {
          typename F::inserter_type()(this->_source, current);
        }
        else {
          constexpr std::byte pad = GetDefaultByte<F>::value;
          std::memset(current, static_cast<int>(pad), F::size);
        }
        current += F::size;
      }(), ...);

      size_t bytes_written = current - destination;
      if (bytes_written < SIZE) {
        std::memset(current, 0, SIZE - bytes_written);
      }
    }

    // order of the list is irrelevant: the key layout follows the field definition order
    static constexpr bool matchList(std::string_view list) noexcept {
      return KeyBuilder::matchTagSet<SelectedFields...>(list);
    }

  private:
      const Type & _source;
  };
};

}
