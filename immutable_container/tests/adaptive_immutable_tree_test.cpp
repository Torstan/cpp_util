#include "immutable_container/adaptive_immutable_tree.h"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "immutable_container/imt_map.h"
#include "immutable_container/imt_set.h"

namespace {
thread_local std::size_t g_alloc_count = 0;
}

void* operator new(std::size_t n) {
  ++g_alloc_count;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void* operator new(std::size_t n, std::align_val_t align) {
  ++g_alloc_count;
  void* p = nullptr;
  const std::size_t a = std::max(static_cast<std::size_t>(align), sizeof(void*));
  if (posix_memalign(&p, a, n ? n : 1) == 0 && p) return p;
  throw std::bad_alloc();
}
void* operator new[](std::size_t n, std::align_val_t align) { return ::operator new(n, align); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept {
  // Matches aligned operator new via posix_memalign.
  // NOLINTNEXTLINE(clang-analyzer-unix.MismatchedDeallocator)
  std::free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }

namespace immutable_container {
using ViewHashTree = AdaptiveImmutableTree<PackedString, PackedString>;
template class ImtMap<PackedString, PackedString, PackedStringLess, NonAtomicRefCount,
                      ViewHashTree>;
}  // namespace immutable_container

namespace {
using namespace immutable_container;

template <typename Map, typename = void>
struct HasFindMember : std::false_type {};
template <typename Map>
struct HasFindMember<Map, std::void_t<decltype(&Map::Find)>> : std::true_type {};

template <typename Map, typename = void>
struct HasKeyFind : std::false_type {};
template <typename Map>
struct HasKeyFind<Map, std::void_t<decltype(std::declval<const Map&>().Find(
                           std::declval<const PackedString&>()))>> : std::true_type {};

using ViewHash =
    ImtMap<PackedString, PackedString, PackedStringLess, NonAtomicRefCount, ViewHashTree>;
static_assert(!HasFindMember<ViewHash>::value && !HasKeyFind<ViewHash>::value);
static_assert(std::is_invocable_v<decltype(&ViewHash::Size), const ViewHash&>);
static_assert(std::is_same_v<decltype(ViewHash{}.Set("key", "value")), ViewHash>);

struct Counted {
  struct Counter {
    Counter() {
      ++live;
      ++created;
    }
    ~Counter() { --live; }
    void Retain() const noexcept { inner_.Retain(); }
    bool Release() const noexcept { return inner_.Release(); }
    std::size_t Load() const noexcept { return inner_.Load(); }
    AtomicRefCount::Counter inner_;
    inline static std::atomic<int> live{0};
    inline static std::atomic<int> created{0};
  };
};

template <class V, class P = CompactPolicy<2, 64>, class C = PackedStringLess>
using Adaptive = AdaptiveImmutableTree<PackedString, V, C, Counted, P>;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

struct BinaryLiteralLess {
  using is_transparent = void;
  // A view queries the text prefix. Arrays and stored keys compare all bytes.
  static std::string_view Prefix(std::string_view view) { return view.substr(0, view.find('\0')); }
  bool operator()(const PackedString& left, const PackedString& right) const noexcept {
    return left.View() < right.View();
  }
  bool operator()(std::string_view left, const PackedString& right) const {
    return Prefix(left) < right.View();
  }
  bool operator()(const PackedString& left, std::string_view right) const {
    return left.View() < Prefix(right);
  }
  template <std::size_t N>
  bool operator()(const char (&left)[N], const PackedString& right) const {
    return std::string_view(left, N - 1) < right.View();
  }
  template <std::size_t N>
  bool operator()(const PackedString& left, const char (&right)[N]) const {
    return left.View() < std::string_view(right, N - 1);
  }
};

void LookupUsesOriginalKey() {
  using Block = CompactBlock<PackedString, UnitValue, NonAtomicRefCount, std::uint16_t>;
  static_assert(std::is_invocable_v<decltype(&Block::Locate<PackedStringLess>), const Block&,
                                    const char*, const PackedStringLess&>);
  using Compact = Adaptive<PackedString, CompactPolicy<2, 256>, BinaryLiteralLess>;
  using Avl = ImmutableTree<PackedString, PackedString, BinaryLiteralLess>;
  const PackedString binary("a\0b", 3);
  const auto compact = Compact{}.Set("a", "prefix").Set(binary, "full");
  const auto promoted = compact.Set("c", "third");
  const auto avl = Avl{}.Set("a", "prefix").Set(binary, "full");
  Check(compact.FindView("a\0b") == "full" && promoted.FindView("a\0b") == "full" &&
            avl.FindView("a\0b") == "full",
        "view lookup honors the binary literal comparator");
  const std::vector<PackedString> erase{binary, "missing"};
  const std::vector<PackedString> erase_one{binary};
  const auto kept = compact.EraseBatch(erase.begin(), erase.end());
  Check(kept.Size() == 1 && kept.Contains(PackedString("a")),
        "batch erasure compares input as stored keys");
  const auto kept_one = compact.EraseBatch(erase_one.begin(), erase_one.end());
  Check(kept_one.Size() == 1 && kept_one.Contains(PackedString("a")),
        "single-key batch erasure compares input as stored keys");
  const auto promoted_kept = promoted.EraseBatch(erase.begin(), erase.end());
  Check(promoted_kept.Size() == 2 && promoted_kept.Contains(PackedString("a")) &&
            promoted_kept.Contains(PackedString("c")),
        "promoted batch erasure compares input as stored keys");
  const auto promoted_kept_one = promoted.EraseBatch(erase_one.begin(), erase_one.end());
  Check(promoted_kept_one.Size() == 2 && promoted_kept_one.Contains(PackedString("a")) &&
            promoted_kept_one.Contains(PackedString("c")),
        "promoted single-key batch erasure compares input as stored keys");

  using Scores = Adaptive<double, CompactPolicy<2, 256>, BinaryLiteralLess>;
  const auto scores = Scores{}.Set("a", 1.).Set(binary, 2.);
  const auto tree_scores = scores.Set("c", 3.);
  const auto* compact_score = scores.FindAs("a\0b");
  const auto* promoted_score = tree_scores.FindAs("a\0b");
  Check(compact_score && *compact_score == 2. && promoted_score && *promoted_score == 2.,
        "score lookup honors the same comparator before and after promotion");
}

struct GenericViewLess {
  using is_transparent = void;
  template <typename A, typename B>
  bool operator()(const A& a, const B& b) const {
    auto to_view = [](const auto& x) -> std::string_view {
      if constexpr (std::is_same_v<std::decay_t<decltype(x)>, PackedString>)
        return x.View();
      else
        return std::string_view(x);
    };
    return to_view(a) < to_view(b);
  }
};

void NullCStringLookup() {
  const char* empty = nullptr;
  const auto hash = Adaptive<PackedString>{}.Set("", "empty").Set("a", "one");
  const auto promoted_hash = hash.Set("b", "two");
  Check(hash.FindView(empty) == "empty" && promoted_hash.FindView(empty) == "empty",
        "a null C string finds the empty hash key before and after promotion");

  const auto scores = Adaptive<double>{}.Set("", 3.5).Set("a", 1.);
  const auto promoted_scores = scores.Set("b", 2.);
  const auto* compact_score = scores.FindAs(empty);
  const auto* promoted_score = promoted_scores.FindAs(empty);
  Check(compact_score && *compact_score == 3.5 && promoted_score && *promoted_score == 3.5,
        "a null C string finds the empty score key before and after promotion");

  using Generic = Adaptive<PackedString, CompactPolicy<2, 256>, GenericViewLess>;
  const auto generic_compact = Generic{}.Set("", "empty").Set("a", "one");
  const auto generic_promoted = generic_compact.Set("b", "two");
  Check(generic_compact.FindView(empty) == "empty" && generic_promoted.FindView(empty) == "empty",
        "generic transparent comparator handles null C string before and after promotion");
}

void OversizeViewComparison() {
  using Block = CompactBlock<PackedString, PackedString, NonAtomicRefCount, std::uint16_t>;
  struct SizeViewLess {
    bool operator()(const PackedString& a, const PackedString& b) const {
      return a.Size() < b.Size();
    }
    bool operator()(std::string_view a, const PackedString& b) const { return a.size() < b.Size(); }
    bool operator()(const PackedString& a, std::string_view b) const { return a.Size() < b.size(); }
    bool operator()(std::string_view a, std::string_view b) const { return a.size() < b.size(); }
  };
  struct KeyViewOnlyLess {
    bool operator()(const PackedString& a, const PackedString& b) const {
      return a.Size() < b.Size();
    }
    bool operator()(std::string_view a, const PackedString& b) const { return a.size() < b.Size(); }
    bool operator()(const PackedString& a, std::string_view b) const { return a.Size() < b.size(); }
  };
  const char dummy = 'a';
  const std::size_t huge = std::size_t{std::numeric_limits<std::uint32_t>::max()} + 10;
  const std::string_view h1(&dummy, huge), h2(&dummy, huge + 10);
  Check(Block::Less(SizeViewLess{}, h1, h2) && !Block::Less(SizeViewLess{}, h2, h1),
        "dual oversize views use view-view comparator when available");
  bool threw = false;
  try {
    (void)Block::Less(KeyViewOnlyLess{}, h1, h2);
  } catch (const std::length_error&) {
    threw = true;
  }
  Check(threw, "dual oversize views throw when comparator cannot compare two views");
}

struct SameKeyLess {
  template <typename K>
  bool operator()(const K& left, const K& right) const {
    return left.View() < right.View();
  }
};

struct CopyAssignOnlyLess {
  CopyAssignOnlyLess() = default;
  CopyAssignOnlyLess(const CopyAssignOnlyLess&) = default;
  CopyAssignOnlyLess& operator=(const CopyAssignOnlyLess&) = default;
  CopyAssignOnlyLess& operator=(CopyAssignOnlyLess&&) = delete;
  bool operator()(const PackedString& a, const PackedString& b) const { return a < b; }
};

void WritesAcceptKeyComparators() {
  using Opaque = Adaptive<double, CompactPolicy<2, 256>, SameKeyLess>;
  static_assert(std::is_copy_assignable_v<Opaque> && std::is_move_assignable_v<Opaque>);
  const auto small = Opaque{}.Set("b", 2.).Set("a", 1.);
  Check(small.Contains("b") && small.Size() == 2, "ordinary writes require only key comparison");

  using CopyOnly = Adaptive<double, CompactPolicy<2, 256>, CopyAssignOnlyLess>;
  using CopyOnlyAvl = ImmutableTree<PackedString, double, CopyAssignOnlyLess, Counted>;
  static_assert(std::is_copy_assignable_v<CopyOnly> == std::is_copy_assignable_v<CopyOnlyAvl>);
  static_assert(std::is_move_assignable_v<CopyOnly> == std::is_move_assignable_v<CopyOnlyAvl>);
  static_assert(std::is_copy_assignable_v<CopyOnly>);
  CopyOnly a = CopyOnly{}.Set("a", 1.);
  const CopyOnly b = CopyOnly{}.Set("b", 2.);
  a = b;
  Check(*a.Find("b") == 2. && !a.Contains("a"),
        "copy-assignable-only comparator supports copy assignment");
  a = CopyOnly{}.Set("c", 3.);
  Check(*a.Find("c") == 3. && !a.Contains("b"),
        "rvalue falls back to copy assignment like ImmutableTree");

  auto order = [descending = true](const PackedString& a, const PackedString& b) {
    return descending ? b < a : a < b;
  };
  using Ordered = Adaptive<double, CompactPolicy<1, 256>, decltype(order)>;
  static_assert(!std::is_copy_assignable_v<Ordered> && !std::is_move_assignable_v<Ordered>);
  const auto one = Ordered::FromSortedUniqueEntries({{"a", 1.}}, order);
  const auto two = one.Insert("b", 2.).value();
  const auto updated = two.Update("a", 3.).value();
  const auto kept = updated.Erase("b").value();
  Check(two.ToVector().at(0).first == "b" && *one.Find("a") == 1. && kept.Size() == 1 &&
            *kept.Find("a") == 3.,
        "single-key operations preserve a captured comparator and earlier versions");
  const std::vector<PackedString> erase{"missing", "b", "a"};
  const auto empty = updated.EraseBatch(erase.begin(), erase.end());
  Check(empty.Empty() && empty.Set("c", 4.).DebugIsCompactForTest() && updated.Size() == 2,
        "batch erase with a captured comparator resets storage when the AVL tree empties");
}

template <typename V>
void CheckThresholds(const V& value, std::size_t single_overhead) {
  using T = Adaptive<V>;
  for (std::size_t bytes : {63, 64, 65}) {
    T t = T{}.Set(std::string(bytes - single_overhead, 'x'), value);
    Check(t.DebugIsCompactForTest() == (bytes <= 64), "inclusive byte budget");
    if (bytes <= 64) Check(t.DebugCompactBytesForTest() == bytes, "physical layout");
  }
  T one = *T{}.Insert("b", value);
  T two = *one.Insert("a", value);
  T three = *two.Insert("c", value);
  Check(
      one.DebugIsCompactForTest() && two.DebugIsCompactForTest() && !three.DebugIsCompactForTest(),
      "inclusive entry budget");
  Check(!two.Insert("a", value) && !two.Update("absent", value) && !two.Erase("absent"),
        "strict operations reject before changing state");
  Check(three.Size() == 3 && !one.Contains("a") && !two.Contains("c"),
        "promotion preserves previous versions");
  T shrunk = *three.Erase("c");
  Check(!shrunk.DebugIsCompactForTest(), "nonempty AVL stays promoted");
  T empty = *shrunk.Erase("b")->Erase("a");
  Check(empty.Empty() && !empty.DebugIsCompactForTest() &&
            empty.Set("x", value).DebugIsCompactForTest(),
        "last removal resets policy");
}

void HashViewsAndBatch() {
  using T = Adaptive<PackedString, CompactPolicy<8, 256>>;
  using M = ImtMap<PackedString, PackedString, PackedStringLess, Counted, T>;
  const std::vector<std::string> keys = {"",
                                         std::string("\0", 1),
                                         "1",
                                         "10",
                                         "2",
                                         std::string(1, char(0x80)),
                                         std::string(1, char(0xff))};
  std::vector<M::Entry> inputs;
  for (auto it = keys.rbegin(); it != keys.rend(); ++it) inputs.emplace_back(*it, *it);
  const std::string long_value(40, 'v');
  inputs.emplace_back("10", long_value);
  M hash = M{}.SetBatch(inputs);
  const auto held = hash.FindView(std::string_view("10"));
  Check(held == long_value && hash.FindView(PackedString("")) == "" && !hash.FindView("missing"),
        "present empty, absent, last input wins");
  std::vector<std::string> seen;
  hash.ForEachView([&](std::string_view k, std::string_view v) {
    seen.emplace_back(k);
    Check(v == (k == "10" ? long_value : k), "view enumerates exact binary value");
  });
  Check(seen == keys, "iteration follows unsigned bytes and prefix order");
  PackedString copy;
  hash.ForEach([&](const PackedString& key, const PackedString& val) {
    if (key.View() == "10") copy = val;
  });
  auto owned = hash.ToVector();
  auto next = hash.Update("10", std::string(300, 'x'));
  Check(next && next->FindView("10")->size() == 300 && *held == long_value,
        "compact to tree overwrite keeps old view alive");
  Check(!next->ForEachViewUntil([](auto, auto) { return false; }), "tree early stop");
  std::size_t visits = 0;
  Check(!hash.ForEachUntil([&](const auto&, const auto&) { return ++visits < 2; }) && visits == 2,
        "compact early stop");
  hash = M{};
  Check(copy.View() == long_value && owned[3].second.View() == long_value,
        "exports and callback copies own their bytes");
}

void ScoresSetsAndLargeOffsets() {
  using Z = Adaptive<double>;
  const Z old = Z{}.SetBatch({{"b", 0.25}, {"a", 4.0}, {"b", -1.5}});
  const double* score = old.FindAs(std::string_view("b"));
  Z next = old.Set("c", 3.);
  Check(old.DebugIsCompactForTest() && score && *score == -1.5 && !next.DebugIsCompactForTest() &&
            *next.Find(PackedString("a")) == 4.,
        "batch scores and stable aligned score pointer");
  next = next.SetBatch({{"b", 5.}, {"b", 9.}});
  Check(*next.FindAs(std::string_view("b")) == 9. && *score == -1.5,
        "tree batch retains order with duplicate score writes");

  using S = ImtSet<PackedString, PackedStringLess, Counted, Adaptive<UnitValue>>;
  S set = S{}.InsertBatch({"b", "a", "a"});
  auto same = set.InsertBatch({"b", "a"});
  Check(set.Size() == 2 && same.Size() == 2 && same.ContainsAs(std::string_view("a")),
        "batch insert deduplicates old and new members");
  auto larger = set.InsertBatch({"d", "b", "c"});
  Check(larger.Size() == 4 && !set.Contains("c"), "set batch can promote");

  using Wide = Adaptive<PackedString, CompactPolicy<4, 100000>>;
  const std::string large(70000, 'z');
  auto wide = Wide::FromSortedUniqueEntries({{"a", large}, {"b", "end"}});
  Check(wide.DebugIsCompactForTest() && wide.FindView("a") == large && wide.FindView("b") == "end",
        "32-bit offsets reach past 64 KiB");
  for (auto invalid : {std::vector<Wide::Entry>{{"b", ""}, {"a", ""}},
                       std::vector<Wide::Entry>{{"b", ""}, {"b", ""}}}) {
    bool rejected = false;
    try {
      (void)Wide::FromSortedUniqueEntries(std::move(invalid));
    } catch (const std::invalid_argument&) {
      rejected = true;
    }
    Check(rejected, "sorted builder rejects duplicate or unsorted entries");
  }
}

void BatchErase() {
  using T = Adaptive<PackedString, CompactPolicy<3, 128>>;
  const T old = T{}.SetBatch({{"a", "one"}, {"b", "two"}, {"c", "three"}});
  const auto held = old.FindView("c");
  const std::vector<std::string_view> remove{"c", "missing", "a", "c"};
  const auto initial_allocations = Counted::Counter::created.load();
  const T kept = old.EraseBatch(remove.begin(), remove.end());
  Check(Counted::Counter::created == initial_allocations + 1 && kept.Size() == 1 &&
            kept.FindView("b") == "two" && held == "three",
        "batch erase retains one compact version and preserves the old view");
  const std::vector<std::string_view> all{"b", "a", "c"};
  const T same = kept.EraseBatch(remove.begin(), remove.end());
  const T empty = old.EraseBatch(all.begin(), all.end());
  Check(same.Size() == 1 && empty.Empty() && Counted::Counter::created == initial_allocations + 1,
        "unchanged and empty results do not allocate a compact block");
  const T tree = old.Set("d", "four").EraseBatch(remove.begin(), remove.end());
  Check(!tree.DebugIsCompactForTest() && tree.Size() == 2 && tree.FindView("d") == "four",
        "batch erase keeps a nonempty AVL promoted");
  const std::vector<std::string_view> rest{"b", "d"};
  Check(tree.EraseBatch(rest.begin(), rest.end()).Set("a", "one").DebugIsCompactForTest(),
        "emptying an AVL in one batch resets the storage policy");
}

void NullCStringBatchErase() {
  const auto compact = Adaptive<PackedString>{}.Set("", "empty").Set("a", "one");
  const auto promoted = compact.Set("b", "two");
  const std::vector<const char*> remove{nullptr, "missing"};
  for (const auto* version : {&compact, &promoted}) {
    const auto kept = version->EraseBatch(remove.begin(), remove.end());
    Check(!kept.Contains("") && kept.FindView("a") == "one" && version->FindView("") == "empty",
          "batch erasure removes the empty key without changing the original version");
  }
}

void ViewSingleKeyAndAvlBatchZeroTempAllocs() {
  using HTree = Adaptive<PackedString, CompactPolicy<4, 512>>;
  using HMap = ImtMap<PackedString, PackedString, PackedStringLess, Counted, HTree>;
  using STree = Adaptive<UnitValue, CompactPolicy<2, 512>>;
  using SSet = ImtSet<PackedString, PackedStringLess, Counted, STree>;
  using ZTree = Adaptive<double, CompactPolicy<2, 512>>;
  using ZMap = ImtMap<PackedString, double, PackedStringLess, Counted, ZTree>;

  const std::string long_k1(32, 'k');
  const std::string long_k2(32, 'm');
  const std::string long_k3(32, 'p');
  const std::string long_missing(32, 'z');
  const std::string long_v1(64, 'v');
  const std::string long_v2(64, 'w');

  // Compact hash SetView allocates only the CompactBlock itself (1 allocation).
  HMap h;
  std::size_t before = g_alloc_count;
  h = h.SetView(long_k1, long_v1);
  Check(g_alloc_count - before == 1, "compact hash SetView does not allocate temp PackedStrings");
  before = g_alloc_count;
  h = h.SetView(long_k1, long_v2);
  Check(g_alloc_count - before == 1 && h.FindView(long_k1) == long_v2,
        "compact hash overwrite SetView allocates only one block");

  // Compact & promoted set InsertView duplicate and EraseView/EraseBatch miss allocate 0.
  SSet s = SSet{}.InsertView(long_k1).value();
  before = g_alloc_count;
  Check(!s.InsertView(long_k1).has_value() && g_alloc_count == before,
        "compact set duplicate InsertView allocates nothing");
  const std::vector<std::string_view> missing_batch{long_missing, long_k3};
  before = g_alloc_count;
  Check(!s.EraseView(long_missing).has_value() && g_alloc_count == before,
        "compact set missing EraseView allocates nothing");

  // Promote set to AVL (limit is 2 entries).
  s = s.InsertView(long_k2).value().InsertView(long_k3).value();
  before = g_alloc_count;
  Check(!s.InsertView(long_k1).has_value() && g_alloc_count == before,
        "AVL set duplicate InsertView allocates nothing");
  const std::vector<std::string_view> dup_batch{long_k1, long_k2};
  before = g_alloc_count;
  auto s_same = s.InsertBatchViews(dup_batch.size(), [&](std::size_t i) { return dup_batch[i]; });
  Check(s_same.Size() == s.Size() && g_alloc_count == before,
        "AVL set duplicate InsertBatchViews allocates nothing");
  const std::vector<std::string_view> miss_only{long_missing,
                                                std::string_view("absent-long-member-1234567890")};
  before = g_alloc_count;
  auto s_erased_miss = s.EraseBatch(miss_only.begin(), miss_only.end());
  Check(s_erased_miss.Size() == s.Size() && g_alloc_count == before,
        "AVL set missing EraseBatch allocates nothing");
  before = g_alloc_count;
  auto s_erased_one = s.EraseBatch(missing_batch.begin(), missing_batch.begin() + 1);
  Check(s_erased_one.Size() == s.Size() && g_alloc_count == before,
        "AVL set single-element missing EraseBatch allocates nothing");

  // ZSet SetView on compact allocates 1 block, and on AVL overwrites without allocating key.
  ZMap z;
  before = g_alloc_count;
  z = z.SetView(long_k1, 1.5);
  Check(g_alloc_count - before == 1 && *z.FindAs(std::string_view(long_k1)) == 1.5,
        "compact zset SetView allocates only one block");
  z = z.SetView(long_k2, 2.5).SetView(long_k3, 3.5);
  z = z.SetView(long_k1, 9.5);
  Check(*z.FindAs(std::string_view(long_k1)) == 9.5, "AVL zset SetView updates existing member");
}

void ConcurrentSnapshots() {
  using T = Adaptive<PackedString>;
  const T old = T{}.Set("a", "original");
  std::thread reader([old] {
    for (int i = 0; i < 10000; ++i) {
      // Intentionally exercises concurrent refcount copy.
      // NOLINTNEXTLINE(performance-unnecessary-copy-initialization)
      const auto copy = old;
      Check(copy.FindView("a") == "original", "reader keeps a stable compact version");
    }
  });
  for (int i = 0; i < 500; ++i) {
    auto promoted = old.Set("b", "two").Set("c", "three");
    Check(promoted.Size() == 3, "writer publishes an independent version");
  }
  reader.join();
}
}  // namespace

int main() {
  try {
    static_assert(sizeof(ImmutableTree<PackedString, double, PackedStringLess>) == 8);
    static_assert(sizeof(Adaptive<double>) == 16);
    LookupUsesOriginalKey();
    NullCStringLookup();
    OversizeViewComparison();
    WritesAcceptKeyComparators();
    CheckThresholds(PackedString(""), 22);
    CheckThresholds(UnitValue{}, 20);
    CheckThresholds(3.0, 28);
    HashViewsAndBatch();
    ScoresSetsAndLargeOffsets();
    BatchErase();
    NullCStringBatchErase();
    ViewSingleKeyAndAvlBatchZeroTempAllocs();
    ConcurrentSnapshots();
    Check(Counted::Counter::live == 0, "all compact blocks and tree nodes released");
    std::cout << "adaptive_immutable_tree_test passed\n";
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
