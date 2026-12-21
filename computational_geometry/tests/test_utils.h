#ifndef COMPUTATIONAL_GEOMETRY_TEST_UTILS_H_
#define COMPUTATIONAL_GEOMETRY_TEST_UTILS_H_

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

inline void AssertEqual(double a, double b, double epsilon, const std::string& message) {
  if (std::abs(a - b) >= epsilon) {
    std::cerr << "测试失败: " << message << " - 期望 " << b << ", 实际 " << a << '\n';
    std::exit(1);
  }
  std::cout << "✓ " << message << '\n';
}

inline void AssertEqual(double a, double b, const std::string& message) {
  AssertEqual(a, b, 1e-9, message);
}

inline void AssertTrue(bool condition, const std::string& message = "") {
  const std::string& label = message.empty() ? "条件应为真" : message;
  if (!condition) {
    std::cerr << "测试失败: " << label << '\n';
    std::exit(1);
  }
  std::cout << "✓ " << label << '\n';
}

inline void AssertFalse(bool condition, const std::string& message = "") {
  const std::string& label = message.empty() ? "条件应为假" : message;
  if (condition) {
    std::cerr << "测试失败: " << label << '\n';
    std::exit(1);
  }
  std::cout << "✓ " << label << '\n';
}

#endif  // COMPUTATIONAL_GEOMETRY_TEST_UTILS_H_
