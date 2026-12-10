#include <atomic>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "immutable_container/adaptive_immutable_tree.h"
#include "immutable_container/imt_map.h"
#include "immutable_container/imt_set.h"

namespace immutable_container {
using ViewHashTree = AdaptiveImmutableTree<PackedString, PackedString>;
template class ImtMap<PackedString, PackedString, PackedStringLess, NonAtomicRefCount, ViewHashTree>;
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
  struct Counter : AtomicRefCount::Counter {
    Counter() { ++live; ++created; }
    ~Counter() { --live; }
    inline static std::atomic<int> live{0};
    inline static std::atomic<int> created{0};
  };
};

template <class V, class P = CompactPolicy<2, 64>, class C = PackedStringLess>
using Adaptive = AdaptiveImmutableTree<PackedString, V, C, Counted, P>;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

struct BinaryLiteralLess : PackedStringLess {
  using PackedStringLess::operator();
  // A view queries the text prefix. Arrays and stored keys compare all bytes.
  static std::string_view Prefix(std::string_view view) {
    return view.substr(0, view.find('\0'));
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
  static_assert(std::is_invocable_v<decltype(&Block::Locate<PackedStringLess>),
                                    const Block&, const char*, const PackedStringLess&>);
  using Compact = Adaptive<PackedString, CompactPolicy<2, 256>, BinaryLiteralLess>;
  using Avl = ImmutableTree<PackedString, PackedString, BinaryLiteralLess>;
  const PackedString binary("a\0b", 3);
  const auto compact = Compact{}.Set("a", "prefix").Set(binary, "full");
  const auto promoted = compact.Set("c", "third");
  const auto avl = Avl{}.Set("a", "prefix").Set(binary, "full");
  Check(compact.FindView("a\0b") == "full" && promoted.FindView("a\0b") == "full" &&
            avl.FindView("a\0b") == "full", "view lookup honors the binary literal comparator");
  const std::vector<PackedString> erase{binary, "missing"};
  const auto kept = compact.EraseBatch(erase.begin(), erase.end());
  Check(kept.Size() == 1 && kept.Contains(PackedString("a")),
        "batch erasure compares input as stored keys");

  using Scores = Adaptive<double, CompactPolicy<2, 256>, BinaryLiteralLess>;
  const auto scores = Scores{}.Set("a", 1.).Set(binary, 2.);
  const auto tree_scores = scores.Set("c", 3.);
  const auto* compact_score = scores.FindAs("a\0b");
  const auto* promoted_score = tree_scores.FindAs("a\0b");
  Check(compact_score && *compact_score == 2. && promoted_score && *promoted_score == 2.,
        "score lookup honors the same comparator before and after promotion");
}

struct SameKeyLess {
  template <typename K>
  bool operator()(const K& left, const K& right) const { return left.View() < right.View(); }
};

void WritesAcceptKeyComparators() {
  using Opaque = Adaptive<double, CompactPolicy<2, 256>, SameKeyLess>;
  const auto small = Opaque{}.Set("b", 2.).Set("a", 1.);
  Check(small.Contains("b") && small.Size() == 2, "ordinary writes require only key comparison");

  auto order = [descending = true](const PackedString& a, const PackedString& b) {
    return descending ? b < a : a < b;
  };
  using Ordered = Adaptive<double, CompactPolicy<1, 256>, decltype(order)>;
  const auto one = Ordered::FromSortedUniqueEntries({{"a", 1.}}, order);
  const auto two = one.Insert("b", 2.).value();
  const auto updated = two.Update("a", 3.).value();
  const auto kept = updated.Erase("b").value();
  Check(two.ToVector().at(0).first == "b" && *one.Find("a") == 1. &&
            kept.Size() == 1 && *kept.Find("a") == 3.,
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
  Check(one.DebugIsCompactForTest() && two.DebugIsCompactForTest() &&
            !three.DebugIsCompactForTest(), "inclusive entry budget");
  Check(!two.Insert("a", value) && !two.Update("absent", value) &&
            !two.Erase("absent"), "strict operations reject before changing state");
  Check(three.Size() == 3 && !one.Contains("a") && !two.Contains("c"),
        "promotion preserves previous versions");
  T shrunk = *three.Erase("c");
  Check(!shrunk.DebugIsCompactForTest(), "nonempty AVL stays promoted");
  T empty = *shrunk.Erase("b")->Erase("a");
  Check(empty.Empty() && !empty.DebugIsCompactForTest() &&
            empty.Set("x", value).DebugIsCompactForTest(), "last removal resets policy");
}

void HashViewsAndBatch() {
  using T = Adaptive<PackedString, CompactPolicy<8, 256>>;
  using M = ImtMap<PackedString, PackedString, PackedStringLess, Counted, T>;
  const std::vector<std::string> keys = {
      "", std::string("\0", 1), "1", "10", "2", std::string(1, char(0x80)),
      std::string(1, char(0xff))};
  std::vector<M::Entry> inputs;
  for (auto it = keys.rbegin(); it != keys.rend(); ++it) inputs.emplace_back(*it, *it);
  const std::string long_value(40, 'v');
  inputs.emplace_back("10", long_value);
  M hash = M{}.SetBatch(std::move(inputs));
  const auto held = hash.FindView(std::string_view("10"));
  Check(held == long_value && hash.FindView(PackedString("")) == "" &&
            !hash.FindView("missing"), "present empty, absent, last input wins");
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
  Check(!hash.ForEachUntil([&](const auto&, const auto&) { return ++visits < 2; }) &&
            visits == 2, "compact early stop");
  hash = M{};
  Check(copy.View() == long_value && owned[3].second.View() == long_value,
        "exports and callback copies own their bytes");
}

void ScoresSetsAndLargeOffsets() {
  using Z = Adaptive<double>;
  const Z old = Z{}.SetBatch({{"b", 0.25}, {"a", 4.0}, {"b", -1.5}});
  const double* score = old.FindAs(std::string_view("b"));
  Z next = old.Set("c", 3.);
  Check(old.DebugIsCompactForTest() && score && *score == -1.5 &&
            !next.DebugIsCompactForTest() && *next.Find(PackedString("a")) == 4.,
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
  Check(wide.DebugIsCompactForTest() && wide.FindView("a") == large &&
            wide.FindView("b") == "end", "32-bit offsets reach past 64 KiB");
  for (auto invalid : {std::vector<Wide::Entry>{{"b", ""}, {"a", ""}},
                       std::vector<Wide::Entry>{{"b", ""}, {"b", ""}}}) {
    bool rejected = false;
    try { (void)Wide::FromSortedUniqueEntries(std::move(invalid)); }
    catch (const std::invalid_argument&) { rejected = true; }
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
  Check(Counted::Counter::created == initial_allocations + 1 &&
            kept.Size() == 1 && kept.FindView("b") == "two" && held == "three",
        "batch erase retains one compact version and preserves the old view");
  const std::vector<std::string_view> all{"b", "a", "c"};
  const T same = kept.EraseBatch(remove.begin(), remove.end());
  const T empty = old.EraseBatch(all.begin(), all.end());
  Check(same.Size() == 1 && empty.Empty() &&
            Counted::Counter::created == initial_allocations + 1,
        "unchanged and empty results do not allocate a compact block");
  const T tree = old.Set("d", "four").EraseBatch(remove.begin(), remove.end());
  Check(!tree.DebugIsCompactForTest() && tree.Size() == 2 && tree.FindView("d") == "four",
        "batch erase keeps a nonempty AVL promoted");
  const std::vector<std::string_view> rest{"b", "d"};
  Check(tree.EraseBatch(rest.begin(), rest.end()).Set("a", "one").DebugIsCompactForTest(),
        "emptying an AVL in one batch resets the storage policy");
}

void ConcurrentSnapshots() {
  using T = Adaptive<PackedString>;
  const T old = T{}.Set("a", "original");
  std::thread reader([old] {
    for (int i = 0; i < 10000; ++i) {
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
    WritesAcceptKeyComparators();
    CheckThresholds(PackedString(""), 22);
    CheckThresholds(UnitValue{}, 20);
    CheckThresholds(3.0, 28);
    HashViewsAndBatch();
    ScoresSetsAndLargeOffsets();
    BatchErase();
    ConcurrentSnapshots();
    Check(Counted::Counter::live == 0, "all compact blocks and tree nodes released");
    std::cout << "adaptive_immutable_tree_test passed\n";
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
