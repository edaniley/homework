#pragma once
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <hw/assembly/Attributes.hpp>
#include <hw/utility/SharedMem.hpp>

namespace hw::assembly {

// Returns the shared memory path configured for an Ether (attribute::SHARED_ETHER_PATH on the Ether name).
// Throws if the path is not configured.
template <typename AppContext>
std::string sharedEtherPath(const AppContext & context, std::string_view etherName) {
  std::string path = context.template getAttribute<std::string>(std::string(etherName), attribute::SHARED_ETHER_PATH, "");
  if (path.empty()) {
    throw std::invalid_argument("Missing '" + attribute::SHARED_ETHER_PATH + "' setting for shared ether " +
        std::string(etherName));
  }
    return path;
}

// Maps the shared memory file of an Ether using settings retrieved from the application context:
//   attribute::SHARED_ETHER_PATH  - required file path
//   attribute::SHARED_ETHER_RESET - optional, default false
class SharedEtherStorage {
public:
  template <typename AppContext>
  SharedEtherStorage(const AppContext & context, std::string_view etherName, size_t size)
    : _path(sharedEtherPath(context, etherName)),
      _resetRequested(context.template getAttribute<bool>(std::string(etherName),
          attribute::SHARED_ETHER_RESET, "false")),
      _memory(_path.c_str(), size, false, _resetRequested) {}

  uint8_t * data() const noexcept { return reinterpret_cast<uint8_t *>(_memory.data()); }
  size_t size() const noexcept { return _memory.size(); }
  const std::string & path() const noexcept { return _path; }

  // Ether content must be (re)initialised when reset is configured or the file has just been created
  bool reset() const noexcept { return _resetRequested || _memory.fresh(); }
  bool hugePages() const noexcept { return _memory.hugePages(); }

private:
  std::string _path;
  bool _resetRequested;
  utility::SharedMem<utility::SharedMemMode::ReadWrite> _memory;
};

}
