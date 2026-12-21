#ifndef COMPUTATIONAL_GEOMETRY_RANGE_TREE_H_
#define COMPUTATIONAL_GEOMETRY_RANGE_TREE_H_

#include "computational_geometry/edge_polygon.h"

namespace computational_geometry {

class RangeTree {
 private:
  struct Node {
    int value;
    std::unique_ptr<Node> left;
    std::unique_ptr<Node> right;

    explicit Node(int val) : value(val) {}
  };

  std::unique_ptr<Node> root_;
  size_t size_ = 0;

  static std::unique_ptr<Node> BuildTree(std::vector<int>::const_iterator begin,
                                         std::vector<int>::const_iterator end) {
    if (begin >= end) {
      return nullptr;
    }
    const auto mid = begin + (end - begin) / 2;
    auto node = std::make_unique<Node>(*mid);
    node->left = BuildTree(begin, mid);
    node->right = BuildTree(mid + 1, end);
    return node;
  }

  static void DisplayRecursive(const Node* node) {
    if (!node) {
      return;
    }
    std::cout << node->value << " ";
    DisplayRecursive(node->left.get());
    DisplayRecursive(node->right.get());
  }

  static void CollectValues(const Node* node, const Interval& interval, std::vector<int>& result) {
    if (!node) {
      return;
    }
    if (node->value > interval.start) {
      CollectValues(node->left.get(), interval, result);
    }
    if (interval.Contains(node->value)) {
      result.push_back(node->value);
    }
    if (node->value < interval.end) {
      CollectValues(node->right.get(), interval, result);
    }
  }

 public:
  RangeTree() = default;

  void Build(std::vector<int>& values) {
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    root_ = BuildTree(values.begin(), values.end());
    size_ = values.size();
  }

  void Display() const {
    DisplayRecursive(root_.get());
    std::cout << '\n';
  }

  std::vector<int> Query(const Interval& interval) const {
    std::vector<int> result;
    CollectValues(root_.get(), interval, result);
    return result;
  }

  size_t Size() const { return size_; }
};

}  // namespace computational_geometry

#endif  // COMPUTATIONAL_GEOMETRY_RANGE_TREE_H_
