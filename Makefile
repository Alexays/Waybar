.PHONY: build build-debug run clean default install

default: build

build:
	meson setup build -Drfkill=enabled
	ninja -C build

build-debug:
	meson setup build --buildtype=debug -Drfkill=enabled
	ninja -C build

install: build
	ninja -C build install

run: build
	./build/waybar

debug-run: build-debug
	./build/waybar --log-level debug

test:
	meson test -C build --verbose --suite waybar
.PHONY: test

test-detailed:
	meson test -C build --verbose --print-errorlogs --test-args='--reporter console -s'
.PHONY: test-detailed

format:
	git diff --name-only --diff-filter=ACMR | \
		grep -E '\.(c|h|cpp|hpp)$$' | \
		xargs -r clang-format -i

clean:
	rm -rf build
