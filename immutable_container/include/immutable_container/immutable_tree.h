#ifndef IMMUTABLE_CONTAINER_IMMUTABLE_TREE_H_
#define IMMUTABLE_CONTAINER_IMMUTABLE_TREE_H_

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <type_traits>
#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
#include <atomic>
#include <unordered_set>
#endif
#include <utility>
#include <vector>

#include "immutable_container/ref_count_policy.h"
#include "immutable_container/shared_ptr.h"

namespace immutable_container {

namespace detail {
// C++17 tuple storage applies empty-base optimization to an empty comparator.
template <typename T, typename Comp>
using CompressedPair = std::tuple<T, Comp>;

template <typename Lookup>
std::string_view StringLookupView(const Lookup& key) {
  using Text = std::decay_t<Lookup>;
  if constexpr (std::is_same_v<Text, char*> || std::is_same_v<Text, const char*> ||
                std::is_null_pointer_v<Text>) {
    // PackedString accepts a null C string as an empty key.
    const char* text = key;
    return text ? std::string_view(text) : std::string_view{};
  } else {
    return std::string_view(key);
  }
}
}  // namespace detail

template <typename Key, typename Value, typename Comp = std::less<Key>,
          typename RefCountPolicy = NonAtomicRefCount>
class ImmutableTree {
 private:
  struct Node;
  using NodePtr = SharedPtr<const Node>;

  struct Node : public RefCountPolicy::Counter {
    Key key;
    Value value;
    NodePtr left;
    NodePtr right;
    std::uint32_t size;
    std::uint16_t height;

    template <typename NodeKey, typename NodeValue>
    Node(NodeKey&& node_key, NodeValue&& node_value, NodePtr node_left,
         NodePtr node_right, std::uint32_t node_size, std::uint16_t node_height)
        : key(std::forward<NodeKey>(node_key)),
          value(std::forward<NodeValue>(node_value)),
          left(std::move(node_left)),
          right(std::move(node_right)),
          size(node_size),
          height(node_height) {
#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
      live_node_count_.fetch_add(1, std::memory_order_relaxed);
#endif
    }

    ~Node() {
#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
      live_node_count_.fetch_sub(1, std::memory_order_relaxed);
#endif
    }

#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
    static std::size_t LiveNodeCountForTest() {
      return live_node_count_.load(std::memory_order_relaxed);
    }

    inline static std::atomic<std::size_t> live_node_count_{0};
#endif
  };

 public:
  using Entry = std::pair<Key, Value>;

  ImmutableTree() = default;

  static ImmutableTree FromSortedUniqueEntries(std::vector<Entry> entries,
                                               Comp comp = Comp{}) {
    ValidateSortedUniqueEntries(entries, comp);
    auto take = [&](std::size_t i) -> Entry&& { return std::move(entries[i]); };
    NodePtr root = BuildBalancedFromSorted(take, 0, entries.size());
    return ImmutableTree(std::move(root), std::move(comp));
  }

  bool Empty() const { return Root() == nullptr; }

  std::size_t Size() const { return Size(Root()); }

  int Height() const { return Height(Root()); }

  // Keep this tree version alive while using the returned pointer.
  const Value* Find(const Key& key) const { return FindValue(key); }

  template <typename LookupKey, typename Compare = Comp,
            typename = typename Compare::is_transparent,
            std::enable_if_t<
                std::is_invocable_r_v<bool, const Compare&, const LookupKey&, const Key&> &&
                std::is_invocable_r_v<bool, const Compare&, const Key&, const LookupKey&>,
                int> = 0>
  const Value* FindAs(const LookupKey& key) const {
    return FindValue(key);
  }

  template <typename LookupKey, typename V = Value>
  auto FindView(const LookupKey& key) const
      -> std::optional<decltype(std::declval<const V&>().View())> {
    const auto* value = FindValue(ComparableKey(key));
    if (value) return value->View();
    return std::nullopt;
  }

  template <typename LookupKey>
  auto ContainsAs(const LookupKey& key) const -> decltype(FindAs(key) != nullptr) {
    return FindAs(key) != nullptr;
  }

  bool Contains(const Key& key) const { return Find(key) != nullptr; }

  std::optional<ImmutableTree> Insert(const Key& key, const Value& value) const {
    return WrapOptional(WriteNode<WriteMode::kInsert>(Root(), key, value));
  }

  std::optional<ImmutableTree> Update(const Key& key, const Value& value) const {
    return WrapOptional(WriteNode<WriteMode::kUpdate>(Root(), key, value));
  }

  std::optional<ImmutableTree> Erase(const Key& key) const {
    return WrapOptional(EraseNode(Root(), key));
  }

  template <typename LookupKey, typename Compare = Comp,
            typename = typename Compare::is_transparent,
            std::enable_if_t<
                std::is_invocable_r_v<bool, const Compare&, const LookupKey&, const Key&> &&
                std::is_invocable_r_v<bool, const Compare&, const Key&, const LookupKey&>,
                int> = 0>
  std::optional<ImmutableTree> EraseAs(const LookupKey& key) const {
    return WrapOptional(EraseNode(Root(), key));
  }

  ImmutableTree Set(const Key& key, const Value& value) const {
    return ImmutableTree(WriteNode<WriteMode::kSet>(Root(), key, value), Compare());
  }

  template <typename LookupKey, typename NodeValue, typename Compare = Comp,
            typename = typename Compare::is_transparent,
            std::enable_if_t<
                std::is_invocable_r_v<bool, const Compare&, const LookupKey&, const Key&> &&
                std::is_invocable_r_v<bool, const Compare&, const Key&, const LookupKey&>,
                int> = 0>
  ImmutableTree SetAs(const LookupKey& key, NodeValue&& value) const {
    return ImmutableTree(
        WriteNode<WriteMode::kSet>(Root(), key, std::forward<NodeValue>(value)), Compare());
  }

  std::vector<std::pair<Key, Value>> ToVector() const {
    std::vector<std::pair<Key, Value>> result;
    result.reserve(Size());
    ForEach([&result](const Key& key, const Value& value) {
      result.emplace_back(key, value);
    });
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
    return ForEachInOrderUntil(Root(), fn);
  }

#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
  long DebugRootUseCountForTest() const {
    return Root() ? static_cast<long>(Root()->Load()) : 0;
  }

  std::size_t DebugSharedNodeCountForTest(const ImmutableTree& other) const {
    std::unordered_set<const Node*> other_nodes;
    CollectNodeAddresses(other.Root(), &other_nodes);
    return CountSharedNodes(Root(), other_nodes);
  }

  static std::size_t DebugLiveNodeCountForTest() { return Node::LiveNodeCountForTest(); }

  static constexpr std::size_t DebugNodeBytesForTest() { return sizeof(Node); }

  static constexpr std::size_t DebugSizeFieldBytesForTest() {
    return sizeof(std::declval<Node>().size);
  }

  static constexpr std::size_t DebugHeightFieldBytesForTest() {
    return sizeof(std::declval<Node>().height);
  }
#endif

 private:
  ImmutableTree(NodePtr root, Comp comp) : state_(std::move(root), std::move(comp)) {}

  template <typename, typename, typename, typename, typename>
  friend class AdaptiveImmutableTree;

  const NodePtr& Root() const { return std::get<0>(state_); }
  const Comp& Compare() const { return std::get<1>(state_); }

  enum class WriteMode { kInsert, kUpdate, kSet };

  std::optional<ImmutableTree> WrapOptional(std::optional<NodePtr> root) const {
    if (!root) return std::nullopt;
    return ImmutableTree(std::move(*root), Compare());
  }

  static int Height(const NodePtr& node) { return node ? node->height : 0; }

  static std::size_t Size(const NodePtr& node) { return node ? node->size : 0; }

  // Keep heterogeneous comparator overloads, including ones for character arrays.
  // Normalize pointer C strings before generic overloads so nullptr stays safe.
  template <typename Lookup>
  static decltype(auto) ComparableKey(const Lookup& key) {
    constexpr bool is_c_string_ptr =
        std::is_same_v<Lookup, char*> || std::is_same_v<Lookup, const char*> ||
        std::is_null_pointer_v<Lookup>;
    constexpr bool accepts_view =
        std::is_invocable_r_v<bool, const Comp&, std::string_view, const Key&> &&
        std::is_invocable_r_v<bool, const Comp&, const Key&, std::string_view>;
    if constexpr (is_c_string_ptr && accepts_view) {
      return detail::StringLookupView(key);
    } else if constexpr (std::is_invocable_r_v<bool, const Comp&, const Lookup&, const Key&> &&
                         std::is_invocable_r_v<bool, const Comp&, const Key&, const Lookup&>) {
      return (key);
    } else if constexpr (std::is_convertible_v<const Lookup&, std::string_view> && accepts_view) {
      return detail::StringLookupView(key);
    } else {
      return Key(key);
    }
  }

  template <typename LookupKey>
  const Value* FindValue(const LookupKey& key) const {
    // Root() owns the path for the duration of the lookup.
    const Node* node = Root().get();
    while (node) {
      if (Compare()(key, node->key)) {
        node = node->left.get();
      } else if (Compare()(node->key, key)) {
        node = node->right.get();
      } else {
        return &node->value;
      }
    }
    return nullptr;
  }

  static void ValidateSortedUniqueEntries(const std::vector<Entry>& entries,
                                          const Comp& comp) {
    for (std::size_t index = 1; index < entries.size(); ++index) {
      const Key& previous = entries[index - 1].first;
      const Key& current = entries[index].first;
      if (!comp(previous, current)) {
        throw std::invalid_argument(
            "ImmutableTree entries must be sorted and unique");
      }
    }
  }

  template <typename NodeKey, typename NodeValue>
  static NodePtr MakeNode(NodeKey&& key, NodeValue&& value, NodePtr left,
                          NodePtr right) {
    const int height = 1 + std::max(Height(left), Height(right));
    if (height > static_cast<int>(std::numeric_limits<std::uint16_t>::max())) {
      throw std::length_error("ImmutableTree node height exceeds uint16_t max");
    }

    const std::size_t left_size = Size(left);
    const std::size_t right_size = Size(right);
    constexpr std::size_t max_size = std::numeric_limits<std::uint32_t>::max();
    if (left_size > max_size - 1 || right_size > max_size - 1 - left_size) {
      throw std::length_error("ImmutableTree node size exceeds uint32_t max");
    }

    const std::size_t size = 1 + left_size + right_size;
    return NodePtr::Adopt(new Node(std::forward<NodeKey>(key),
                                   std::forward<NodeValue>(value), std::move(left),
                                   std::move(right), static_cast<std::uint32_t>(size),
                                   static_cast<std::uint16_t>(height)));
  }

  static int BalanceFactor(const NodePtr& node) {
    return node ? Height(node->left) - Height(node->right) : 0;
  }

  static NodePtr RotateLeft(const NodePtr& node) {
    NodePtr pivot = node->right;
    NodePtr moved_subtree = pivot->left;
    NodePtr new_left = MakeNode(node->key, node->value, node->left, moved_subtree);
    return MakeNode(pivot->key, pivot->value, new_left, pivot->right);
  }

  static NodePtr RotateRight(const NodePtr& node) {
    NodePtr pivot = node->left;
    NodePtr moved_subtree = pivot->right;
    NodePtr new_right = MakeNode(node->key, node->value, moved_subtree, node->right);
    return MakeNode(pivot->key, pivot->value, pivot->left, new_right);
  }

  NodePtr Balance(NodePtr node) const {
    if (!node) {
      return nullptr;
    }

    const int factor = BalanceFactor(node);
    if (factor > 1) {
      if (BalanceFactor(node->left) < 0) {
        NodePtr new_left = RotateLeft(node->left);
        return RotateRight(MakeNode(node->key, node->value, std::move(new_left), node->right));
      }
      return RotateRight(node);
    }

    if (factor < -1) {
      if (BalanceFactor(node->right) > 0) {
        NodePtr new_right = RotateRight(node->right);
        return RotateLeft(MakeNode(node->key, node->value, node->left, std::move(new_right)));
      }
      return RotateLeft(node);
    }

    return node;
  }

  template <WriteMode Mode, typename LookupKey, typename NodeValue>
  auto WriteNode(const NodePtr& node, const LookupKey& key,
                 NodeValue&& value) const
      -> std::conditional_t<Mode == WriteMode::kSet, NodePtr, std::optional<NodePtr>> {
    if (!node) {
      if constexpr (Mode == WriteMode::kUpdate) return std::nullopt;
      else return MakeNode(key, std::forward<NodeValue>(value), nullptr, nullptr);
    }
    if (Compare()(key, node->key)) {
      if constexpr (Mode == WriteMode::kSet) {
        return Balance(MakeNode(node->key, node->value,
                                WriteNode<Mode>(node->left, key, std::forward<NodeValue>(value)),
                                node->right));
      } else {
        auto next = WriteNode<Mode>(node->left, key, std::forward<NodeValue>(value));
        if (!next) return std::nullopt;
        auto rebuilt = MakeNode(node->key, node->value, std::move(*next), node->right);
        return Mode == WriteMode::kInsert ? Balance(std::move(rebuilt)) : std::move(rebuilt);
      }
    }
    if (Compare()(node->key, key)) {
      if constexpr (Mode == WriteMode::kSet) {
        return Balance(MakeNode(node->key, node->value, node->left,
                                WriteNode<Mode>(node->right, key, std::forward<NodeValue>(value))));
      } else {
        auto next = WriteNode<Mode>(node->right, key, std::forward<NodeValue>(value));
        if (!next) return std::nullopt;
        auto rebuilt = MakeNode(node->key, node->value, node->left, std::move(*next));
        return Mode == WriteMode::kInsert ? Balance(std::move(rebuilt)) : std::move(rebuilt);
      }
    }
    if constexpr (Mode == WriteMode::kInsert) return std::nullopt;
    else return MakeNode(node->key, std::forward<NodeValue>(value), node->left, node->right);
  }

  static NodePtr FindMin(const NodePtr& node) {
    NodePtr current = node;
    while (current && current->left) {
      current = current->left;
    }
    return current;
  }

  NodePtr EraseMin(const NodePtr& node) const {
    if (!node->left) {
      return node->right;
    }
    return Balance(MakeNode(node->key, node->value, EraseMin(node->left), node->right));
  }

  template <typename LookupKey>
  std::optional<NodePtr> EraseNode(const NodePtr& node, const LookupKey& key) const {
    if (!node) {
      return std::nullopt;
    }

    if (Compare()(key, node->key)) {
      auto new_left = EraseNode(node->left, key);
      if (!new_left.has_value()) {
        return std::nullopt;
      }
      return Balance(MakeNode(node->key, node->value, std::move(*new_left), node->right));
    }

    if (Compare()(node->key, key)) {
      auto new_right = EraseNode(node->right, key);
      if (!new_right.has_value()) {
        return std::nullopt;
      }
      return Balance(MakeNode(node->key, node->value, node->left, std::move(*new_right)));
    }

    if (!node->left) {
      return node->right;
    }
    if (!node->right) {
      return node->left;
    }

    NodePtr successor = FindMin(node->right);
    NodePtr new_right = EraseMin(node->right);
    return Balance(MakeNode(successor->key, successor->value, node->left, std::move(new_right)));
  }

  template <typename F>
  static bool ForEachInOrderUntil(const NodePtr& node, F& fn) {
    if (!node) {
      return true;
    }
    if (!ForEachInOrderUntil(node->left, fn)) {
      return false;
    }
    if (!fn(node->key, node->value)) {
      return false;
    }
    return ForEachInOrderUntil(node->right, fn);
  }

  template <typename EntryAt>
  static NodePtr BuildBalancedFromSorted(EntryAt& entry_at,
                                         std::size_t begin, std::size_t end) {
    if (begin == end) {
      return nullptr;
    }

    const std::size_t middle = begin + (end - begin) / 2;
    NodePtr left = BuildBalancedFromSorted(entry_at, begin, middle);
    NodePtr right = BuildBalancedFromSorted(entry_at, middle + 1, end);
    auto&& entry = entry_at(middle);
    return MakeNode(std::move(entry.first), std::move(entry.second),
                    std::move(left), std::move(right));
  }

#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
  static void CollectNodeAddresses(const NodePtr& node,
                                   std::unordered_set<const Node*>* addresses) {
    if (!node) {
      return;
    }
    addresses->insert(node.get());
    CollectNodeAddresses(node->left, addresses);
    CollectNodeAddresses(node->right, addresses);
  }

  static std::size_t CountSharedNodes(
      const NodePtr& node, const std::unordered_set<const Node*>& other_nodes) {
    if (!node) {
      return 0;
    }
    const std::size_t current = other_nodes.count(node.get());
    return current + CountSharedNodes(node->left, other_nodes) +
           CountSharedNodes(node->right, other_nodes);
  }
#endif

  detail::CompressedPair<NodePtr, Comp> state_;
};

}  // namespace immutable_container

#endif  // IMMUTABLE_CONTAINER_IMMUTABLE_TREE_H_
