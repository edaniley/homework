#pragma once

#include <execinfo.h>
#include <unistd.h>

namespace hw::utility
{
  /**
    * Use with std::set_terminate to generate a backtrace when process crashes
    */
  inline void custom_terminate() {
      void* buffer[256];
      const int size = backtrace(buffer, 256);
      backtrace_symbols_fd(buffer, size, STDERR_FILENO);
      abort();
  }

}
