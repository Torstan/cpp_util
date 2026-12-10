#ifndef IMMUTABLE_CONTAINER_COMPACT_BLOCK_H_
#define IMMUTABLE_CONTAINER_COMPACT_BLOCK_H_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

#include "immutable_container/packed_string.h"
#include "immutable_container/ref_count_policy.h"
#include "immutable_container/shared_ptr.h"
#include "immutable_container/unit_value.h"

namespace immutable_container {

// A single immutable allocation: header, optional double scores, offsets,
// then concatenated strings. Offsets are relative to the start of the arena.
template <typename Value, typename RefCountPolicy, typename Offset>
class alignas(double) alignas(typename RefCountPolicy::Counter)
    CompactBlock<PackedString, Value, RefCountPolicy, Offset> final
    : public RefCountPolicy::Counter {
  static constexpr bool kHash = std::is_same_v<Value, PackedString>;
  static constexpr bool kScores = std::is_same_v<Value, double>;
  static_assert(kHash || kScores || std::is_same_v<Value, UnitValue>);
  static_assert(std::is_same_v<Offset, std::uint16_t> ||
                std::is_same_v<Offset, std::uint32_t>);
  static constexpr std::size_t kStringsPerEntry = kHash ? 2 : 1;
  static constexpr std::size_t kScoreBytes = kScores ? sizeof(double) : 0;
  static constexpr std::size_t kBytesPerEntry =
      kStringsPerEntry * sizeof(Offset) + kScoreBytes;

 public:
  using ViewValue = std::conditional_t<kHash, std::string_view, Value>;
  using EntryView = std::pair<std::string_view, ViewValue>;

  CompactBlock(const CompactBlock&) = delete;
  CompactBlock& operator=(const CompactBlock&) = delete;

  static std::optional<std::size_t> AllocationBytes(std::size_t count,
                                                    std::size_t arena_size) {
    constexpr std::size_t limit = std::numeric_limits<std::uint32_t>::max();
    constexpr std::size_t base = sizeof(CompactBlock) + sizeof(Offset);
    if (arena_size > std::numeric_limits<Offset>::max() || arena_size > limit - base ||
        count > (limit - base - arena_size) / kBytesPerEntry) {
      return std::nullopt;
    }
    return base + count * kBytesPerEntry + arena_size;
  }

  // enumerate emits exactly count sorted entries with the precomputed size.
  // The owner exists before invoking it, including when a comparator throws.
  template <typename Enumerate>
  static SharedPtr<const CompactBlock> Build(std::size_t count,
                                             std::size_t total_bytes,
                                             Enumerate&& enumerate) {
    auto dest = Allocate(count, total_bytes);
    std::size_t index = 0;
    enumerate([&](const EntryView& entry) {
      if (index == count) {
        throw std::length_error("too many CompactBlock entries");
      }
      dest.Write(index++, entry);
    });
    if (index != count || dest.offsets[count * kStringsPerEntry] != dest.owner->ArenaSize()) {
      throw std::invalid_argument("CompactBlock entries do not fill reserved layout");
    }
    return std::move(dest.owner);
  }

  // Replace the half-open range [at, at + found) with zero or one entry.
  SharedPtr<const CompactBlock> Splice(std::size_t at, bool found, const EntryView* replacement,
                                       std::size_t next_count, std::size_t next_bytes) const {
    if (at > Size() || (found && at == Size()) ||
        next_count != Size() - found + (replacement != nullptr)) {
      throw std::invalid_argument("invalid CompactBlock splice range");
    }
    auto dest = Allocate(next_count, next_bytes);
    const Offset* offsets = Region<Offset>(OffsetsStart());
    const char* arena = Region<char>(ArenaStart());
    const std::size_t first_slot = at * kStringsPerEntry;
    const std::size_t prefix_bytes = offsets[first_slot];
    if (prefix_bytes > dest.owner->ArenaSize()) {
      throw std::length_error("CompactBlock prefix exceeds reserved arena");
    }
    std::memcpy(dest.arena, arena, prefix_bytes);
    std::memcpy(dest.offsets, offsets, (first_slot + 1) * sizeof(Offset));
    if (replacement) dest.Write(at, *replacement);

    const std::size_t from = at + found;
    const std::size_t to = at + (replacement != nullptr);
    const Offset* old_tail = offsets + from * kStringsPerEntry;
    Offset* new_tail = dest.offsets + to * kStringsPerEntry;
    const std::size_t old_start = old_tail[0];
    const std::size_t new_start = new_tail[0];
    const std::size_t tail_bytes = ArenaSize() - old_start;
    if (tail_bytes != dest.owner->ArenaSize() - new_start) {
      throw std::invalid_argument("CompactBlock splice does not fill reserved layout");
    }
    std::memcpy(dest.arena + new_start, arena + old_start, tail_bytes);
    const std::size_t tail_entries = Size() - from;
    const std::size_t tail_slots = tail_entries * kStringsPerEntry;
    if (new_start == old_start) {
      std::memcpy(new_tail + 1, old_tail + 1, tail_slots * sizeof(Offset));
    } else {
      for (std::size_t i = 1; i <= tail_slots; ++i) {
        new_tail[i] = static_cast<Offset>(new_start + (old_tail[i] - old_start));
      }
    }
    if constexpr (kScores) {
      const double* scores = Region<double>(sizeof(CompactBlock));
      std::memcpy(dest.scores, scores, at * sizeof(double));
      std::memcpy(dest.scores + to, scores + from, tail_entries * sizeof(double));
    }
    return std::move(dest.owner);
  }

  static void operator delete(void* ptr) noexcept {
    ::operator delete(ptr, std::align_val_t{alignof(CompactBlock)});
  }

  std::size_t Size() const noexcept { return count_; }
  std::size_t Bytes() const noexcept { return bytes_; }
  std::size_t ArenaSize() const noexcept { return Bytes() - ArenaStart(); }

  std::string_view KeyAt(std::size_t i) const noexcept {
    return StringAt(i * kStringsPerEntry);
  }

  template <typename V = Value,
            std::enable_if_t<std::is_same_v<V, Value> && std::is_same_v<V, double>, int> = 0>
  const double* ScoreAt(std::size_t i) const noexcept {
    return Region<double>(sizeof(CompactBlock)) + i;
  }

  EntryView EntryAt(std::size_t i) const noexcept {
    if constexpr (kHash) {
      return {KeyAt(i), StringAt(i * kStringsPerEntry + 1)};
    } else if constexpr (kScores) {
      return {KeyAt(i), *ScoreAt(i)};
    } else {
      return {KeyAt(i), UnitValue{}};
    }
  }

  template <typename Comp>
  static bool Less(const Comp& comp, std::string_view left, std::string_view right) {
    if constexpr (std::is_same_v<Comp, PackedStringLess>) {
      return PackedStringLess::LessViews(left, right);
    } else {
      constexpr bool accepts_mixed_views =
          std::is_invocable_r_v<bool, const Comp&, std::string_view, const PackedString&> &&
          std::is_invocable_r_v<bool, const Comp&, const PackedString&, std::string_view>;
      const bool left_over = left.size() > PackedString::kMaxLongSize;
      const bool right_over = right.size() > PackedString::kMaxLongSize;
      if (left_over && right_over) {
        if constexpr (accepts_mixed_views &&
                      std::is_invocable_r_v<bool, const Comp&, std::string_view,
                                            std::string_view>) {
          return comp(left, right);
        }
        throw std::length_error("PackedString length exceeds uint32_t max");
      }
      if (left_over) {
        if constexpr (accepts_mixed_views) {
          return comp(left, Borrow(right));
        }
        throw std::length_error("PackedString length exceeds uint32_t max");
      }
      if (right_over) {
        if constexpr (accepts_mixed_views) {
          return comp(Borrow(left), right);
        }
        throw std::length_error("PackedString length exceeds uint32_t max");
      }
      return comp(Borrow(left), Borrow(right));
    }
  }

  // Representable byte input denotes a stored key, including during batch erasure.
  template <typename Comp>
  std::pair<std::size_t, bool> Locate(std::string_view key, const Comp& comp) const {
    return LocateBy(key, [&](std::string_view a, std::string_view b) { return Less(comp, a, b); },
                    [this](std::size_t i) { return KeyAt(i); });
  }

  // The callback can copy these const keys/values into owning PackedStrings.
  template <typename F>
  decltype(auto) Visit(std::size_t i, F&& fn) const {
    const PackedString key = Borrow(KeyAt(i));
    if constexpr (kHash) {
      const PackedString value = Borrow(StringAt(i * kStringsPerEntry + 1));
      return std::forward<F>(fn)(key, value);
    } else if constexpr (kScores) {
      return std::forward<F>(fn)(key, *ScoreAt(i));
    } else {
      constexpr UnitValue unit{};
      return std::forward<F>(fn)(key, unit);
    }
  }

 private:
  template <typename, typename, typename, typename, typename>
  friend class AdaptiveImmutableTree;

  template <typename Lookup, typename Comp>
  std::pair<std::size_t, bool> LocateAs(const Lookup& key, const Comp& comp) const {
    if constexpr (std::is_same_v<Comp, PackedStringLess> && std::is_same_v<Lookup, PackedString>) {
      return LocateAs(key.View(), comp);
    } else if constexpr (std::is_same_v<Comp, PackedStringLess> &&
                         std::is_same_v<Lookup, std::string_view>) {
      return LocateBy(key, PackedStringLess::LessViews, [this](std::size_t i) { return KeyAt(i); });
    } else {
      return LocateBy(key, comp, [this](std::size_t i) { return Borrow(KeyAt(i)); });
    }
  }

  template <typename Lookup, typename Comp, typename KeyAtIndex>
  std::pair<std::size_t, bool> LocateBy(const Lookup& key, const Comp& comp,
                                        KeyAtIndex key_at) const {
    const auto before = [&](std::size_t i) {
      const auto& stored = key_at(i);
      return comp(stored, key);
    };
    std::size_t first = 0;
    std::size_t last = Size();
    if (last <= 8) {
      while (first < last && before(first)) ++first;
    } else {
      while (first < last) {
        const std::size_t mid = first + (last - first) / 2;
        if (before(mid)) first = mid + 1;
        else last = mid;
      }
    }
    if (first == Size()) return {first, false};
    const auto& stored = key_at(first);
    return {first, !comp(key, stored)};
  }

  // Writable only while a new block is being filled. No pointer to mutable
  // storage survives publication of the intrusive, const owner.
  struct Destination {
    SharedPtr<const CompactBlock> owner;
    Offset* offsets;
    char* arena;
    double* scores;

    void Write(std::size_t index, const EntryView& entry) {
      std::size_t slot = index * kStringsPerEntry;
      std::size_t position = offsets[slot];
      auto append = [&](std::string_view text) {
        if (text.size() > owner->ArenaSize() - position) {
          throw std::length_error("CompactBlock string exceeds reserved arena");
        }
        if (!text.empty()) {
          std::memcpy(arena + position, text.data(), text.size());
          position += text.size();
        }
        offsets[++slot] = static_cast<Offset>(position);
      };
      append(entry.first);
      if constexpr (kHash) append(entry.second);
      if constexpr (kScores) scores[index] = entry.second;
    }
  };

  static Destination Allocate(std::size_t count, std::size_t total_bytes) {
    const auto prefix = AllocationBytes(count, 0);
    if (!prefix || total_bytes < *prefix ||
        AllocationBytes(count, total_bytes - *prefix) != total_bytes) {
      throw std::length_error("CompactBlock layout exceeds its limits");
    }
    auto* block = new (Extent{total_bytes}) CompactBlock(count, total_bytes);
    auto owner = SharedPtr<const CompactBlock>::Adopt(block);
    double* scores = nullptr;
    if constexpr (kScores) {
      scores = block->template StartArray<double>(sizeof(CompactBlock), count);
    }
    Offset* offsets = block->template StartArray<Offset>(
        block->OffsetsStart(), count * kStringsPerEntry + 1);
    char* arena = block->template StartArray<char>(*prefix, total_bytes - *prefix);
    offsets[0] = 0;
    return {std::move(owner), offsets, arena, scores};
  }

  struct Extent { std::size_t bytes; };

  static void* operator new(std::size_t, Extent extent) {
    return ::operator new(extent.bytes, std::align_val_t{alignof(CompactBlock)});
  }
  static void operator delete(void* ptr, Extent) noexcept { operator delete(ptr); }

  CompactBlock(std::size_t count, std::size_t bytes)
      : count_(static_cast<std::uint32_t>(count)), bytes_(static_cast<std::uint32_t>(bytes)) {}

  static PackedString Borrow(std::string_view s) noexcept {
    return PackedString::Borrowed(s.data(), s.size());
  }

  std::size_t OffsetsStart() const noexcept { return sizeof(CompactBlock) + Size() * kScoreBytes; }
  std::size_t ArenaStart() const noexcept {
    return sizeof(CompactBlock) + sizeof(Offset) + Size() * kBytesPerEntry;
  }

  // Each tail array is a separate C++17 object in this allocation. Compute
  // its address in bytes; typed pointer arithmetic stays within its own array.
  template <typename T>
  const T* Region(std::size_t offset) const noexcept {
    return reinterpret_cast<const T*>(reinterpret_cast<std::uintptr_t>(this) + offset);
  }

  template <typename T>
  T* StartArray(std::size_t offset, std::size_t count) {
    return ::new (const_cast<T*>(Region<T>(offset))) T[count];
  }

  std::string_view StringAt(std::size_t slot) const noexcept {
    const Offset* offsets = Region<Offset>(OffsetsStart());
    return {Region<char>(ArenaStart()) + offsets[slot],
            static_cast<std::size_t>(offsets[slot + 1] - offsets[slot])};
  }

  std::uint32_t count_;
  std::uint32_t bytes_;
};

}  // namespace immutable_container

#endif  // IMMUTABLE_CONTAINER_COMPACT_BLOCK_H_
