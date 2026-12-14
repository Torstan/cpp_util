include ../mk/common.mk

CXXFLAGS ?= $(COMMON_CXXFLAGS)
CPPFLAGS ?= -Iinclude
LDFLAGS ?= $(COMMON_LDFLAGS)

SRC_DIR := src
TEST_DIR := tests

SRCS := $(wildcard $(SRC_DIR)/*.cpp)
OBJS := $(patsubst $(SRC_DIR)/%.cpp,$(BUILD_DIR)/%.o,$(SRCS))
DEPS := $(OBJS:.o=.d)
TEST_SRCS := $(wildcard $(TEST_DIR)/*_test.cpp)
TEST_BINS := $(patsubst $(TEST_DIR)/%.cpp,$(BUILD_DIR)/%,$(TEST_SRCS))
HEADERS := $(wildcard include/conn_util/*.h)

.PHONY: all test clean lint
.SECONDARY: $(OBJS)

all: $(TEST_BINS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.cpp $(HEADERS) Makefile ../mk/common.mk | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/%: $(TEST_DIR)/%.cpp $(OBJS) $(HEADERS) Makefile ../mk/common.mk | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< $(OBJS) -o $@ $(LDFLAGS)

test: all
	@for test_bin in $(TEST_BINS); do \
		./$$test_bin || exit $$?; \
	done

lint:
	bash ../scripts/lint.sh all ../build .

clean:
	rm -rf $(SAN_CLEAN_DIRS)

-include $(DEPS)
