#ifndef IMMUTABLE_CONTAINER_IMMUTABLE_BLOCK_TREE_H_
#define IMMUTABLE_CONTAINER_IMMUTABLE_BLOCK_TREE_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include "immutable_container/ref_count_policy.h"
#include "immutable_container/shared_ptr.h"
#include "immutable_container/zip_list.h"

namespace immutable_container {

template <typename Key, typename Value, typename Comp = std::less<Key>,
          typename RefCountPolicy = NonAtomicRefCount, std::size_t TargetBlockBytes = 4096>
class ImmutableBlockTree {
 private:
  struct Node;
  using NodePtr = SharedPtr<const Node>;

  static constexpr std::size_t kExpectedNodePaddingBytes = 16;
  static constexpr std::size_t kNodeEnvelopeBytes =
      sizeof(typename RefCountPolicy::Counter) + sizeof(NodePtr) * 2 + sizeof(std::uint32_t) +
      sizeof(std::uint16_t) + kExpectedNodePaddingBytes;
  static constexpr std::size_t kZipListTargetBytes =
      TargetBlockBytes > kNodeEnvelopeBytes ? TargetBlockBytes - kNodeEnvelopeBytes : 1;

  using Block = ZipList<Key, Value, kZipListTargetBytes>;
  using Entry = typename Block::Entry;

  struct Node : public RefCountPolicy::Counter {
    Block block;
    NodePtr left;
    NodePtr right;
    std::uint32_t size;
    std::uint16_t height;

    Node(Block node_block, NodePtr node_left, NodePtr node_right, std::uint32_t node_size,
         std::uint16_t node_height)
        : block(std::move(node_block)),
          left(std::move(node_left)),
          right(std::move(node_right)),
          size(node_size),
          height(node_height) {}
  };

  static_assert(TargetBlockBytes <= kNodeEnvelopeBytes || kZipListTargetBytes < TargetBlockBytes,
                "ImmutableBlockTree must compute a reduced ZipList target");
  static_assert(!(TargetBlockBytes >= 2048 && std::is_same_v<Key, PackedString> &&
                  std::is_same_v<Value, PackedString>) ||
                    (sizeof(Node) <= TargetBlockBytes && sizeof(Block) < TargetBlockBytes),
                "Packed ImmutableBlockTree node must fit TargetBlockBytes");

 public:
#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
  struct DebugStats {
    std::size_t node_count = 0;
    std::size_t zip_list_count = 0;
    std::size_t entry_count = 0;
    std::size_t entry_capacity = 0;
    std::size_t min_block_count = 0;

    double AverageFillRate() const {
      if (entry_capacity == 0) {
        return 0.0;
      }
      return static_cast<double>(entry_count) / static_cast<double>(entry_capacity);
    }
  };
#endif

  ImmutableBlockTree() = default;

  static ImmutableBlockTree FromSortedUniqueEntries(std::vector<std::pair<Key, Value>> entries,
                                                    Comp comp = Comp{}) {
    ValidateSortedUniqueEntries(entries, comp);
    std::vector<Block> blocks = Block::PackSortedEntriesIntoBlocks(std::move(entries));
    NodePtr root = BuildBalancedFromBlocks(&blocks, 0, blocks.size());
    return ImmutableBlockTree(std::move(root), std::move(comp));
  }

  bool Empty() const { return root_ == nullptr; }

  std::size_t Size() const { return Size(root_); }

  int Height() const { return Height(root_); }

  const Value* Find(const Key& key) const {
    // Borrow nodes via const NodePtr* to avoid per-level Retain/Release without losing
    // SharedPtr call boundaries during clang-tidy static analysis.
    const NodePtr* node = &root_;
    while (*node) {
      if (Less(key, BlockFrontKey((*node)->block))) {
        node = &(*node)->left;
      } else if (Less(BlockBackKey((*node)->block), key)) {
        node = &(*node)->right;
      } else {
        return (*node)->block.FindValue(key, comp_);
      }
    }
    return nullptr;
  }

  bool Contains(const Key& key) const { return Find(key) != nullptr; }

  std::optional<ImmutableBlockTree> Insert(const Key& key, const Value& value) const {
    return WrapOptional(WriteNode<WriteMode::kInsert>(root_, key, value));
  }

  std::optional<ImmutableBlockTree> Update(const Key& key, const Value& value) const {
    return WrapOptional(WriteNode<WriteMode::kUpdate>(root_, key, value));
  }

  std::optional<ImmutableBlockTree> Erase(const Key& key) const {
    return WrapOptional(EraseNode(root_, key));
  }

  ImmutableBlockTree Set(const Key& key, const Value& value) const {
    return ImmutableBlockTree(WriteNode<WriteMode::kSet>(root_, key, value), comp_);
  }

  std::vector<std::pair<Key, Value>> ToVector() const {
    std::vector<std::pair<Key, Value>> result;
    result.reserve(Size());
    ForEach([&result](const Key& key, const Value& value) { result.emplace_back(key, value); });
    return result;
  }

  // Visits every (key, value) in ascending Comp order. Read-only; with the
  // default NonAtomicRefCount, concurrent access to the same snapshot is the
  // caller's responsibility. fn is invoked as fn(const Key&, const Value&).
  template <typename F>
  void ForEach(F&& fn) const {
    ForEachUntil([&fn](const Key& key, const Value& value) {
      fn(key, value);
      return true;
    });
  }

  // Like ForEach, but fn returns bool: false short-circuits the walk.
  // Returns true iff the walk completed without being stopped.
  template <typename F>
  bool ForEachUntil(F&& fn) const {
    return ForEachInOrderUntil(root_, fn);
  }

#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
  DebugStats DebugStatsForTest() const {
    DebugStats stats;
    CollectStats(root_, &stats);
    if (Block::DefaultCapacity() > 0) {
      stats.min_block_count =
          (stats.entry_count + Block::DefaultCapacity() - 1) / Block::DefaultCapacity();
    }
    return stats;
  }

  bool DebugValidateInvariantsForTest() const {
    return ValidateInvariants(root_, nullptr, nullptr).valid;
  }
#endif

 private:
  enum class WriteMode : std::uint8_t { kInsert, kUpdate, kSet };

  ImmutableBlockTree(NodePtr root, Comp comp) : root_(std::move(root)), comp_(std::move(comp)) {}

  std::optional<ImmutableBlockTree> WrapOptional(std::optional<NodePtr> new_root) const {
    if (!new_root.has_value()) {
      return std::nullopt;
    }
    return ImmutableBlockTree(std::move(*new_root), comp_);
  }

  static int Height(const NodePtr& node) { return node ? node->height : 0; }

  static std::size_t Size(const NodePtr& node) { return node ? node->size : 0; }

  bool Less(const Key& lhs, const Key& rhs) const { return comp_(lhs, rhs); }

  static decltype(auto) BlockFrontKey(const Block& block) { return block.KeyAtTransient(0); }

  static decltype(auto) BlockBackKey(const Block& block) {
    return block.KeyAtTransient(block.Count() - 1);
  }

  static decltype(auto) BlockKeyAt(const Block& block, std::size_t index) {
    return block.KeyAtTransient(index);
  }

  static void ValidateSortedUniqueEntries(const std::vector<std::pair<Key, Value>>& entries,
                                          const Comp& comp) {
    for (std::size_t index = 1; index < entries.size(); ++index) {
      const Key& previous = entries[index - 1].first;
      const Key& current = entries[index].first;
      if (!comp(previous, current)) {
        throw std::invalid_argument("ImmutableBlockTree entries must be sorted and unique");
      }
    }
  }

  bool Equivalent(const Key& lhs, const Key& rhs) const {
    return !Less(lhs, rhs) && !Less(rhs, lhs);
  }

  static NodePtr MakeNode(Block block, NodePtr left, NodePtr right) {
    const std::size_t block_size = block.Count();
    const int height = 1 + std::max(Height(left), Height(right));
    if (height > static_cast<int>(std::numeric_limits<std::uint16_t>::max())) {
      throw std::length_error("ImmutableBlockTree node height exceeds uint16_t max");
    }

    const std::size_t left_size = Size(left);
    const std::size_t right_size = Size(right);
    constexpr std::size_t max_size = std::numeric_limits<std::uint32_t>::max();
    if (block_size > max_size || left_size > max_size - block_size ||
        right_size > max_size - block_size - left_size) {
      throw std::length_error("ImmutableBlockTree node size exceeds uint32_t max");
    }

    const std::size_t size = block_size + left_size + right_size;
    return NodePtr::Adopt(new Node(std::move(block), std::move(left), std::move(right),
                                   static_cast<std::uint32_t>(size),
                                   static_cast<std::uint16_t>(height)));
  }

  static int BalanceFactor(const NodePtr& node) {
    return node ? Height(node->left) - Height(node->right) : 0;
  }

  static NodePtr RotateLeft(const NodePtr& node) {
    NodePtr pivot = node->right;
    NodePtr moved_subtree = pivot->left;
    NodePtr new_left = MakeNode(node->block, node->left, moved_subtree);
    return MakeNode(pivot->block, new_left, pivot->right);
  }

  static NodePtr RotateRight(const NodePtr& node) {
    NodePtr pivot = node->left;
    NodePtr moved_subtree = pivot->right;
    NodePtr new_right = MakeNode(node->block, moved_subtree, node->right);
    return MakeNode(pivot->block, pivot->left, new_right);
  }

  NodePtr Balance(const NodePtr& node) const {
    if (!node) {
      return nullptr;
    }

    const int factor = BalanceFactor(node);
    if (factor > 1) {
      if (BalanceFactor(node->left) < 0) {
        NodePtr new_left = RotateLeft(node->left);
        return RotateRight(MakeNode(node->block, new_left, node->right));
      }
      return RotateRight(node);
    }

    if (factor < -1) {
      if (BalanceFactor(node->right) > 0) {
        NodePtr new_right = RotateRight(node->right);
        return RotateLeft(MakeNode(node->block, node->left, new_right));
      }
      return RotateLeft(node);
    }

    return node;
  }

  NodePtr MakeBalanced(Block block, NodePtr left, NodePtr right) const {
    return Balance(MakeNode(std::move(block), std::move(left), std::move(right)));
  }

  NodePtr JoinNode(Block block, NodePtr left, NodePtr right) const {
    if (Height(left) > Height(right) + 1) {
      NodePtr joined_right = JoinNode(std::move(block), left->right, std::move(right));
      return Balance(MakeNode(left->block, left->left, std::move(joined_right)));
    }

    if (Height(right) > Height(left) + 1) {
      NodePtr joined_left = JoinNode(std::move(block), std::move(left), right->left);
      return Balance(MakeNode(right->block, std::move(joined_left), right->right));
    }

    return MakeBalanced(std::move(block), std::move(left), std::move(right));
  }

  static const Node* FindMin(const NodePtr& node) noexcept {
    const Node* current = node.get();
    while (current->left) {
      current = current->left.get();
    }
    return current;
  }

  static const Node* FindMax(const NodePtr& node) noexcept {
    const Node* current = node.get();
    while (current->right) {
      current = current->right.get();
    }
    return current;
  }

  NodePtr EraseMinNode(const NodePtr& node) const {
    if (!node->left) {
      return node->right;
    }
    return NormalizeNode(node->block, EraseMinNode(node->left), node->right);
  }

  NodePtr EraseMaxNode(const NodePtr& node) const {
    if (!node->right) {
      return node->left;
    }
    return NormalizeNode(node->block, node->left, EraseMaxNode(node->right));
  }

  NodePtr NormalizeNode(Block block, NodePtr left, NodePtr right) const {
    while (left) {
      const Node* predecessor = FindMax(left);
      if (!Block::CanMerge(predecessor->block, block)) {
        break;
      }
      block = Block::Merged(predecessor->block, block);
      left = EraseMaxNode(left);
    }

    while (right) {
      const Node* successor = FindMin(right);
      if (!Block::CanMerge(block, successor->block)) {
        break;
      }
      block = Block::Merged(block, successor->block);
      right = EraseMinNode(right);
    }

    return JoinNode(std::move(block), std::move(left), std::move(right));
  }

  NodePtr BuildSplitNodes(std::vector<Block> blocks, NodePtr left, NodePtr right) const {
    NodePtr result = std::move(right);
    if (blocks.empty()) {
      return result;
    }
    for (std::size_t remaining = blocks.size(); remaining > 1; --remaining) {
      result = NormalizeNode(std::move(blocks[remaining - 1]), nullptr, std::move(result));
    }
    return NormalizeNode(std::move(blocks[0]), std::move(left), std::move(result));
  }

  NodePtr InsertInNodeBlock(const NodePtr& node, std::size_t index, const Key& key,
                            const Value& value) const {
    if (!node->block.Full() && node->block.CanInsert(key, value)) {
      return MakeBalanced(node->block.WithInserted(index, key, value), node->left, node->right);
    }

    return BuildSplitNodes(node->block.SplitWithInsertedBlocks(index, key, value), node->left,
                           node->right);
  }

  NodePtr UpdateInNodeBlock(const NodePtr& node, std::size_t index, const Value& value) const {
    if (node->block.CanUpdate(index, value)) {
      return MakeBalanced(node->block.WithUpdated(index, value), node->left, node->right);
    }

    return BuildSplitNodes(node->block.SplitWithUpdatedBlocks(index, value), node->left,
                           node->right);
  }

  template <WriteMode Mode>
  auto WriteNode(const NodePtr& node, const Key& key, const Value& value) const
      -> std::conditional_t<Mode == WriteMode::kSet, NodePtr, std::optional<NodePtr>> {
    if (!node) {
      if constexpr (Mode == WriteMode::kUpdate) {
        return std::nullopt;
      } else {
        return MakeNode(Block::FromSortedEntries({Entry{key, value}}), nullptr, nullptr);
      }
    }

    auto descend = [&](bool go_left) {
      const NodePtr& branch = go_left ? node->left : node->right;
      if (!branch) {
        if constexpr (Mode == WriteMode::kUpdate) {
          return std::optional<NodePtr>{std::nullopt};
        } else {
          const std::size_t edge_index = go_left ? 0 : node->block.Count();
          NodePtr updated = InsertInNodeBlock(node, edge_index, key, value);
          if constexpr (Mode == WriteMode::kSet) {
            return updated;
          } else {
            return std::optional<NodePtr>(std::move(updated));
          }
        }
      }

      auto rebuild = [&](NodePtr&& child) {
        if constexpr (Mode == WriteMode::kUpdate) {
          return go_left ? MakeBalanced(node->block, std::move(child), node->right)
                         : MakeBalanced(node->block, node->left, std::move(child));
        } else {
          return go_left ? NormalizeNode(node->block, std::move(child), node->right)
                         : NormalizeNode(node->block, node->left, std::move(child));
        }
      };

      if constexpr (Mode == WriteMode::kSet) {
        return rebuild(WriteNode<Mode>(branch, key, value));
      } else {
        auto next = WriteNode<Mode>(branch, key, value);
        return next ? std::optional<NodePtr>(rebuild(std::move(*next))) : std::nullopt;
      }
    };

    if (Less(key, BlockFrontKey(node->block))) {
      return descend(true);
    }
    if (Less(BlockBackKey(node->block), key)) {
      return descend(false);
    }

    const std::size_t index = node->block.LowerBound(key, comp_);
    const bool found =
        index < node->block.Count() && Equivalent(BlockKeyAt(node->block, index), key);
    if (found) {
      if constexpr (Mode == WriteMode::kInsert) {
        return std::nullopt;
      } else {
        return UpdateInNodeBlock(node, index, value);
      }
    }
    if constexpr (Mode == WriteMode::kUpdate) {
      return std::nullopt;
    } else {
      return InsertInNodeBlock(node, index, key, value);
    }
  }

  std::optional<NodePtr> EraseNode(const NodePtr& node, const Key& key) const {
    if (!node) {
      return std::nullopt;
    }

    if (Less(key, BlockFrontKey(node->block))) {
      auto new_left = EraseNode(node->left, key);
      if (!new_left.has_value()) {
        return std::nullopt;
      }
      return NormalizeNode(node->block, std::move(*new_left), node->right);
    }

    if (Less(BlockBackKey(node->block), key)) {
      auto new_right = EraseNode(node->right, key);
      if (!new_right.has_value()) {
        return std::nullopt;
      }
      return NormalizeNode(node->block, node->left, std::move(*new_right));
    }

    const std::size_t index = node->block.LowerBound(key, comp_);
    if (index == node->block.Count() || !Equivalent(BlockKeyAt(node->block, index), key)) {
      return std::nullopt;
    }

    if (node->block.Count() > 1) {
      return NormalizeNode(node->block.WithErased(index), node->left, node->right);
    }

    if (!node->left) {
      return node->right;
    }
    if (!node->right) {
      return node->left;
    }

    const Node* successor = FindMin(node->right);
    NodePtr new_right = EraseMinNode(node->right);
    return NormalizeNode(successor->block, node->left, std::move(new_right));
  }

  template <typename F>
  static bool ForEachInOrderUntil(const NodePtr& node, F& fn) {
    if (!node) {
      return true;
    }
    if (!ForEachInOrderUntil(node->left, fn)) {
      return false;
    }
    if (!ForEachInBlockUntil(node->block, fn)) {
      return false;
    }
    return ForEachInOrderUntil(node->right, fn);
  }

  template <typename F>
  static bool ForEachInBlockUntil(const Block& block, F& fn) {
    const std::size_t count = block.Count();
    for (std::size_t i = 0; i < count; ++i) {
      // const auto& binds to const Key& for the normal ZipList<K,V>
      // (zero copy) and lifetime-extends the temporary returned by the
      // PackedString-specialized ZipList::KeyAtTransient (no extra cost).
      const auto& key = block.KeyAtTransient(i);
      if (!fn(key, block.ValueAt(i))) {
        return false;
      }
    }
    return true;
  }

  static NodePtr BuildBalancedFromBlocks(std::vector<Block>* blocks, std::size_t begin,
                                         std::size_t end) {
    if (begin == end) {
      return nullptr;
    }

    const std::size_t middle = begin + (end - begin) / 2;
    NodePtr left = BuildBalancedFromBlocks(blocks, begin, middle);
    NodePtr right = BuildBalancedFromBlocks(blocks, middle + 1, end);
    return MakeNode(std::move((*blocks)[middle]), std::move(left), std::move(right));
  }

#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
  struct DebugValidationResult {
    bool valid = true;
    int height = 0;
    std::size_t size = 0;
  };

  DebugValidationResult ValidateInvariants(const NodePtr& node, const Key* min_key,
                                           const Key* max_key) const {
    if (!node) {
      return {};
    }

    DebugValidationResult result;
    if (node->block.Empty()) {
      result.valid = false;
      return result;
    }

    const Key front_key = BlockFrontKey(node->block);
    const Key back_key = BlockBackKey(node->block);

    if (min_key != nullptr && !Less(*min_key, front_key)) {
      result.valid = false;
    }
    if (max_key != nullptr && !Less(back_key, *max_key)) {
      result.valid = false;
    }
    for (std::size_t index = 1; index < node->block.Count(); ++index) {
      if (!Less(BlockKeyAt(node->block, index - 1), BlockKeyAt(node->block, index))) {
        result.valid = false;
      }
    }

    const auto left = ValidateInvariants(node->left, min_key, &front_key);
    const auto right = ValidateInvariants(node->right, &back_key, max_key);
    const int expected_height = 1 + std::max(left.height, right.height);
    const std::size_t expected_size = node->block.Count() + left.size + right.size;
    const int height_delta =
        left.height > right.height ? left.height - right.height : right.height - left.height;

    result.height = expected_height;
    result.size = expected_size;
    result.valid = result.valid && left.valid && right.valid && node->height == expected_height &&
                   node->size == expected_size && height_delta <= 1;
    return result;
  }

  static void CollectStats(const NodePtr& node, DebugStats* stats) {
    if (!node) {
      return;
    }
    ++stats->node_count;
    ++stats->zip_list_count;
    stats->entry_count += node->block.Count();
    stats->entry_capacity += node->block.Capacity();
    CollectStats(node->left, stats);
    CollectStats(node->right, stats);
  }
#endif

  NodePtr root_;
  Comp comp_{};
};

}  // namespace immutable_container

#endif  // IMMUTABLE_CONTAINER_IMMUTABLE_BLOCK_TREE_H_
