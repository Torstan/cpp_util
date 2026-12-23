SUBDIRS := computational_geometry concurrent_queue conn_util immutable_container redis signal_backtrace

.PHONY: all test clean format lint test-lint build-asan test-asan build-ubsan test-ubsan build-tsan test-tsan test-sanitizers help $(SUBDIRS)

all build-asan test-asan build-ubsan test-ubsan build-tsan test-tsan:
	@for dir in $(SUBDIRS); do \
		$(MAKE) -C $$dir $@ || exit $$?; \
	done

test:
	@for dir in $(SUBDIRS); do \
		$(MAKE) -C $$dir test || exit $$?; \
	done
	bash scripts/lint_self_test.sh
	bash scripts/lint.sh all build

format:
	bash scripts/lint.sh format

lint:
	bash scripts/lint.sh all build

test-lint:
	bash scripts/lint_self_test.sh

test-sanitizers: test-asan test-ubsan test-tsan

clean:
	rm -rf build build-asan build-ubsan build-asan-ubsan build-tsan
	@for dir in $(SUBDIRS); do \
		$(MAKE) -C $$dir clean || exit $$?; \
	done

help:
	@echo "Available targets:"
	@echo "  make all"
	@echo "  make format"
	@echo "  make lint"
	@echo "  make test-lint"
	@echo "  make test"
	@echo "  make build-asan / make test-asan"
	@echo "  make build-ubsan / make test-ubsan"
	@echo "  make build-tsan / make test-tsan"
	@echo "  make test-sanitizers"
	@echo "  make clean"

$(SUBDIRS):
	$(MAKE) -C $@ all
