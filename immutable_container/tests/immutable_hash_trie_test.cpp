#include "immutable_container/immutable_hash_trie.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "immutable_container/imt_map.h"
#include "immutable_container/imt_set.h"

namespace {
using namespace immutable_container;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

struct Counted {
  struct Counter {
    Counter() { ++live; }
    ~Counter() { --live; }
    void Retain() const noexcept { inner_.Retain(); }
    bool Release() const noexcept { return inner_.Release(); }
    std::size_t Load() const noexcept { return inner_.Load(); }
    AtomicRefCount::Counter inner_;
    inline static std::atomic<int> live{0};
  };
};

struct ConstantHash {
  std::uint64_t operator()(std::string_view) const noexcept { return 0; }
};

struct PrefixCollisionHash {
  std::uint64_t operator()(std::string_view key) const noexcept {
    // Same lower 12 bits (3 levels of 4-bit or 4 levels of 3-bit), distinct upper bits.
    return (StringHash64{}(key) << 12U) | 0x5A3ULL;
  }
};

template <typename Hash>
bool IsTrie(const Hash& hash) {
  return !hash.Empty() && !hash.IsCompact();
}

template <std::size_t BranchBits>
void TestBasicLifecycleAndPromotion() {
  using SmallPolicy = HashTriePolicy<4, 256, BranchBits, 4, 128>;
  using Hash = AdaptiveImmutableHash<PackedString, Counted, SmallPolicy>;
  using Set = AdaptiveImmutableHash<UnitValue, Counted, SmallPolicy>;
  using ZSet = AdaptiveImmutableHash<double, Counted, SmallPolicy>;

  Check(Counted::Counter::live.load() == 0, "starts with zero live allocations");
  {
    Hash h;
    Check(h.Empty() && h.Size() == 0 && h.Height() == 0, "empty hash");
    Check(!h.FindView("missing").has_value(), "missing lookup on empty");
    Check(!h.Update("missing", "v").has_value(), "update missing returns nullopt");
    Check(!h.Erase("missing").has_value(), "erase missing returns nullopt");

    for (int i = 0; i < 4; ++i) {
      h = h.SetView("k" + std::to_string(i), "v" + std::to_string(i));
    }
    Check(h.IsCompact() && h.Size() == 4, "stays compact at limit");

    const Hash snapshot_compact = h;
    h = h.SetView("k4", "v4");
    Check(IsTrie(h) && h.Size() == 5, "promotes to hash-trie past limit");
    Check(snapshot_compact.IsCompact() && snapshot_compact.Size() == 4 &&
              !snapshot_compact.FindView("k4").has_value(),
          "compact snapshot unaffected by promotion");

    // Grow across multiple levels.
    for (int i = 5; i < 400; ++i) {
      h = h.SetView("key_" + std::to_string(i), "val_" + std::to_string(i));
    }
    Check(h.Size() == 400 && IsTrie(h), "400 entries in trie");
    const Hash snapshot_trie = h;

    // Strict Insert/Update contracts.
    Check(!h.InsertView("key_10", "dup").has_value(), "insert existing fails");
    auto updated = h.Update("key_10", "updated_10");
    Check(updated.has_value() && updated->FindView("key_10") == "updated_10", "update succeeds");
    Check(snapshot_trie.FindView("key_10") == "val_10", "trie snapshot unchanged after update");
    h = std::move(*updated);

    // Verify all 400 entries via lookup and ForEachView.
    std::map<std::string, std::string> seen;
    h.ForEachView([&](std::string_view k, std::string_view v) {
      seen.emplace(std::string(k), std::string(v));
    });
    Check(seen.size() == 400, "ForEachView visits every entry");
    Check(seen.at("key_10") == "updated_10" && seen.at("k0") == "v0", "values match");

    // Delete everything one by one and confirm reset back to compact on next write.
    for (const auto& [k, _] : seen) {
      auto erased = h.EraseView(k);
      Check(erased.has_value(), "erase existing succeeds");
      h = std::move(*erased);
    }
    Check(h.Empty() && h.Size() == 0 && !IsTrie(h), "empty after full erase");
    h = h.SetView("reborn", "compact");
    Check(h.IsCompact() && h.FindView("reborn") == "compact",
          "re-uses compact block after emptying");

    // Set and ZSet wrappers.
    using ImtSetType = ImtSet<PackedString, PackedStringLess, Counted, Set>;
    using ImtZSetType = ImtMap<PackedString, double, PackedStringLess, Counted, ZSet>;
    ImtSetType s;
    for (int i = 0; i < 100; ++i) {
      auto next = s.InsertView("m" + std::to_string(i));
      Check(next.has_value(), "set insert new member");
      s = std::move(*next);
    }
    Check(s.Size() == 100 && !s.InsertView("m50").has_value(), "set dedupes");
    Check(s.ContainsAs("m99") && !s.ContainsAs("missing"), "set lookup");

    ImtZSetType z;
    for (int i = 0; i < 100; ++i) {
      z = z.SetView("z" + std::to_string(i), static_cast<double>(i) * 1.5);
    }
    Check(z.Size() == 100, "zset size");
    const double* sc = z.FindAs("z42");
    Check(sc != nullptr && *sc == 63.0, "zset score lookup");
  }
  Check(Counted::Counter::live.load() == 0, "zero leaks after lifecycle test");
}

template <typename CollidingHash, std::size_t BranchBits>
void TestHashCollisions() {
  using Policy = HashTriePolicy<2, 64, BranchBits, 4, 128>;
  using Hash = AdaptiveImmutableHash<PackedString, Counted, Policy, CollidingHash>;

  Check(Counted::Counter::live.load() == 0, "starts clean before collision test");
  {
    Hash h;
    for (int i = 0; i < 40; ++i) {
      h = h.SetView("c_" + std::to_string(i), "v_" + std::to_string(i));
    }
    Check(h.Size() == 40 && IsTrie(h), "collision entries stored in trie");
    for (int i = 0; i < 40; ++i) {
      Check(h.FindView("c_" + std::to_string(i)) == "v_" + std::to_string(i),
            "collision lookup finds exact key");
    }
    // Consecutive writes on a full-collision leaf must not thrash height back to 1.
    const int height_before = h.Height();
    h = h.SetView("c_0", "v_0_next");
    Check(h.Height() == height_before, "collision overwrite keeps stable trie height");
    h = h.SetView("c_0", "v_0");
    Check(h.Height() == height_before, "second collision overwrite keeps stable trie height");
    // Overwrite and batch update under collisions.
    h = h.SetBatchViews(5, [&](std::size_t i) -> std::pair<std::string_view, std::string_view> {
      static const char* keys[] = {"c_0", "c_1", "c_0", "c_new", "c_39"};
      static const char* vals[] = {"first", "one", "last", "added", "end"};
      return {keys[i], vals[i]};
    });
    Check(h.Size() == 41, "batch under collision updates size");
    Check(h.FindView("c_0") == "last" && h.FindView("c_1") == "one" &&
              h.FindView("c_new") == "added" && h.FindView("c_39") == "end",
          "batch under collision preserves last value");

    // Erase half in batch and rest one by one (verifying collapse!).
    std::vector<std::string> batch_del;
    batch_del.reserve(20);
    for (int i = 0; i < 20; ++i) batch_del.push_back("c_" + std::to_string(i));
    h = h.EraseBatch(batch_del.begin(), batch_del.end());
    Check(h.Size() == 21, "batch erase under collision");
    for (int i = 20; i < 40; ++i) {
      auto next = h.EraseView("c_" + std::to_string(i));
      Check(next.has_value(), "single erase under collision");
      h = std::move(*next);
    }
    Check(h.Size() == 1 && h.FindView("c_new") == "added", "single survivor after collapse");
    Check(h.Height() == 1, "single remaining leaf collapses to height 1");
    auto empty = h.EraseView("c_new");
    Check(empty.has_value() && empty->Empty(), "final erase empties trie");
  }
  Check(Counted::Counter::live.load() == 0, "zero leaks after collision test");
}

void TestOversizedValuesAndBinaryKeys() {
  using Policy = HashTriePolicy<4, 256, 3, 8, 512>;
  using Hash = AdaptiveImmutableHash<PackedString, Counted, Policy>;

  Check(Counted::Counter::live.load() == 0, "starts clean before oversized test");
  {
    const std::string huge(100 * 1024, 'H');  // > 64 KiB, exercises uint32_t leaf offsets
    const std::string binary_key("bin\0key\xff", 8);
    const std::string binary_val("\0\x01\xff\0", 4);

    Hash h;
    h = h.SetView(binary_key, binary_val);
    h = h.SetView("", "empty_key_val");
    h = h.SetView("huge", huge);
    Check(IsTrie(h), "oversized value promotes immediately to trie");
    for (int i = 0; i < 50; ++i) {
      h = h.SetView("small_" + std::to_string(i), "sval_" + std::to_string(i));
    }
    Check(h.FindView("huge") == huge, "100 KiB value preserved");
    Check(h.FindView(binary_key) == binary_val, "binary key and value preserved");
    const char* null_cstr = nullptr;
    Check(h.FindView(null_cstr) == "empty_key_val", "null C string maps to empty key");

#ifdef IMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS
    // Verify huge value is isolated in its own 1-entry leaf (not sharing with small keys).
    const auto stats = h.DebugTrieStatsForTest();
    Check(stats.leaf_nodes >= 2, "huge entry splits away from small keys");
#endif
  }
  Check(Counted::Counter::live.load() == 0, "zero leaks after oversized test");
}

void TestBulkFromEntryViewsAndBatches() {
  using Policy = HashTriePolicy<8, 256, 4, 16, 1024>;
  using Hash = AdaptiveImmutableHash<PackedString, Counted, Policy>;
  using Set = AdaptiveImmutableHash<UnitValue, Counted, Policy>;

  Check(Counted::Counter::live.load() == 0, "starts clean before bulk test");
  {
    // Sorted unique > compact limit -> direct O(N) trie build.
    std::vector<std::pair<std::string, std::string>> sorted;
    for (int i = 0; i < 1000; ++i) {
      char buf[32];
      std::snprintf(buf, sizeof(buf), "k%06d", i);
      sorted.emplace_back(buf, "v_" + std::to_string(i));
    }
    auto h = Hash::FromEntryViews(sorted.size(), [&](std::size_t i) {
      return std::pair<std::string_view, std::string_view>{sorted[i].first, sorted[i].second};
    });
    Check(h.Size() == 1000 && IsTrie(h), "bulk sorted builds trie");
    for (const auto& [k, v] : sorted) {
      Check(h.FindView(k) == v, "bulk sorted lookup matches");
    }

    // Unsorted with duplicates -> last value wins.
    std::vector<std::pair<std::string, std::string>> dupes = {
        {"b", "1"}, {"a", "first"}, {"b", "2"}, {"c", "3"}, {"a", "last"}};
    for (int i = 0; i < 50; ++i) dupes.emplace_back("x" + std::to_string(i), "vx");
    auto h2 = Hash::FromEntryViews(dupes.size(), [&](std::size_t i) {
      return std::pair<std::string_view, std::string_view>{dupes[i].first, dupes[i].second};
    });
    Check(h2.Size() == 53 && h2.FindView("a") == "last" && h2.FindView("b") == "2",
          "unsorted duplicate FromEntryViews keeps last value");

    // Set InsertBatchViews on trie keeps existing members and ignores duplicates.
    Set s;
    std::vector<std::string> init;
    init.reserve(100);
    for (int i = 0; i < 100; ++i) init.push_back("m" + std::to_string(i));
    s = s.InsertBatchViews(init.size(), [&](std::size_t i) -> std::string_view { return init[i]; });
    Check(s.Size() == 100 && IsTrie(s), "set bulk builds trie");
    const auto s_same =
        s.InsertBatchViews(init.size(), [&](std::size_t i) -> std::string_view { return init[i]; });
    Check(s_same.Size() == 100, "duplicate InsertBatchViews is a no-op");
  }
  Check(Counted::Counter::live.load() == 0, "zero leaks after bulk test");
}

void TestRandomizedModelEquivalence() {
  using Policy = HashTriePolicy<8, 256, 3, 12, 512>;
  using Hash = AdaptiveImmutableHash<PackedString, Counted, Policy>;

  Check(Counted::Counter::live.load() == 0, "starts clean before randomized test");
  {
    // NOLINTNEXTLINE(bugprone-random-generator-seed) -- deterministic test seed
    std::mt19937_64 rng(20261210ULL);
    std::map<std::string, std::string> model;
    Hash actual;
    std::vector<std::pair<Hash, std::map<std::string, std::string>>> snapshots;

    for (int step = 0; step < 3000; ++step) {
      const int op = static_cast<int>(rng() % 10);
      if (op < 4) {
        // Single SetView
        const std::string k = "f_" + std::to_string(rng() % 400);
        const std::string v =
            "v_" + std::to_string(rng() % 10000) + "_" + std::string(rng() % 30, 'x');
        actual = actual.SetView(k, v);
        model[k] = v;
      } else if (op < 6) {
        // Single EraseView
        const std::string k = "f_" + std::to_string(rng() % 400);
        auto res = actual.EraseView(k);
        const bool existed = model.erase(k) > 0;
        Check(res.has_value() == existed, "erase existence matches model");
        if (res) actual = std::move(*res);
      } else if (op < 8) {
        // SetBatchViews (up to 15 items with possible duplicates)
        const std::size_t n = 1 + (rng() % 15);
        std::vector<std::pair<std::string, std::string>> batch;
        batch.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
          std::string k = "f_" + std::to_string(rng() % 400);
          std::string v = "bv_" + std::to_string(rng() % 10000);
          model[k] = v;
          batch.emplace_back(std::move(k), std::move(v));
        }
        actual = actual.SetBatchViews(batch.size(), [&](std::size_t i) {
          return std::pair<std::string_view, std::string_view>{batch[i].first, batch[i].second};
        });
      } else {
        // EraseBatch
        const std::size_t n = 1 + (rng() % 10);
        std::vector<std::string> keys;
        keys.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
          std::string k = "f_" + std::to_string(rng() % 400);
          model.erase(k);
          keys.push_back(std::move(k));
        }
        actual = actual.EraseBatch(keys.begin(), keys.end());
      }

      Check(actual.Size() == model.size(), "size matches model");
      if (step % 300 == 0) snapshots.emplace_back(actual, model);
    }

    auto verify = [](const Hash& h, const std::map<std::string, std::string>& m) {
      Check(h.Size() == m.size(), "snapshot size matches model");
      std::map<std::string, std::string> collected;
      h.ForEachView([&](std::string_view k, std::string_view v) {
        const auto [_, inserted] = collected.emplace(std::string(k), std::string(v));
        Check(inserted, "no duplicate keys during ForEachView");
      });
      Check(collected == m, "ForEachView contents match model exactly");
      for (const auto& [k, v] : m) {
        Check(h.FindView(k) == v, "point lookup matches model");
      }
    };

    verify(actual, model);
    for (const auto& [snap, snap_model] : snapshots) verify(snap, snap_model);
  }
  Check(Counted::Counter::live.load() == 0, "zero leaks after randomized model test");
}

void TestConcurrentReadersAndSnapshots() {
  using Hash =
      AdaptiveImmutableHash<PackedString, AtomicRefCount, HashTriePolicy<8, 256, 3, 16, 1024>>;

  Hash base;
  for (int i = 0; i < 1000; ++i) {
    base = base.SetView("k" + std::to_string(i), "base_" + std::to_string(i));
  }

  std::vector<Hash> versions;
  versions.push_back(base);
  Hash cur = base;
  for (int v = 1; v <= 20; ++v) {
    for (int i = 0; i < 50; ++i) {
      cur = cur.SetView("k" + std::to_string((v * 37 + i) % 1000), "v" + std::to_string(v));
    }
    versions.push_back(cur);
  }

  std::atomic<bool> failed{false};
  std::vector<std::thread> threads;
  threads.reserve(4);
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t]() {
      for (int round = 0; round < 50; ++round) {
        // Intentionally exercises concurrent refcount copy.
        // NOLINTNEXTLINE(performance-unnecessary-copy-initialization)
        const Hash snap = versions[(t + round) % versions.size()];
        if (snap.Size() != 1000) {
          failed.store(true);
          return;
        }
        std::size_t count = 0;
        snap.ForEachView([&](std::string_view k, std::string_view v) {
          if (snap.FindView(k) != v) failed.store(true);
          ++count;
        });
        if (count != 1000) failed.store(true);
      }
    });
  }
  for (auto& th : threads) th.join();
  Check(!failed.load(), "concurrent version readers observed consistent snapshots");
}

template <typename Map, typename = void>
struct HasFindMember : std::false_type {};
template <typename Map>
struct HasFindMember<Map, std::void_t<decltype(&Map::Find)>> : std::true_type {};

void TestBatchCollapseAndImtMapContract() {
  using Policy = HashTriePolicy<2, 64, 3, 4, 128>;
  using Hash = AdaptiveImmutableHash<PackedString, Counted, Policy, ConstantHash>;

  Check(Counted::Counter::live.load() == 0, "starts clean before batch collapse test");
  {
    Hash h;
    const std::string big(200, 'B');
    h = h.SetView("k1", big);
    h = h.SetView("k2", big);
    Check(h.Height() > 1, "two oversized colliding entries form deep branch chain");
    const std::pair<std::string_view, std::string_view> shrunk[] = {{"k1", "a"}, {"k2", "b"}};
    h = h.SetBatchViews(2, [&](std::size_t i) { return shrunk[i]; });
    Check(h.Height() == 1, "SetBatchViews shrinking colliding leaf collapses single-child chain");
    Check(h.FindView("k1") == "a" && h.FindView("k2") == "b", "shrunk values preserved");
  }
  Check(Counted::Counter::live.load() == 0, "zero leaks after batch collapse test");

  using ImtHashMap = ImtMap<PackedString, PackedString, PackedStringLess, NonAtomicRefCount,
                            AdaptiveImmutableHash<PackedString, NonAtomicRefCount>>;
  static_assert(!HasFindMember<ImtHashMap>::value,
                "ImtMap<AdaptiveImmutableHash<PackedString>> must not expose Find()");
  ImtHashMap m;
  m = m.SetView("a", "b");
  Check(m.FindView("a") == "b", "ImtMap view-only hash specialization works");
}

}  // namespace

template class immutable_container::ImtMap<
    immutable_container::PackedString, immutable_container::PackedString,
    immutable_container::PackedStringLess, immutable_container::NonAtomicRefCount,
    immutable_container::AdaptiveImmutableHash<immutable_container::PackedString,
                                               immutable_container::NonAtomicRefCount>>;

int main() {
  TestBasicLifecycleAndPromotion<3>();
  TestBasicLifecycleAndPromotion<4>();
  TestHashCollisions<ConstantHash, 3>();
  TestHashCollisions<ConstantHash, 4>();
  TestHashCollisions<PrefixCollisionHash, 3>();
  TestHashCollisions<PrefixCollisionHash, 4>();
  TestOversizedValuesAndBinaryKeys();
  TestBulkFromEntryViewsAndBatches();
  TestRandomizedModelEquivalence();
  TestConcurrentReadersAndSnapshots();
  TestBatchCollapseAndImtMapContract();
  std::cout << "immutable_hash_trie_test passed\n";
  return 0;
}
