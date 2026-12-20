#pragma once

#include <sched.h>
#include <unistd.h>
#include <fstream>
#include <set>
#include <ranges>
#include <algorithm>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <errno.h>
#include <x86intrin.h>
#include <thread>

#include <hw/utility/Text.hpp>

namespace hw::utility
{

#define breakpoint() asm ("int $3")

  using CPUCycles = int64_t;

  inline CPUCycles tsc() noexcept {
    unsigned int aux;
    return static_cast<CPUCycles>(__rdtscp(&aux));
  }

  // Family of functions intended for CPU core management during process
  // or thread startup.

  // getAvailableCores() returns the list of CPU cores on which the current
  // user is permitted to set thread affinity.
  //
  // Selection of cores for thread affinity should be coordinated with system
  // administrators and application owners to avoid resource contention and
  // ensure compliance with deployment guidelines.
  [[nodiscard]] inline std::set<int> getAvailableCores() {
    std::set<int> result;
    if (const int cpumax = static_cast<int>(::sysconf(_SC_NPROCESSORS_CONF)); cpumax > 0) {
      std::thread worker([&] {
        if (cpu_set_t* cpuset = CPU_ALLOC(cpumax); cpuset) {
          const size_t setsize = CPU_ALLOC_SIZE(cpumax);
          for (int cpu = 0; cpu < cpumax; ++cpu) {
            CPU_ZERO_S(setsize, cpuset);
            CPU_SET_S(cpu, setsize, cpuset);
            if (::sched_setaffinity(0, setsize, cpuset) == 0) {
              result.emplace(cpu);
            }
          }
          CPU_FREE(cpuset);
        }
      });
      worker.join();
    }
    return result;
  }

  [[nodiscard]] inline std::set<int> getCpuAffinity() {
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    std::set<int> cores;
    if (sched_getaffinity(0, sizeof(cpu_set_t), &cpuset) == 0) {
      std::ranges::for_each(std::views::iota(0, CPU_SETSIZE), [&cores, &cpuset](int core) {
        if (CPU_ISSET(core, &cpuset)) {
          cores.insert(core);
        }
      });
    }
    return cores;
  }

  [[nodiscard]] inline int setCpuAffinity(int core) {
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(core, &cpuset);
    return sched_setaffinity(0, sizeof(cpuset), &cpuset);
  }

  //
  // resets cpu affinity to all available cores
  // and forwards return code from syscall
  [[nodiscard]] inline int resetCpuAffinityToAllAvailableCores() {
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    std::set<int> available = getAvailableCores();
    for (int core : available) {
      CPU_SET(core, &cpuset);
    }
    return sched_setaffinity(0, sizeof(cpuset), &cpuset);
  }

}
