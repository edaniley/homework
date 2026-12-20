#pragma once

#include <map>
#include <memory>
#include <stdexcept>
#include <typeindex>

#include <hw/type/TypeInfo.hpp>
#include <hw/utility/Format.hpp>

namespace hw::assembly {

// Type-erased lookup of the Ethers owned by an Assembly
// Enables Dispatchers and Components to reach other Ethers without depending on the Assembly type
// Lookups are init-time operations
// Callers should cache the returned pointer
class EtherRegistry {
public:
  template <typename EtherType>
  void add(std::shared_ptr<EtherType> ether) {
    _ethers[std::type_index(typeid(EtherType))] = std::move(ether);
  }

  template <typename EtherType>
  std::shared_ptr<EtherType> get() const {
    auto it = _ethers.find(std::type_index(typeid(EtherType)));
    if (it == _ethers.end()) {
      throw std::invalid_argument(frmt::format("Ether type is not registered: {}", type::TypeName<EtherType>()));
    }
    return std::static_pointer_cast<EtherType>(it->second);
  }

private:
  std::map<std::type_index, std::shared_ptr<void>> _ethers;
};

}
