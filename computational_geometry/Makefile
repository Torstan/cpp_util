include ../mk/common.mk

CXXFLAGS ?= $(COMMON_CXXFLAGS)
CPPFLAGS ?= -Iinclude
LDFLAGS ?= $(COMMON_LDFLAGS)

TEST_DIR := tests
TEST_SRCS := $(wildcard $(TEST_DIR)/*_test.cpp)
TEST_BINS := $(patsubst $(TEST_DIR)/%.cpp,$(BUILD_DIR)/%,$(TEST_SRCS))
HEADERS := $(wildcard include/computational_geometry/*.h) $(TEST_DIR)/test_utils.h

.PHONY: all test

all: $(TEST_BINS)

$(BUILD_DIR)/%: $(TEST_DIR)/%.cpp $(HEADERS) Makefile ../mk/common.mk | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

test: all
	@for test_bin in $(TEST_BINS); do \
		./$$test_bin || exit $$?; \
	done
