#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <new>
#include <string>
#include <utility>

#include <sys/mman.h>

namespace hw::utility {

// Anonymous private memory for hot-path structures (e.g. private Ether ring buffers).
// Tries explicit huge pages (MAP_HUGETLB, from the pool reserved by the administrator) and silently
// falls back to a regular aligned allocation when they are unavailable.
// Huge pages are never split, compacted or swapped, unlike transparent huge pages.
class HugePageBuffer {
public:
  HugePageBuffer(size_t size, size_t alignment, bool tryHugePages = true) {
    if (tryHugePages) {
      if (const size_t pageSize = defaultHugePageSize(); pageSize != 0) {
        const size_t mappedSize = (size + pageSize - 1) / pageSize * pageSize;
        void * address = ::mmap(nullptr, mappedSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
        if (address != MAP_FAILED) {
          _data = static_cast<uint8_t *>(address);
          _size = mappedSize;
          _hugePages = true;
          return;
        }
      }
    }

    _data = static_cast<uint8_t *>(::operator new(size, std::align_val_t(alignment)));
    _size = size;
    _alignment = alignment;
  }

  ~HugePageBuffer() noexcept { release(); }

  HugePageBuffer(const HugePageBuffer &) = delete;
  HugePageBuffer & operator = (const HugePageBuffer &) = delete;

  HugePageBuffer(HugePageBuffer && other) noexcept
    : _data(std::exchange(other._data, nullptr)),
      _size(std::exchange(other._size, 0)),
      _alignment(other._alignment),
      _hugePages(std::exchange(other._hugePages, false)) {}

  HugePageBuffer & operator = (HugePageBuffer && other) noexcept {
      if (this != &other) {
        release();
        _data = std::exchange(other._data, nullptr);
        _size = std::exchange(other._size, 0);
        _alignment = other._alignment;
        _hugePages = std::exchange(other._hugePages, false);
      }
      return *this;
  }

  [[nodiscard]] uint8_t * data() const noexcept { return _data; }
  [[nodiscard]] size_t size() const noexcept { return _size; }
  [[nodiscard]] bool hugePages() const noexcept { return _hugePages; }

  template <typename Type>
  [[nodiscard]] Type * as() const noexcept { return reinterpret_cast<Type *>(_data); }

  // Faults in every page without changing content: one locked add of zero per page
  // (a plain read would map the shared zero page only).
  void warmup() noexcept {
    const size_t step = _hugePages ? defaultHugePageSize() : 4096;
    for (size_t offset = 0; offset < _size; offset += step) {
      __atomic_fetch_add(_data + offset, uint8_t{0}, __ATOMIC_RELAXED);
    }
  }

  // Default huge page size of the system in bytes, 0 if unknown/unsupported.
  static size_t defaultHugePageSize() noexcept {
    static const size_t size = [] {
      size_t kb = 0;
      if (FILE * meminfo = std::fopen("/proc/meminfo", "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), meminfo)) {
          if (std::sscanf(line, "Hugepagesize: %zu kB", &kb) == 1) {
              break;
          }
        }
        std::fclose(meminfo);
      }
      return kb * 1024;
    }();
    return size;
  }

private:
  void release() noexcept {
    if (_data == nullptr) {
      return;
    }
    if (_hugePages) {
      ::munmap(_data, _size);
    } else {
      ::operator delete(_data, std::align_val_t(_alignment));
    }
    _data = nullptr;
    _size = 0;
  }

  uint8_t * _data = nullptr;
  size_t _size = 0;
  size_t _alignment = 0;
  bool _hugePages = false;
};

}
