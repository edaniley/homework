#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>

#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace hw::utility {

enum class SharedMemMode { ReadWrite, ReadOnly };

template <SharedMemMode Mode = SharedMemMode::ReadOnly>
class SharedMem {
public:
  static constexpr bool READ_ONLY = Mode == SharedMemMode::ReadOnly;
  using PointerType = std::conditional_t<READ_ONLY, const std::byte *, std::byte *>;

  SharedMem(const char *path, size_t size, bool tryHugePages, bool reset)
  requires(Mode == SharedMemMode::ReadWrite)
  {
    if (path == nullptr || *path == '\0') {
      throw std::invalid_argument("SharedMem path is empty");
    }
    if (size == 0) {
      throw std::invalid_argument("SharedMem size must be greater than zero");
    }

    const auto [fd, created] = openWritableFile(path);
    try {
      _fresh = prepareWritableFile(fd, path, size, reset, created);
      _size = size;
      _data = static_cast<PointerType>(mapFile(fd, path, size, PROT_READ | PROT_WRITE, tryHugePages, _hugePages));
      ::close(fd);
    } catch (...) {
      ::close(fd);
      throw;
    }
  }

  SharedMem(const char *path, size_t size)
  requires(Mode == SharedMemMode::ReadOnly)
  {
    if (path == nullptr || *path == '\0') {
      throw std::invalid_argument("SharedMem path is empty");
    }
    if (size == 0) {
      throw std::invalid_argument("SharedMem size must be greater than zero");
    }

    const int fd = openFile(path, O_RDONLY | O_CLOEXEC, 0);
    try {
      validateFileSize(fd, path, size);
      _data = static_cast<PointerType>(mapFile(fd, path, size, PROT_READ, false, _hugePages));
      _size = size;
      ::close(fd);
    } catch (...) {
      ::close(fd);
      throw;
    }
  }

  ~SharedMem() noexcept { reset(); }

  SharedMem(const SharedMem &) = delete;
  SharedMem & operator = (const SharedMem &) = delete;

  SharedMem(SharedMem && other) noexcept
    : _data(std::exchange(other._data, nullptr)),
      _size(std::exchange(other._size, 0)),
      _fresh(std::exchange(other._fresh, false)),
      _hugePages(std::exchange(other._hugePages, false)) {}

  SharedMem & operator = (SharedMem && other) noexcept {
    if (this != &other) {
      reset();
      _data = std::exchange(other._data, nullptr);
      _size = std::exchange(other._size, 0);
      _fresh = std::exchange(other._fresh, false);
      _hugePages = std::exchange(other._hugePages, false);
    }
    return *this;
  }

  [[nodiscard]] PointerType data() const noexcept { return _data; }

  [[nodiscard]] size_t size() const noexcept { return _size; }

  // True if the file was created or was empty when opened, i.e. its content is not initialised yet.
  [[nodiscard]] bool fresh() const noexcept { return _fresh; }
  [[nodiscard]] bool hugePages() const noexcept { return _hugePages; }

private:
  static std::pair<int, bool> openWritableFile(const char * path) {
    int fd = ::open(path, O_RDWR | O_CLOEXEC);
    if (fd != -1) {
      return {fd, false};
    }

    if (errno != ENOENT) {
      throwSystemError("open", path);
    }

    fd = ::open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0660);
    if (fd != -1) {
      return {fd, true};
    }

    if (errno == EEXIST) {
      fd = ::open(path, O_RDWR | O_CLOEXEC);
      if (fd != -1) {
        return {fd, false};
      }
    }

    throwSystemError("open", path);
  }

  static int openFile(const char *path, int flags, mode_t mode) {
    const int fd = flags & O_CREAT ? ::open(path, flags, mode) : ::open(path, flags);
    if (fd == -1) {
      throwSystemError("open", path);
    }
    return fd;
  }

  // Returns true if the file had no content before sizing (created by us or empty).
  // An empty file is grown rather than rejected, so that concurrent openers racing with the creator
  // (between O_EXCL create and ftruncate) converge on the same size.
  static bool prepareWritableFile(int fd, const char *path, size_t size, bool reset, bool created) {
    struct stat status {};
    if (::fstat(fd, &status) == -1) {
      throwSystemError("fstat", path);
    }
    const bool empty = status.st_size == 0;
    if (reset || created || empty) {
      if (::ftruncate(fd, static_cast<off_t>(size)) == -1) {
        throwSystemError("ftruncate", path);
      }
      return created || empty;
    }
    validateFileSize(fd, path, size);
    return false;
  }

  static void validateFileSize(int fd, const char *path, size_t expectedSize) {
    struct stat status {};
    if (::fstat(fd, &status) == -1) {
      throwSystemError("fstat", path);
    }

    if (status.st_size < 0 ||
      static_cast<std::uintmax_t>(status.st_size) != static_cast<std::uintmax_t>(expectedSize)) {
      throw std::runtime_error(std::string("SharedMem file size mismatch for ") + path + ": expected " +
                                std::to_string(expectedSize) + ", actual " + std::to_string(status.st_size));
    }
  }

  static void * mapFile(int fd, const char *path, size_t size, int protection, bool tryHugePages, bool &hugePages) {
    hugePages = false;
    if (tryHugePages) {
      // opportunistic : assume path is in hugetlbfs file system
      void * address = ::mmap(nullptr, size, protection, MAP_SHARED | MAP_HUGETLB, fd, 0);
      if (address != MAP_FAILED) {
        hugePages = true;
        return address;
      }
    }

    void * address = ::mmap(nullptr, size, protection, MAP_SHARED, fd, 0);
    if (address == MAP_FAILED) {
      throwSystemError("mmap", path);
    }
    return address;
  }

  [[noreturn]] static void throwSystemError(const char *operation, const char *path) {
    const int error = errno;
    throw std::system_error(error, std::generic_category(), std::string(operation) + " failed for " + path);
  }

  void reset() noexcept {
    if (_data != nullptr) {
      ::munmap(const_cast<std::byte *>(_data), _size);
      _data = nullptr;
      _size = 0;
    }
  }

private:
  PointerType _data = nullptr;
  size_t _size = 0;
  bool _fresh = false;
  bool _hugePages = false;
};

}
