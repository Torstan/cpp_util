# AGENTS.md

Entry point for agents working in `cpp_util`. Usage, build commands, and
toolchain requirements live in [README.md](README.md); significant decisions
live in [DECISIONS.md](DECISIONS.md); the diagram view of this overview is
[architecture.html](architecture.html).

## Map

| Path | Role | Docs |
| --- | --- | --- |
| `computational_geometry/` | Header-only 2D geometry primitives, polygon helpers, range tree, generic KD-tree | [README](computational_geometry/README.md) |
| `concurrent_queue/` | Header-only concurrent queue implementations, functional tests, benchmark drivers | [README](concurrent_queue/README.md) |
| `conn_util/` | Compiled POSIX helpers: IPv4 endpoints, TCP socket setup, pipe-backed fd notifier | [README](conn_util/README.md) |
| `immutable_container/` | Header-only persistent maps/sets with AVL, block-tree, compact-block, and Hash-Trie backends | [README](immutable_container/README.md) |
| `redis/` | Header-only RESP2 pack/unpack helpers | [README](redis/README.md) |
| `signal_backtrace/` | C11/C++11 signal handler and backtrace library imported from `shbt` (CMake) | [README](signal_backtrace/README.md) |
| `mk/common.mk` | Shared warning, sanitizer, build-dir, and `lint` rules for the five C++17 subprojects | — |
| `scripts/lint.sh`, `scripts/lint_self_test.sh` | Repository `clang-format` / `clang-tidy` gate and its self-test | — |
| `thirdparty/jemalloc` | Git submodule; only used by `immutable_container` `bench-jemalloc` | — |
| `signal_backtrace/docs/superpowers/` | Historical design specs and implementation plans (read-only) | — |

Public documents: root and subproject `README.md`, `DECISIONS.md`,
`architecture.html`. Internal documents: this file and
`signal_backtrace/docs/superpowers/`.

## Goals and non-goals

- Goals: small, independent C++ utilities and experiments, each with its own
  `Makefile`, tests, and README, buildable and verifiable from the root.
- Non-goals: a shared runtime framework, cross-subproject abstractions, or a
  single installable package. Subprojects do not depend on each other.

## Red lines

- Do not break `signal_backtrace` source/ABI compatibility: public headers
  `include/shbt/*`, `shbt_*` symbols, `namespace shbt`, environment variables
  `SHBT_WORKER_MODE` / `SHBT_SIGNAL_EXIT_ACTION`, and CMake target `shbt`
  ([D003](DECISIONS.md#d003-integrate-shbt-as-signal_backtrace-behind-a-cmake-backed-makefile-adapter)).
- Do not relax `-Werror`, the lint gate, or sanitizer test targets to get a pass.
- Do not change existing borrowing/lifetime contracts silently (RESP views into
  caller input, container `Find`/`FindView` results tied to a live version).

## Architecture overview

### Build and verification layer

- Root [Makefile](Makefile) iterates `SUBDIRS` for `all`, `test`, sanitizer
  targets, and `clean`; `make test` also runs the lint self-test and
  `scripts/lint.sh all build`.
- The five C++17 subprojects include [mk/common.mk](mk/common.mk): strict
  warnings with `WERROR=1` by default, `SANITIZER=none|asan|ubsan|asan_ubsan|tsan`
  selecting an isolated `build*/` directory, and a per-subproject `lint` target.
- `signal_backtrace` keeps its own CMake build behind a thin
  [Makefile adapter](signal_backtrace/Makefile); every CTest suite runs in
  best-effort mode and with `SHBT_WORKER_MODE=1`. It is excluded from the C++17
  lint gate (deferred in D003).

### Libraries

- **`computational_geometry`**: value types (`Point`, `Circle`, `Segment`) and
  free functions in `namespace computational_geometry`; floating-point
  comparisons go through `config::kEpsilon`. No shared state.
- **`concurrent_queue`**: independent queue classes (`TwoLockQueue`,
  `LockFreeQueue`, `VyukovBoundedQueue`, `ShardedVyukovQueue`,
  `SimpleConcurrentQueue`) plus the vendored `moodycamel.h` reference queue.
  Each queue owns its nodes/slots; `LockFreeQueue` defers node reclamation to
  destruction; `ShardedVyukovQueue` keeps FIFO only within a shard. TBB is an
  optional benchmark dependency.
- **`conn_util`**: the only compiled C++17 library (`src/*.cpp`).
  `Endpoint` parses IPv4 `host:port`; socket helpers return fds owned by the
  caller; `FdNotifier` owns a non-blocking pipe pair and reports failures as
  `Status`.
- **`immutable_container`**: every write returns a new version; earlier
  versions stay valid and share unchanged structure via intrusive reference
  counts (`NonAtomicRefCount` default, `AtomicRefCount` for cross-thread version
  sharing). `ImtMap` / `ImtSet` are facades over a `Tree` backend parameter:
  - `ImmutableTree` (default): persistent AVL, ordered by `Comp`.
  - `ImmutableBlockTree`: experimental, several sorted entries per AVL node.
  - `AdaptiveImmutableTree`: compact sorted block that promotes to AVL
    ([D001](DECISIONS.md#d001-adaptive-storage-for-immutable-string-collections)).
  - `AdaptiveImmutableHash`: compact block that promotes to a chunked Hash-Trie;
    promoted versions iterate in hash order
    ([D002](DECISIONS.md#d002-persistent-chunked-hash-trie-for-large-string-collections)).

  Pointers and views returned by lookups are valid only while a version that
  shares the storage is alive.
- **`redis`**: stateless free functions in [resp.h](redis/include/redis/resp.h).
  `Pack*` appends to a caller-owned `std::string`; `UnpackOne` decodes at most
  one value from caller-owned input into caller-owned `RespValue` scratch,
  returns `kOk` / `kNeedMore` / `kError` / `kNoMemory`, never allocates, and
  returns `std::string_view`s into the input. The caller owns stream buffering.
- **`signal_backtrace`**: `shbt_signal.c` installs handlers;
  `shbt_backtrace.cpp` unwinds with `libunwind` into `thread_local` buffers;
  `demangle_ia64.c` (default, allocation-free) or `demangle_abi.cpp` demangles;
  `shbt_altstack.c` manages per-thread alternate stacks. In best-effort mode the
  diagnostics and user callback run in signal context. In worker mode
  (`shbt_worker.c`) the handler claims an event slot, writes its index to a
  pipe, and waits up to a timeout (default 2000 ms) while a worker thread prints
  diagnostics and runs the callback; the handler then applies the configured
  exit action (`EXIT`, `RETURN`, or `RERAISE`). Neither mode is strictly
  async-signal-safe.

### Dependency and failure boundaries

- External runtime dependencies: POSIX sockets/pipes (`conn_util`), threads
  (`concurrent_queue` tests and benchmarks, `signal_backtrace` worker),
  `libunwind` (system SDK on macOS). Optional: TBB, jemalloc, MPI (`SHBT_ENABLE_MPI`).
- Known platform gaps (Linux keeps full coverage): on macOS, `libshbt.dylib`
  cannot be unloaded by `dlclose()` and the `dlclose_*` / `altstack_retry` tests
  are skipped (deferred in D003); on ARM64, `ill` and integer divide-by-zero trap
  tests are skipped.
- Observed implementation gap (source reading, not runtime-verified): in worker
  mode the worker thread calls `shbt_print_backtrace()`
  ([shbt_worker.c](signal_backtrace/src/shbt_worker.c) `shbt_worker_thread_main`),
  which unwinds the current thread with `unw_getcontext`
  ([shbt_backtrace.cpp](signal_backtrace/src/shbt_backtrace.cpp)), and the
  handler's `ucontext` is ignored, so the printed frames are likely the worker's
  stack rather than the faulting thread's.

## Verification

Use the root targets documented in [README.md](README.md#build-test-and-lint):
`make test` (functional tests + lint), `make test-sanitizers`, `make lint`,
`make test-lint`. Each subproject supports the same targets via
`make -C <subproject> <target>`.

## Document write zones

- Update routinely with the change that affects them: this file,
  `architecture.html`, `DECISIONS.md`, root and subproject `README.md`.
- Change only on explicit request: `signal_backtrace/docs/superpowers/**`,
  generated reports under `immutable_container/reports/`, and
  `signal_backtrace/LICENSE`.
- No spec/issue store is declared; do not create one without approval.

## Code navigation

The repository has a `.codegraph/` index. Use CodeGraph
(`codegraph_explore` or `codegraph explore "<symbol or question>"`) before
grep/find when locating code.
