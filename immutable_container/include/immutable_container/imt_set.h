#ifndef IMMUTABLE_CONTAINER_IMT_SET_H_
#define IMMUTABLE_CONTAINER_IMT_SET_H_

#include <algorithm>
#include <cstddef>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "immutable_container/immutable_tree.h"
#include "immutable_container/unit_value.h"

namespace immutable_container {

struct NonAtomicRefCount;

namespace detail {
template <typename F>
struct SetEntryViewAt {
  F& key_at;
  auto operator()(std::size_t i) const { return std::make_pair(key_at(i), UnitValue{}); }
};

template <typename F>
struct SetViewVisitor {
  F& fn;
  decltype(auto) operator()(std::string_view key, UnitValue) const { return fn(key); }
};
}  // namespace detail

template <typename Key, typename Comp = std::less<Key>,
          typename RefCountPolicy = NonAtomicRefCount,
          typename Tree = ImmutableTree<Key, UnitValue, Comp, RefCountPolicy>>
class ImtSet {
 public:
  ImtSet() = default;

  template <typename KeyAt, typename Backend = Tree,
            typename = decltype(Backend::FromEntryViews(
                std::size_t{}, std::declval<detail::SetEntryViewAt<KeyAt>>()))>
  static ImtSet FromKeyViews(std::size_t count, KeyAt key_at) {
    return ImtSet(Tree::FromEntryViews(count, detail::SetEntryViewAt<KeyAt>{key_at}));
  }

  static ImtSet FromKeys(std::vector<Key> keys) {
    Comp comp{};
    std::sort(keys.begin(), keys.end(), comp);

    auto unique_end = std::unique(keys.begin(), keys.end(),
                                  [&comp](const Key& left, const Key& right) {
                                    return !comp(left, right) && !comp(right, left);
                                  });
    keys.erase(unique_end, keys.end());

    std::vector<std::pair<Key, UnitValue>> entries;
    entries.reserve(keys.size());
    for (auto& key : keys) {
      entries.push_back({std::move(key), UnitValue{}});
    }

    return ImtSet(Tree::FromSortedUniqueEntries(std::move(entries), std::move(comp)));
  }

  bool Empty() const { return tree_.Empty(); }

  std::size_t Size() const { return tree_.Size(); }

  int Height() const { return tree_.Height(); }

  bool Contains(const Key& key) const { return tree_.Contains(key); }

  template <typename LookupKey, typename Backend = Tree>
  auto ContainsAs(const LookupKey& key) const
      -> decltype(std::declval<const Backend&>().FindAs(key) != nullptr) {
    return tree_.FindAs(key) != nullptr;
  }

  std::optional<ImtSet> Insert(const Key& key) const {
    auto next = tree_.Insert(key, UnitValue{});
    if (!next.has_value()) {
      return std::nullopt;
    }
    return ImtSet(std::move(*next));
  }

  template <typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().InsertView(
                std::string_view{}, UnitValue{}))>
  std::optional<ImtSet> InsertView(std::string_view key) const {
    auto next = tree_.InsertView(key, UnitValue{});
    if (!next.has_value()) {
      return std::nullopt;
    }
    return ImtSet(std::move(*next));
  }

  std::optional<ImtSet> Erase(const Key& key) const {
    auto next = tree_.Erase(key);
    if (!next.has_value()) {
      return std::nullopt;
    }
    return ImtSet(std::move(*next));
  }

  template <typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().EraseView(std::string_view{}))>
  std::optional<ImtSet> EraseView(std::string_view key) const {
    auto next = tree_.EraseView(key);
    if (!next.has_value()) {
      return std::nullopt;
    }
    return ImtSet(std::move(*next));
  }

  template <typename ForwardIt, typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().EraseBatch(
                std::declval<ForwardIt>(), std::declval<ForwardIt>()))>
  ImtSet EraseBatch(ForwardIt first, ForwardIt last) const {
    return ImtSet(tree_.EraseBatch(first, last));
  }

  template <typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().InsertBatch(
                std::declval<const std::vector<Key>&>()))>
  ImtSet InsertBatch(const std::vector<Key>& members) const {
    return ImtSet(tree_.InsertBatch(members));
  }

  template <typename KeyAt, typename Backend = Tree,
            typename = decltype(std::declval<const Backend&>().InsertBatchViews(
                std::size_t{}, std::declval<KeyAt>()))>
  ImtSet InsertBatchViews(std::size_t count, KeyAt key_at) const {
    return ImtSet(tree_.InsertBatchViews(count, std::move(key_at)));
  }

  ImtSet Add(const Key& key) const {
    auto inserted = Insert(key);
    if (inserted.has_value()) {
      return *inserted;
    }
    return *this;
  }

  std::vector<Key> ToVector() const {
    std::vector<Key> result;
    const auto pairs = tree_.ToVector();
    result.reserve(pairs.size());
    for (const auto& item : pairs) {
      result.push_back(item.first);
    }
    return result;
  }

  template <typename F>
  void ForEach(F&& fn) const {
    tree_.ForEach(
        [&fn](const Key& key, const UnitValue&) { fn(key); });
  }

  template <typename F>
  bool ForEachUntil(F&& fn) const {
    return tree_.ForEachUntil(
        [&fn](const Key& key, const UnitValue&) { return fn(key); });
  }

  template <typename F, typename Backend = Tree>
  auto ForEachView(F&& fn) const
      -> decltype(std::declval<const Backend&>().ForEachView(detail::SetViewVisitor<F>{fn})) {
    return tree_.ForEachView(detail::SetViewVisitor<F>{fn});
  }

  template <typename F, typename Backend = Tree>
  auto ForEachViewUntil(F&& fn) const
      -> decltype(std::declval<const Backend&>().ForEachViewUntil(detail::SetViewVisitor<F>{fn})) {
    return tree_.ForEachViewUntil(detail::SetViewVisitor<F>{fn});
  }

  template <typename T = Tree>
  auto DebugStatsForTest() const -> decltype(std::declval<const T&>().DebugStatsForTest()) {
    return tree_.DebugStatsForTest();
  }

 private:
  explicit ImtSet(Tree tree) : tree_(std::move(tree)) {}

  Tree tree_;
};

}  // namespace immutable_container

#endif  // IMMUTABLE_CONTAINER_IMT_SET_H_
