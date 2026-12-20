#pragma once

#include <string>

namespace hw::assembly {

namespace attribute {
  static constexpr std::string DEFAULT_DISPATCHER_SLEEP_TIME = "10ms";
  static constexpr std::string DISPATCHER_SLEEP_TIME = "sleeptime";
  static constexpr std::string DISPATCHER_CORE = "core";
  static constexpr std::string DISPATCHER_AERON_ENABLED = "aeron-enabled";
  static constexpr std::string DISPATCHER_AERON_DIR = "aeron-dir";
  static constexpr std::string DISPATCHER_AERON_MD_TIMEOUT = "md-timeout";

  static constexpr std::string SHARED_ETHER_PATH = "ether-path";
  static constexpr std::string SHARED_ETHER_RESET = "ether-reset";
  // number of message slots of an Ether, rounded up to a power of two
  static constexpr std::string ETHER_CAPACITY = "ether-capacity";

  // Aeron specific
  static constexpr std::string ETHER_AERON_CHANNEL = "aeron-channel";
  static constexpr std::string ETHER_AERON_STREAM_ID = "aeron-stream-id";
  // directory of the media driver; empty means the Aeron default
  static constexpr std::string ETHER_AERON_DIR = "aeron-dir";
}

}
