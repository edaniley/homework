#pragma once

#include <string>
#include <hw/assembly/Config.hpp>

namespace hw::assembly
{

struct Context {
  explicit Context(const std::string name)
  : appname(name) { }
  const std::string appname;
  Config config;

  void setAttribute(std::string_view object, const std::string & attribute, const std::string & val) {
    config.setAttribute(std::string(object), attribute, val);
  }

  template <typename Type>
  Type getAttribute(std::string_view object, const std::string & attribute, const std::string & defval) const {
    return config.getAttribute<Type>(std::string(object), attribute, defval);
  }
};

}
