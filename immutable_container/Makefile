CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -pedantic
CPPFLAGS ?= -Iinclude -DIMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS

BUILD_DIR := build
TEST_DIR := tests
BENCH_DIR := benchmarks
REPORT_DIR := reports
STRING_REPORT_BENCH_SRC := $(BENCH_DIR)/block_tree_string_report_bench.cpp
STRING_REPORT_BENCH_BIN := $(BUILD_DIR)/bench_block_tree_string_report_jemalloc
STRING_REPORT_RAW := $(BUILD_DIR)/immutable_tree_vs_block_tree_string.csv
STRING_REPORT_HTML := $(REPORT_DIR)/immutable_tree_vs_block_tree.html
JEMALLOC_DIR ?= ../thirdparty/jemalloc
JEMALLOC_OBJ_DIR ?= $(JEMALLOC_DIR)/obj
JEMALLOC_SUBMODULE_PATH ?= thirdparty/jemalloc
JEMALLOC_CONFIGURE_FLAGS ?= --enable-autogen
JEMALLOC_INCLUDE := $(JEMALLOC_OBJ_DIR)/include
JEMALLOC_STATIC_LIB := $(JEMALLOC_OBJ_DIR)/lib/libjemalloc.a
JEMALLOC_SUBMODULE_STAMP := $(JEMALLOC_OBJ_DIR)/.submodule-head
JEMALLOC_LOCAL_LIBS ?= -Wl,--whole-archive $(JEMALLOC_STATIC_LIB) -Wl,--no-whole-archive -pthread -ldl -lm
TEST_SRCS := $(wildcard $(TEST_DIR)/*_test.cpp)
TEST_BINS := $(patsubst $(TEST_DIR)/%.cpp,$(BUILD_DIR)/%,$(TEST_SRCS))
BENCH_SRCS := $(filter-out $(STRING_REPORT_BENCH_SRC),$(wildcard $(BENCH_DIR)/*.cpp))
BENCH_BINS := $(patsubst $(BENCH_DIR)/%.cpp,$(BUILD_DIR)/bench_%,$(BENCH_SRCS))
JEMALLOC_BINS := $(patsubst $(BENCH_DIR)/%.cpp,$(BUILD_DIR)/bench_%_jemalloc,$(BENCH_SRCS))
HEADERS := $(wildcard include/immutable_container/*.h)
LINT_CPP_SRCS := $(TEST_SRCS)
LINT_DIRS := include $(TEST_DIR)
CLANG_TIDY ?= bash ../scripts/run_clang_tidy_errors.sh
CLANG_TIDY_FLAGS ?= --warnings-as-errors=clang-analyzer-core.StackAddressEscape
CPPCHECK ?= bash ../scripts/run_cppcheck_errors.sh
CPPCHECK_FLAGS ?= --enable=all --std=c++17 -Iinclude --suppress=missingIncludeSystem

.DELETE_ON_ERROR:

.PHONY: all test bench bench-jemalloc string-report jemalloc update-jemalloc-submodule clean lint FORCE

all: $(TEST_BINS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(REPORT_DIR):
	mkdir -p $(REPORT_DIR)

$(BUILD_DIR)/%: $(TEST_DIR)/%.cpp $(HEADERS) Makefile | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

$(BUILD_DIR)/adaptive_immutable_tree_test: CXXFLAGS += -pthread
$(BUILD_DIR)/immutable_hash_trie_test: CXXFLAGS += -pthread

$(BUILD_DIR)/bench_%: $(BENCH_DIR)/%.cpp $(HEADERS) Makefile | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

$(BUILD_DIR)/bench_%_jemalloc: $(BENCH_DIR)/%.cpp $(HEADERS) Makefile $(JEMALLOC_STATIC_LIB) | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) -I$(JEMALLOC_INCLUDE) -DIMMUTABLE_CONTAINER_USE_JEMALLOC $(CXXFLAGS) $< -o $@ $(JEMALLOC_LOCAL_LIBS)

jemalloc: $(JEMALLOC_STATIC_LIB)

update-jemalloc-submodule: $(JEMALLOC_SUBMODULE_STAMP)

FORCE:

$(JEMALLOC_SUBMODULE_STAMP): FORCE
	git -C .. submodule update --init --remote -- $(JEMALLOC_SUBMODULE_PATH)
	@mkdir -p $(JEMALLOC_OBJ_DIR)
	@new_head=$$(git -C "$(JEMALLOC_DIR)" rev-parse HEAD); \
	if [ ! -f "$@" ] || [ "$$(cat "$@")" != "$$new_head" ]; then \
		printf '%s\n' "$$new_head" > "$@"; \
	fi

$(JEMALLOC_OBJ_DIR)/Makefile: $(JEMALLOC_SUBMODULE_STAMP)
	@if [ ! -x "$(JEMALLOC_DIR)/autogen.sh" ]; then \
		echo "missing $(JEMALLOC_DIR)/autogen.sh"; \
		exit 1; \
	fi
	@if [ ! -x "$(JEMALLOC_DIR)/configure" ]; then \
		cd "$(JEMALLOC_DIR)" && ./autogen.sh; \
	fi
	mkdir -p $(JEMALLOC_OBJ_DIR)
	cd "$(JEMALLOC_OBJ_DIR)" && ../configure $(JEMALLOC_CONFIGURE_FLAGS)

$(JEMALLOC_STATIC_LIB): $(JEMALLOC_OBJ_DIR)/Makefile
	$(MAKE) -C $(JEMALLOC_OBJ_DIR) lib/libjemalloc.a

$(STRING_REPORT_BENCH_BIN): $(STRING_REPORT_BENCH_SRC) $(HEADERS) Makefile $(JEMALLOC_STATIC_LIB) | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) -I$(JEMALLOC_INCLUDE) -DIMMUTABLE_CONTAINER_USE_JEMALLOC $(CXXFLAGS) $< -o $@ $(JEMALLOC_LOCAL_LIBS)

$(STRING_REPORT_RAW): $(STRING_REPORT_BENCH_BIN)
	@tmp="$(STRING_REPORT_RAW).tmp"; \
	rm -f "$$tmp"; \
	./$(STRING_REPORT_BENCH_BIN) --env > "$$tmp"; \
	for name in map_tree_std_string map_block_tree_2048_std_string map_block_tree_4096_std_string map_tree_packed_string map_block_tree_2048_packed_string map_block_tree_4096_packed_string; do \
		for pattern in sorted random; do \
			for key_bytes in 32 64; do \
				for value_bytes in 64 128 256 1024; do \
					for size in 1 10 100 1000 10000 100000; do \
						./$(STRING_REPORT_BENCH_BIN) --name "$$name" --pattern "$$pattern" \
							--size "$$size" --key-bytes "$$key_bytes" \
							--value-bytes "$$value_bytes" >> "$$tmp" || exit $$?; \
					done; \
				done; \
			done; \
		done; \
	done; \
	for name in map_tree_int32 map_block_tree_2048_int32 map_block_tree_4096_int32; do \
		for pattern in sorted random; do \
			for size in 1 10 100 1000 10000 100000; do \
				./$(STRING_REPORT_BENCH_BIN) --name "$$name" --pattern "$$pattern" \
					--size "$$size" --key-bytes 4 \
					--value-bytes 4 >> "$$tmp" || exit $$?; \
			done; \
		done; \
	done; \
	for name in set_tree_packed_string set_block_tree_4096_packed_string; do \
		for pattern in sorted random; do \
			for key_bytes in 32 64; do \
				for size in 1 10 100 1000 10000 100000; do \
					./$(STRING_REPORT_BENCH_BIN) --name "$$name" --pattern "$$pattern" \
						--size "$$size" --key-bytes "$$key_bytes" \
						--value-bytes 0 >> "$$tmp" || exit $$?; \
				done; \
			done; \
		done; \
	done; \
	mv "$$tmp" "$(STRING_REPORT_RAW)"

$(STRING_REPORT_HTML): $(STRING_REPORT_RAW) scripts/generate_block_tree_report.py Makefile | $(REPORT_DIR)
	python3 scripts/generate_block_tree_report.py --input $(STRING_REPORT_RAW) --output $(STRING_REPORT_HTML) --bench-command ./$(STRING_REPORT_BENCH_BIN) --jemalloc-path $(JEMALLOC_DIR)

string-report: $(STRING_REPORT_HTML)

test: all
	@for test_bin in $(TEST_BINS); do \
		./$$test_bin || exit $$?; \
	done

bench: $(BENCH_BINS)
	@for bench_bin in $(BENCH_BINS); do \
		./$$bench_bin; \
	done

bench-jemalloc: $(JEMALLOC_BINS)
	@for bench_bin in $(JEMALLOC_BINS); do \
		./$$bench_bin; \
	done

lint:
	@if command -v clang-tidy >/dev/null 2>&1; then \
		$(CLANG_TIDY) $(CLANG_TIDY_FLAGS) $(LINT_CPP_SRCS) -- $(CPPFLAGS) $(CXXFLAGS); \
	else \
		echo "clang-tidy not installed; skipping"; \
	fi
	@if command -v cppcheck >/dev/null 2>&1; then \
		$(CPPCHECK) $(CPPCHECK_FLAGS) $(LINT_DIRS); \
	else \
		echo "cppcheck not installed; skipping"; \
	fi

clean:
	rm -rf $(BUILD_DIR)
