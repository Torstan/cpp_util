#include "immutable_container/immutable_tree.h"

#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "immutable_container/packed_string.h"
#include "immutable_container/ref_count_policy.h"

namespace {

template <typename T, typename U>
void RequireEqual(const T& actual, const U& expected, const std::string& message) {
  if (!(actual == expected)) {
    throw std::runtime_error(message);
  }
}

void Require(bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

template <typename Func>
void RequireThrowsInvalidArgument(Func func, const std::string& message) {
  try {
    func();
  } catch (const std::invalid_argument&) {
    return;
  }
  throw std::runtime_error(message);
}

immutable_container::ImmutableTree<int, std::string> BuildTree(
    const std::vector<std::pair<int, std::string>>& values) {
  immutable_container::ImmutableTree<int, std::string> tree;
  for (const auto& item : values) {
    auto next = tree.Insert(item.first, item.second);
    Require(next.has_value(), "BuildTree insert succeeds");
    tree = *next;
  }
  return tree;
}

void TestEmptyTree() {
  immutable_container::ImmutableTree<int, std::string> tree;

  Require(tree.Empty(), "empty tree reports Empty");
  RequireEqual(tree.Size(), std::size_t{0}, "empty tree size is zero");
  RequireEqual(tree.Height(), 0, "empty tree height is zero");
  Require(!tree.Contains(7), "empty tree does not contain a key");
  Require(tree.Find(7) == nullptr, "empty tree Find returns nullptr");
  Require(tree.ToVector().empty(), "empty tree ToVector is empty");
}

struct WrappedKey {
  int value;
};

struct WrappedKeyLess {
  bool operator()(const WrappedKey& lhs, const WrappedKey& rhs) const {
    return lhs.value < rhs.value;
  }
};

void TestInsertPersistenceAndDuplicateFailure() {
  immutable_container::ImmutableTree<int, std::string> empty;

  auto maybe_one = empty.Insert(2, "two");
  Require(maybe_one.has_value(), "insert into empty tree succeeds");
  const auto& tree_one = *maybe_one;

  Require(empty.Empty(), "original empty tree remains empty after insert");
  Require(!empty.Contains(2), "original empty tree does not contain inserted key");
  RequireEqual(tree_one.Size(), std::size_t{1}, "one-node tree size");
  RequireEqual(tree_one.Height(), 1, "one-node tree height");
  Require(tree_one.Contains(2), "new tree contains inserted key");
  RequireEqual(*tree_one.Find(2), std::string("two"), "new tree stores inserted value");

  auto duplicate = tree_one.Insert(2, "second two");
  Require(!duplicate.has_value(), "duplicate Insert returns nullopt");
  RequireEqual(*tree_one.Find(2), std::string("two"), "duplicate Insert does not change tree");

  auto maybe_three = tree_one.Insert(1, "one");
  Require(maybe_three.has_value(), "second insert succeeds");
  const auto& tree_two = *maybe_three;

  Require(!tree_one.Contains(1), "previous version does not contain later key");
  Require(tree_two.Contains(1), "new version contains later key");

  const std::vector<std::pair<int, std::string>> expected = {
      {1, "one"},
      {2, "two"},
  };
  Require(tree_two.ToVector() == expected, "ToVector returns sorted key-value pairs");
}

void TestComparatorDoesNotRequireKeyEquality() {
  immutable_container::ImmutableTree<WrappedKey, std::string, WrappedKeyLess> tree;

  auto maybe_one = tree.Insert(WrappedKey{1}, "one");
  Require(maybe_one.has_value(), "custom comparator insert succeeds");
  const auto& with_one = *maybe_one;

  Require(with_one.Contains(WrappedKey{1}), "custom comparator contains inserted key");
  RequireEqual(*with_one.Find(WrappedKey{1}), std::string("one"),
               "custom comparator find returns value");

  auto duplicate = with_one.Insert(WrappedKey{1}, "duplicate one");
  Require(!duplicate.has_value(), "custom comparator detects duplicate without operator==");
}

void TestUpdateAndSetCreateNewVersions() {
  const auto tree = BuildTree({{2, "two"}, {1, "one"}, {3, "three"}});

  auto missing_update = tree.Update(9, "nine");
  Require(!missing_update.has_value(), "Update of missing key returns nullopt");

  auto maybe_updated = tree.Update(2, "TWO");
  Require(maybe_updated.has_value(), "Update of existing key succeeds");
  const auto& updated = *maybe_updated;

  RequireEqual(*tree.Find(2), std::string("two"), "Update leaves old version unchanged");
  RequireEqual(*updated.Find(2), std::string("TWO"), "Update changes value in new version");
  RequireEqual(updated.Size(), tree.Size(), "Update keeps size unchanged");

  const auto set_existing = tree.Set(3, "THREE");
  RequireEqual(*tree.Find(3), std::string("three"), "Set existing leaves old version unchanged");
  RequireEqual(*set_existing.Find(3), std::string("THREE"), "Set existing changes new version");
  RequireEqual(set_existing.Size(), tree.Size(), "Set existing keeps size unchanged");

  const auto set_missing = tree.Set(4, "four");
  Require(!tree.Contains(4), "Set missing leaves old version without key");
  RequireEqual(*set_missing.Find(4), std::string("four"), "Set missing inserts in new version");
  RequireEqual(set_missing.Size(), tree.Size() + 1, "Set missing increases new version size");
}

void TestEraseCreatesNewVersions() {
  const auto tree = BuildTree({
      {4, "four"},
      {2, "two"},
      {6, "six"},
      {1, "one"},
      {3, "three"},
      {5, "five"},
      {7, "seven"},
  });

  auto missing_erase = tree.Erase(9);
  Require(!missing_erase.has_value(), "Erase of missing key returns nullopt");

  auto maybe_without_leaf = tree.Erase(1);
  Require(maybe_without_leaf.has_value(), "Erase leaf succeeds");
  const auto& without_leaf = *maybe_without_leaf;
  Require(tree.Contains(1), "Erase leaf leaves old version unchanged");
  Require(!without_leaf.Contains(1), "Erase leaf removes key in new version");
  RequireEqual(without_leaf.Size(), tree.Size() - 1, "Erase leaf decreases size");

  auto maybe_without_one_child = without_leaf.Erase(2);
  Require(maybe_without_one_child.has_value(), "Erase one-child node succeeds");
  const auto& without_one_child = *maybe_without_one_child;
  Require(without_leaf.Contains(2), "Erase one-child leaves previous version unchanged");
  Require(!without_one_child.Contains(2), "Erase one-child removes key in new version");

  auto maybe_without_two_children = tree.Erase(4);
  Require(maybe_without_two_children.has_value(), "Erase two-child node succeeds");
  const auto& without_two_children = *maybe_without_two_children;
  Require(tree.Contains(4), "Erase two-child leaves old version unchanged");
  Require(!without_two_children.Contains(4), "Erase two-child removes key in new version");

  const std::vector<std::pair<int, std::string>> expected = {
      {1, "one"}, {2, "two"}, {3, "three"}, {5, "five"}, {6, "six"}, {7, "seven"},
  };
  Require(without_two_children.ToVector() == expected,
          "Erase two-child keeps sorted key-value order");
}

void TestAvlBalancingForSortedInput() {
  immutable_container::ImmutableTree<int, std::string> tree;
  for (int i = 1; i <= 100; ++i) {
    auto next = tree.Insert(i, std::to_string(i));
    Require(next.has_value(), "sorted Insert succeeds");
    tree = *next;
  }

  RequireEqual(tree.Size(), std::size_t{100}, "sorted insertion size");
  Require(tree.Height() > 6 && tree.Height() < 9,
          "AVL height remains logarithmic for sorted insertion");
  for (int i = 1; i <= 100; ++i) {
    RequireEqual(*tree.Find(i), std::to_string(i), "AVL tree finds key");
  }

  const auto left_right = BuildTree({{3, "three"}, {1, "one"}, {2, "two"}});
  const std::vector<std::pair<int, std::string>> expected_lr = {
      {1, "one"},
      {2, "two"},
      {3, "three"},
  };
  Require(left_right.ToVector() == expected_lr, "left-right rotation preserves order");
  Require(left_right.Height() <= 2, "left-right rotation balances height");

  const auto right_left = BuildTree({{1, "one"}, {3, "three"}, {2, "two"}});
  Require(right_left.ToVector() == expected_lr, "right-left rotation preserves order");
  Require(right_left.Height() <= 2, "right-left rotation balances height");
}

void TestFromSortedUniqueEntriesBuildsBalancedTree() {
  using Tree = immutable_container::ImmutableTree<int, std::string>;
  std::vector<std::pair<int, std::string>> entries;
  for (int i = 1; i <= 15; ++i) {
    entries.push_back({i, "v" + std::to_string(i)});
  }

  const Tree tree = Tree::FromSortedUniqueEntries(std::move(entries));
  RequireEqual(tree.Size(), std::size_t{15}, "bulk tree size");
  RequireEqual(tree.Height(), 4, "bulk tree height for 15 entries");
  RequireEqual(*tree.Find(1), std::string("v1"), "bulk tree finds first key");
  RequireEqual(*tree.Find(8), std::string("v8"), "bulk tree finds middle key");
  RequireEqual(*tree.Find(15), std::string("v15"), "bulk tree finds last key");

  const auto values = tree.ToVector();
  RequireEqual(values.front().first, 1, "bulk tree vector first key");
  RequireEqual(values.back().first, 15, "bulk tree vector last key");
}

void TestFromSortedUniqueEntriesRejectsInvalidInput() {
  using Tree = immutable_container::ImmutableTree<int, std::string>;

  RequireThrowsInvalidArgument(
      [] {
        Tree::FromSortedUniqueEntries({
            {2, "two"},
            {1, "one"},
        });
      },
      "bulk tree rejects unsorted entries");

  RequireThrowsInvalidArgument(
      [] {
        Tree::FromSortedUniqueEntries({
            {1, "one"},
            {1, "ONE"},
        });
      },
      "bulk tree rejects duplicate entries");
}

struct CountingRefCount {
  class Counter {
   public:
    Counter() {
      ++live;
      ++created;
    }

    Counter(const Counter&) {
      ++live;
      ++created;
    }

    Counter& operator=(const Counter&) { return *this; }

    ~Counter() { --live; }

    void Retain() const {
      ++operations;
      inner_.Retain();
    }

    bool Release() const {
      ++operations;
      return inner_.Release();
    }

    std::size_t Load() const { return inner_.Load(); }

    inline static std::size_t operations = 0;
    inline static std::size_t live = 0;
    inline static std::size_t created = 0;

   private:
    immutable_container::NonAtomicRefCount::Counter inner_;
  };
};

void TestSharedNodeObservation() {
  using Tree =
      immutable_container::ImmutableTree<int, std::string, std::less<int>, CountingRefCount>;
  const auto tree = Tree::FromSortedUniqueEntries({
      {1, "one"},
      {2, "two"},
      {3, "three"},
      {4, "four"},
      {5, "five"},
      {6, "six"},
      {7, "seven"},
  });

  const auto created_before_copy = CountingRefCount::Counter::created;
  const auto ops_before_copy = CountingRefCount::Counter::operations;
  // Intentionally retains second handle to verify root refcount sharing.
  // NOLINTNEXTLINE(performance-unnecessary-copy-initialization)
  const auto copied = tree;
  (void)copied;
  RequireEqual(CountingRefCount::Counter::created, created_before_copy,
               "copying a tree allocates no new nodes");
  RequireEqual(CountingRefCount::Counter::operations, ops_before_copy + 1,
               "copying a tree retains shared root pointer");

  const auto created_before_insert = CountingRefCount::Counter::created;
  auto maybe_inserted = tree.Insert(8, "eight");
  Require(maybe_inserted.has_value(), "insert for sharing test succeeds");
  const auto& inserted = *maybe_inserted;
  const std::size_t insert_allocs = CountingRefCount::Counter::created - created_before_insert;
  Require(insert_allocs > 0 && insert_allocs < inserted.Size(),
          "new version allocates only path nodes and shares untouched subtrees");

  const auto created_before_update = CountingRefCount::Counter::created;
  auto maybe_updated = tree.Update(7, "SEVEN");
  Require(maybe_updated.has_value(), "update for sharing test succeeds");
  const auto& updated = *maybe_updated;
  const std::size_t update_allocs = CountingRefCount::Counter::created - created_before_update;
  Require(update_allocs > 0 && update_allocs < updated.Size(),
          "updated version allocates only path nodes and shares untouched subtrees");
}

void TestIntrusiveRefCountPolicyParameterAndLiveNodes() {
  using AtomicTree = immutable_container::ImmutableTree<int, std::string, std::less<int>,
                                                        immutable_container::AtomicRefCount>;

  AtomicTree atomic_tree;
  auto atomic_one = atomic_tree.Insert(1, "one");
  Require(atomic_one.has_value(), "atomic policy tree Insert succeeds");
  RequireEqual(*atomic_one->Find(1), std::string("one"), "atomic policy tree Find works");

  using Tree =
      immutable_container::ImmutableTree<int, std::string, std::less<int>, CountingRefCount>;
  const std::size_t before = CountingRefCount::Counter::live;
  {
    Tree tree;
    auto one = tree.Insert(1, "one");
    Require(one.has_value(), "live node test first insert succeeds");
    auto two = one->Insert(2, "two");
    Require(two.has_value(), "live node test second insert succeeds");
    auto three = two->Set(3, "three");
    Require(three.Contains(3), "live node test Set succeeds");
    Require(CountingRefCount::Counter::live > before,
            "live node count increases while versions are alive");
  }
  RequireEqual(CountingRefCount::Counter::live, before,
               "all intrusive tree nodes are released after scope");
}

void TestInsertUpdateEraseMoveWithoutExtraRefCounts() {
  using Tree =
      immutable_container::ImmutableTree<int, std::string, std::less<int>, CountingRefCount>;
  Tree empty;
  const auto before_insert = CountingRefCount::Counter::operations;
  auto one = empty.Insert(1, "one");
  Require(one.has_value(), "insert into empty tree succeeds");
  RequireEqual(CountingRefCount::Counter::operations, before_insert,
               "ImmutableTree::Insert moves root without extra Retain/Release");

  const auto before_update = CountingRefCount::Counter::operations;
  auto updated = one->Update(1, "ONE");
  Require(updated.has_value(), "update single-node tree succeeds");
  RequireEqual(CountingRefCount::Counter::operations, before_update,
               "ImmutableTree::Update moves root without extra Retain/Release");

  const auto before_erase = CountingRefCount::Counter::operations;
  auto erased = updated->Erase(1);
  Require(erased.has_value() && erased->Empty(), "erase single-node tree succeeds");
  RequireEqual(CountingRefCount::Counter::operations, before_erase,
               "ImmutableTree::Erase moves empty root without extra Retain/Release");
}

void TestFindBorrowsNodesWithoutChangingRefCounts() {
  using Tree =
      immutable_container::ImmutableTree<int, std::string, std::less<int>, CountingRefCount>;
  const auto original = Tree::FromSortedUniqueEntries({{1, "one"}, {2, "two"}, {3, "three"}});
  const auto updated = original.Set(3, "THREE");
  const auto before_lookup = CountingRefCount::Counter::operations;

  const auto find = &Tree::Find;
  const auto* old_value = (original.*find)(3);
  const auto* new_value = updated.Find(3);
  Require(old_value != nullptr && *old_value == "three", "old snapshot's value remains readable");
  Require(new_value != nullptr && *new_value == "THREE", "updated snapshot has the new value");
  Require(updated.Find(4) == nullptr, "lookup misses above the greatest key");
  RequireEqual(CountingRefCount::Counter::operations, before_lookup,
               "Find does not retain or release nodes along the path");
}

void TestPackedStringTreeNodeLayoutBudget() {
  static_assert(
      std::is_same_v<
          decltype(std::declval<const immutable_container::ImmutableTree<int, int>&>().Size()),
          std::size_t>,
      "ImmutableTree::Size must return std::size_t");
#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
  using PackedString = immutable_container::PackedString;
  using Tree = immutable_container::ImmutableTree<PackedString, PackedString>;

  Require(Tree::DebugNodeBytesForTest() <= 64, "packed ImmutableTree node stays within 64 bytes");
#endif
}

void TestForEachOnEmptyTreeDoesNothing() {
  immutable_container::ImmutableTree<int, std::string> tree;
  std::size_t count = 0;
  tree.ForEach([&count](const int&, const std::string&) { ++count; });
  RequireEqual(count, std::size_t{0}, "ForEach on empty tree never invokes callback");
}

void TestForEachVisitsAllInAscendingOrder() {
  const auto tree = BuildTree({{3, "c"}, {1, "a"}, {4, "d"}, {5, "e"}, {2, "b"}});
  std::vector<std::pair<int, std::string>> seen;
  tree.ForEach(
      [&seen](const int& key, const std::string& value) { seen.emplace_back(key, value); });
  RequireEqual(seen.size(), std::size_t{5}, "ForEach visits every key once");
  for (std::size_t i = 1; i < seen.size(); ++i) {
    Require(seen[i - 1].first < seen[i].first, "ForEach yields keys in strictly ascending order");
  }
  Require(seen == tree.ToVector(), "ForEach output matches ToVector");
}

void TestForEachUntilStopsOnFalseAndReportsCompletion() {
  const auto tree = BuildTree({{1, "a"}, {2, "b"}, {3, "c"}, {4, "d"}, {5, "e"}});

  std::vector<int> seen_full;
  const bool full_walk = tree.ForEachUntil([&seen_full](const int& key, const std::string&) {
    seen_full.push_back(key);
    return true;
  });
  Require(full_walk, "ForEachUntil returns true when never stopped");
  RequireEqual(seen_full.size(), std::size_t{5}, "ForEachUntil completes when always true");

  std::vector<int> seen_stopped;
  const bool stopped = tree.ForEachUntil([&seen_stopped](const int& key, const std::string&) {
    seen_stopped.push_back(key);
    return key < 3;
  });
  Require(!stopped, "ForEachUntil returns false when callback returns false");
  RequireEqual(seen_stopped.size(), std::size_t{3},
               "ForEachUntil stops immediately after the false-returning call");
  RequireEqual(seen_stopped.back(), 3, "ForEachUntil includes the key that triggered stop");
}

void TestForEachRespectsCustomComparator() {
  immutable_container::ImmutableTree<int, std::string, std::greater<int>> tree;
  for (const auto& item : std::vector<std::pair<int, std::string>>{{1, "a"}, {3, "c"}, {2, "b"}}) {
    auto next = tree.Insert(item.first, item.second);
    Require(next.has_value(), "Insert into greater-ordered tree succeeds");
    tree = *next;
  }
  std::vector<int> seen;
  tree.ForEach([&seen](const int& key, const std::string&) { seen.push_back(key); });
  RequireEqual(seen.size(), std::size_t{3}, "ForEach with greater visits all keys");
  Require(seen[0] == 3 && seen[1] == 2 && seen[2] == 1,
          "ForEach yields keys in Comp order (descending here)");
}

void TestTransparentSetAsAndEraseAs() {
  using PackedString = immutable_container::PackedString;
  using Tree = immutable_container::ImmutableTree<PackedString, std::string,
                                                  immutable_container::PackedStringLess>;

  Tree t;
  std::string payload(64, 'a');
  t = t.SetAs(std::string_view("long_key_alpha_0001"), std::move(payload));
  Require(t.Size() == 1, "SetAs inserts via string_view");
  Require(t.FindAs(std::string_view("long_key_alpha_0001")) != nullptr &&
              *t.FindAs(std::string_view("long_key_alpha_0001")) == std::string(64, 'a'),
          "SetAs stores moved value");

  std::string replacement(64, 'b');
  const Tree updated = t.SetAs(std::string_view("long_key_alpha_0001"), std::move(replacement));
  RequireEqual(*t.FindAs(std::string_view("long_key_alpha_0001")), std::string(64, 'a'),
               "SetAs keeps earlier version intact");
  RequireEqual(*updated.FindAs(std::string_view("long_key_alpha_0001")), std::string(64, 'b'),
               "SetAs overwrites existing key via string_view");

  Require(!updated.EraseAs(std::string_view("missing_key_000000")).has_value(),
          "EraseAs returns nullopt for missing key");
  const auto erased = updated.EraseAs(std::string_view("long_key_alpha_0001"));
  Require(erased.has_value() && erased->Empty(), "EraseAs removes existing key via string_view");
}

}  // namespace

int main() {
  try {
    TestEmptyTree();
    TestInsertPersistenceAndDuplicateFailure();
    TestComparatorDoesNotRequireKeyEquality();
    TestUpdateAndSetCreateNewVersions();
    TestEraseCreatesNewVersions();
    TestAvlBalancingForSortedInput();
    TestFromSortedUniqueEntriesBuildsBalancedTree();
    TestFromSortedUniqueEntriesRejectsInvalidInput();
    TestSharedNodeObservation();
    TestIntrusiveRefCountPolicyParameterAndLiveNodes();
    TestFindBorrowsNodesWithoutChangingRefCounts();
    TestInsertUpdateEraseMoveWithoutExtraRefCounts();
    TestPackedStringTreeNodeLayoutBudget();
    TestForEachOnEmptyTreeDoesNothing();
    TestForEachVisitsAllInAscendingOrder();
    TestForEachUntilStopsOnFalseAndReportsCompletion();
    TestForEachRespectsCustomComparator();
    TestTransparentSetAsAndEraseAs();
    std::cout << "immutable_tree_test passed\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << "\n";
    return 1;
  }
}
