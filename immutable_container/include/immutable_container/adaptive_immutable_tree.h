#ifndef IMMUTABLE_CONTAINER_ADAPTIVE_IMMUTABLE_TREE_H_
#define IMMUTABLE_CONTAINER_ADAPTIVE_IMMUTABLE_TREE_H_

#include <algorithm>
#include <iterator>
#include <limits>
#include <new>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "immutable_container/compact_block.h"
#include "immutable_container/immutable_tree.h"

namespace immutable_container {

template <std::size_t MaxEntries = 128, std::size_t MaxBytes = 4096>
struct CompactPolicy {
  static constexpr std::size_t kMaxEntries = MaxEntries;
  static constexpr std::size_t kMaxBytes = MaxBytes;
};

namespace detail {

template <typename Block, typename Tree, typename Comp>
class AdaptiveStorage {
 protected:
  using BlockPtr = SharedPtr<const Block>;
  enum class Kind : std::uint8_t { kEmpty, kCompact, kTree };
  static constexpr bool kNothrowMoveAssign =
      std::is_nothrow_move_assignable_v<Comp> && std::is_nothrow_move_constructible_v<Comp>;

  AdaptiveStorage() = default;
  AdaptiveStorage(BlockPtr block, Comp comp) : kind_and_comp_(Kind::kEmpty, std::move(comp)) {
    if (block) {
      ::new (&storage_.block) BlockPtr(std::move(block));
      std::get<0>(kind_and_comp_) = Kind::kCompact;
    }
  }
  AdaptiveStorage(Tree&& tree, const Comp& comp) : kind_and_comp_(Kind::kTree, comp) {
    ::new (&storage_.tree) Tree(std::move(tree));
  }
  AdaptiveStorage(const AdaptiveStorage& other) : kind_and_comp_(Kind::kEmpty, other.Compare()) {
    InitStorage(other);
  }
  AdaptiveStorage(AdaptiveStorage&& other) noexcept(std::is_nothrow_move_constructible_v<Comp>)
      : kind_and_comp_(Kind::kEmpty, std::move(std::get<1>(other.kind_and_comp_))) {
    MoveStorageFrom(&other);
  }
  ~AdaptiveStorage() { Clear(); }

  void AssignCopy(const AdaptiveStorage& other) {
    if (this == &other) return;
    AdaptiveStorage copy(other);
    Clear();
    std::get<1>(kind_and_comp_) = copy.Compare();
    MoveStorageFrom(&copy);
  }
  void AssignMove(AdaptiveStorage&& other) noexcept(kNothrowMoveAssign) {
    if (this == &other) return;
    Clear();
    std::get<1>(kind_and_comp_) = std::move(std::get<1>(other.kind_and_comp_));
    MoveStorageFrom(&other);
  }

  // Empty has no active union member. Publish the tag after constructing
  // the member, so a throwing comparator leaves assignment safely empty.
  template <typename Other>
  void InitStorage(Other&& other) {
    const Kind kind = std::get<0>(other.kind_and_comp_);
    if (kind == Kind::kCompact) {
      ::new (&storage_.block) BlockPtr(std::forward<Other>(other).storage_.block);
    } else if (kind == Kind::kTree) {
      ::new (&storage_.tree) Tree(std::forward<Other>(other).storage_.tree);
    }
    std::get<0>(kind_and_comp_) = kind;
  }
  void MoveStorageFrom(AdaptiveStorage* other) noexcept {
    InitStorage(std::move(*other));
    other->Clear();
  }
  void Clear() noexcept {
    auto& kind = std::get<0>(kind_and_comp_);
    if (kind == Kind::kCompact)
      storage_.block.~BlockPtr();
    else if (kind == Kind::kTree)
      storage_.tree.~Tree();
    kind = Kind::kEmpty;
  }
  const Tree* Avl() const {
    return std::get<0>(kind_and_comp_) == Kind::kTree ? &storage_.tree : nullptr;
  }
  const Block* Compact() const {
    return std::get<0>(kind_and_comp_) == Kind::kCompact ? storage_.block.get() : nullptr;
  }
  const Comp& Compare() const { return std::get<1>(kind_and_comp_); }

 private:
  union Storage {
    Storage() noexcept {}
    ~Storage() {}
    BlockPtr block;
    Tree tree;
  } storage_;
  CompressedPair<Kind, Comp> kind_and_comp_{};
};

template <typename Storage, bool CanCopyAssign>
struct AdaptiveCopyAssign : Storage {
  using Storage::Storage;
  AdaptiveCopyAssign() = default;
  AdaptiveCopyAssign(const AdaptiveCopyAssign&) = default;
  AdaptiveCopyAssign(AdaptiveCopyAssign&&) = default;
  AdaptiveCopyAssign& operator=(const AdaptiveCopyAssign& other) {
    this->AssignCopy(other);
    return *this;
  }
  AdaptiveCopyAssign& operator=(AdaptiveCopyAssign&&) = default;
};

template <typename Storage>
struct AdaptiveCopyAssign<Storage, false> : Storage {
  using Storage::Storage;
  AdaptiveCopyAssign() = default;
  AdaptiveCopyAssign(const AdaptiveCopyAssign&) = default;
  AdaptiveCopyAssign(AdaptiveCopyAssign&&) = default;
  AdaptiveCopyAssign& operator=(const AdaptiveCopyAssign&) = delete;
  AdaptiveCopyAssign& operator=(AdaptiveCopyAssign&&) = default;
};

template <typename Base, bool CanMoveAssign>
struct AdaptiveMoveAssign : Base {
  using Base::Base;
  AdaptiveMoveAssign() = default;
  AdaptiveMoveAssign(const AdaptiveMoveAssign&) = default;
  AdaptiveMoveAssign(AdaptiveMoveAssign&&) = default;
  AdaptiveMoveAssign& operator=(const AdaptiveMoveAssign&) = default;
  AdaptiveMoveAssign& operator=(AdaptiveMoveAssign&& other) noexcept(Base::kNothrowMoveAssign) {
    this->AssignMove(std::move(other));
    return *this;
  }
};

template <typename Base>
struct AdaptiveMoveAssign<Base, false> : Base {
  using Base::Base;
  AdaptiveMoveAssign() = default;
  AdaptiveMoveAssign(const AdaptiveMoveAssign&) = default;
  AdaptiveMoveAssign(AdaptiveMoveAssign&&) = default;
  AdaptiveMoveAssign& operator=(const AdaptiveMoveAssign&) = default;
  AdaptiveMoveAssign& operator=(AdaptiveMoveAssign&&) = delete;
};

}  // namespace detail

template <typename Key, typename Value, typename Comp = PackedStringLess,
          typename RefCountPolicy = NonAtomicRefCount, typename Policy = CompactPolicy<>>
class AdaptiveImmutableTree
    : private detail::AdaptiveMoveAssign<
          detail::AdaptiveCopyAssign<
              detail::AdaptiveStorage<
                  CompactBlock<Key, Value, RefCountPolicy,
                               std::conditional_t<(Policy::kMaxBytes <= UINT16_MAX), std::uint16_t,
                                                  std::uint32_t>>,
                  ImmutableTree<Key, Value, Comp, RefCountPolicy>, Comp>,
              std::is_copy_assignable_v<Comp>>,
          std::is_move_assignable_v<Comp>> {
  using Tree = ImmutableTree<Key, Value, Comp, RefCountPolicy>;
  using Offset =
      std::conditional_t<(Policy::kMaxBytes <= UINT16_MAX), std::uint16_t, std::uint32_t>;
  using Block = CompactBlock<Key, Value, RefCountPolicy, Offset>;
  using BlockPtr = SharedPtr<const Block>;
  using ViewVal = typename Block::ViewValue;
  using EntryView = typename Block::EntryView;
  using StorageBase = detail::AdaptiveStorage<Block, Tree, Comp>;
  using Base = detail::AdaptiveMoveAssign<
      detail::AdaptiveCopyAssign<StorageBase, std::is_copy_assignable_v<Comp>>,
      std::is_move_assignable_v<Comp>>;
  using Base::Avl;
  using Base::Compact;
  using Base::Compare;
  enum class Op : std::uint8_t { kInsert, kUpdate, kSet, kErase };

 public:
  using Entry = std::pair<Key, Value>;

  AdaptiveImmutableTree() = default;
  AdaptiveImmutableTree(const AdaptiveImmutableTree&) = default;
  AdaptiveImmutableTree(AdaptiveImmutableTree&&) = default;
  AdaptiveImmutableTree& operator=(const AdaptiveImmutableTree&) = default;
  AdaptiveImmutableTree& operator=(AdaptiveImmutableTree&&) = default;
  ~AdaptiveImmutableTree() = default;

  static AdaptiveImmutableTree FromSortedUniqueEntries(std::vector<Entry> entries,
                                                       Comp comp = Comp{}) {
    AdaptiveImmutableTree empty(BlockPtr{}, std::move(comp));
    if (entries.empty()) return empty;
    if (entries.size() <= Policy::kMaxEntries) {
      std::size_t arena = 0;
      for (const Entry& e : entries) arena = AddBytes(arena, Payload(View(e)));
      if (auto bytes = CompactBytes(entries.size(), arena)) {
        Tree::ValidateSortedUniqueEntries(entries, empty.Compare());
        auto block = Block::Build(entries.size(), *bytes, [&](auto emit) {
          for (const Entry& e : entries) emit(View(e));
        });
        return AdaptiveImmutableTree(std::move(block), empty.Compare());
      }
    }
    return AdaptiveImmutableTree(
        Tree::FromSortedUniqueEntries(std::move(entries), empty.Compare()));
  }

  // entry_at may be called more than once. Its views borrow input storage for
  // this call only. Already ordered unique input is copied straight to its owner.
  template <typename EntryAt>
  static AdaptiveImmutableTree FromEntryViews(std::size_t count, EntryAt entry_at) {
    static_assert(
        std::is_same_v<std::decay_t<std::invoke_result_t<EntryAt&, std::size_t>>, EntryView>);
    AdaptiveImmutableTree empty;
    if (!count) return empty;
    std::size_t arena = 0;
    std::string_view previous;
    for (std::size_t i = 0; i < count; ++i) {
      const EntryView entry = entry_at(i);
      if (i && !Block::Less(empty.Compare(), previous, entry.first)) {
        return empty.ApplyBatch<Op::kSet>(count, entry_at);
      }
      arena = AddBytes(arena, Payload(entry));
      previous = entry.first;
    }
    if (auto bytes = CompactBytes(count, arena)) {
      auto block = Block::Build(count, *bytes, [&](auto emit) {
        for (std::size_t i = 0; i < count; ++i) emit(entry_at(i));
      });
      return AdaptiveImmutableTree(std::move(block), empty.Compare());
    }
    return AdaptiveImmutableTree(
        Tree(Tree::BuildBalancedFromSorted(entry_at, 0, count), empty.Compare()));
  }

  bool Empty() const { return Size() == 0; }
  std::size_t Size() const {
    if (auto* tree = Avl()) return tree->Size();
    const Block* block = Compact();
    return block ? block->Size() : 0;
  }
  int Height() const {
    if (auto* tree = Avl()) return tree->Height();
    return Compact() ? 1 : 0;
  }

  // A result borrows storage from this immutable version.
  template <typename Lookup, typename V = Value,
            std::enable_if_t<std::is_same_v<V, PackedString>, int> = 0>
  std::optional<std::string_view> FindView(const Lookup& key) const {
    if (auto* tree = Avl()) return tree->FindView(key);
    const Block* block = Compact();
    if (block) {
      const auto [i, found] = block->LocateAs(Tree::ComparableKey(key), Compare());
      if (found) return block->EntryAt(i).second;
    }
    return std::nullopt;
  }

  template <typename V = Value, std::enable_if_t<!std::is_same_v<V, PackedString>, int> = 0>
  const Value* Find(const Key& key) const {
    if (auto* tree = Avl()) return tree->Find(key);
    return FindCompact(key);
  }

  template <typename Lookup, typename C = Comp, typename = typename C::is_transparent,
            typename V = Value, std::enable_if_t<!std::is_same_v<V, PackedString>, int> = 0>
  const Value* FindAs(const Lookup& key) const {
    const auto& lookup = Tree::ComparableKey(key);
    if (auto* tree = Avl()) return tree->FindAs(lookup);
    return FindCompact(lookup);
  }

  bool Contains(const Key& key) const {
    if constexpr (std::is_same_v<Value, PackedString>)
      return FindView(key).has_value();
    else
      return Find(key) != nullptr;
  }

  template <typename Lookup, typename C = Comp, typename = typename C::is_transparent>
  bool ContainsAs(const Lookup& key) const {
    if constexpr (std::is_same_v<Value, PackedString>)
      return FindView(key).has_value();
    else
      return FindAs(key) != nullptr;
  }

  std::optional<AdaptiveImmutableTree> Insert(const Key& key, const Value& value) const {
    return Change<Op::kInsert>(key, &value);
  }
  std::optional<AdaptiveImmutableTree> InsertView(std::string_view key,
                                                  const ViewVal& value) const {
    return Change<Op::kInsert>(key, &value);
  }
  std::optional<AdaptiveImmutableTree> Update(const Key& key, const Value& value) const {
    return Change<Op::kUpdate>(key, &value);
  }
  AdaptiveImmutableTree Set(const Key& key, const Value& value) const {
    return Change<Op::kSet>(key, &value).value();
  }
  AdaptiveImmutableTree SetView(std::string_view key, const ViewVal& value) const {
    return Change<Op::kSet>(key, &value).value();
  }
  std::optional<AdaptiveImmutableTree> Erase(const Key& key) const {
    return Change<Op::kErase>(key, static_cast<const Value*>(nullptr));
  }
  std::optional<AdaptiveImmutableTree> EraseView(std::string_view key) const {
    return Change<Op::kErase>(key, static_cast<const ViewVal*>(nullptr));
  }

  template <typename ForwardIt>
  AdaptiveImmutableTree EraseBatch(ForwardIt first, ForwardIt last) const {
    if (first == last) return *this;
    if (std::next(first) == last) {
      return Change<Op::kErase>(*first, static_cast<const Value*>(nullptr)).value_or(*this);
    }
    if (auto* tree = Avl()) {
      auto root = tree->Root();
      for (; first != last && root; ++first) {
        if (auto erased = tree->EraseNode(root, Tree::ComparableKey(*first))) {
          root = std::move(*erased);
        }
      }
      if (root) return AdaptiveImmutableTree(Tree(std::move(root), Compare()));
      return AdaptiveImmutableTree(BlockPtr{}, Compare());
    }
    const Block* block = Compact();
    if (!block) return *this;
    std::vector<bool> removed(block->Size());
    std::size_t count = block->Size();
    std::size_t arena = block->ArenaSize();
    for (; first != last; ++first) {
      const auto [index, found] = block->LocateAs(Tree::ComparableKey(*first), Compare());
      if (found && !removed[index]) {
        removed[index] = true;
        if (--count == 0) return AdaptiveImmutableTree(BlockPtr{}, Compare());
        arena -= Payload(block->EntryAt(index));
      }
    }
    if (count == block->Size()) return *this;
    return Build(count, CompactBytes(count, arena), [&](auto emit) {
      for (std::size_t i = 0; i < block->Size(); ++i) {
        if (!removed[i]) emit(block->EntryAt(i));
      }
    });
  }

  AdaptiveImmutableTree SetBatch(const std::vector<Entry>& entries) const {
    return ApplyBatch<Op::kSet>(entries.size(),
                                [&](std::size_t i) -> const Entry& { return entries[i]; });
  }

  // Input bytes stay valid until the call returns. The result owns its entries.
  template <typename EntryAt>
  AdaptiveImmutableTree SetBatchViews(std::size_t count, EntryAt entry_at) const {
    static_assert(
        std::is_same_v<std::decay_t<std::invoke_result_t<EntryAt&, std::size_t>>, EntryView>);
    return ApplyBatch<Op::kSet>(count, entry_at);
  }

  template <typename V = Value, std::enable_if_t<std::is_same_v<V, UnitValue>, int> = 0>
  AdaptiveImmutableTree InsertBatch(const std::vector<Key>& members) const {
    return ApplyBatch<Op::kInsert>(members.size(),
                                   [&](std::size_t i) -> const Key& { return members[i]; });
  }

  template <typename KeyAt, typename V = Value,
            std::enable_if_t<std::is_same_v<V, UnitValue>, int> = 0>
  AdaptiveImmutableTree InsertBatchViews(std::size_t count, KeyAt key_at) const {
    static_assert(
        std::is_same_v<std::decay_t<std::invoke_result_t<KeyAt&, std::size_t>>, std::string_view>);
    return ApplyBatch<Op::kInsert>(count, key_at);
  }

  template <typename F>
  bool ForEachUntil(F&& fn) const {
    if (auto* tree = Avl()) return tree->ForEachUntil(std::forward<F>(fn));
    if (const Block* block = Compact()) {
      for (std::size_t i = 0; i < block->Size(); ++i) {
        if (!block->Visit(i, fn)) return false;
      }
    }
    return true;
  }

  template <typename F>
  bool ForEachViewUntil(F&& fn) const {
    if (auto* tree = Avl()) {
      return tree->ForEachUntil(
          [&](const Key& key, const Value& value) { return fn(key.View(), ValueView(value)); });
    }
    if (const Block* block = Compact()) {
      for (std::size_t i = 0; i < block->Size(); ++i) {
        const auto e = block->EntryAt(i);
        if (!fn(e.first, e.second)) return false;
      }
    }
    return true;
  }

  template <typename F>
  void ForEach(F&& fn) const {
    ForEachUntil([&](const Key& key, const Value& value) {
      fn(key, value);
      return true;
    });
  }
  template <typename F>
  void ForEachView(F&& fn) const {
    ForEachViewUntil([&](auto key, auto value) {
      fn(key, value);
      return true;
    });
  }
  std::vector<Entry> ToVector() const {
    std::vector<Entry> result;
    result.reserve(Size());
    ForEachView([&](auto key, auto value) { result.emplace_back(key, value); });
    return result;
  }

#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
  bool DebugIsCompactForTest() const { return Compact() != nullptr; }
  std::size_t DebugCompactBytesForTest() const { return Compact() ? Compact()->Bytes() : 0; }
#endif

 private:
  AdaptiveImmutableTree(BlockPtr block, Comp comp) : Base(std::move(block), std::move(comp)) {}
  explicit AdaptiveImmutableTree(Tree tree) : Base(std::move(tree), tree.Compare()) {}

  static std::string_view KeyView(const Key& key) { return key.View(); }
  template <typename Lookup>
  static std::string_view KeyView(const Lookup& key) {
    return detail::StringLookupView(key);
  }

  static ViewVal ValueView(const Value& value) {
    if constexpr (std::is_same_v<Value, PackedString>)
      return value.View();
    else
      return value;
  }
  template <typename V = Value, std::enable_if_t<std::is_same_v<V, PackedString>, int> = 0>
  static ViewVal ValueView(std::string_view value) {
    return value;
  }
  static EntryView View(const Entry& e) { return {e.first.View(), ValueView(e.second)}; }
  static EntryView View(const Key& member) { return {member.View(), UnitValue{}}; }
  static EntryView View(EntryView e) { return e; }
  static EntryView View(std::string_view member) { return {member, UnitValue{}}; }

  template <typename Lookup>
  const Value* FindCompact(const Lookup& key) const {
    const Block* block = Compact();
    if (!block) return nullptr;
    const auto [i, found] = block->LocateAs(key, Compare());
    if (!found) return nullptr;
    if constexpr (std::is_same_v<Value, double>)
      return block->ScoreAt(i);
    else {
      static constexpr UnitValue present{};
      return &present;
    }
  }

  static std::size_t AddBytes(std::size_t a, std::size_t b) {
    constexpr auto max = std::numeric_limits<std::size_t>::max();
    return a > max - b ? max : a + b;
  }
  static std::size_t Payload(const EntryView& e) {
    if constexpr (std::is_same_v<Value, PackedString>) {
      return AddBytes(e.first.size(), e.second.size());
    }
    return e.first.size();
  }
  static std::optional<std::size_t> CompactBytes(std::size_t count, std::size_t arena) {
    if (count > Policy::kMaxEntries) return std::nullopt;
    auto bytes = Block::AllocationBytes(count, arena);
    return bytes && *bytes <= Policy::kMaxBytes ? bytes : std::nullopt;
  }

  template <typename Enumerate>
  AdaptiveImmutableTree Build(std::size_t count, std::optional<std::size_t> bytes,
                              Enumerate enumerate) const {
    if (bytes) {
      return AdaptiveImmutableTree(Block::Build(count, *bytes, enumerate), Compare());
    }
    std::vector<Entry> entries;
    entries.reserve(count);
    enumerate([&](EntryView e) { entries.emplace_back(e.first, e.second); });
    return AdaptiveImmutableTree(Tree::FromSortedUniqueEntries(std::move(entries), Compare()));
  }

  template <Op op, typename LookupKey, typename LookupValue>
  std::optional<AdaptiveImmutableTree> Change(const LookupKey& key,
                                              const LookupValue* value) const {
    if (auto* tree = Avl()) {
      const auto& lookup = Tree::ComparableKey(key);
      if constexpr (op == Op::kSet) {
        return AdaptiveImmutableTree(
            Tree(tree->template WriteNode<Tree::WriteMode::kSet>(tree->Root(), lookup, *value),
                 tree->Compare()));
      } else {
        auto next_root = [&] {
          if constexpr (op == Op::kInsert) {
            return tree->template WriteNode<Tree::WriteMode::kInsert>(tree->Root(), lookup, *value);
          } else if constexpr (op == Op::kUpdate) {
            return tree->template WriteNode<Tree::WriteMode::kUpdate>(tree->Root(), lookup, *value);
          } else {
            return tree->EraseNode(tree->Root(), lookup);
          }
        }();
        if (!next_root) return std::nullopt;
        if (!*next_root) return AdaptiveImmutableTree(BlockPtr{}, Compare());
        return AdaptiveImmutableTree(Tree(std::move(*next_root), tree->Compare()));
      }
    }

    const Block* block = Compact();
    const std::string_view key_view = KeyView(key);
    const auto position = block ? block->LocateAs(Tree::ComparableKey(key), Compare())
                                : std::pair<std::size_t, bool>{0, false};
    const std::size_t at = position.first;
    const bool found = position.second;
    if ((op == Op::kInsert && found) || ((op == Op::kUpdate || op == Op::kErase) && !found)) {
      return std::nullopt;
    }
    const std::size_t old_count = block ? block->Size() : 0;
    const std::size_t count = old_count - found + (value != nullptr);
    if (count == 0) return AdaptiveImmutableTree(BlockPtr{}, Compare());
    std::size_t arena = block ? block->ArenaSize() : 0;
    if (found) arena -= Payload(block->EntryAt(at));
    EntryView replacement;
    if (value) {
      // Equivalent keys retain their original bytes, as in ImmutableTree::Set.
      replacement = {found ? block->KeyAt(at) : key_view, ValueView(*value)};
      arena = AddBytes(arena, Payload(replacement));
    }
    const auto bytes = CompactBytes(count, arena);
    if (block && bytes) {
      return AdaptiveImmutableTree(
          block->Splice(at, found, value ? &replacement : nullptr, count, *bytes), Compare());
    }
    return Build(count, bytes, [&](auto emit) {
      for (std::size_t i = 0; i < at; ++i) emit(block->EntryAt(i));
      if (value) emit(replacement);
      for (std::size_t i = at + found; i < old_count; ++i) emit(block->EntryAt(i));
    });
  }

  template <Op op, typename InputAt>
  AdaptiveImmutableTree ApplyBatch(std::size_t count, InputAt&& input_at) const {
    if (!count) return *this;
    if (const auto* tree = Avl()) {
      auto root = tree->Root();
      for (std::size_t i = 0; i < count; ++i) {
        const auto& input = input_at(i);
        if constexpr (op == Op::kInsert) {
          if (auto inserted = tree->template WriteNode<Tree::WriteMode::kInsert>(
                  root, Tree::ComparableKey(input), UnitValue{})) {
            root = std::move(*inserted);
          }
        } else {
          root = tree->template WriteNode<Tree::WriteMode::kSet>(
              root, Tree::ComparableKey(input.first), input.second);
        }
      }
      return AdaptiveImmutableTree(Tree(std::move(root), tree->Compare()));
    }

    std::vector<EntryView> changes;
    changes.reserve(count);
    for (std::size_t i = 0; i < count; ++i) changes.push_back(View(input_at(i)));
    return MergeBatchViews(std::move(changes));
  }

  AdaptiveImmutableTree MergeBatchViews(std::vector<EntryView> changes) const {
    const auto less = [&](const EntryView& a, const EntryView& b) {
      return Block::Less(Compare(), a.first, b.first);
    };
    if (!std::is_sorted(changes.begin(), changes.end(), less)) {
      std::stable_sort(changes.begin(), changes.end(), less);
    }

    // Keep the first equivalent key and the last supplied value.
    std::size_t unique = 0;
    for (auto e : changes) {
      if (unique && !less(changes[unique - 1], e))
        changes[unique - 1].second = e.second;
      else
        changes[unique++] = e;
    }
    changes.resize(unique);

    const Block* old = Compact();
    const std::size_t old_count = old ? old->Size() : 0;
    const auto merge = [&](auto emit) {
      std::size_t i = 0;
      for (EntryView e : changes) {
        while (i < old_count && Block::Less(Compare(), old->KeyAt(i), e.first)) {
          emit(old->EntryAt(i++));
        }
        if (i < old_count && !Block::Less(Compare(), e.first, old->KeyAt(i))) {
          e.first = old->KeyAt(i++);
        }
        emit(e);
      }
      while (i < old_count) emit(old->EntryAt(i++));
    };
    std::size_t count = 0, arena = 0;
    merge([&](EntryView e) {
      ++count;
      arena = AddBytes(arena, Payload(e));
    });
    if constexpr (std::is_same_v<Value, UnitValue>) {
      if (count == old_count) return *this;
    }
    return Build(count, CompactBytes(count, arena), merge);
  }
};

}  // namespace immutable_container

#endif  // IMMUTABLE_CONTAINER_ADAPTIVE_IMMUTABLE_TREE_H_
