#pragma once

#include <map>
#include <string>

#include <hw/utility/Text.hpp>

namespace hw::assembly {

// Config is an in-memory key/value store for assembly::Context.
// It does not parse any configuration file format itself.
// Applications load their own configuration and populate Config through setAttribute()
class Config {
public:
  void setAttribute(const std::string & object, const std::string & attribute, const std::string & val) {
    _attributes[object][attribute] = val;
  }

  template <typename Type>
  Type getAttribute(const std::string & object, const std::string & attribute, const std::string & defval) const {
    if (auto oit = _attributes.find(object); oit != _attributes.end()) {
      if (auto ait = oit->second.find(attribute); ait != oit->second.end()) {
        return utility::text::fromString<Type>(ait->second);
      }
    }
    return utility::text::fromString<Type>(defval);
  }

private:
  std::map<std::string, std::map<std::string, std::string>> _attributes;
};

}
