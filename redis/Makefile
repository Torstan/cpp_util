include ../mk/common.mk

CXXFLAGS ?= $(COMMON_CXXFLAGS)
CPPFLAGS ?= -Iinclude
LDFLAGS ?= $(COMMON_LDFLAGS)

TEST_DIR := tests
BENCH_DIR := benchmarks
TEST_SRCS := $(wildcard $(TEST_DIR)/*_test.cpp)
TEST_BINS := $(patsubst $(TEST_DIR)/%.cpp,$(BUILD_DIR)/%,$(TEST_SRCS))
BENCH_SRCS := $(wildcard $(BENCH_DIR)/*.cpp)
BENCH_BINS := $(patsubst $(BENCH_DIR)/%.cpp,$(BUILD_DIR)/bench_%,$(BENCH_SRCS))
HEADERS := $(wildcard include/redis/*.h)

.PHONY: all test bench lint clean

all: $(TEST_BINS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%: $(TEST_DIR)/%.cpp $(HEADERS) Makefile ../mk/common.mk | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

$(BUILD_DIR)/bench_%: $(BENCH_DIR)/%.cpp $(HEADERS) Makefile ../mk/common.mk | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

test: all
	@for test_bin in $(TEST_BINS); do \
		./$$test_bin || exit $$?; \
	done

bench: $(BENCH_BINS)
	@for bench_bin in $(BENCH_BINS); do \
		./$$bench_bin || exit $$?; \
	done

lint:
	bash ../scripts/lint.sh all ../build .

clean:
	rm -rf $(SAN_CLEAN_DIRS)
