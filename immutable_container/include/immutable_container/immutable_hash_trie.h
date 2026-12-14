#ifndef IMMUTABLE_CONTAINER_IMMUTABLE_HASH_TRIE_H_
#define IMMUTABLE_CONTAINER_IMMUTABLE_HASH_TRIE_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <new>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "immutable_container/compact_block.h"
#include "immutable_container/packed_string.h"
#include "immutable_container/ref_count_policy.h"
#include "immutable_container/shared_ptr.h"
#include "immutable_container/unit_value.h"

namespace immutable_container {

struct StringHash64 {
  static std::uint64_t Mix64(std::uint64_t x) noexcept {
    x ^= x >> 30U;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27U;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31U;
    return x;
  }

  std::uint64_t operator()(std::string_view key) const noexcept {
    std::uint64_t h =
        0x9e3779b97f4a7c15ULL ^ (static_cast<std::uint64_t>(key.size()) * 0x517cc1b727220a95ULL);
    const char* p = key.data();
    std::size_t n = key.size();
    while (n >= 8) {
      std::uint64_t word = 0;
      std::memcpy(&word, p, 8);
      h ^= Mix64(word);
      h = ((h << 27U) | (h >> 37U)) * 0x9e3779b97f4a7c15ULL + 0x52dce729ULL;
      p += 8;
      n -= 8;
    }
    if (n > 0) {
      std::uint64_t tail = 0;
      std::memcpy(&tail, p, n);
      h ^= Mix64(tail);
    }
    return Mix64(h);
  }
};

template <std::size_t CompactMaxEntries = 128, std::size_t CompactMaxBytes = 4096,
          std::size_t BranchBits = 3, std::size_t LeafMaxEntries = 32,
          std::size_t LeafMaxBytes = 2048>
struct HashTriePolicy {
  static_assert(BranchBits >= 1 && BranchBits <= 4, "HashTriePolicy BranchBits must be in [1, 4]");
  static_assert(LeafMaxEntries >= 1, "HashTriePolicy LeafMaxEntries must be >= 1");
  static constexpr std::size_t kCompactMaxEntries = CompactMaxEntries;
  static constexpr std::size_t kCompactMaxBytes = CompactMaxBytes;
  static constexpr std::size_t kBranchBits = BranchBits;
  static constexpr std::size_t kLeafMaxEntries = LeafMaxEntries;
  static constexpr std::size_t kLeafMaxBytes = LeafMaxBytes;
};

namespace detail {

inline std::size_t PopCount32(std::uint32_t value) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  return static_cast<std::size_t>(__builtin_popcount(value));
#else
  std::size_t count = 0;
  while (value != 0) {
    value &= (value - 1);
    ++count;
  }
  return count;
#endif
}

template <typename Key>
std::string_view HashLookupView(const Key& key) noexcept {
  using Decayed = std::decay_t<Key>;
  if constexpr (std::is_same_v<Decayed, PackedString>) {
    return key.View();
  } else if constexpr (std::is_same_v<Decayed, char*> || std::is_same_v<Decayed, const char*> ||
                       std::is_null_pointer_v<Decayed>) {
    const char* text = key;
    return text ? std::string_view(text) : std::string_view{};
  } else {
    return std::string_view(key);
  }
}

}  // namespace detail

template <typename Value, typename RefCountPolicy = NonAtomicRefCount,
          typename Policy = HashTriePolicy<>, typename Hash = StringHash64>
class AdaptiveImmutableHash {
  static constexpr bool kHashVal = std::is_same_v<Value, PackedString>;
  static constexpr bool kScoreVal = std::is_same_v<Value, double>;
  static constexpr bool kUnitVal = std::is_same_v<Value, UnitValue>;
  static_assert(kHashVal || kScoreVal || kUnitVal,
                "AdaptiveImmutableHash supports PackedString, double, or UnitValue");

  static constexpr std::size_t kBranchBits = Policy::kBranchBits;
  static constexpr std::size_t kFanout = std::size_t{1} << kBranchBits;
  static constexpr std::uint32_t kBranchMask = static_cast<std::uint32_t>(kFanout - 1);
  static constexpr std::size_t kMaxShift = 64 - kBranchBits;

  using CompactOffset =
      std::conditional_t<(Policy::kCompactMaxBytes <= UINT16_MAX), std::uint16_t, std::uint32_t>;
  using Block = CompactBlock<PackedString, Value, RefCountPolicy, CompactOffset>;
  using BlockPtr = SharedPtr<const Block>;

 public:
  using Entry = std::pair<PackedString, Value>;
  using ViewValue = std::conditional_t<kHashVal, std::string_view, Value>;
  using EntryView = std::pair<std::string_view, ViewValue>;

 private:
  // Single final heap node class for both Branch and Leaf nodes:
  // - 16-byte header (Counter + count_ + meta_), no vtable overhead.
  // - kBranchFlag (bit 31 of meta_) distinguishes Branch (lower 16 bits = bitmap)
  //   from Leaf (lower 31 bits = total allocation bytes, max 2 GiB - 1).
  class alignas(double) alignas(void*) alignas(typename RefCountPolicy::Counter) TrieNode final
      : public RefCountPolicy::Counter {
    static constexpr std::uint32_t kBranchFlag = 0x80000000U;
    static constexpr std::uint32_t kMetaMask = 0x7FFFFFFFU;
    static constexpr std::size_t kHeaderBytes =
        sizeof(typename RefCountPolicy::Counter) + 2 * sizeof(std::uint32_t);
    using LeafLayout = detail::CompactLayout<Value, std::uint32_t, kHeaderBytes, kMetaMask>;

   public:
    using NodePtr = SharedPtr<const TrieNode>;

    TrieNode(const TrieNode&) = delete;
    TrieNode& operator=(const TrieNode&) = delete;

    ~TrieNode() noexcept {
      if (IsBranch()) {
        const std::size_t n = ChildCount();
        NodePtr* children = MutableChildren();
        for (std::size_t i = n; i > 0; --i) children[i - 1].~NodePtr();
      }
    }

    static void operator delete(void* ptr) noexcept {
      ::operator delete(ptr, std::align_val_t{alignof(TrieNode)});
    }

    bool IsBranch() const noexcept { return (meta_ & kBranchFlag) != 0; }
    bool IsLeaf() const noexcept { return (meta_ & kBranchFlag) == 0; }
    std::size_t Size() const noexcept { return count_; }
    std::uint32_t Bitmap() const noexcept { return meta_ & kMetaMask; }
    std::size_t ChildCount() const noexcept { return detail::PopCount32(Bitmap()); }
    std::size_t LeafBytes() const noexcept { return meta_ & kMetaMask; }
    std::size_t LeafArenaSize() const noexcept {
      return LeafLayout::ArenaSize(Size(), LeafBytes());
    }

    const NodePtr* Children() const noexcept {
      return LeafLayout::template Region<NodePtr>(this, sizeof(TrieNode));
    }

    const TrieNode* FindChild(std::uint32_t slot) const noexcept {
      const std::uint32_t bit = std::uint32_t{1} << slot;
      const std::uint32_t map = Bitmap();
      if ((map & bit) == 0) return nullptr;
      return Children()[detail::PopCount32(map & (bit - 1))].get();
    }

    template <typename V = Value,
              std::enable_if_t<std::is_same_v<V, Value> && std::is_same_v<V, double>, int> = 0>
    const double* ScoreAt(std::size_t i) const noexcept {
      return LeafLayout::ScoreAt(this, i);
    }

    EntryView EntryAt(std::size_t i) const noexcept { return LeafLayout::EntryAt(this, Size(), i); }

    template <typename F>
    decltype(auto) Visit(std::size_t i, F&& fn) const {
      return LeafLayout::Visit(this, Size(), i, std::forward<F>(fn));
    }

    std::pair<std::size_t, bool> Locate(std::string_view key) const noexcept {
      return LeafLayout::LocateView(this, Size(), key);
    }

    static std::optional<std::size_t> LeafAllocationBytes(std::size_t count,
                                                          std::size_t arena_size) noexcept {
      static_assert(sizeof(TrieNode) == kHeaderBytes);
      return LeafLayout::AllocationBytes(count, arena_size);
    }

    static NodePtr MakeBranchMoved(std::uint32_t bitmap, std::size_t total_size, NodePtr* children,
                                   std::size_t child_count) {
      if (total_size > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("HashTrie size exceeds uint32_t max");
      }
      const std::size_t bytes = sizeof(TrieNode) + child_count * sizeof(NodePtr);
      auto* node = new (Extent{bytes})
          TrieNode(static_cast<std::uint32_t>(total_size), bitmap | kBranchFlag);
      NodePtr* dst = node->MutableChildren();
      for (std::size_t i = 0; i < child_count; ++i) {
        ::new (dst + i) NodePtr(std::move(children[i]));
      }
      return NodePtr::Adopt(node);
    }

    static bool CanCollapseLeaf(const TrieNode* node) noexcept {
      return node->IsLeaf() && (node->Size() == 1 || (node->Size() <= Policy::kLeafMaxEntries &&
                                                      node->LeafBytes() <= Policy::kLeafMaxBytes));
    }

    NodePtr WithReplacedChild(std::uint32_t slot, NodePtr replacement) const {
      const std::uint32_t bit = std::uint32_t{1} << slot;
      const std::uint32_t old_map = Bitmap();
      const std::size_t idx = detail::PopCount32(old_map & (bit - 1));
      const std::size_t old_n = detail::PopCount32(old_map);
      const NodePtr* old_children = Children();

      const bool existed = (old_map & bit) != 0;
      const bool has_rep = replacement != nullptr;
      const std::size_t next_total =
          Size() - (existed ? old_children[idx]->Size() : 0) + (has_rep ? replacement->Size() : 0);
      if (next_total > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("HashTrie size exceeds uint32_t max");
      }

      const std::size_t new_n = old_n - existed + has_rep;
      if (new_n == 0) return nullptr;
      if (new_n == 1) {
        const NodePtr& sole = has_rep ? replacement : old_children[idx == 0 ? 1 : 0];
        if (CanCollapseLeaf(sole.get())) return sole;
      }

      const std::uint32_t new_map = has_rep ? (old_map | bit) : (old_map & ~bit);
      const std::size_t bytes = sizeof(TrieNode) + new_n * sizeof(NodePtr);
      auto* node = new (Extent{bytes})
          TrieNode(static_cast<std::uint32_t>(next_total), new_map | kBranchFlag);
      NodePtr* dst = node->MutableChildren();
      for (std::size_t i = 0; i < idx; ++i) ::new (dst + i) NodePtr(old_children[i]);
      if (has_rep) ::new (dst + idx) NodePtr(std::move(replacement));
      const std::size_t from = idx + existed;
      const std::size_t to = idx + has_rep;
      for (std::size_t i = from; i < old_n; ++i) {
        ::new (dst + to + (i - from)) NodePtr(old_children[i]);
      }
      return NodePtr::Adopt(node);
    }

    template <typename Enumerate>
    static NodePtr BuildLeaf(std::size_t count, std::size_t total_bytes, Enumerate&& enumerate) {
      auto alloc = AllocateLeaf(count, total_bytes);
      std::size_t index = 0;
      enumerate([&](const EntryView& entry) { alloc.second.Write(index++, entry); });
      return std::move(alloc.first);
    }

    NodePtr SpliceLeaf(std::size_t at, bool found, const EntryView* replacement,
                       std::size_t next_count, std::size_t next_bytes) const {
      auto [owner, writer] = AllocateLeaf(next_count, next_bytes);
      LeafLayout::SpliceTail(this, Size(), LeafBytes(), writer, at, found, replacement);
      return std::move(owner);
    }

   private:
    struct Extent {
      std::size_t bytes;
    };

    static void* operator new(std::size_t, Extent extent) {
      return ::operator new(extent.bytes, std::align_val_t{alignof(TrieNode)});
    }
    static void operator delete(void* ptr, Extent) noexcept { operator delete(ptr); }

    TrieNode(std::uint32_t count, std::uint32_t meta) noexcept : count_(count), meta_(meta) {}

    static std::pair<NodePtr, typename LeafLayout::Writer> AllocateLeaf(std::size_t count,
                                                                        std::size_t total_bytes) {
      const std::size_t prefix = LeafLayout::ValidatePrefix(count, total_bytes);
      auto* node = new (Extent{total_bytes})
          TrieNode(static_cast<std::uint32_t>(count), static_cast<std::uint32_t>(total_bytes));
      auto owner = NodePtr::Adopt(node);
      return {std::move(owner), LeafLayout::InitTail(node, count, total_bytes, prefix)};
    }

    NodePtr* MutableChildren() noexcept { return const_cast<NodePtr*>(Children()); }

    std::uint32_t count_;
    std::uint32_t meta_;
  };

  static_assert(sizeof(TrieNode) == 16, "TrieNode header must stay compact (16 bytes)");

  using NodePtr = typename TrieNode::NodePtr;
  enum class Kind : std::uint8_t { kEmpty = 0, kCompact = 1, kTrie = 2 };
  enum class Op : std::uint8_t { kInsert, kUpdate, kSet };

  struct HashedEntry {
    std::uint64_t hash;
    EntryView entry;
  };

  struct HashedKey {
    std::uint64_t hash;
    std::string_view key;
  };

 public:
  AdaptiveImmutableHash() = default;
  AdaptiveImmutableHash(const AdaptiveImmutableHash& other)
      : kind_and_hash_(Kind::kEmpty, other.Hasher()) {
    InitStorage(other);
  }
  AdaptiveImmutableHash(AdaptiveImmutableHash&& other) noexcept(
      std::is_nothrow_move_constructible_v<Hash>)
      : kind_and_hash_(Kind::kEmpty, std::move(std::get<1>(other.kind_and_hash_))) {
    MoveStorageFrom(&other);
  }
  AdaptiveImmutableHash& operator=(const AdaptiveImmutableHash& other) {
    if (this == &other) return *this;
    AdaptiveImmutableHash copy(other);
    return *this = std::move(copy);
  }
  AdaptiveImmutableHash& operator=(AdaptiveImmutableHash&& other) noexcept(
      std::is_nothrow_move_assignable_v<Hash> && std::is_nothrow_move_constructible_v<Hash>) {
    if (this == &other) return *this;
    Clear();
    std::get<1>(kind_and_hash_) = std::move(std::get<1>(other.kind_and_hash_));
    MoveStorageFrom(&other);
    return *this;
  }
  ~AdaptiveImmutableHash() { Clear(); }

  static AdaptiveImmutableHash FromSortedUniqueEntries(std::vector<Entry> entries,
                                                       PackedStringLess = {}) {
    if (entries.empty()) return {};
    for (std::size_t i = 1; i < entries.size(); ++i) {
      if (!(entries[i - 1].first < entries[i].first)) {
        throw std::invalid_argument("HashTrie entries must be sorted and unique");
      }
    }
    return FromEntryViews(entries.size(),
                          [&](std::size_t i) -> EntryView { return View(entries[i]); });
  }

  template <typename EntryAt>
  static AdaptiveImmutableHash FromEntryViews(std::size_t count, EntryAt entry_at) {
    static_assert(
        std::is_same_v<std::decay_t<std::invoke_result_t<EntryAt&, std::size_t>>, EntryView>);
    AdaptiveImmutableHash empty;
    if (count == 0) return empty;
    std::size_t arena = 0;
    std::string_view previous;
    bool sorted_unique = true;
    for (std::size_t i = 0; i < count; ++i) {
      const EntryView entry = entry_at(i);
      if (i > 0 && !(previous < entry.first)) {
        sorted_unique = false;
        break;
      }
      arena = AddBytes(arena, Payload(entry));
      previous = entry.first;
    }
    if (!sorted_unique) return empty.ApplyBatch<Op::kSet>(count, entry_at);
    if (auto bytes = CompactBytes(count, arena)) {
      return AdaptiveImmutableHash(Block::Build(count, *bytes,
                                                [&](auto emit) {
                                                  for (std::size_t i = 0; i < count; ++i)
                                                    emit(entry_at(i));
                                                }),
                                   empty.Hasher());
    }
    std::vector<HashedEntry> items;
    items.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      const EntryView e = entry_at(i);
      items.push_back({empty.Hasher()(e.first), e});
    }
    std::vector<HashedEntry> scratch(count);
    return AdaptiveImmutableHash(BuildTrieFromUnique(items.data(), scratch.data(), count, 0),
                                 empty.Hasher());
  }

  bool Empty() const noexcept { return Size() == 0; }

  std::size_t Size() const noexcept {
    const Kind kind = GetKind();
    if (kind == Kind::kCompact) return storage_.block->Size();
    if (kind == Kind::kTrie) return storage_.trie->Size();
    return 0;
  }

  int Height() const noexcept {
    const Kind kind = GetKind();
    if (kind == Kind::kCompact) return 1;
    if (kind == Kind::kTrie) return NodeHeight(storage_.trie.get());
    return 0;
  }

  template <typename Lookup, typename V = Value,
            std::enable_if_t<std::is_same_v<V, PackedString>, int> = 0>
  std::optional<std::string_view> FindView(const Lookup& key) const noexcept {
    return LocateEntry(detail::HashLookupView(key), std::optional<std::string_view>{},
                       [](const auto* container, std::size_t i) -> std::optional<std::string_view> {
                         return container->EntryAt(i).second;
                       });
  }

  template <typename V = Value, std::enable_if_t<!std::is_same_v<V, PackedString>, int> = 0>
  const Value* Find(const PackedString& key) const noexcept {
    return FindAs(key.View());
  }

  template <typename Lookup, typename V = Value,
            std::enable_if_t<!std::is_same_v<V, PackedString>, int> = 0>
  const Value* FindAs(const Lookup& key) const noexcept {
    return LocateEntry(detail::HashLookupView(key), static_cast<const Value*>(nullptr),
                       [](const auto* container, std::size_t i) -> const Value* {
                         if constexpr (kScoreVal)
                           return container->ScoreAt(i);
                         else {
                           (void)container;
                           (void)i;
                           static constexpr UnitValue present{};
                           return &present;
                         }
                       });
  }

  bool Contains(const PackedString& key) const noexcept { return ContainsAs(key.View()); }

  template <typename Lookup>
  bool ContainsAs(const Lookup& key) const noexcept {
    if constexpr (kHashVal)
      return FindView(key).has_value();
    else
      return FindAs(key) != nullptr;
  }

  std::optional<AdaptiveImmutableHash> Insert(const PackedString& key, const Value& value) const {
    return Change<Op::kInsert>(key.View(), ValueView(value));
  }
  std::optional<AdaptiveImmutableHash> InsertView(std::string_view key,
                                                  const ViewValue& value) const {
    return Change<Op::kInsert>(key, value);
  }
  std::optional<AdaptiveImmutableHash> Update(const PackedString& key, const Value& value) const {
    return Change<Op::kUpdate>(key.View(), ValueView(value));
  }
  AdaptiveImmutableHash Set(const PackedString& key, const Value& value) const {
    return Change<Op::kSet>(key.View(), ValueView(value)).value();
  }
  AdaptiveImmutableHash SetView(std::string_view key, const ViewValue& value) const {
    return Change<Op::kSet>(key, value).value();
  }
  std::optional<AdaptiveImmutableHash> Erase(const PackedString& key) const {
    return ChangeErase(key.View());
  }
  std::optional<AdaptiveImmutableHash> EraseView(std::string_view key) const {
    return ChangeErase(key);
  }

  template <typename ForwardIt>
  AdaptiveImmutableHash EraseBatch(ForwardIt first, ForwardIt last) const {
    if (first == last || Empty()) return *this;
    if (std::next(first) == last) {
      return ChangeErase(detail::HashLookupView(*first)).value_or(*this);
    }
    if (GetKind() == Kind::kCompact) {
      const Block* block = storage_.block.get();
      auto next = FilterPackedEntries<BlockPtr>(
          block, block->ArenaSize(),
          [&](std::string_view key) { return block->Locate(key, PackedStringLess{}); },
          [&](auto&& mark) {
            for (; first != last; ++first) mark(detail::HashLookupView(*first));
          },
          [](std::size_t count, std::size_t arena, auto emit) {
            return Block::Build(count, *CompactBytes(count, arena), emit);
          });
      if (!next) return *this;
      return AdaptiveImmutableHash(std::move(*next), Hasher());
    }

    std::vector<HashedKey> keys;
    for (; first != last; ++first) {
      const std::string_view sv = detail::HashLookupView(*first);
      keys.push_back({Hasher()(sv), sv});
    }
    std::vector<HashedKey> scratch(keys.size());
    auto next = EraseBatchFromNode(storage_.trie, keys.data(), scratch.data(), keys.size(), 0);
    if (!next) return *this;
    if (!*next) return AdaptiveImmutableHash(BlockPtr{}, Hasher());
    return AdaptiveImmutableHash(std::move(*next), Hasher());
  }

  AdaptiveImmutableHash SetBatch(const std::vector<Entry>& entries) const {
    return ApplyBatch<Op::kSet>(entries.size(),
                                [&](std::size_t i) -> EntryView { return View(entries[i]); });
  }

  template <typename EntryAt>
  AdaptiveImmutableHash SetBatchViews(std::size_t count, EntryAt entry_at) const {
    static_assert(
        std::is_same_v<std::decay_t<std::invoke_result_t<EntryAt&, std::size_t>>, EntryView>);
    return ApplyBatch<Op::kSet>(count, entry_at);
  }

  template <typename V = Value, std::enable_if_t<std::is_same_v<V, UnitValue>, int> = 0>
  AdaptiveImmutableHash InsertBatch(const std::vector<PackedString>& members) const {
    return ApplyBatch<Op::kInsert>(members.size(), [&](std::size_t i) -> EntryView {
      return {members[i].View(), UnitValue{}};
    });
  }

  template <typename KeyAt, typename V = Value,
            std::enable_if_t<std::is_same_v<V, UnitValue>, int> = 0>
  AdaptiveImmutableHash InsertBatchViews(std::size_t count, KeyAt key_at) const {
    static_assert(
        std::is_same_v<std::decay_t<std::invoke_result_t<KeyAt&, std::size_t>>, std::string_view>);
    return ApplyBatch<Op::kInsert>(
        count, [&](std::size_t i) -> EntryView { return {key_at(i), UnitValue{}}; });
  }

  template <typename F>
  bool ForEachUntil(F&& fn) const {
    return VisitContainersUntil([&](const auto* node) {
      for (std::size_t i = 0; i < node->Size(); ++i) {
        if (!node->Visit(i, fn)) return false;
      }
      return true;
    });
  }

  template <typename F>
  bool ForEachViewUntil(F&& fn) const {
    return VisitContainersUntil([&](const auto* node) {
      for (std::size_t i = 0; i < node->Size(); ++i) {
        const auto e = node->EntryAt(i);
        if (!fn(e.first, e.second)) return false;
      }
      return true;
    });
  }

  template <typename F>
  void ForEach(F&& fn) const {
    ForEachUntil([&](const PackedString& key, const Value& value) {
      fn(key, value);
      return true;
    });
  }

  template <typename F>
  void ForEachView(F&& fn) const {
    ForEachViewUntil([&](std::string_view key, ViewValue value) {
      fn(key, value);
      return true;
    });
  }

  std::vector<Entry> ToVector() const {
    std::vector<Entry> result;
    result.reserve(Size());
    ForEachView([&](std::string_view key, ViewValue value) { result.emplace_back(key, value); });
    return result;
  }

  bool IsCompact() const noexcept { return GetKind() == Kind::kCompact; }

#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
  bool DebugIsCompactForTest() const noexcept { return GetKind() == Kind::kCompact; }
  bool DebugIsTrieForTest() const noexcept { return GetKind() == Kind::kTrie; }
  std::size_t DebugCompactBytesForTest() const noexcept {
    return GetKind() == Kind::kCompact ? storage_.block->Bytes() : 0;
  }
  struct DebugTrieStats {
    std::size_t branch_nodes = 0;
    std::size_t leaf_nodes = 0;
    std::size_t total_bytes = 0;
    int max_depth = 0;
  };
  DebugTrieStats DebugTrieStatsForTest() const noexcept {
    DebugTrieStats stats;
    if (GetKind() == Kind::kTrie) CollectTrieStats(storage_.trie.get(), 1, &stats);
    return stats;
  }
#endif

 private:
  AdaptiveImmutableHash(BlockPtr block, Hash hasher)
      : kind_and_hash_(Kind::kEmpty, std::move(hasher)) {
    if (block) {
      ::new (&storage_.block) BlockPtr(std::move(block));
      std::get<0>(kind_and_hash_) = Kind::kCompact;
    }
  }
  AdaptiveImmutableHash(NodePtr trie, Hash hasher)
      : kind_and_hash_(Kind::kEmpty, std::move(hasher)) {
    if (trie) {
      ::new (&storage_.trie) NodePtr(std::move(trie));
      std::get<0>(kind_and_hash_) = Kind::kTrie;
    }
  }

  template <typename Other>
  void InitStorage(Other&& other) noexcept {
    const Kind kind = other.GetKind();
    if (kind == Kind::kCompact) {
      ::new (&storage_.block) BlockPtr(std::forward<Other>(other).storage_.block);
    } else if (kind == Kind::kTrie) {
      ::new (&storage_.trie) NodePtr(std::forward<Other>(other).storage_.trie);
    }
    std::get<0>(kind_and_hash_) = kind;
  }

  void MoveStorageFrom(AdaptiveImmutableHash* other) noexcept {
    InitStorage(std::move(*other));
    other->Clear();
  }

  void Clear() noexcept {
    auto& kind = std::get<0>(kind_and_hash_);
    if (kind == Kind::kCompact)
      storage_.block.~BlockPtr();
    else if (kind == Kind::kTrie)
      storage_.trie.~NodePtr();
    kind = Kind::kEmpty;
  }

  Kind GetKind() const noexcept { return std::get<0>(kind_and_hash_); }
  const Hash& Hasher() const noexcept { return std::get<1>(kind_and_hash_); }

  static ViewValue ValueView(const Value& value) noexcept {
    if constexpr (kHashVal)
      return value.View();
    else
      return value;
  }
  static EntryView View(const Entry& e) noexcept { return {e.first.View(), ValueView(e.second)}; }

  static std::size_t AddBytes(std::size_t a, std::size_t b) noexcept {
    constexpr auto max = std::numeric_limits<std::size_t>::max();
    return a > max - b ? max : a + b;
  }
  static std::size_t Payload(const EntryView& e) noexcept {
    if constexpr (kHashVal) return AddBytes(e.first.size(), e.second.size());
    return e.first.size();
  }
  static std::optional<std::size_t> CompactBytes(std::size_t count, std::size_t arena) noexcept {
    if (count > Policy::kCompactMaxEntries) return std::nullopt;
    auto bytes = Block::AllocationBytes(count, arena);
    return bytes && *bytes <= Policy::kCompactMaxBytes ? bytes : std::nullopt;
  }

  static const TrieNode* LocateLeaf(const TrieNode* node, std::uint64_t hash) noexcept {
    std::size_t shift = 0;
    while (node && node->IsBranch()) {
      node = node->FindChild(static_cast<std::uint32_t>((hash >> shift) & kBranchMask));
      shift += kBranchBits;
    }
    return node;
  }

  template <typename Result, typename Extract>
  Result LocateEntry(std::string_view sv, Result miss, Extract&& extract) const noexcept {
    const Kind kind = GetKind();
    if (kind == Kind::kCompact) {
      const Block* block = storage_.block.get();
      const auto [i, found] = block->Locate(sv, PackedStringLess{});
      return found ? extract(block, i) : miss;
    }
    if (kind == Kind::kTrie) {
      const TrieNode* leaf = LocateLeaf(storage_.trie.get(), Hasher()(sv));
      if (!leaf) return miss;
      const auto [i, found] = leaf->Locate(sv);
      return found ? extract(leaf, i) : miss;
    }
    return miss;
  }

  static int NodeHeight(const TrieNode* node) noexcept {
    if (!node) return 0;
    if (node->IsLeaf()) return 1;
    int max_child = 0;
    const std::size_t n = node->ChildCount();
    const NodePtr* children = node->Children();
    for (std::size_t i = 0; i < n; ++i) {
      max_child = std::max(max_child, NodeHeight(children[i].get()));
    }
    return 1 + max_child;
  }

  template <typename F>
  static bool ForEachLeafUntil(const TrieNode* node, F&& fn) {
    if (!node) return true;
    if (node->IsLeaf()) return fn(node);
    const std::size_t n = node->ChildCount();
    const NodePtr* children = node->Children();
    for (std::size_t i = 0; i < n; ++i) {
      if (!ForEachLeafUntil(children[i].get(), fn)) return false;
    }
    return true;
  }

  template <typename Visitor>
  bool VisitContainersUntil(Visitor&& visit) const {
    const Kind kind = GetKind();
    if (kind == Kind::kCompact) return visit(storage_.block.get());
    if (kind == Kind::kTrie) return ForEachLeafUntil(storage_.trie.get(), visit);
    return true;
  }

  template <typename Ptr, typename Source, typename LocateFn, typename ForEachKey, typename BuildFn>
  static std::optional<Ptr> FilterPackedEntries(const Source* src, std::size_t arena,
                                                LocateFn&& locate, ForEachKey&& for_each_key,
                                                BuildFn&& build) {
    const std::size_t n = src->Size();
    std::vector<bool> removed(n);
    std::size_t remaining = n;
    for_each_key([&](std::string_view key) {
      if (remaining == 0) return;
      const auto [at, found] = locate(key);
      if (found && !removed[at]) {
        removed[at] = true;
        --remaining;
        arena -= Payload(src->EntryAt(at));
      }
    });
    if (remaining == n) return std::nullopt;
    if (remaining == 0) return Ptr{};
    return build(remaining, arena, [&](auto emit) {
      for (std::size_t i = 0; i < n; ++i) {
        if (!removed[i]) emit(src->EntryAt(i));
      }
    });
  }

  static bool ShouldSplitLeaf(std::size_t count, std::size_t bytes, std::size_t shift) noexcept {
    return count > 1 && shift <= kMaxShift &&
           (count > Policy::kLeafMaxEntries || bytes > Policy::kLeafMaxBytes);
  }

  template <typename HashedItem>
  static void PartitionByHash(const HashedItem* items, HashedItem* scratch, std::size_t count,
                              std::size_t shift, std::array<std::size_t, kFanout>* starts,
                              std::array<std::size_t, kFanout>* counts) noexcept {
    counts->fill(0);
    for (std::size_t i = 0; i < count; ++i) {
      ++(*counts)[(items[i].hash >> shift) & kBranchMask];
    }
    std::size_t offset = 0;
    for (std::size_t b = 0; b < kFanout; ++b) {
      (*starts)[b] = offset;
      offset += (*counts)[b];
    }
    auto cursors = *starts;
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t b = static_cast<std::size_t>((items[i].hash >> shift) & kBranchMask);
      scratch[cursors[b]++] = items[i];
    }
  }

  template <Op op, typename OldAt, typename NewAt, typename OnOld, typename OnNew>
  static void MergeSortedEntries(std::size_t old_count, OldAt&& old_at, std::size_t new_count,
                                 NewAt&& new_at, OnOld&& on_old, OnNew&& on_new) {
    std::size_t i = 0;
    for (std::size_t j = 0; j < new_count; ++j) {
      const std::string_view new_key = new_at(j).first;
      while (i < old_count && old_at(i).first < new_key) on_old(i++);
      if (i < old_count && old_at(i).first == new_key) {
        if constexpr (op == Op::kInsert)
          on_old(i++);
        else {
          ++i;
          on_new(j);
        }
      } else {
        on_new(j);
      }
    }
    while (i < old_count) on_old(i++);
  }

  // Build a subtrie from `count` sorted unique entries in `items[0..count)` using `scratch`.
  static NodePtr BuildTrieFromUnique(HashedEntry* items, HashedEntry* scratch, std::size_t count,
                                     std::size_t shift) {
    std::size_t arena = 0;
    for (std::size_t i = 0; i < count; ++i) arena = AddBytes(arena, Payload(items[i].entry));
    const auto leaf_bytes = TrieNode::LeafAllocationBytes(count, arena);
    if (!leaf_bytes && (count == 1 || shift > kMaxShift)) {
      throw std::length_error("HashTrie leaf exceeds byte limit");
    }
    if (leaf_bytes && !ShouldSplitLeaf(count, *leaf_bytes, shift)) {
      return TrieNode::BuildLeaf(count, *leaf_bytes, [&](auto emit) {
        for (std::size_t i = 0; i < count; ++i) emit(items[i].entry);
      });
    }

    std::array<std::size_t, kFanout> starts{};
    std::array<std::size_t, kFanout> counts{};
    PartitionByHash(items, scratch, count, shift, &starts, &counts);

    std::uint32_t bitmap = 0;
    std::array<NodePtr, kFanout> children;
    std::size_t child_count = 0;
    for (std::size_t b = 0; b < kFanout; ++b) {
      if (counts[b] == 0) continue;
      bitmap |= (std::uint32_t{1} << b);
      children[child_count++] = BuildTrieFromUnique(scratch + starts[b], items + starts[b],
                                                    counts[b], shift + kBranchBits);
    }
    return TrieNode::MakeBranchMoved(bitmap, count, children.data(), child_count);
  }

  template <typename Source>
  NodePtr BuildTrieWithChange(const Source* src, std::size_t at, bool found,
                              const EntryView& replacement, std::uint64_t rep_hash,
                              std::size_t next_count, std::size_t shift) const {
    const std::size_t old_count = src ? src->Size() : 0;
    std::vector<HashedEntry> items;
    items.reserve(next_count);
    for (std::size_t i = 0; i < at; ++i) {
      const EntryView e = src->EntryAt(i);
      items.push_back({Hasher()(e.first), e});
    }
    items.push_back({rep_hash, replacement});
    for (std::size_t i = at + found; i < old_count; ++i) {
      const EntryView e = src->EntryAt(i);
      items.push_back({Hasher()(e.first), e});
    }
    std::vector<HashedEntry> scratch(next_count);
    return BuildTrieFromUnique(items.data(), scratch.data(), next_count, shift);
  }

  template <Op op>
  auto WriteNode(const NodePtr& node, std::uint64_t hash, const EntryView& entry,
                 std::size_t shift) const
      -> std::conditional_t<op == Op::kSet, NodePtr, std::optional<NodePtr>> {
    if (!node) {
      if constexpr (op == Op::kUpdate) return std::nullopt;
      const auto bytes = TrieNode::LeafAllocationBytes(1, Payload(entry));
      if (!bytes) throw std::length_error("HashTrie entry exceeds leaf byte limit");
      return TrieNode::BuildLeaf(1, *bytes, [&](auto emit) { emit(entry); });
    }
    if (node->IsLeaf()) {
      const auto [at, found] = node->Locate(entry.first);
      if constexpr (op == Op::kInsert) {
        if (found) return std::nullopt;
      } else if constexpr (op == Op::kUpdate) {
        if (!found) return std::nullopt;
      }
      const std::size_t next_count = node->Size() + (found ? 0 : 1);
      std::size_t arena = node->LeafArenaSize();
      if (found) arena -= Payload(node->EntryAt(at));
      arena = AddBytes(arena, Payload(entry));
      const auto leaf_bytes = TrieNode::LeafAllocationBytes(next_count, arena);
      if (!leaf_bytes && (next_count == 1 || shift > kMaxShift)) {
        throw std::length_error("HashTrie leaf exceeds byte limit");
      }
      if (leaf_bytes && !ShouldSplitLeaf(next_count, *leaf_bytes, shift)) {
        return node->SpliceLeaf(at, found, &entry, next_count, *leaf_bytes);
      }
      return BuildTrieWithChange(node.get(), at, found, entry, hash, next_count, shift);
    }

    const std::uint32_t slot = static_cast<std::uint32_t>((hash >> shift) & kBranchMask);
    const std::uint32_t bit = std::uint32_t{1} << slot;
    const std::uint32_t map = node->Bitmap();
    const NodePtr empty;
    const NodePtr& child =
        (map & bit) != 0 ? node->Children()[detail::PopCount32(map & (bit - 1))] : empty;
    if constexpr (op == Op::kSet) {
      return node->WithReplacedChild(slot, WriteNode<op>(child, hash, entry, shift + kBranchBits));
    } else {
      auto next_child = WriteNode<op>(child, hash, entry, shift + kBranchBits);
      if (!next_child) return std::nullopt;
      return node->WithReplacedChild(slot, std::move(*next_child));
    }
  }

  std::optional<NodePtr> EraseFromNode(const NodePtr& node, std::uint64_t hash,
                                       std::string_view key, std::size_t shift) const {
    if (!node) return std::nullopt;
    if (node->IsLeaf()) {
      const auto [at, found] = node->Locate(key);
      if (!found) return std::nullopt;
      const std::size_t next_count = node->Size() - 1;
      if (next_count == 0) return NodePtr{};
      const std::size_t arena = node->LeafArenaSize() - Payload(node->EntryAt(at));
      const auto leaf_bytes = TrieNode::LeafAllocationBytes(next_count, arena);
      return node->SpliceLeaf(at, true, nullptr, next_count, leaf_bytes.value());
    }
    const std::uint32_t slot = static_cast<std::uint32_t>((hash >> shift) & kBranchMask);
    const std::uint32_t bit = std::uint32_t{1} << slot;
    const std::uint32_t map = node->Bitmap();
    if ((map & bit) == 0) return std::nullopt;
    const NodePtr& child = node->Children()[detail::PopCount32(map & (bit - 1))];
    auto next_child = EraseFromNode(child, hash, key, shift + kBranchBits);
    if (!next_child) return std::nullopt;
    return node->WithReplacedChild(slot, std::move(*next_child));
  }

  template <Op op>
  std::optional<AdaptiveImmutableHash> Change(std::string_view key, const ViewValue& value) const {
    const EntryView entry{key, value};
    if (GetKind() == Kind::kTrie) {
      const std::uint64_t hash = Hasher()(key);
      if constexpr (op == Op::kSet) {
        return AdaptiveImmutableHash(WriteNode<Op::kSet>(storage_.trie, hash, entry, 0), Hasher());
      } else {
        auto next = WriteNode<op>(storage_.trie, hash, entry, 0);
        if (!next) return std::nullopt;
        return AdaptiveImmutableHash(std::move(*next), Hasher());
      }
    }

    const Block* block = GetKind() == Kind::kCompact ? storage_.block.get() : nullptr;
    const auto [at, found] =
        block ? block->Locate(key, PackedStringLess{}) : std::pair<std::size_t, bool>{0, false};
    if ((op == Op::kInsert && found) || (op == Op::kUpdate && !found)) return std::nullopt;
    const std::size_t count = (block ? block->Size() : 0) + (found ? 0 : 1);
    std::size_t arena = block ? block->ArenaSize() : 0;
    if (found) arena -= Payload(block->EntryAt(at));
    arena = AddBytes(arena, Payload(entry));
    if (const auto bytes = CompactBytes(count, arena)) {
      if (block) {
        return AdaptiveImmutableHash(block->Splice(at, found, &entry, count, *bytes), Hasher());
      }
      return AdaptiveImmutableHash(Block::Build(1, *bytes, [&](auto emit) { emit(entry); }),
                                   Hasher());
    }
    return AdaptiveImmutableHash(
        BuildTrieWithChange(block, at, found, entry, Hasher()(key), count, 0), Hasher());
  }

  std::optional<AdaptiveImmutableHash> ChangeErase(std::string_view key) const {
    const Kind kind = GetKind();
    if (kind == Kind::kEmpty) return std::nullopt;
    if (kind == Kind::kTrie) {
      auto next = EraseFromNode(storage_.trie, Hasher()(key), key, 0);
      if (!next) return std::nullopt;
      if (!*next) return AdaptiveImmutableHash(BlockPtr{}, Hasher());
      return AdaptiveImmutableHash(std::move(*next), Hasher());
    }
    const Block* block = storage_.block.get();
    const auto [at, found] = block->Locate(key, PackedStringLess{});
    if (!found) return std::nullopt;
    const std::size_t count = block->Size() - 1;
    if (count == 0) return AdaptiveImmutableHash(BlockPtr{}, Hasher());
    const std::size_t arena = block->ArenaSize() - Payload(block->EntryAt(at));
    const auto bytes = CompactBytes(count, arena);
    return AdaptiveImmutableHash(block->Splice(at, true, nullptr, count, bytes.value()), Hasher());
  }

  template <typename HashedItem, typename Recurse>
  static std::optional<NodePtr> UpdateBranchBatch(const NodePtr& node, HashedItem* items,
                                                  HashedItem* scratch, std::size_t count,
                                                  std::size_t shift, bool insert_missing,
                                                  Recurse&& recurse) {
    std::array<std::size_t, kFanout> starts{};
    std::array<std::size_t, kFanout> counts{};
    PartitionByHash(items, scratch, count, shift, &starts, &counts);

    const std::uint32_t old_map = node->Bitmap();
    const NodePtr* old_children = node->Children();
    const NodePtr empty;
    std::uint32_t new_map = 0;
    std::array<NodePtr, kFanout> next_children;
    std::size_t child_count = 0;
    std::size_t total_size = 0;
    bool any_changed = false;
    std::size_t old_idx = 0;

    auto keep = [&](std::size_t b, NodePtr child) {
      new_map |= (std::uint32_t{1} << b);
      total_size += child->Size();
      next_children[child_count++] = std::move(child);
    };

    for (std::size_t b = 0; b < kFanout; ++b) {
      const bool had_old = (old_map & (std::uint32_t{1} << b)) != 0;
      const NodePtr& old_child = had_old ? old_children[old_idx++] : empty;
      if (counts[b] == 0) {
        if (had_old) keep(b, old_child);
        continue;
      }
      if (!had_old && !insert_missing) continue;
      auto updated = recurse(old_child, scratch + starts[b], items + starts[b], counts[b]);
      if (!updated) {
        if (had_old) keep(b, old_child);
        continue;
      }
      any_changed = true;
      if (*updated) keep(b, std::move(*updated));
    }
    if (!any_changed) return std::nullopt;
    if (child_count == 0) return NodePtr{};
    if (child_count == 1 && TrieNode::CanCollapseLeaf(next_children[0].get())) {
      return std::move(next_children[0]);
    }
    return TrieNode::MakeBranchMoved(new_map, total_size, next_children.data(), child_count);
  }

  template <Op op>
  NodePtr ApplyBatchToNode(const NodePtr& node, HashedEntry* items, HashedEntry* scratch,
                           std::size_t count, std::size_t shift) const {
    if (count == 0) return node;
    if (!node) return BuildTrieFromUnique(items, scratch, count, shift);
    if (node->IsLeaf()) {
      std::vector<HashedEntry> merged;
      merged.reserve(node->Size() + count);
      bool changed = false;
      MergeSortedEntries<op>(
          node->Size(), [&](std::size_t i) { return node->EntryAt(i); }, count,
          [&](std::size_t j) { return items[j].entry; },
          [&](std::size_t i) { merged.push_back({0, node->EntryAt(i)}); },
          [&](std::size_t j) {
            merged.push_back(items[j]);
            changed = true;
          });
      if (!changed) return node;

      std::size_t arena = 0;
      for (const auto& item : merged) arena = AddBytes(arena, Payload(item.entry));
      const auto leaf_bytes = TrieNode::LeafAllocationBytes(merged.size(), arena);
      if (!leaf_bytes && (merged.size() == 1 || shift > kMaxShift)) {
        throw std::length_error("HashTrie leaf exceeds byte limit");
      }
      if (leaf_bytes && !ShouldSplitLeaf(merged.size(), *leaf_bytes, shift)) {
        return TrieNode::BuildLeaf(merged.size(), *leaf_bytes, [&](auto emit) {
          for (const auto& item : merged) emit(item.entry);
        });
      }
      for (auto& item : merged) {
        if (item.hash == 0) item.hash = Hasher()(item.entry.first);
      }
      std::vector<HashedEntry> split_scratch(merged.size());
      return BuildTrieFromUnique(merged.data(), split_scratch.data(), merged.size(), shift);
    }

    auto updated = UpdateBranchBatch(
        node, items, scratch, count, shift, true,
        [&](const NodePtr& old_child, HashedEntry* sub_items, HashedEntry* sub_scratch,
            std::size_t sub_count) -> std::optional<NodePtr> {
          NodePtr next = ApplyBatchToNode<op>(old_child, sub_items, sub_scratch, sub_count,
                                              shift + kBranchBits);
          if (next.get() == old_child.get()) return std::nullopt;
          return next;
        });
    return updated ? std::move(*updated) : node;
  }

  std::optional<NodePtr> EraseBatchFromNode(const NodePtr& node, HashedKey* keys,
                                            HashedKey* scratch, std::size_t count,
                                            std::size_t shift) const {
    if (!node || count == 0) return std::nullopt;
    if (node->IsLeaf()) {
      return FilterPackedEntries<NodePtr>(
          node.get(), node->LeafArenaSize(),
          [&](std::string_view key) { return node->Locate(key); },
          [&](auto&& mark) {
            for (std::size_t i = 0; i < count; ++i) mark(keys[i].key);
          },
          [](std::size_t remaining, std::size_t arena, auto emit) {
            return TrieNode::BuildLeaf(remaining, *TrieNode::LeafAllocationBytes(remaining, arena),
                                       emit);
          });
    }

    return UpdateBranchBatch(node, keys, scratch, count, shift, false,
                             [&](const NodePtr& old_child, HashedKey* sub_keys,
                                 HashedKey* sub_scratch, std::size_t sub_count) {
                               return EraseBatchFromNode(old_child, sub_keys, sub_scratch,
                                                         sub_count, shift + kBranchBits);
                             });
  }

  template <Op op, typename EntryAt>
  AdaptiveImmutableHash ApplyBatch(std::size_t count, EntryAt&& entry_at) const {
    if (count == 0) return *this;
    if (count == 1) {
      const EntryView e = entry_at(0);
      auto res = Change<op>(e.first, e.second);
      return res ? std::move(*res) : *this;
    }

    std::vector<EntryView> changes;
    changes.reserve(count);
    for (std::size_t i = 0; i < count; ++i) changes.push_back(entry_at(i));

    const auto less = [](const EntryView& a, const EntryView& b) { return a.first < b.first; };
    if (!std::is_sorted(changes.begin(), changes.end(), less)) {
      std::stable_sort(changes.begin(), changes.end(), less);
    }
    // Keep the last supplied value for duplicate keys.
    std::size_t unique = 0;
    for (const EntryView& e : changes) {
      if (unique > 0 && changes[unique - 1].first == e.first) {
        changes[unique - 1].second = e.second;
      } else {
        changes[unique++] = e;
      }
    }
    changes.resize(unique);

    if (GetKind() == Kind::kTrie) {
      std::vector<HashedEntry> items;
      items.reserve(changes.size());
      for (const EntryView& e : changes) items.push_back({Hasher()(e.first), e});
      std::vector<HashedEntry> scratch(items.size());
      NodePtr next =
          ApplyBatchToNode<op>(storage_.trie, items.data(), scratch.data(), items.size(), 0);
      if (next.get() == storage_.trie.get()) return *this;
      return AdaptiveImmutableHash(std::move(next), Hasher());
    }

    const Block* old = GetKind() == Kind::kCompact ? storage_.block.get() : nullptr;
    const std::size_t old_count = old ? old->Size() : 0;
    const auto merge = [&](auto emit) {
      MergeSortedEntries<op>(
          old_count, [&](std::size_t i) { return old->EntryAt(i); }, changes.size(),
          [&](std::size_t j) { return changes[j]; }, [&](std::size_t i) { emit(old->EntryAt(i)); },
          [&](std::size_t j) { emit(changes[j]); });
    };

    std::size_t total_count = 0;
    std::size_t arena = 0;
    merge([&](const EntryView& e) {
      ++total_count;
      arena = AddBytes(arena, Payload(e));
    });
    if constexpr (op == Op::kInsert) {
      if (total_count == old_count) return *this;
    }
    if (auto bytes = CompactBytes(total_count, arena)) {
      return AdaptiveImmutableHash(Block::Build(total_count, *bytes, merge), Hasher());
    }
    std::vector<HashedEntry> items;
    items.reserve(total_count);
    merge([&](const EntryView& e) { items.push_back({Hasher()(e.first), e}); });
    std::vector<HashedEntry> scratch(total_count);
    return AdaptiveImmutableHash(BuildTrieFromUnique(items.data(), scratch.data(), total_count, 0),
                                 Hasher());
  }

#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
  static void CollectTrieStats(const TrieNode* node, int depth, DebugTrieStats* stats) noexcept {
    if (!node) return;
    stats->max_depth = std::max(stats->max_depth, depth);
    if (node->IsLeaf()) {
      ++stats->leaf_nodes;
      stats->total_bytes += node->LeafBytes();
      return;
    }
    ++stats->branch_nodes;
    stats->total_bytes += sizeof(TrieNode) + node->ChildCount() * sizeof(NodePtr);
    const std::size_t n = node->ChildCount();
    const NodePtr* children = node->Children();
    for (std::size_t i = 0; i < n; ++i) {
      CollectTrieStats(children[i].get(), depth + 1, stats);
    }
  }
#endif

  union Storage {
    Storage() noexcept {}
    ~Storage() {}
    BlockPtr block;
    NodePtr trie;
  } storage_;
  std::tuple<Kind, Hash> kind_and_hash_{Kind::kEmpty, Hash{}};
};

static_assert(sizeof(AdaptiveImmutableHash<PackedString, AtomicRefCount>) == 16,
              "AdaptiveImmutableHash handle must fit in 16 bytes");
static_assert(sizeof(AdaptiveImmutableHash<UnitValue, AtomicRefCount>) == 16,
              "AdaptiveImmutableHash set handle must fit in 16 bytes");
static_assert(sizeof(AdaptiveImmutableHash<double, AtomicRefCount>) == 16,
              "AdaptiveImmutableHash zset handle must fit in 16 bytes");

}  // namespace immutable_container

#endif  // IMMUTABLE_CONTAINER_IMMUTABLE_HASH_TRIE_H_
