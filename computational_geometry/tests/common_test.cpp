#include "computational_geometry/common.h"

#include <cmath>
#include <iostream>

#include "test_utils.h"

namespace cg = computational_geometry;

using namespace std;

void TestCommon() {
  cout << "\n=== 测试common模块 ===" << '\n';

  double old_epsilon = cg::config::GetEpsilon();
  cg::config::SetEpsilon(1e-6);
  AssertEqual(cg::config::GetEpsilon(), 1e-6, 1e-9, "EPSILON设置");
  cg::config::SetEpsilon(old_epsilon);

  cg::PerformanceTimer timer;
  timer.Start();
  volatile double sink = 0.0;
  for (int i = 0; i < 1000; ++i) {
    sink += std::sin(i * 0.01);
  }
  (void)sink;
  AssertTrue(timer.ElapsedMs() >= 0.0, "cg::PerformanceTimer可用");
}

int main() {
  try {
    TestCommon();
    cout << "\ncommon_test 通过" << '\n';
    return 0;
  } catch (const exception& e) {
    cerr << "common_test 异常: " << e.what() << '\n';
    return 1;
  }
}
