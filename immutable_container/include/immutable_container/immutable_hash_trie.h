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
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
  }

  std::uint64_t operator()(std::string_view key) const noexcept {
    std::uint64_t h =
        0x9e3779b97f4a7c15ULL ^
        (static_cast<std::uint64_t>(key.size()) * 0x517cc1b727220a95ULL);
    const char* p = key.data();
    std::size_t n = key.size();
    while (n >= 8) {
      std::uint64_t word = 0;
      std::memcpy(&word, p, 8);
      h ^= Mix64(word);
      h = ((h << 27) | (h >> 37)) * 0x9e3779b97f4a7c15ULL + 0x52dce729ULL;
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
  static_assert(BranchBits >= 1 && BranchBits <= 4,
                "HashTriePolicy BranchBits must be in [1, 4]");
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
  } else if constexpr (std::is_same_v<Decayed, char*> ||
                       std::is_same_v<Decayed, const char*> ||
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

  static constexpr std::size_t kStringsPerEntry = kHashVal ? 2 : 1;
  static constexpr std::size_t kScoreBytes = kScoreVal ? sizeof(double) : 0;
  static constexpr std::size_t kLeafBytesPerEntry =
      kStringsPerEntry * sizeof(std::uint32_t) + kScoreBytes;
  static constexpr std::size_t kBranchBits = Policy::kBranchBits;
  static constexpr std::size_t kFanout = std::size_t{1} << kBranchBits;
  static constexpr std::uint32_t kBranchMask = static_cast<std::uint32_t>(kFanout - 1);
  static constexpr std::size_t kMaxShift = 64 - kBranchBits;

  using CompactOffset =
      std::conditional_t<(Policy::kCompactMaxBytes <= UINT16_MAX), std::uint16_t,
                         std::uint32_t>;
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
  class alignas(double) alignas(void*) alignas(typename RefCountPolicy::Counter)
      TrieNode final : public RefCountPolicy::Counter {
    static constexpr std::uint32_t kBranchFlag = 0x80000000U;
    static constexpr std::uint32_t kMetaMask = 0x7FFFFFFFU;

   public:
    using NodePtr = SharedPtr<const TrieNode>;

    TrieNode(const TrieNode&) = delete;
    TrieNode& operator=(const TrieNode&) = delete;

    ~TrieNode() noexcept {
      if (IsBranch()) {
        const std::size_t n = ChildCount();
        NodePtr* children = MutableChildren();
        for (std::size_t i = n; i > 0; --i) {
          children[i - 1].~NodePtr();
        }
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
    std::size_t LeafArenaSize() const noexcept { return LeafBytes() - LeafArenaStart(); }

    const NodePtr* Children() const noexcept {
      return Region<NodePtr>(sizeof(TrieNode));
    }

    const TrieNode* FindChild(std::uint32_t slot) const noexcept {
      const std::uint32_t bit = std::uint32_t{1} << slot;
      const std::uint32_t map = Bitmap();
      if ((map & bit) == 0) return nullptr;
      return Children()[detail::PopCount32(map & (bit - 1))].get();
    }

    std::string_view KeyAt(std::size_t i) const noexcept {
      return StringAt(i * kStringsPerEntry);
    }

    template <typename V = Value,
              std::enable_if_t<std::is_same_v<V, Value> && std::is_same_v<V, double>, int> = 0>
    const double* ScoreAt(std::size_t i) const noexcept {
      return Region<double>(sizeof(TrieNode)) + i;
    }

    EntryView EntryAt(std::size_t i) const noexcept {
      if constexpr (kHashVal) {
        return {KeyAt(i), StringAt(i * kStringsPerEntry + 1)};
      } else if constexpr (kScoreVal) {
        return {KeyAt(i), *ScoreAt(i)};
      } else {
        return {KeyAt(i), UnitValue{}};
      }
    }

    std::pair<std::size_t, bool> Locate(std::string_view key) const noexcept {
      std::size_t first = 0;
      std::size_t last = Size();
      if (last <= 8) {
        while (first < last && KeyAt(first) < key) ++first;
      } else {
        while (first < last) {
          const std::size_t mid = first + (last - first) / 2;
          if (KeyAt(mid) < key) first = mid + 1;
          else last = mid;
        }
      }
      if (first == Size()) return {first, false};
      return {first, !(key < KeyAt(first))};
    }

    static std::optional<std::size_t> LeafAllocationBytes(std::size_t count,
                                                          std::size_t arena_size) noexcept {
      constexpr std::size_t limit = kMetaMask;
      constexpr std::size_t base = sizeof(TrieNode) + sizeof(std::uint32_t);
      if (arena_size > limit - base ||
          count > (limit - base - arena_size) / kLeafBytesPerEntry) {
        return std::nullopt;
      }
      return base + count * kLeafBytesPerEntry + arena_size;
    }

    static NodePtr MakeBranchMoved(std::uint32_t bitmap, std::size_t total_size,
                                   NodePtr* children, std::size_t child_count) {
      if (total_size > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("HashTrie size exceeds uint32_t max");
      }
      const std::size_t bytes = sizeof(TrieNode) + child_count * sizeof(NodePtr);
      auto* node = new (Extent{bytes}) TrieNode(
          static_cast<std::uint32_t>(total_size), bitmap | kBranchFlag);
      NodePtr* dst = node->MutableChildren();
      for (std::size_t i = 0; i < child_count; ++i) {
        ::new (dst + i) NodePtr(std::move(children[i]));
      }
      return NodePtr::Adopt(node);
    }

    static bool CanCollapseLeaf(const TrieNode* node) noexcept {
      return node->IsLeaf() &&
             (node->Size() == 1 ||
              (node->Size() <= Policy::kLeafMaxEntries &&
               node->LeafBytes() <= Policy::kLeafMaxBytes));
    }

    NodePtr WithReplacedChild(std::uint32_t slot, NodePtr replacement) const {
      const std::uint32_t bit = std::uint32_t{1} << slot;
      const std::uint32_t old_map = Bitmap();
      const std::size_t idx = detail::PopCount32(old_map & (bit - 1));
      const std::size_t old_n = detail::PopCount32(old_map);
      const NodePtr* old_children = Children();

      const bool existed = (old_map & bit) != 0;
      const std::size_t old_child_size = existed ? old_children[idx]->Size() : 0;
      const std::size_t new_child_size = replacement ? replacement->Size() : 0;
      const std::size_t next_total = Size() - old_child_size + new_child_size;
      if (next_total > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("HashTrie size exceeds uint32_t max");
      }

      if (existed && replacement) {
        if (old_n == 1 && CanCollapseLeaf(replacement.get())) return replacement;
        const std::size_t bytes = sizeof(TrieNode) + old_n * sizeof(NodePtr);
        auto* node = new (Extent{bytes}) TrieNode(
            static_cast<std::uint32_t>(next_total), old_map | kBranchFlag);
        NodePtr* dst = node->MutableChildren();
        for (std::size_t i = 0; i < idx; ++i) ::new (dst + i) NodePtr(old_children[i]);
        ::new (dst + idx) NodePtr(std::move(replacement));
        for (std::size_t i = idx + 1; i < old_n; ++i) {
          ::new (dst + i) NodePtr(old_children[i]);
        }
        return NodePtr::Adopt(node);
      }
      if (!existed && replacement) {
        const std::uint32_t new_map = old_map | bit;
        const std::size_t new_n = old_n + 1;
        const std::size_t bytes = sizeof(TrieNode) + new_n * sizeof(NodePtr);
        auto* node = new (Extent{bytes}) TrieNode(
            static_cast<std::uint32_t>(next_total), new_map | kBranchFlag);
        NodePtr* dst = node->MutableChildren();
        for (std::size_t i = 0; i < idx; ++i) ::new (dst + i) NodePtr(old_children[i]);
        ::new (dst + idx) NodePtr(std::move(replacement));
        for (std::size_t i = idx; i < old_n; ++i) {
          ::new (dst + i + 1) NodePtr(old_children[i]);
        }
        return NodePtr::Adopt(node);
      }
      // Removing an existing child.
      const std::size_t new_n = old_n - 1;
      if (new_n == 0) return nullptr;
      if (new_n == 1) {
        const NodePtr& sole = old_children[idx == 0 ? 1 : 0];
        if (CanCollapseLeaf(sole.get())) return sole;
      }
      const std::uint32_t new_map = old_map & ~bit;
      const std::size_t bytes = sizeof(TrieNode) + new_n * sizeof(NodePtr);
      auto* node = new (Extent{bytes}) TrieNode(
          static_cast<std::uint32_t>(next_total), new_map | kBranchFlag);
      NodePtr* dst = node->MutableChildren();
      for (std::size_t i = 0; i < idx; ++i) ::new (dst + i) NodePtr(old_children[i]);
      for (std::size_t i = idx + 1; i < old_n; ++i) {
        ::new (dst + i - 1) NodePtr(old_children[i]);
      }
      return NodePtr::Adopt(node);
    }

    template <typename Enumerate>
    static NodePtr BuildLeaf(std::size_t count, std::size_t total_bytes,
                             Enumerate&& enumerate) {
      auto dest = AllocateLeaf(count, total_bytes);
      std::size_t index = 0;
      enumerate([&](const EntryView& entry) { dest.Write(index++, entry); });
      return std::move(dest.owner);
    }

    NodePtr SpliceLeaf(std::size_t at, bool found, const EntryView* replacement,
                       std::size_t next_count, std::size_t next_bytes) const {
      auto dest = AllocateLeaf(next_count, next_bytes);
      const std::uint32_t* offsets = Region<std::uint32_t>(LeafOffsetsStart());
      const char* arena = Region<char>(LeafArenaStart());
      const std::size_t first_slot = at * kStringsPerEntry;
      const std::size_t prefix_bytes = offsets[first_slot];
      std::memcpy(dest.arena, arena, prefix_bytes);
      std::memcpy(dest.offsets, offsets, (first_slot + 1) * sizeof(std::uint32_t));
      if (replacement) dest.Write(at, *replacement);

      const std::size_t from = at + found;
      const std::size_t to = at + (replacement != nullptr);
      const std::uint32_t* old_tail = offsets + from * kStringsPerEntry;
      std::uint32_t* new_tail = dest.offsets + to * kStringsPerEntry;
      const std::size_t old_start = old_tail[0];
      const std::size_t new_start = new_tail[0];
      const std::size_t tail_bytes = LeafArenaSize() - old_start;
      std::memcpy(dest.arena + new_start, arena + old_start, tail_bytes);
      const std::size_t tail_entries = Size() - from;
      const std::size_t tail_slots = tail_entries * kStringsPerEntry;
      if (new_start == old_start) {
        std::memcpy(new_tail + 1, old_tail + 1, tail_slots * sizeof(std::uint32_t));
      } else {
        for (std::size_t i = 1; i <= tail_slots; ++i) {
          new_tail[i] = static_cast<std::uint32_t>(new_start + (old_tail[i] - old_start));
        }
      }
      if constexpr (kScoreVal) {
        const double* scores = Region<double>(sizeof(TrieNode));
        std::memcpy(dest.scores, scores, at * sizeof(double));
        std::memcpy(dest.scores + to, scores + from, tail_entries * sizeof(double));
      }
      return std::move(dest.owner);
    }

   private:
    struct Extent {
      std::size_t bytes;
    };

    static void* operator new(std::size_t, Extent extent) {
      return ::operator new(extent.bytes, std::align_val_t{alignof(TrieNode)});
    }
    static void operator delete(void* ptr, Extent) noexcept { operator delete(ptr); }

    TrieNode(std::uint32_t count, std::uint32_t meta) noexcept
        : count_(count), meta_(meta) {}

    struct LeafDest {
      NodePtr owner;
      std::uint32_t* offsets;
      char* arena;
      double* scores;

      void Write(std::size_t index, const EntryView& entry) noexcept {
        std::size_t slot = index * kStringsPerEntry;
        std::size_t pos = offsets[slot];
        auto append = [&](std::string_view text) noexcept {
          if (!text.empty()) {
            std::memcpy(arena + pos, text.data(), text.size());
            pos += text.size();
          }
          offsets[++slot] = static_cast<std::uint32_t>(pos);
        };
        append(entry.first);
        if constexpr (kHashVal) append(entry.second);
        if constexpr (kScoreVal) scores[index] = entry.second;
      }
    };

    static LeafDest AllocateLeaf(std::size_t count, std::size_t total_bytes) {
      const auto prefix = LeafAllocationBytes(count, 0);
      if (!prefix || total_bytes < *prefix || total_bytes > kMetaMask) {
        throw std::length_error("HashTrie leaf layout exceeds limits");
      }
      auto* node = new (Extent{total_bytes})
          TrieNode(static_cast<std::uint32_t>(count), static_cast<std::uint32_t>(total_bytes));
      auto owner = NodePtr::Adopt(node);
      double* scores = nullptr;
      if constexpr (kScoreVal) {
        scores = node->template StartArray<double>(sizeof(TrieNode), count);
      }
      auto* offsets = node->template StartArray<std::uint32_t>(
          node->LeafOffsetsStart(), count * kStringsPerEntry + 1);
      char* arena = node->template StartArray<char>(*prefix, total_bytes - *prefix);
      offsets[0] = 0;
      return {std::move(owner), offsets, arena, scores};
    }

    std::size_t LeafOffsetsStart() const noexcept {
      return sizeof(TrieNode) + Size() * kScoreBytes;
    }
    std::size_t LeafArenaStart() const noexcept {
      return sizeof(TrieNode) + sizeof(std::uint32_t) + Size() * kLeafBytesPerEntry;
    }

    template <typename T>
    const T* Region(std::size_t offset) const noexcept {
      return reinterpret_cast<const T*>(reinterpret_cast<std::uintptr_t>(this) + offset);
    }

    template <typename T>
    T* StartArray(std::size_t offset, std::size_t count) noexcept {
      return ::new (const_cast<T*>(Region<T>(offset))) T[count];
    }

    NodePtr* MutableChildren() noexcept {
      return const_cast<NodePtr*>(Children());
    }

    std::string_view StringAt(std::size_t slot) const noexcept {
      const std::uint32_t* offsets = Region<std::uint32_t>(LeafOffsetsStart());
      return {Region<char>(LeafArenaStart()) + offsets[slot],
              static_cast<std::size_t>(offsets[slot + 1] - offsets[slot])};
    }

    std::uint32_t count_;
    std::uint32_t meta_;
  };

  static_assert(sizeof(TrieNode) == 16, "TrieNode header must stay compact (16 bytes)");

  using NodePtr = typename TrieNode::NodePtr;
  enum class Kind : std::uint8_t { kEmpty = 0, kCompact = 1, kTrie = 2 };
  enum class Op { kInsert, kUpdate, kSet, kErase };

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
    InitStorage(std::move(other));
    other.Clear();
  }
  AdaptiveImmutableHash& operator=(const AdaptiveImmutableHash& other) {
    if (this == &other) return *this;
    AdaptiveImmutableHash copy(other);
    Clear();
    std::get<1>(kind_and_hash_) = copy.Hasher();
    InitStorage(std::move(copy));
    return *this;
  }
  AdaptiveImmutableHash& operator=(AdaptiveImmutableHash&& other) noexcept(
      std::is_nothrow_move_assignable_v<Hash> &&
      std::is_nothrow_move_constructible_v<Hash>) {
    if (this == &other) return *this;
    Clear();
    std::get<1>(kind_and_hash_) = std::move(std::get<1>(other.kind_and_hash_));
    InitStorage(std::move(other));
    other.Clear();
    return *this;
  }
  ~AdaptiveImmutableHash() { Clear(); }

  static AdaptiveImmutableHash FromSortedUniqueEntries(std::vector<Entry> entries,
                                                       PackedStringLess = {}) {
    AdaptiveImmutableHash empty;
    if (entries.empty()) return empty;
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
    static_assert(std::is_same_v<std::decay_t<std::invoke_result_t<EntryAt&, std::size_t>>,
                                 EntryView>);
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
    if (!sorted_unique) {
      return empty.ApplyBatch<Op::kSet>(count, entry_at);
    }
    if (auto bytes = CompactBytes(count, arena)) {
      auto block = Block::Build(count, *bytes, [&](auto emit) {
        for (std::size_t i = 0; i < count; ++i) emit(entry_at(i));
      });
      return AdaptiveImmutableHash(std::move(block), empty.Hasher());
    }
    std::vector<HashedEntry> items;
    items.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      const EntryView e = entry_at(i);
      items.push_back({empty.Hasher()(e.first), e});
    }
    std::vector<HashedEntry> scratch(count);
    return AdaptiveImmutableHash(
        BuildTrieFromUnique(items.data(), scratch.data(), count, 0, true), empty.Hasher());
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
    const std::string_view sv = detail::HashLookupView(key);
    const Kind kind = GetKind();
    if (kind == Kind::kCompact) {
      const Block* block = storage_.block.get();
      const auto [i, found] = block->Locate(sv, PackedStringLess{});
      if (found) return block->EntryAt(i).second;
      return std::nullopt;
    }
    if (kind == Kind::kTrie) {
      const TrieNode* leaf = LocateLeaf(storage_.trie.get(), Hasher()(sv));
      if (!leaf) return std::nullopt;
      const auto [i, found] = leaf->Locate(sv);
      if (found) return leaf->EntryAt(i).second;
    }
    return std::nullopt;
  }

  template <typename V = Value, std::enable_if_t<!std::is_same_v<V, PackedString>, int> = 0>
  const Value* Find(const PackedString& key) const noexcept {
    return FindAs(key.View());
  }

  template <typename Lookup, typename V = Value,
            std::enable_if_t<!std::is_same_v<V, PackedString>, int> = 0>
  const Value* FindAs(const Lookup& key) const noexcept {
    const std::string_view sv = detail::HashLookupView(key);
    const Kind kind = GetKind();
    if (kind == Kind::kCompact) {
      const Block* block = storage_.block.get();
      const auto [i, found] = block->Locate(sv, PackedStringLess{});
      if (!found) return nullptr;
      if constexpr (kScoreVal) return block->ScoreAt(i);
      else {
        static constexpr UnitValue present{};
        return &present;
      }
    }
    if (kind == Kind::kTrie) {
      const TrieNode* leaf = LocateLeaf(storage_.trie.get(), Hasher()(sv));
      if (!leaf) return nullptr;
      const auto [i, found] = leaf->Locate(sv);
      if (!found) return nullptr;
      if constexpr (kScoreVal) return leaf->ScoreAt(i);
      else {
        static constexpr UnitValue present{};
        return &present;
      }
    }
    return nullptr;
  }

  bool Contains(const PackedString& key) const noexcept { return ContainsAs(key.View()); }

  template <typename Lookup>
  bool ContainsAs(const Lookup& key) const noexcept {
    if constexpr (kHashVal) return FindView(key).has_value();
    else return FindAs(key) != nullptr;
  }

  std::optional<AdaptiveImmutableHash> Insert(const PackedString& key,
                                              const Value& value) const {
    return Change<Op::kInsert>(key.View(), ValueView(value));
  }
  std::optional<AdaptiveImmutableHash> InsertView(std::string_view key,
                                                  const ViewValue& value) const {
    return Change<Op::kInsert>(key, value);
  }
  std::optional<AdaptiveImmutableHash> Update(const PackedString& key,
                                              const Value& value) const {
    return Change<Op::kUpdate>(key.View(), ValueView(value));
  }
  AdaptiveImmutableHash Set(const PackedString& key, const Value& value) const {
    return *Change<Op::kSet>(key.View(), ValueView(value));
  }
  AdaptiveImmutableHash SetView(std::string_view key, const ViewValue& value) const {
    return *Change<Op::kSet>(key, value);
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
      std::vector<bool> removed(block->Size());
      std::size_t count = block->Size();
      std::size_t arena = block->ArenaSize();
      for (; first != last; ++first) {
        const auto [index, found] =
            block->Locate(detail::HashLookupView(*first), PackedStringLess{});
        if (found && !removed[index]) {
          removed[index] = true;
          if (--count == 0) return AdaptiveImmutableHash(BlockPtr{}, Hasher());
          arena -= Payload(block->EntryAt(index));
        }
      }
      if (count == block->Size()) return *this;
      auto bytes = CompactBytes(count, arena);
      auto next = Block::Build(count, *bytes, [&](auto emit) {
        for (std::size_t i = 0; i < block->Size(); ++i) {
          if (!removed[i]) emit(block->EntryAt(i));
        }
      });
      return AdaptiveImmutableHash(std::move(next), Hasher());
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
    static_assert(std::is_same_v<std::decay_t<std::invoke_result_t<EntryAt&, std::size_t>>,
                                 EntryView>);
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
    static_assert(std::is_same_v<std::decay_t<std::invoke_result_t<KeyAt&, std::size_t>>,
                                 std::string_view>);
    return ApplyBatch<Op::kInsert>(count, [&](std::size_t i) -> EntryView {
      return {key_at(i), UnitValue{}};
    });
  }

  template <typename F>
  bool ForEachUntil(F&& fn) const {
    const Kind kind = GetKind();
    if (kind == Kind::kCompact) {
      const Block* block = storage_.block.get();
      for (std::size_t i = 0; i < block->Size(); ++i) {
        if (!block->Visit(i, fn)) return false;
      }
      return true;
    }
    if (kind == Kind::kTrie) {
      return ForEachNodeUntil(storage_.trie.get(), [&](const EntryView& e) {
        const PackedString key(e.first);
        if constexpr (kHashVal) {
          const PackedString val(e.second);
          return fn(key, val);
        } else {
          return fn(key, e.second);
        }
      });
    }
    return true;
  }

  template <typename F>
  bool ForEachViewUntil(F&& fn) const {
    const Kind kind = GetKind();
    if (kind == Kind::kCompact) {
      const Block* block = storage_.block.get();
      for (std::size_t i = 0; i < block->Size(); ++i) {
        const auto e = block->EntryAt(i);
        if (!fn(e.first, e.second)) return false;
      }
      return true;
    }
    if (kind == Kind::kTrie) {
      return ForEachNodeUntil(storage_.trie.get(), [&](const EntryView& e) {
        return fn(e.first, e.second);
      });
    }
    return true;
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
    ForEachView([&](std::string_view key, ViewValue value) {
      result.emplace_back(key, value);
    });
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
  AdaptiveImmutableHash(BlockPtr block, Hash hasher) : kind_and_hash_(Kind::kEmpty, std::move(hasher)) {
    if (block) {
      ::new (&storage_.block) BlockPtr(std::move(block));
      std::get<0>(kind_and_hash_) = Kind::kCompact;
    }
  }
  AdaptiveImmutableHash(NodePtr trie, Hash hasher) : kind_and_hash_(Kind::kEmpty, std::move(hasher)) {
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

  void Clear() noexcept {
    auto& kind = std::get<0>(kind_and_hash_);
    if (kind == Kind::kCompact) storage_.block.~BlockPtr();
    else if (kind == Kind::kTrie) storage_.trie.~NodePtr();
    kind = Kind::kEmpty;
  }

  Kind GetKind() const noexcept { return std::get<0>(kind_and_hash_); }
  const Hash& Hasher() const noexcept { return std::get<1>(kind_and_hash_); }

  static ViewValue ValueView(const Value& value) noexcept {
    if constexpr (kHashVal) return value.View();
    else return value;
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
      const std::uint32_t slot = static_cast<std::uint32_t>((hash >> shift) & kBranchMask);
      node = node->FindChild(slot);
      shift += kBranchBits;
    }
    return node;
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
  static bool ForEachNodeUntil(const TrieNode* node, F&& fn) {
    if (!node) return true;
    if (node->IsLeaf()) {
      for (std::size_t i = 0; i < node->Size(); ++i) {
        if (!fn(node->EntryAt(i))) return false;
      }
      return true;
    }
    const std::size_t n = node->ChildCount();
    const NodePtr* children = node->Children();
    for (std::size_t i = 0; i < n; ++i) {
      if (!ForEachNodeUntil(children[i].get(), fn)) return false;
    }
    return true;
  }

  static bool ShouldSplitLeaf(std::size_t count, std::size_t bytes, std::size_t shift) noexcept {
    return count > 1 && shift <= kMaxShift &&
           (count > Policy::kLeafMaxEntries || bytes > Policy::kLeafMaxBytes);
  }

  template <typename HashedItem>
  static void PartitionByHash(const HashedItem* items, HashedItem* scratch,
                              std::size_t count, std::size_t shift,
                              std::array<std::size_t, kFanout>* starts,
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

  // Build a subtrie from `count` unique entries in `items[0..count)` using `scratch[0..count)`.
  // If `already_sorted` is true, entries within each bucket preserve sorted key order.
  static NodePtr BuildTrieFromUnique(HashedEntry* items, HashedEntry* scratch,
                                     std::size_t count, std::size_t shift,
                                     bool already_sorted) {
    std::size_t arena = 0;
    for (std::size_t i = 0; i < count; ++i) arena = AddBytes(arena, Payload(items[i].entry));
    const auto leaf_bytes = TrieNode::LeafAllocationBytes(count, arena);
    if (!leaf_bytes && count == 1) {
      throw std::length_error("HashTrie entry exceeds leaf byte limit");
    }
    if (leaf_bytes && !ShouldSplitLeaf(count, *leaf_bytes, shift)) {
      if (!already_sorted && count > 1) {
        std::sort(items, items + count, [](const HashedEntry& a, const HashedEntry& b) {
          return a.entry.first < b.entry.first;
        });
      }
      return TrieNode::BuildLeaf(count, *leaf_bytes, [&](auto emit) {
        for (std::size_t i = 0; i < count; ++i) emit(items[i].entry);
      });
    }
    if (shift > kMaxShift) {
      if (!leaf_bytes) throw std::length_error("HashTrie collision leaf exceeds limits");
      if (!already_sorted && count > 1) {
        std::sort(items, items + count, [](const HashedEntry& a, const HashedEntry& b) {
          return a.entry.first < b.entry.first;
        });
      }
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
      children[child_count++] = BuildTrieFromUnique(
          scratch + starts[b], items + starts[b], counts[b], shift + kBranchBits,
          already_sorted);
    }
    return TrieNode::MakeBranchMoved(bitmap, count, children.data(), child_count);
  }

  NodePtr SplitLeafWithChange(const TrieNode* leaf, std::size_t at, bool found,
                              const EntryView& replacement, std::uint64_t rep_hash,
                              std::size_t next_count, std::size_t shift) const {
    std::vector<HashedEntry> items;
    items.reserve(next_count);
    for (std::size_t i = 0; i < at; ++i) {
      const EntryView e = leaf->EntryAt(i);
      items.push_back({Hasher()(e.first), e});
    }
    items.push_back({rep_hash, replacement});
    for (std::size_t i = at + found; i < leaf->Size(); ++i) {
      const EntryView e = leaf->EntryAt(i);
      items.push_back({Hasher()(e.first), e});
    }
    std::vector<HashedEntry> scratch(next_count);
    return BuildTrieFromUnique(items.data(), scratch.data(), next_count, shift, true);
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
      const std::size_t old_count = node->Size();
      const std::size_t next_count = old_count + (found ? 0 : 1);
      std::size_t arena = node->LeafArenaSize();
      if (found) arena -= Payload(node->EntryAt(at));
      arena = AddBytes(arena, Payload(entry));
      const auto leaf_bytes = TrieNode::LeafAllocationBytes(next_count, arena);
      if (leaf_bytes && !ShouldSplitLeaf(next_count, *leaf_bytes, shift)) {
        return node->SpliceLeaf(at, found, &entry, next_count, *leaf_bytes);
      }
      if (shift > kMaxShift) {
        if (!leaf_bytes) throw std::length_error("HashTrie leaf exceeds byte limit");
        return node->SpliceLeaf(at, found, &entry, next_count, *leaf_bytes);
      }
      return SplitLeafWithChange(node.get(), at, found, entry, hash, next_count, shift);
    }

    const std::uint32_t slot = static_cast<std::uint32_t>((hash >> shift) & kBranchMask);
    const std::uint32_t bit = std::uint32_t{1} << slot;
    const std::uint32_t map = node->Bitmap();
    const bool present = (map & bit) != 0;
    const NodePtr& child =
        present ? node->Children()[detail::PopCount32(map & (bit - 1))] : EmptyNode();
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
      return node->SpliceLeaf(at, true, nullptr, next_count, *leaf_bytes);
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
  std::optional<AdaptiveImmutableHash> Change(std::string_view key,
                                              const ViewValue& value) const {
    const EntryView entry{key, value};
    if (GetKind() == Kind::kTrie) {
      const std::uint64_t hash = Hasher()(key);
      if constexpr (op == Op::kSet) {
        return AdaptiveImmutableHash(WriteNode<Op::kSet>(storage_.trie, hash, entry, 0),
                                     Hasher());
      } else {
        auto next = WriteNode<op>(storage_.trie, hash, entry, 0);
        if (!next) return std::nullopt;
        return AdaptiveImmutableHash(std::move(*next), Hasher());
      }
    }

    const Block* block = GetKind() == Kind::kCompact ? storage_.block.get() : nullptr;
    const auto [at, found] =
        block ? block->Locate(key, PackedStringLess{}) : std::pair<std::size_t, bool>{0, false};
    if ((op == Op::kInsert && found) || (op == Op::kUpdate && !found)) {
      return std::nullopt;
    }
    const std::size_t old_count = block ? block->Size() : 0;
    const std::size_t count = old_count + (found ? 0 : 1);
    std::size_t arena = block ? block->ArenaSize() : 0;
    if (found) arena -= Payload(block->EntryAt(at));
    arena = AddBytes(arena, Payload(entry));
    const auto bytes = CompactBytes(count, arena);
    if (bytes) {
      if (block) {
        return AdaptiveImmutableHash(
            block->Splice(at, found, &entry, count, *bytes), Hasher());
      }
      return AdaptiveImmutableHash(
          Block::Build(1, *bytes, [&](auto emit) { emit(entry); }), Hasher());
    }

    // Promote from CompactBlock (or empty) to Hash-Trie.
    std::vector<HashedEntry> items;
    items.reserve(count);
    for (std::size_t i = 0; i < at; ++i) {
      const EntryView e = block->EntryAt(i);
      items.push_back({Hasher()(e.first), e});
    }
    items.push_back({Hasher()(entry.first), entry});
    for (std::size_t i = at + found; i < old_count; ++i) {
      const EntryView e = block->EntryAt(i);
      items.push_back({Hasher()(e.first), e});
    }
    std::vector<HashedEntry> scratch(count);
    return AdaptiveImmutableHash(
        BuildTrieFromUnique(items.data(), scratch.data(), count, 0, true), Hasher());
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
    return AdaptiveImmutableHash(block->Splice(at, true, nullptr, count, *bytes), Hasher());
  }

  template <Op op>
  NodePtr ApplyBatchToNode(const NodePtr& node, HashedEntry* items, HashedEntry* scratch,
                           std::size_t count, std::size_t shift) const {
    if (count == 0) return node;
    if (!node) {
      return BuildTrieFromUnique(items, scratch, count, shift, false);
    }
    if (node->IsLeaf()) {
      if (count > 1) {
        std::sort(items, items + count, [](const HashedEntry& a, const HashedEntry& b) {
          return a.entry.first < b.entry.first;
        });
      }
      std::vector<HashedEntry> merged;
      merged.reserve(node->Size() + count);
      std::size_t i = 0;
      std::size_t j = 0;
      bool changed = false;
      while (i < node->Size() && j < count) {
        const EntryView old_e = node->EntryAt(i);
        const HashedEntry& new_e = items[j];
        if (old_e.first < new_e.entry.first) {
          merged.push_back({0, old_e});
          ++i;
        } else if (new_e.entry.first < old_e.first) {
          merged.push_back(new_e);
          changed = true;
          ++j;
        } else {
          if constexpr (op == Op::kInsert) {
            merged.push_back({0, old_e});
          } else {
            merged.push_back(new_e);
            changed = true;
          }
          ++i;
          ++j;
        }
      }
      while (i < node->Size()) merged.push_back({0, node->EntryAt(i++)});
      while (j < count) {
        merged.push_back(items[j++]);
        changed = true;
      }
      if (!changed) return node;

      std::size_t arena = 0;
      for (const auto& item : merged) arena = AddBytes(arena, Payload(item.entry));
      const auto leaf_bytes = TrieNode::LeafAllocationBytes(merged.size(), arena);
      if (leaf_bytes && !ShouldSplitLeaf(merged.size(), *leaf_bytes, shift)) {
        return TrieNode::BuildLeaf(merged.size(), *leaf_bytes, [&](auto emit) {
          for (const auto& item : merged) emit(item.entry);
        });
      }
      if (shift > kMaxShift) {
        if (!leaf_bytes) throw std::length_error("HashTrie leaf exceeds byte limit");
        return TrieNode::BuildLeaf(merged.size(), *leaf_bytes, [&](auto emit) {
          for (const auto& item : merged) emit(item.entry);
        });
      }
      for (auto& item : merged) {
        if (item.hash == 0) item.hash = Hasher()(item.entry.first);
      }
      std::vector<HashedEntry> split_scratch(merged.size());
      return BuildTrieFromUnique(merged.data(), split_scratch.data(), merged.size(), shift, true);
    }

    // Branch node: partition incoming batch by current hash bits and update touched slots once.
    std::array<std::size_t, kFanout> starts{};
    std::array<std::size_t, kFanout> counts{};
    PartitionByHash(items, scratch, count, shift, &starts, &counts);

    const std::uint32_t old_map = node->Bitmap();
    const NodePtr* old_children = node->Children();
    std::uint32_t new_map = 0;
    std::array<NodePtr, kFanout> next_children;
    std::size_t child_count = 0;
    std::size_t total_size = 0;
    bool any_changed = false;
    std::size_t old_idx = 0;

    for (std::size_t b = 0; b < kFanout; ++b) {
      const bool had_old = (old_map & (std::uint32_t{1} << b)) != 0;
      const NodePtr& old_child = had_old ? old_children[old_idx++] : EmptyNode();
      if (counts[b] == 0) {
        if (had_old) {
          new_map |= (std::uint32_t{1} << b);
          total_size += old_child->Size();
          next_children[child_count++] = old_child;
        }
        continue;
      }
      NodePtr updated = ApplyBatchToNode<op>(
          old_child, scratch + starts[b], items + starts[b], counts[b], shift + kBranchBits);
      if (updated.get() != old_child.get()) any_changed = true;
      if (updated) {
        new_map |= (std::uint32_t{1} << b);
        total_size += updated->Size();
        next_children[child_count++] = std::move(updated);
      }
    }
    if (!any_changed) return node;
    return TrieNode::MakeBranchMoved(new_map, total_size, next_children.data(), child_count);
  }

  std::optional<NodePtr> EraseBatchFromNode(const NodePtr& node, HashedKey* keys,
                                            HashedKey* scratch, std::size_t count,
                                            std::size_t shift) const {
    if (!node || count == 0) return std::nullopt;
    if (node->IsLeaf()) {
      std::vector<bool> removed(node->Size());
      std::size_t remaining = node->Size();
      std::size_t arena = node->LeafArenaSize();
      for (std::size_t i = 0; i < count; ++i) {
        const auto [at, found] = node->Locate(keys[i].key);
        if (found && !removed[at]) {
          removed[at] = true;
          if (--remaining == 0) return NodePtr{};
          arena -= Payload(node->EntryAt(at));
        }
      }
      if (remaining == node->Size()) return std::nullopt;
      const auto leaf_bytes = TrieNode::LeafAllocationBytes(remaining, arena);
      return TrieNode::BuildLeaf(remaining, *leaf_bytes, [&](auto emit) {
        for (std::size_t i = 0; i < node->Size(); ++i) {
          if (!removed[i]) emit(node->EntryAt(i));
        }
      });
    }

    std::array<std::size_t, kFanout> starts{};
    std::array<std::size_t, kFanout> counts{};
    PartitionByHash(keys, scratch, count, shift, &starts, &counts);

    const std::uint32_t old_map = node->Bitmap();
    const NodePtr* old_children = node->Children();
    std::uint32_t new_map = 0;
    std::array<NodePtr, kFanout> next_children;
    std::size_t child_count = 0;
    std::size_t total_size = 0;
    bool any_changed = false;
    std::size_t old_idx = 0;

    for (std::size_t b = 0; b < kFanout; ++b) {
      const bool had_old = (old_map & (std::uint32_t{1} << b)) != 0;
      if (!had_old) continue;
      const NodePtr& old_child = old_children[old_idx++];
      if (counts[b] == 0) {
        new_map |= (std::uint32_t{1} << b);
        total_size += old_child->Size();
        next_children[child_count++] = old_child;
        continue;
      }
      auto updated = EraseBatchFromNode(
          old_child, scratch + starts[b], keys + starts[b], counts[b], shift + kBranchBits);
      if (!updated) {
        new_map |= (std::uint32_t{1} << b);
        total_size += old_child->Size();
        next_children[child_count++] = old_child;
        continue;
      }
      any_changed = true;
      if (*updated) {
        new_map |= (std::uint32_t{1} << b);
        total_size += (*updated)->Size();
        next_children[child_count++] = std::move(*updated);
      }
    }
    if (!any_changed) return std::nullopt;
    if (child_count == 0) return NodePtr{};
    if (child_count == 1 && TrieNode::CanCollapseLeaf(next_children[0].get())) {
      return std::move(next_children[0]);
    }
    return TrieNode::MakeBranchMoved(new_map, total_size, next_children.data(), child_count);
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

    const auto less = [](const EntryView& a, const EntryView& b) {
      return a.first < b.first;
    };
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
      NodePtr next = ApplyBatchToNode<op>(storage_.trie, items.data(), scratch.data(),
                                          items.size(), 0);
      if (next.get() == storage_.trie.get()) return *this;
      return AdaptiveImmutableHash(std::move(next), Hasher());
    }

    // Empty or CompactBlock: merge sorted existing entries and sorted batch once.
    const Block* old = GetKind() == Kind::kCompact ? storage_.block.get() : nullptr;
    const std::size_t old_count = old ? old->Size() : 0;
    const auto merge = [&](auto emit) {
      std::size_t i = 0;
      for (const EntryView& e : changes) {
        while (i < old_count && old->KeyAt(i) < e.first) emit(old->EntryAt(i++));
        if (i < old_count && old->KeyAt(i) == e.first) {
          if constexpr (op == Op::kInsert) emit(old->EntryAt(i++));
          else {
            ++i;
            emit(e);
          }
        } else {
          emit(e);
        }
      }
      while (i < old_count) emit(old->EntryAt(i++));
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
    return AdaptiveImmutableHash(
        BuildTrieFromUnique(items.data(), scratch.data(), total_count, 0, true), Hasher());
  }

  static const NodePtr& EmptyNode() noexcept {
    static const NodePtr kNull{};
    return kNull;
  }

#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
  static void CollectTrieStats(const TrieNode* node, int depth,
                               DebugTrieStats* stats) noexcept {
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
