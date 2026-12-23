CMAKE ?= cmake
CTEST ?= ctest
JOBS ?= 2
CMAKE_EXTRA_ARGS ?=

.PHONY: all test lint clean \
	build-asan test-asan \
	build-ubsan test-ubsan \
	build-tsan test-tsan \
	test-sanitizers

define run_ctest_both_modes
	$(CTEST) --test-dir $(1) $(2) --output-on-failure
	$(CMAKE) -E env SHBT_WORKER_MODE=1 $(CTEST) --test-dir $(1) $(2) --output-on-failure
endef

all:
	$(CMAKE) -S . -B build -DCMAKE_BUILD_TYPE=Release $(CMAKE_EXTRA_ARGS)
	$(CMAKE) --build build -j $(JOBS)

test: all
	$(call run_ctest_both_modes,build,)

build-asan:
	$(CMAKE) -S . -B build-asan -DSHBT_SANITIZER=address -DCMAKE_BUILD_TYPE=Debug $(CMAKE_EXTRA_ARGS)
	$(CMAKE) --build build-asan -j $(JOBS)

test-asan: build-asan
	$(call run_ctest_both_modes,build-asan,-L asan)

build-ubsan:
	$(CMAKE) -S . -B build-ubsan -DSHBT_SANITIZER=undefined -DCMAKE_BUILD_TYPE=Debug $(CMAKE_EXTRA_ARGS)
	$(CMAKE) --build build-ubsan -j $(JOBS)

test-ubsan: build-ubsan
	$(call run_ctest_both_modes,build-ubsan,-L ubsan)

build-tsan:
	$(CMAKE) -S . -B build-tsan -DSHBT_SANITIZER=thread -DCMAKE_BUILD_TYPE=Debug $(CMAKE_EXTRA_ARGS)
	$(CMAKE) --build build-tsan -j $(JOBS)

test-tsan: build-tsan
	$(call run_ctest_both_modes,build-tsan,-L tsan)

test-sanitizers: test-asan test-ubsan test-tsan

lint:
	@echo "signal_backtrace uses C11/C++11 + CMake and is excluded from the root C++17 clang-tidy/clang-format gate."

clean:
	rm -rf build build-asan build-ubsan build-asan-ubsan build-tsan
