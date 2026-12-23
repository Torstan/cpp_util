# Design decisions

## D001 Adaptive storage for immutable string collections

Accepted on 2026-12-10 for the optional `AdaptiveImmutableTree` backend. It supports `PackedString` keys with `PackedString`, `UnitValue`, or `double` values. Small versions own their entries in one sorted, reference-counted byte block. Crossing the configured entry or byte limit builds a balanced AVL. A nonempty AVL stays promoted through deletion. Once empty, the next write selects the representation again.

A block avoids allocating one node per short entry. The tradeoff is copying the block on a write and rebuilding once on promotion. Keeping the AVL for a shrinking collection avoids repeated promotion near a limit. Callers can select the existing AVL backend or tune the compile-time policy if their write sizes or snapshot retention change.

Both representations use the caller's comparator. A lookup uses the original query type when the comparator accepts it in both directions. Taking a value view only changes how the result is returned. A strict insert, update or erase can construct its next version with a copy-constructible comparator. The caller retains the version while using a returned string view or score pointer.

Batch input views borrow caller storage for the duration of the call. The new version owns the bytes it retains. Equivalent map keys keep the first key and last assigned value, and equivalent set members occur once. Earlier versions keep their original contents.

[Adaptive tree](immutable_container/include/immutable_container/adaptive_immutable_tree.h) · [Container contract tests](immutable_container/tests/adaptive_immutable_tree_test.cpp)

## D002 Persistent chunked Hash-Trie for large string collections

Accepted on 2026-12-10 for `AdaptiveImmutableHash` (`PackedString` keys with `PackedString`, `UnitValue`, or `double` values). Versions within the compact limit (default 128 entries, 4096 bytes) keep the single sorted `CompactBlock` from D001. Promoted versions use an immutable bitmap-compressed radix Hash-Trie (default 8-way / 3-bit branching) whose leaves pack up to 32 entries or 2048 bytes contiguously with 32-bit offsets.

Compared to single-entry AVL path copying, chunked Hash-Trie reduces 10K collection depth from ~14 to 3–4, eliminates per-ancestor `PackedString` deep copies during path copying, and halves heap footprint (~45 B/entry vs ~95 B/entry on 16B/16B hashes). Iteration order for promoted versions is hash order rather than lexicographical order; callers needing canonical order sort on the cold path. Batch writes and bulk `FromEntryViews` partition by hash slot per level to avoid per-item root copying, oversized entries isolate into 1-entry leaves, and 64-bit hash collisions degrade to a sorted leaf at `shift > 60`.

[Adaptive Hash-Trie](immutable_container/include/immutable_container/immutable_hash_trie.h) · [Hash-Trie contract tests](immutable_container/tests/immutable_hash_trie_test.cpp)

## D003 Integrate `shbt` as `signal_backtrace` behind a CMake-backed Makefile adapter

Accepted on 2026-12-23 for migrating the standalone `shbt` repository into `cpp_util/signal_backtrace`. The full upstream and local Git history (17 commits) is imported into `signal_backtrace/` via Git subtree merge.

Only the subproject directory and top-level documentation are renamed to `signal_backtrace`. Public headers (`include/shbt/*`), C/C++ API symbols (`shbt_*`, `namespace shbt`), environment variables (`SHBT_WORKER_MODE`, `SHBT_SIGNAL_EXIT_ACTION`), the CMake target (`shbt`), and Apache-2.0 / Chromium / glog `LICENSE` notices remain unchanged so existing callers stay source- and ABI-compatible and upstream attribution remains intact. Reversing this later into a full symbol rename is straightforward if external compatibility is no longer needed.

`signal_backtrace` keeps its internal CMake build and exposes a thin `Makefile` adapter (`all`, `test`, `build/test-{asan,ubsan,tsan}`, `test-sanitizers`, `lint`, `clean`) wired into root `Makefile`, rather than rewriting into `mk/common.mk`. Keeping CMake preserves shared-library builds, `install()` rules, optional MPI/demangler configuration, and dual-mode CTest suites (`best-effort` + `SHBT_WORKER_MODE=1`).

Two items are explicitly deferred rather than forced into this migration:
- **Root C++17 lint gate exclusion**: `scripts/lint.sh` and `.clang-tidy` currently target repository-owned C++17 translation units, whereas `signal_backtrace` is mostly C11 and includes `src/demangle_ia64.c` adapted from glog. Revisit if `signal_backtrace` is rewritten in C++17 or if `scripts/lint.sh` gains C11 + per-file exclusion support.
- **macOS `dlclose` unload support**: `src/shbt_backtrace.cpp` uses `thread_local` buffers (`~132 KB`), causing Mach-O `libshbt.dylib` to carry `MH_HAS_TLV_DESCRIPTORS` so Apple `dyld` pins it as non-unloadable (`dlclose()` does not run `shbt_cleanup()`). Rather than altering production signal-path storage for this migration, the three `dlclose_*` unload tests (alongside GNU-ld `--wrap` test `altstack_retry`) are gated with `if (NOT APPLE)` and remain enforced on Linux. Revisit if macOS callers require runtime `dlclose()` unloading of `libshbt.dylib`.

[signal_backtrace Makefile](signal_backtrace/Makefile) · [signal_backtrace CMakeLists](signal_backtrace/CMakeLists.txt) · [signal_backtrace tests](signal_backtrace/test/CMakeLists.txt)
