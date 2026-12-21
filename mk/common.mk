.DEFAULT_GOAL := all

CXX ?= g++
UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)

WERROR ?= 1
SANITIZER ?= none

STRICT_WARN_FLAGS := \
	-Wall \
	-Wextra \
	-Wpedantic \
	-Wshadow \
	-Wnon-virtual-dtor \
	-Woverloaded-virtual \
	-Wformat=2 \
	-Wimplicit-fallthrough \
	-Wnull-dereference \
	-Wundef
ifeq ($(WERROR),1)
STRICT_WARN_FLAGS += -Werror
endif

ifeq ($(SANITIZER),none)
  BUILD_DIR := build
  OPT_FLAGS ?= -O2
  SAN_CXXFLAGS :=
  SAN_LDFLAGS :=
else ifeq ($(SANITIZER),asan)
  BUILD_DIR := build-asan
  OPT_FLAGS := -O1 -g
  SAN_CXXFLAGS := -fsanitize=address -fno-omit-frame-pointer
  SAN_LDFLAGS := -fsanitize=address
else ifeq ($(SANITIZER),ubsan)
  BUILD_DIR := build-ubsan
  OPT_FLAGS := -O1 -g
  SAN_CXXFLAGS := -fsanitize=undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
  SAN_LDFLAGS := -fsanitize=undefined -fno-sanitize-recover=all
else ifeq ($(SANITIZER),asan_ubsan)
  BUILD_DIR := build-asan-ubsan
  OPT_FLAGS := -O1 -g
  SAN_CXXFLAGS := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
  SAN_LDFLAGS := -fsanitize=address,undefined -fno-sanitize-recover=all
else ifeq ($(SANITIZER),tsan)
  BUILD_DIR := build-tsan
  OPT_FLAGS := -O1 -g
  SAN_CXXFLAGS := -fsanitize=thread -fno-omit-frame-pointer
  SAN_LDFLAGS := -fsanitize=thread
else
  $(error Unsupported SANITIZER='$(SANITIZER)'. Expected one of: none, asan, ubsan, asan_ubsan, tsan.)
endif

ASAN_OPTIONS ?= halt_on_error=1:abort_on_error=0:detect_stack_use_after_return=0
UBSAN_OPTIONS ?= print_stacktrace=1:halt_on_error=1
TSAN_OPTIONS ?= halt_on_error=1:abort_on_error=0

COMMON_CXXFLAGS := -std=c++17 $(OPT_FLAGS) $(STRICT_WARN_FLAGS) $(SAN_CXXFLAGS)
COMMON_LDFLAGS := $(SAN_LDFLAGS)
SAN_CLEAN_DIRS := build build-asan build-ubsan build-asan-ubsan build-tsan
SAN_BUILD_TARGET ?= all

ifeq ($(SANITIZER),none)
.PHONY: build-asan test-asan build-ubsan test-ubsan build-tsan test-tsan test-sanitizers

build-asan:
	$(MAKE) SANITIZER=asan $(SAN_BUILD_TARGET)

test-asan:
	ASAN_OPTIONS="$(ASAN_OPTIONS)" $(MAKE) SANITIZER=asan test

build-ubsan:
	$(MAKE) SANITIZER=ubsan $(SAN_BUILD_TARGET)

test-ubsan:
	UBSAN_OPTIONS="$(UBSAN_OPTIONS)" $(MAKE) SANITIZER=ubsan test

build-tsan:
	$(MAKE) SANITIZER=tsan $(SAN_BUILD_TARGET)

test-tsan:
	TSAN_OPTIONS="$(TSAN_OPTIONS)" $(MAKE) SANITIZER=tsan test

test-sanitizers: test-asan test-ubsan test-tsan
endif

.PHONY: lint
$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

lint:
	bash ../scripts/lint.sh all ../build .

ifndef CUSTOM_CLEAN
.PHONY: clean
clean:
	rm -rf $(SAN_CLEAN_DIRS)
endif
