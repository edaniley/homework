#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <map>
#include <memory>
#include <stdexcept>
#include <fstream>
#include <sstream>
#include <type_traits>
#include <optional>

//#include <rapidyaml/rapidyaml-0.9.0.hpp>
#include <ryml.hpp>
#include <c4/yml/std/std.hpp>

namespace hw::utility {
  class Yaml
  {
  public:
      enum class type { null_t, scalar, sequence, map };

      // ---- construct / parse ----
      Yaml() = default;

      static Yaml load(std::string_view yaml) {
          auto t = std::make_shared<ryml::Tree>();
          ryml::parse_in_arena(ryml::to_csubstr(yaml), t.get());
          return Yaml(std::move(t), normalize_root(t->rootref()));
      }

      static Yaml load_file(const std::string& path) {
          std::ifstream f(path, std::ios::binary);
          if (!f) throw std::runtime_error("hw::core::Config: cannot open file: " + path);
          std::string buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
          return load(buf); // load() normalizes
      }

      // ---- validity / kind ----
      bool valid() const noexcept { return static_cast<bool>(_tree) && !_ref.invalid(); }

      type get_type() const {
          ensure();
          return classify();
      }

      bool is_null() const {
          ensure();
          return classify() == type::null_t;
      }

      bool is_scalar() const {
          ensure();
          return classify() == type::scalar;
      }

      bool is_seq() const {
          ensure();
          return classify() == type::sequence;
      }

      bool is_map() const {
          ensure();
          return classify() == type::map;
      }

      // ---- container size ----
      [[nodiscard]] std::size_t size() const {
          ensure();
          return _ref.is_container() ? static_cast<std::size_t>(_ref.num_children()) : 0u;
      }

      // ---- sequence access (portable: sibling walk) ----
      Yaml operator[](std::size_t i) const {
          ensure();
          if (!_ref.is_seq()) throw std::runtime_error("hw::core::Config: not a sequence");
          const std::size_t n = static_cast<std::size_t>(_ref.num_children());
          if (i >= n) throw std::out_of_range("hw::core::Config: sequence index out of range");
          ryml::ConstNodeRef ch = _ref.first_child();
          for (std::size_t k = 0; k < i && !ch.invalid(); ++k) ch = ch.next_sibling();
          if (ch.invalid()) throw std::out_of_range("hw::core::Config: sequence index out of range");
          return Yaml(_tree, ch);
      }

      // ---- map access (uses find_child) ----
      bool contains(std::string_view key) const {
          ensure();
          if (!_ref.is_map()) return false;
          auto ch = _ref.find_child(ryml::to_csubstr(key));
          return !ch.invalid();
      }

      Yaml operator[](std::string_view key) const {
          ensure();
          if (!_ref.is_map()) throw std::runtime_error(std::string("hw::core::Config: not a map: ") + std::string(key));
          auto ch = _ref.find_child(ryml::to_csubstr(key));
          if (ch.invalid()) throw std::out_of_range(std::string("hw::core::Config: key not found: ") + std::string(key));
          return Yaml(_tree, ch);
      }

      std::vector<std::string> keys() const {
          ensure();
          std::vector<std::string> out;
          if (!_ref.is_map()) return out;
          out.reserve(static_cast<std::size_t>(_ref.num_children()));
          for (ryml::ConstNodeRef ch = _ref.first_child(); !ch.invalid(); ch = ch.next_sibling()) {
              auto k = ch.key();
              out.emplace_back(k.str, k.len);
          }
          return out;
      }

      // ---- dump subtree to YAML (value-only for containers; raw for scalars) ----
      std::string dump() const {
          ensure();
          if (is_scalar()) {
              return scalar();
          }
          std::ostringstream oss;
          emit_yaml_value_only(_ref, oss, 0);
          return oss.str();
      }

      // ---- scalar raw string (no conversion) ----
      std::string scalar() const {
          ensure();
          if (!_ref.has_val()) return {};
          return std::string(_ref.val().str, _ref.val().len);
      }

      // ---- conversions ----
      template <class T>
      T as() const {
          ensure();

          if constexpr (std::is_same<T, std::string>::value) {
              // Scalars -> raw value; Containers -> YAML text (value-only)
              return is_scalar() ? scalar() : dump();
          } else if constexpr (std::is_same<T, bool>::value ||
                                std::is_same<T, short>::value ||
                                std::is_same<T, int>::value ||
                                std::is_same<T, long>::value ||
                                std::is_same<T, long long>::value ||
                                std::is_same<T, unsigned>::value ||
                                std::is_same<T, float>::value ||
                                std::is_same<T, double>::value ||
                                std::is_same<T, long double>::value) {
              if (!is_scalar())
                  throw std::runtime_error("hw::core::Config: scalar expected for numeric/bool");
              return lexical_cast<T>(scalar());
          } else if constexpr (std::is_same<T, std::vector<Yaml>>::value) {
              if (!is_seq()) throw std::runtime_error("hw::core::Config: as<vector<Config>> expects sequence");
              std::vector<Yaml> out;
              out.reserve(size());
              for (std::size_t i = 0; i < size(); ++i) out.emplace_back((*this)[i]);
              return out;
          } else if constexpr (std::is_same<T, std::map<std::string, Yaml>>::value) {
              if (!is_map()) throw std::runtime_error("hw::core::Config: as<map<string,Config>> expects map");
              std::map<std::string, Yaml> out;
              for (auto& k : keys()) out.emplace(k, (*this)[k]);
              return out;
          } else {
              return unsupported_as<T>();
          }
      }

      // YAML-in-string or container -> reparse to a new root (normalized)
      Yaml as_yaml() const {
          return Yaml::load(to_string_view());
      }

      // Small path helper: "a.b[2].c" (no quotes/escapes)
      Yaml get_path(std::string_view path) const {
          ensure();
          ryml::ConstNodeRef cur = _ref;
          std::size_t i = 0, n = path.size();

          auto read_ident = [&](std::size_t& pos) -> std::string {
              std::size_t s = pos;
              while (pos < n) {
                  char ch = path[pos];
                  if (ch == '.' || ch == '[') break;
                  ++pos;
              }
              if (pos == s) throw std::runtime_error("hw::core::Config: empty key in path");
              return std::string(path.substr(s, pos - s));
          };

          while (i < n) {
              // enforce strict dot usage: dot must be followed by an identifier
              if (path[i] == '.') {
                  if (i + 1 >= n || path[i + 1] == '.' || path[i + 1] == '[' || path[i + 1] == ']')
                      throw std::runtime_error("hw::core::Config: empty key in path");
                  ++i;
              }
              if (i >= n) break;

              if (path[i] == '[') {
                  // [index] at current
                  ++i;
                  std::size_t j = i;
                  while (j < n && path[j] != ']') ++j;
                  if (j == n) throw std::runtime_error("hw::core::Config: missing ']'");
                  std::size_t idx = static_cast<std::size_t>(std::stoul(std::string(path.substr(i, j - i))));
                  if (!cur.is_seq() || idx >= static_cast<std::size_t>(cur.num_children()))
                      throw std::out_of_range("hw::core::Config: path index out of range");
                  // sibling-walk idx steps
                  ryml::ConstNodeRef ch = cur.first_child();
                  for (std::size_t k = 0; k < idx && !ch.invalid(); ++k) ch = ch.next_sibling();
                  if (ch.invalid()) throw std::out_of_range("hw::core::Config: path index out of range");
                  cur = ch;
                  i = j + 1;
              } else {
                  // key then optional [idx] chains
                  std::string key = read_ident(i);
                  auto ch = cur.find_child(ryml::to_csubstr(key));
                  if (ch.invalid()) throw std::out_of_range("hw::core::Config: path key not found");
                  cur = ch;

                  while (i < n && path[i] == '[') {
                      ++i;
                      std::size_t j = i;
                      while (j < n && path[j] != ']') ++j;
                      if (j == n) throw std::runtime_error("hw::core::Config: missing ']'");
                      std::size_t idx = static_cast<std::size_t>(std::stoul(std::string(path.substr(i, j - i))));
                      if (!cur.is_seq() || idx >= static_cast<std::size_t>(cur.num_children()))
                          throw std::out_of_range("hw::core::Config: path index out of range");
                      ryml::ConstNodeRef ch2 = cur.first_child();
                      for (std::size_t k = 0; k < idx && !ch2.invalid(); ++k) ch2 = ch2.next_sibling();
                      if (ch2.invalid()) throw std::out_of_range("hw::core::Config: path index out of range");
                      cur = ch2;
                      i = j + 1;
                  }
              }
              // next loop will re-check dot rules
          }
          return Yaml(_tree, cur);
      }

      template <typename T>
      T get_value(const std::string &name, const std::optional<T> & defaultValue = std::nullopt) const {
          if (contains(name)) {
              const T value = (*this)[name].as<T>();
              return value;
          }
          if (defaultValue.has_value()) {
              return *defaultValue;
          }
          throw std::invalid_argument("Missing value for configuration parameter " + name);
      }

  private:
      Yaml(std::shared_ptr<ryml::Tree> t, ryml::ConstNodeRef r) : _tree(std::move(t)), _ref(r) {
      }

      void ensure() const {
          if (!valid()) throw std::runtime_error("hw::core::Config: invalid/null node");
      }

      static ryml::ConstNodeRef normalize_root(ryml::ConstNodeRef r) {
          // unwrap only doc/stream wrappers with exactly one child;
          // stop on actual data nodes (map/seq/scalar)
          while (!r.invalid()
              && !r.is_map()
              && !r.is_seq()
              && !r.has_val()
              && r.num_children() >= 1) {
              r = r.first_child();
          }
          return r;
      }

      type classify() const {
          if (_ref.is_seq()) return type::sequence;
          if (_ref.is_map()) return type::map;
          if (_ref.has_val()) return type::scalar;
          return type::null_t;
      }

      std::string to_string_view() const {
          return is_scalar() ? scalar() : dump();
      }

      // unsupported-as<T> helper (compile-time message)
      template <class T>
      [[noreturn]] static T unsupported_as() {
          static_assert(!std::is_same<T, T>::value,
                        "hw::core::Config::as<T>: unsupported T.\n"
                        "Scalars: string/bool/short/int/long/long long/unsigned/float/double/long double\n"
                        "Containers: std::vector<Config>, std::map<std::string,Config>\n"
                        "Non-scalars -> std::string returns YAML text of the subtree (value-only).");
#if defined(__GNUC__)
          __builtin_unreachable();
#else
          throw std::logic_error("unreachable");
#endif
      }

      // strict lexical casts with normalized errors
      template <class T, class U=T>
      static U lexical_cast(const std::string& s) {
          if constexpr (std::is_same<U, std::string>::value) {
              return s;
          } else if constexpr (std::is_same<U, bool>::value) {
              if (s == "true" || s == "True" || s == "yes" || s == "on" || s == "1") return true;
              if (s == "false" || s == "False" || s == "no" || s == "off" || s == "0") return false;
              throw std::runtime_error("hw::core::Config: bad bool: " + s);
          } else if constexpr (std::is_integral<U>::value) {
              std::size_t idx = 0;
              long long v = 0;
              try { v = std::stoll(s, &idx, 0); } catch (const std::invalid_argument&) {
                  throw std::runtime_error("hw::core::Config: invalid integer: " + s);
              }
              catch (const std::out_of_range&) {
                  throw std::runtime_error("hw::core::Config: integer out of range: " + s);
              }
              if (idx != s.size()) throw std::runtime_error("hw::core::Config: int trailing chars: " + s);
              if constexpr (std::is_same<U, long long>::value) return v;
              if constexpr (std::is_same<U, long>::value) return static_cast<long>(v);
              if constexpr (std::is_same<U, int>::value) return static_cast<int>(v);
              if constexpr (std::is_same<U, short>::value) return static_cast<short>(v);
              if constexpr (std::is_same<U, unsigned>::value) {
                  if (v < 0) throw std::runtime_error("hw::core::Config: negative to unsigned");
                  return static_cast<unsigned>(v);
              }
              return static_cast<U>(v);
          } else if constexpr (std::is_floating_point<U>::value) {
              std::size_t idx = 0;
              long double v = 0;
              try { v = std::stold(s, &idx); } catch (const std::invalid_argument&) {
                  throw std::runtime_error("hw::core::Config: invalid float: " + s);
              }
              catch (const std::out_of_range&) {
                  throw std::runtime_error("hw::core::Config: float out of range: " + s);
              }
              if (idx != s.size()) throw std::runtime_error("hw::core::Config: float trailing chars: " + s);
              if constexpr (std::is_same<U, long double>::value) return v;
              if constexpr (std::is_same<U, double>::value) return static_cast<double>(v);
              if constexpr (std::is_same<U, float>::value) return static_cast<float>(v);
              return static_cast<U>(v);
          } else {
              return unsupported_as<U>();
          }
      }

      // value-only YAML emitter (simple: no quoting/escaping for tricky scalars)
      static void emit_yaml_value_only(ryml::ConstNodeRef n, std::ostringstream& oss, int indent) {
          auto indent_spaces = [&](int k) { for (int i = 0; i < k; ++i) oss.put(' '); };

          if (n.is_map()) {
              for (ryml::ConstNodeRef ch = n.first_child(); !ch.invalid(); ch = ch.next_sibling()) {
                  auto k = ch.key();
                  indent_spaces(indent);
                  oss.write(k.str, k.len);
                  oss << ":";
                  if (ch.is_map() || ch.is_seq()) {
                      oss << "\n";
                      emit_yaml_value_only(ch, oss, indent + 2);
                  } else {
                      if (ch.has_val()) {
                          oss << " ";
                          auto v = ch.val();
                          oss.write(v.str, v.len);
                      }
                      oss << "\n";
                  }
              }
          } else if (n.is_seq()) {
              for (ryml::ConstNodeRef ch = n.first_child(); !ch.invalid(); ch = ch.next_sibling()) {
                  indent_spaces(indent);
                  oss << "-";
                  if (ch.is_map() || ch.is_seq()) {
                      oss << "\n";
                      emit_yaml_value_only(ch, oss, indent + 2);
                  } else {
                      if (ch.has_val()) {
                          oss << " ";
                          auto v = ch.val();
                          oss.write(v.str, v.len);
                      }
                      oss << "\n";
                  }
              }
          } else {
              // scalar or null-ish
              if (n.has_val()) {
                  auto v = n.val();
                  oss.write(v.str, v.len);
              }
              oss << "\n";
          }
      }

      std::shared_ptr<ryml::Tree> _tree;
      ryml::ConstNodeRef _ref;
  };
}
