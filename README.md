# C++ Utilities

This repository contains small C++17 utility projects and experiments.

Architecture overview: [AGENTS.md](AGENTS.md) and
[architecture.html](architecture.html). Design decisions:
[DECISIONS.md](DECISIONS.md).

## Projects

- `computational_geometry`: two-dimensional geometry primitives, polygon helpers,
  range-tree tests, and a generic KD-tree.
- `concurrent_queue`: educational and reference concurrent queue
  implementations with functional tests and benchmark drivers.
- `conn_util`: POSIX connection utilities for IPv4 endpoints, TCP socket setup,
  and pipe-backed fd notifications.
- `immutable_container`: immutable data structures, starting with a
  persistent AVL-backed ordered key-value tree.
- `redis`: RESP2 pack/unpack helpers for Redis protocol messages.
- `signal_backtrace`: C/C++ signal handler and backtrace library (originating
  from `shbt`, preserving `include/shbt/*` headers and `shbt_*` APIs) with
  best-effort and worker-thread modes, `libunwind` stack unwinding, symbol
  demangling, and C++ exception backtraces.

## Build, Test, And Lint

Full test and lint verification requires GNU Make, CMake, Python 3, a C11/C++17
toolchain, `libunwind` (on Linux; macOS uses the system SDK `libunwind`),
`clang-format`, and `clang-tidy` (on macOS install LLVM via `brew install llvm`;
on Linux install via `apt install clang-format clang-tidy`).

Run all functional tests, the lint self-test, and repository-wide format +
`clang-tidy` checks under strict compiler warnings (`-Werror`, isolating
third-party code; `signal_backtrace` is a C11/C++11 CMake library built via its
thin `Makefile` wrapper and is currently excluded from the C++17 lint gate):

```bash
make test
```

Format or lint repository-owned C++ sources independently:

```bash
make format
make lint
make test-lint
```

Run ASan, UBSan, and TSan builds and tests across all subprojects (each uses its
own isolated `build-asan`, `build-ubsan`, or `build-tsan` directory):

```bash
make test-asan
make test-ubsan
make test-tsan
make test-sanitizers
```

Build every default target:

```bash
make all
```

Remove generated artifacts (including `build-*` directories):

```bash
make clean
```

Each subproject also has its own `Makefile` and `README.md` supporting `all`,
`test`, `lint`, `test-asan`, `test-ubsan`, `test-tsan`, `test-sanitizers`, and
`clean`.
