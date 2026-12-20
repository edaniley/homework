#pragma once

#include <array>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>

#include <hw/utility/Format.hpp>
#include <hw/type/TypeList.hpp>
#include <hw/type/TypeInfo.hpp>

namespace hw::utility {

using namespace hw::type;

template <typename... MsgTypes>
class MsgCounter {
public:
  using MsgList = type_list<MsgTypes ...>;
  static constexpr size_t MSG_COUNT = mp_size<MsgList>::value;
  static constexpr size_t NAME_SIZE = 1 + MaxTypeNameSize<MsgList>();

  MsgCounter() {
    reset();
  }

  void reset() {
    for (auto &cnt : _counters)
        cnt = 0;
  }

  template <typename MsgType>
  void increment () {
    _counters[mp_find<MsgList, MsgType>::value]++;
  }

  std::string toString() {
    std::ostringstream oss;
    mp_for_each<mp_iota_c<MSG_COUNT>>( [this, &oss] (auto idx) {
      using MsgType = mp_at_c<MsgList, idx>;
      oss << frmt::format("MsgType:{:<{}} {:>{}}\n", TypeName<MsgType>(), NAME_SIZE, _counters[idx], 8);
    });
    return oss.str();
  }

  void foreach(std::function<void(std::string_view msgType, size_t msgCount)> callback) {
    mp_for_each<mp_iota_c<MSG_COUNT>>( [this, callback] (auto idx) {
      using MsgType = mp_at_c<MsgList, idx>;
      callback(TypeName<MsgType>(), _counters[idx]);
    });
  }

private:
  std::array<size_t, MSG_COUNT> _counters;
};

}
