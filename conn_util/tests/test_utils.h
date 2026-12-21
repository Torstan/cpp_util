#pragma once

#include <fcntl.h>

#include <stdexcept>
#include <string>
#include <string_view>

namespace conn_util_test {

inline void Require(bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

inline void RequireEqual(std::string_view actual, std::string_view expected,
                         const std::string& message) {
  Require(actual == expected, message + ": expected [" + std::string(expected) + "], got [" +
                                  std::string(actual) + "]");
}

inline void RequireEqualInt(int actual, int expected, const std::string& message) {
  Require(actual == expected,
          message + ": expected " + std::to_string(expected) + ", got " + std::to_string(actual));
}

inline bool IsNonBlocking(int fd) {
  const int flags = fcntl(fd, F_GETFL, 0);
  Require(flags >= 0, "fcntl F_GETFL succeeds");
  return (static_cast<unsigned int>(flags) & static_cast<unsigned int>(O_NONBLOCK)) != 0U;
}

}  // namespace conn_util_test
