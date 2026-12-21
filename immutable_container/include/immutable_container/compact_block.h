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

namespace detail {

inline std::size_t AddBytes(std::size_t a, std::size_t b) noexcept {
  constexpr auto max = std::numeric_limits<std::size_t>::max();
  return a > max - b ? max : a + b;
}

template <typename Value, typename EntryView>
std::size_t CompactPayloadBytes(const EntryView& entry) noexcept {
  if constexpr (std::is_same_v<Value, PackedString>) {
    return AddBytes(entry.first.size(), entry.second.size());
  }
  return entry.first.size();
}

// Shared immutable packed tail layout: header, optional double scores, offsets,
// then concatenated strings. Used by both CompactBlock and Hash-Trie leaves.
template <typename Value, typename Offset, std::size_t HeaderBytes, std::size_t MaxBytes>
struct CompactLayout {
  static constexpr bool kHash = std::is_same_v<Value, PackedString>;
  static constexpr bool kScores = std::is_same_v<Value, double>;
  static_assert(kHash || kScores || std::is_same_v<Value, UnitValue>);
  static_assert(std::is_same_v<Offset, std::uint16_t> || std::is_same_v<Offset, std::uint32_t>);

  static constexpr std::size_t kStringsPerEntry = kHash ? 2 : 1;
  static constexpr std::size_t kScoreBytes = kScores ? sizeof(double) : 0;
  static constexpr std::size_t kBytesPerEntry = kStringsPerEntry * sizeof(Offset) + kScoreBytes;

  using ViewValue = std::conditional_t<kHash, std::string_view, Value>;
  using EntryView = std::pair<std::string_view, ViewValue>;

  struct Writer {
    Offset* offsets;
    char* arena;
    double* scores;
    std::size_t arena_size;

    void Write(std::size_t index, const EntryView& entry) {
      std::size_t slot = index * kStringsPerEntry;
      std::size_t position = offsets[slot];
      auto append = [&](std::string_view text) {
        if (text.size() > arena_size - position) {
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

  static std::optional<std::size_t> AllocationBytes(std::size_t count,
                                                    std::size_t arena_size) noexcept {
    constexpr std::size_t base = HeaderBytes + sizeof(Offset);
    constexpr std::size_t kOffsetMax = std::numeric_limits<Offset>::max();
    constexpr std::size_t kMaxArena =
        (MaxBytes - base < kOffsetMax) ? (MaxBytes - base) : kOffsetMax;
    if (arena_size > kMaxArena || count > (MaxBytes - base - arena_size) / kBytesPerEntry) {
      return std::nullopt;
    }
    return base + count * kBytesPerEntry + arena_size;
  }

  static std::size_t OffsetsStart(std::size_t count) noexcept {
    return HeaderBytes + count * kScoreBytes;
  }
  static std::size_t ArenaStart(std::size_t count) noexcept {
    return HeaderBytes + sizeof(Offset) + count * kBytesPerEntry;
  }
  static std::size_t ArenaSize(std::size_t count, std::size_t total_bytes) noexcept {
    return total_bytes - ArenaStart(count);
  }

  // Each tail array is a separate C++17 object in this allocation. Compute
  // its address in bytes; typed pointer arithmetic stays within its own array.
  template <typename T>
  static const T* Region(const void* base, std::size_t offset) noexcept {
    return reinterpret_cast<const T*>(static_cast<const char*>(base) + offset);
  }

  template <typename T>
  static T* StartArray(void* base, std::size_t offset, std::size_t count) noexcept {
    return ::new (const_cast<T*>(Region<T>(base, offset))) T[count];
  }

  static std::string_view StringAt(const void* base, std::size_t count, std::size_t slot) noexcept {
    const Offset* offsets = Region<Offset>(base, OffsetsStart(count));
    return {Region<char>(base, ArenaStart(count)) + offsets[slot],
            static_cast<std::size_t>(offsets[slot + 1] - offsets[slot])};
  }

  static std::string_view KeyAt(const void* base, std::size_t count, std::size_t i) noexcept {
    return StringAt(base, count, i * kStringsPerEntry);
  }

  static const double* ScoreAt(const void* base, std::size_t i) noexcept {
    return Region<double>(base, HeaderBytes) + i;
  }

  static EntryView EntryAt(const void* base, std::size_t count, std::size_t i) noexcept {
    if constexpr (kHash)
      return {KeyAt(base, count, i), StringAt(base, count, i * kStringsPerEntry + 1)};
    else if constexpr (kScores)
      return {KeyAt(base, count, i), *ScoreAt(base, i)};
    else
      return {KeyAt(base, count, i), UnitValue{}};
  }

  static PackedString Borrow(std::string_view s) noexcept {
    return PackedString::Borrowed(s.data(), s.size());
  }

  template <typename F>
  static decltype(auto) Visit(const void* base, std::size_t count, std::size_t i, F&& fn) {
    const PackedString key = Borrow(KeyAt(base, count, i));
    if constexpr (kHash) {
      const PackedString value = Borrow(StringAt(base, count, i * kStringsPerEntry + 1));
      return std::forward<F>(fn)(key, value);
    } else if constexpr (kScores) {
      return std::forward<F>(fn)(key, *ScoreAt(base, i));
    } else {
      constexpr UnitValue unit{};
      return std::forward<F>(fn)(key, unit);
    }
  }

  template <typename Lookup, typename Comp, typename KeyAtIndex>
  static std::pair<std::size_t, bool> LocateBy(std::size_t count, const Lookup& key,
                                               const Comp& comp, KeyAtIndex key_at) {
    const auto before = [&](std::size_t i) {
      const auto& stored = key_at(i);
      return comp(stored, key);
    };
    std::size_t first = 0;
    std::size_t last = count;
    if (last <= 8) {
      while (first < last && before(first)) ++first;
    } else {
      while (first < last) {
        const std::size_t mid = first + (last - first) / 2;
        if (before(mid))
          first = mid + 1;
        else
          last = mid;
      }
    }
    if (first == count) return {first, false};
    const auto& stored = key_at(first);
    return {first, !comp(key, stored)};
  }

  static std::pair<std::size_t, bool> LocateView(const void* base, std::size_t count,
                                                 std::string_view key) noexcept {
    return LocateBy(count, key, PackedStringLess::LessViews,
                    [base, count](std::size_t i) { return KeyAt(base, count, i); });
  }

  static std::size_t ValidatePrefix(std::size_t count, std::size_t total_bytes) {
    const auto prefix = AllocationBytes(count, 0);
    if (!prefix || total_bytes < *prefix ||
        AllocationBytes(count, total_bytes - *prefix) != total_bytes) {
      throw std::length_error("CompactBlock layout exceeds its limits");
    }
    return *prefix;
  }

  static Writer InitTail(void* base, std::size_t count, std::size_t total_bytes,
                         std::size_t prefix) noexcept {
    double* scores = kScores ? StartArray<double>(base, HeaderBytes, count) : nullptr;
    Offset* offsets = StartArray<Offset>(base, OffsetsStart(count), count * kStringsPerEntry + 1);
    char* arena = StartArray<char>(base, prefix, total_bytes - prefix);
    offsets[0] = 0;
    return {offsets, arena, scores, total_bytes - prefix};
  }

  static void SpliceTail(const void* src, std::size_t old_count, std::size_t old_bytes, Writer& dst,
                         std::size_t at, bool found, const EntryView* replacement) {
    const Offset* offsets = Region<Offset>(src, OffsetsStart(old_count));
    const char* arena = Region<char>(src, ArenaStart(old_count));
    const std::size_t first_slot = at * kStringsPerEntry;
    const std::size_t prefix_bytes = offsets[first_slot];
    if (prefix_bytes > dst.arena_size) {
      throw std::length_error("CompactBlock prefix exceeds reserved arena");
    }
    std::memcpy(dst.arena, arena, prefix_bytes);
    std::memcpy(dst.offsets, offsets, (first_slot + 1) * sizeof(Offset));
    if (replacement) dst.Write(at, *replacement);

    const std::size_t from = at + found;
    const std::size_t to = at + (replacement != nullptr);
    const Offset* old_tail = offsets + from * kStringsPerEntry;
    Offset* new_tail = dst.offsets + to * kStringsPerEntry;
    const std::size_t old_start = old_tail[0];
    const std::size_t new_start = new_tail[0];
    const std::size_t tail_bytes = ArenaSize(old_count, old_bytes) - old_start;
    if (tail_bytes != dst.arena_size - new_start) {
      throw std::invalid_argument("CompactBlock splice does not fill reserved layout");
    }
    std::memcpy(dst.arena + new_start, arena + old_start, tail_bytes);
    const std::size_t tail_entries = old_count - from;
    const std::size_t tail_slots = tail_entries * kStringsPerEntry;
    if (new_start == old_start) {
      std::memcpy(new_tail + 1, old_tail + 1, tail_slots * sizeof(Offset));
    } else {
      for (std::size_t i = 1; i <= tail_slots; ++i) {
        new_tail[i] = static_cast<Offset>(new_start + (old_tail[i] - old_start));
      }
    }
    if constexpr (kScores) {
      const double* scores = Region<double>(src, HeaderBytes);
      std::memcpy(dst.scores, scores, at * sizeof(double));
      std::memcpy(dst.scores + to, scores + from, tail_entries * sizeof(double));
    }
  }
};

}  // namespace detail

// A single immutable allocation: header, optional double scores, offsets,
// then concatenated strings. Offsets are relative to the start of the arena.
template <typename Value, typename RefCountPolicy, typename Offset>
class alignas(double) alignas(typename RefCountPolicy::Counter)
    CompactBlock<PackedString, Value, RefCountPolicy, Offset> final
    : public RefCountPolicy::Counter {
  static constexpr std::size_t kMaxBytes = std::numeric_limits<std::uint32_t>::max();
  // Defer Layout alias until CompactBlock is complete via static methods below.
  using SelfLayout =
      detail::CompactLayout<Value, Offset,
                            sizeof(typename RefCountPolicy::Counter) + 2 * sizeof(std::uint32_t),
                            kMaxBytes>;

 public:
  using ViewValue = typename SelfLayout::ViewValue;
  using EntryView = typename SelfLayout::EntryView;

  CompactBlock(const CompactBlock&) = delete;
  CompactBlock& operator=(const CompactBlock&) = delete;

  static std::optional<std::size_t> AllocationBytes(std::size_t count,
                                                    std::size_t arena_size) noexcept {
    static_assert(sizeof(CompactBlock) ==
                  sizeof(typename RefCountPolicy::Counter) + 2 * sizeof(std::uint32_t));
    return SelfLayout::AllocationBytes(count, arena_size);
  }

  // enumerate emits exactly count sorted entries with the precomputed size.
  // The owner exists before invoking it, including when a comparator throws.
  template <typename Enumerate>
  static SharedPtr<const CompactBlock> Build(std::size_t count, std::size_t total_bytes,
                                             Enumerate&& enumerate) {
    auto alloc = Allocate(count, total_bytes);
    std::size_t index = 0;
    enumerate([&](const EntryView& entry) {
      if (index == count) {
        throw std::length_error("too many CompactBlock entries");
      }
      alloc.second.Write(index++, entry);
    });
    if (index != count ||
        alloc.second.offsets[count * SelfLayout::kStringsPerEntry] != alloc.second.arena_size) {
      throw std::invalid_argument("CompactBlock entries do not fill reserved layout");
    }
    return std::move(alloc.first);
  }

  // Replace the half-open range [at, at + found) with zero or one entry.
  SharedPtr<const CompactBlock> Splice(std::size_t at, bool found, const EntryView* replacement,
                                       std::size_t next_count, std::size_t next_bytes) const {
    if (at > Size() || (found && at == Size()) ||
        next_count != Size() - found + (replacement != nullptr)) {
      throw std::invalid_argument("invalid CompactBlock splice range");
    }
    auto [owner, writer] = Allocate(next_count, next_bytes);
    SelfLayout::SpliceTail(this, Size(), Bytes(), writer, at, found, replacement);
    return std::move(owner);
  }

  static void operator delete(void* ptr) noexcept {
    ::operator delete(ptr, std::align_val_t{alignof(CompactBlock)});
  }

  std::size_t Size() const noexcept { return count_; }
  std::size_t Bytes() const noexcept { return bytes_; }
  std::size_t ArenaSize() const noexcept { return SelfLayout::ArenaSize(Size(), Bytes()); }

  std::string_view KeyAt(std::size_t i) const noexcept {
    return SelfLayout::KeyAt(this, Size(), i);
  }

  template <typename V = Value,
            std::enable_if_t<std::is_same_v<V, Value> && std::is_same_v<V, double>, int> = 0>
  const double* ScoreAt(std::size_t i) const noexcept {
    return SelfLayout::ScoreAt(this, i);
  }

  EntryView EntryAt(std::size_t i) const noexcept { return SelfLayout::EntryAt(this, Size(), i); }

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
        if constexpr (accepts_mixed_views) return comp(left, SelfLayout::Borrow(right));
        throw std::length_error("PackedString length exceeds uint32_t max");
      }
      if (right_over) {
        if constexpr (accepts_mixed_views) return comp(SelfLayout::Borrow(left), right);
        throw std::length_error("PackedString length exceeds uint32_t max");
      }
      return comp(SelfLayout::Borrow(left), SelfLayout::Borrow(right));
    }
  }

  template <typename Comp>
  std::pair<std::size_t, bool> Locate(std::string_view key, const Comp& comp) const {
    return SelfLayout::LocateBy(
        Size(), key, [&](std::string_view a, std::string_view b) { return Less(comp, a, b); },
        [this](std::size_t i) { return KeyAt(i); });
  }

  template <typename F>
  decltype(auto) Visit(std::size_t i, F&& fn) const {
    return SelfLayout::Visit(this, Size(), i, std::forward<F>(fn));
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
      return SelfLayout::LocateView(this, Size(), key);
    } else {
      return SelfLayout::LocateBy(Size(), key, comp,
                                  [this](std::size_t i) { return SelfLayout::Borrow(KeyAt(i)); });
    }
  }

  static std::pair<SharedPtr<const CompactBlock>, typename SelfLayout::Writer> Allocate(
      std::size_t count, std::size_t total_bytes) {
    const std::size_t prefix = SelfLayout::ValidatePrefix(count, total_bytes);
    auto* block = new (Extent{total_bytes}) CompactBlock(count, total_bytes);
    auto owner = SharedPtr<const CompactBlock>::Adopt(block);
    return {std::move(owner), SelfLayout::InitTail(block, count, total_bytes, prefix)};
  }

  struct Extent {
    std::size_t bytes;
  };

  static void* operator new(std::size_t, Extent extent) {
    return ::operator new(extent.bytes, std::align_val_t{alignof(CompactBlock)});
  }
  static void operator delete(void* ptr, Extent) noexcept { operator delete(ptr); }

  CompactBlock(std::size_t count, std::size_t bytes) noexcept
      : count_(static_cast<std::uint32_t>(count)), bytes_(static_cast<std::uint32_t>(bytes)) {}

  std::uint32_t count_;
  std::uint32_t bytes_;
};

}  // namespace immutable_container

#endif  // IMMUTABLE_CONTAINER_COMPACT_BLOCK_H_
