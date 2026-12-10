#ifndef IMMUTABLE_CONTAINER_IMT_MAP_H_
#define IMMUTABLE_CONTAINER_IMT_MAP_H_

#include <algorithm>
#include <cstddef>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "immutable_container/immutable_tree.h"

namespace immutable_container {

struct NonAtomicRefCount;
class PackedString;
template <typename, typename, typename, typename, typename>
class AdaptiveImmutableTree;

namespace detail {
template <typename Entry, typename Comp>
bool SortAndCheckUniqueMapEntries(std::vector<Entry>& entries, Comp& comp) {
  std::sort(entries.begin(), entries.end(), [&comp](const Entry& left, const Entry& right) {
    return comp(left.first, right.first);
  });
  for (std::size_t i = 1; i < entries.size(); ++i) {
    const auto& previous = entries[i - 1].first;
    const auto& current = entries[i].first;
    if (!comp(previous, current) && !comp(current, previous)) return false;
  }
  return true;
}
}  // namespace detail

template <typename Key, typename Value, typename Comp = std::less<Key>,
          typename RefCountPolicy = NonAtomicRefCount,
          typename Tree = ImmutableTree<Key, Value, Comp, RefCountPolicy>>
class ImtMap {
 public:
  using Entry = std::pair<Key, Value>;

  ImtMap() = default;

  template <typename EntryAt, typename Backend = Tree,
            typename = decltype(Backend::FromEntryViews(std::size_t{}, std::declval<EntryAt>()))>
  static ImtMap FromEntryViews(std::size_t count, EntryAt entry_at) {
    return ImtMap(Tree::FromEntryViews(count, std::move(entry_at)));
  }

  static std::optional<ImtMap> FromEntries(std::vector<Entry> entries) {
    Comp comp{};
    if (!detail::SortAndCheckUniqueMapEntries(entries, comp)) return std::nullopt;
    return ImtMap(Tree::FromSortedUniqueEntries(std::move(entries), std::move(comp)));
  }

  bool Empty() const { return tree_.Empty(); }

  std::size_t Size() const { return tree_.Size(); }

  int Height() const { return tree_.Height(); }

  const Value* Find(const Key& key) const { return tree_.Find(key); }

  template <typename LookupKey, typename Backend = Tree>
  auto FindAs(const LookupKey& key) const -> decltype(std::declval<const Backend&>().FindAs(key)) {
    return tree_.FindAs(key);
  }

  template <typename LookupKey, typename Backend = Tree>
  auto FindView(const LookupKey& key) const -> decltype(std::declval<const Backend&>().FindView(key)) {
    return tree_.FindView(key);
  }

  template <typename LookupKey, typename Backend = Tree>
  auto ContainsAs(const LookupKey& key) const -> decltype(std::declval<const Backend&>().ContainsAs(key)) {
    return tree_.ContainsAs(key);
  }

  bool Contains(const Key& key) const { return tree_.Contains(key); }

  std::optional<ImtMap> Insert(const Key& key, const Value& value) const {
    return FromOptionalTree(tree_.Insert(key, value));
  }

  std::optional<ImtMap> Update(const Key& key, const Value& value) const {
    return FromOptionalTree(tree_.Update(key, value));
  }

  std::optional<ImtMap> Erase(const Key& key) const {
    return FromOptionalTree(tree_.Erase(key));
  }

  template <typename LookupKey, typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().EraseAs(
                std::declval<const LookupKey&>()))>
  std::optional<ImtMap> EraseAs(const LookupKey& key) const {
    return FromOptionalTree(tree_.EraseAs(key));
  }

  template <typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().EraseView(std::string_view{}))>
  std::optional<ImtMap> EraseView(std::string_view key) const {
    return FromOptionalTree(tree_.EraseView(key));
  }

  template <typename ForwardIt, typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().EraseBatch(
                std::declval<ForwardIt>(), std::declval<ForwardIt>()))>
  ImtMap EraseBatch(ForwardIt first, ForwardIt last) const {
    return ImtMap(tree_.EraseBatch(first, last));
  }

  ImtMap Set(const Key& key, const Value& value) const {
    return ImtMap(tree_.Set(key, value));
  }

  template <typename LookupKey, typename NodeValue, typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().SetAs(
                std::declval<const LookupKey&>(), std::declval<NodeValue>()))>
  ImtMap SetAs(const LookupKey& key, NodeValue&& value) const {
    return ImtMap(tree_.SetAs(key, std::forward<NodeValue>(value)));
  }

  template <typename ViewVal, typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().SetView(
                std::string_view{}, std::declval<const ViewVal&>()))>
  ImtMap SetView(std::string_view key, const ViewVal& value) const {
    return ImtMap(tree_.SetView(key, value));
  }

  template <typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().SetBatch(
                std::declval<const std::vector<Entry>&>()))>
  ImtMap SetBatch(const std::vector<Entry>& entries) const {
    return ImtMap(tree_.SetBatch(entries));
  }

  template <typename EntryAt, typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().SetBatchViews(
                std::size_t{}, std::declval<EntryAt>()))>
  ImtMap SetBatchViews(std::size_t count, EntryAt entry_at) const {
    return ImtMap(tree_.SetBatchViews(count, std::move(entry_at)));
  }

  std::vector<std::pair<Key, Value>> ToVector() const { return tree_.ToVector(); }

  template <typename F>
  void ForEach(F&& fn) const {
    tree_.ForEach(std::forward<F>(fn));
  }

  template <typename F>
  bool ForEachUntil(F&& fn) const {
    return tree_.ForEachUntil(std::forward<F>(fn));
  }

  template <typename F, typename Backend = Tree>
  auto ForEachView(F&& fn) const -> decltype(std::declval<const Backend&>().ForEachView(fn)) {
    return tree_.ForEachView(std::forward<F>(fn));
  }

  template <typename F, typename Backend = Tree>
  auto ForEachViewUntil(F&& fn) const -> decltype(std::declval<const Backend&>().ForEachViewUntil(fn)) {
    return tree_.ForEachViewUntil(std::forward<F>(fn));
  }

  template <typename T = Tree>
  auto IsCompact() const -> decltype(std::declval<const T&>().IsCompact()) {
    return tree_.IsCompact();
  }

  template <typename T = Tree>
  auto DebugStatsForTest() const -> decltype(std::declval<const T&>().DebugStatsForTest()) {
    return tree_.DebugStatsForTest();
  }

 private:
  explicit ImtMap(Tree tree) : tree_(std::move(tree)) {}
  static std::optional<ImtMap> FromOptionalTree(std::optional<Tree> tree) {
    if (!tree) return std::nullopt;
    return ImtMap(std::move(*tree));
  }

  Tree tree_;
};

// The compact hash stores value bytes without addressable PackedString objects.
template <typename Key, typename Comp, typename RefCountPolicy, typename TreeComp,
          typename TreeRefCount, typename Policy>
class ImtMap<Key, PackedString, Comp, RefCountPolicy,
             AdaptiveImmutableTree<Key, PackedString, TreeComp, TreeRefCount, Policy>> {
  using Tree = AdaptiveImmutableTree<Key, PackedString, TreeComp, TreeRefCount, Policy>;

 public:
  using Entry = typename Tree::Entry;

  ImtMap() = default;

  template <typename EntryAt>
  static ImtMap FromEntryViews(std::size_t count, EntryAt entry_at) {
    return ImtMap(Tree::FromEntryViews(count, std::move(entry_at)));
  }
  static std::optional<ImtMap> FromEntries(std::vector<Entry> entries) {
    Comp comp{};
    if (!detail::SortAndCheckUniqueMapEntries(entries, comp)) return std::nullopt;
    return ImtMap(Tree::FromSortedUniqueEntries(std::move(entries), std::move(comp)));
  }

  bool Empty() const { return tree_.Empty(); }
  std::size_t Size() const { return tree_.Size(); }
  int Height() const { return tree_.Height(); }
  bool Contains(const Key& key) const { return tree_.Contains(key); }
  template <typename LookupKey, typename Backend = Tree>
  auto ContainsAs(const LookupKey& key) const -> decltype(std::declval<const Backend&>().ContainsAs(key)) {
    return tree_.ContainsAs(key);
  }
  template <typename LookupKey>
  auto FindView(const LookupKey& key) const { return tree_.FindView(key); }

  std::optional<ImtMap> Insert(const Key& key, const PackedString& value) const {
    return FromOptionalTree(tree_.Insert(key, value));
  }
  std::optional<ImtMap> Update(const Key& key, const PackedString& value) const {
    return FromOptionalTree(tree_.Update(key, value));
  }
  std::optional<ImtMap> Erase(const Key& key) const {
    return FromOptionalTree(tree_.Erase(key));
  }
  std::optional<ImtMap> EraseView(std::string_view key) const {
    return FromOptionalTree(tree_.EraseView(key));
  }
  ImtMap Set(const Key& key, const PackedString& value) const {
    return ImtMap(tree_.Set(key, value));
  }
  ImtMap SetView(std::string_view key, std::string_view value) const {
    return ImtMap(tree_.SetView(key, value));
  }
  ImtMap SetBatch(const std::vector<Entry>& entries) const {
    return ImtMap(tree_.SetBatch(entries));
  }
  template <typename EntryAt>
  ImtMap SetBatchViews(std::size_t count, EntryAt entry_at) const {
    return ImtMap(tree_.SetBatchViews(count, std::move(entry_at)));
  }
  template <typename ForwardIt>
  ImtMap EraseBatch(ForwardIt first, ForwardIt last) const {
    return ImtMap(tree_.EraseBatch(first, last));
  }
  std::vector<Entry> ToVector() const { return tree_.ToVector(); }
  template <typename F>
  void ForEach(F&& fn) const { tree_.ForEach(std::forward<F>(fn)); }
  template <typename F>
  bool ForEachUntil(F&& fn) const { return tree_.ForEachUntil(std::forward<F>(fn)); }
  template <typename F>
  void ForEachView(F&& fn) const { tree_.ForEachView(std::forward<F>(fn)); }
  template <typename F>
  bool ForEachViewUntil(F&& fn) const { return tree_.ForEachViewUntil(std::forward<F>(fn)); }
  template <typename T = Tree>
  auto IsCompact() const -> decltype(std::declval<const T&>().IsCompact()) {
    return tree_.IsCompact();
  }

  template <typename T = Tree>
  auto DebugStatsForTest() const -> decltype(std::declval<const T&>().DebugStatsForTest()) {
    return tree_.DebugStatsForTest();
  }

 private:
  explicit ImtMap(Tree tree) : tree_(std::move(tree)) {}
  static std::optional<ImtMap> FromOptionalTree(std::optional<Tree> tree) {
    if (!tree) return std::nullopt;
    return ImtMap(std::move(*tree));
  }
  Tree tree_;
};

}  // namespace immutable_container

#endif  // IMMUTABLE_CONTAINER_IMT_MAP_H_
