CFLAGS ?= -O2 -Wall -Wextra -Wpedantic -std=c11
.PHONY: all clean demo test
all: build/ordered_ipc build/monitor
build:
	mkdir -p build
build/%: src/%.c | build
	$(CC) $(CFLAGS) -pthread $< -o $@
test: all
	python3 tests/check.py
demo: all
	@dir=$$(mktemp -d) || exit 1; trap 'rm -rf "$$dir"' EXIT; \
	./build/ordered_ipc examples/lines.txt "$$dir/log" && cat "$$dir/log"
	./build/monitor 10000
clean:
	rm -rf build
