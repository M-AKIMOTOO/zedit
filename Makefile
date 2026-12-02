ifneq ($(filter default undefined,$(origin CC)),)
CC := gcc
endif
OBJC := clang
CFLAGS ?= -O2 -g0
TERMINAL_SRC := src/terminal.c src/term_text.c src/term_io.c src/paths.c src/search.c
TERMINAL_HDR := $(TERMINAL_SRC:.c=.h)
CLI_SRC := src/cli.c src/vim_mode.c $(TERMINAL_SRC)
CLI_HDR := src/cli.h src/vim_mode.h $(TERMINAL_HDR)
MAC_SRC := src/zip.c $(CLI_SRC)
MAC_OBJ := $(patsubst src/%.c,build/%-macos.o,$(MAC_SRC))
WARN := -std=c11 -Wall -Wextra -Wpedantic -Werror
PKG_CONFIG ?= pkg-config
GTK_FLAGS = $$($(PKG_CONFIG) --cflags --libs gtk+-3.0 | sed 's/-I/-isystem /g')
PREFIX ?= $(HOME)
BINDIR ?= $(PREFIX)/bin
DESTDIR ?=
INSTALL ?= install
ifeq ($(OS),Windows_NT)
DEFAULT := windows
WINCC ?= $(CC)
else
WINCC ?= x86_64-w64-mingw32-gcc
HOST_OS := $(shell uname -s)
ifeq ($(HOST_OS),Darwin)
DEFAULT := macos
else
DEFAULT := linux
endif
endif

.PHONY: all linux windows macos test test-sanitize clean
all: $(DEFAULT)
linux: build/zedit
windows: build/zedit.exe
macos: build/zedit.app/Contents/MacOS/zedit

build:
	mkdir -p build

build/zedit: src/gtk.c src/entry_list.c src/entry_list.h src/fast_view.c src/fast_view.h src/zip.c src/zip.h src/crc32_table.h $(CLI_SRC) $(CLI_HDR) Makefile | build
	$(CC) $(WARN) $(CFLAGS) src/gtk.c src/entry_list.c src/fast_view.c src/zip.c $(CLI_SRC) $(GTK_FLAGS) -o $@

build/zedit.exe: src/win32.c src/zip.c src/zip.h src/crc32_table.h $(CLI_SRC) $(CLI_HDR) Makefile | build
	$(WINCC) $(WARN) $(CFLAGS) -municode -Wl,--subsystem,windows src/win32.c src/zip.c $(CLI_SRC) -lcomdlg32 -luser32 -lgdi32 -lshell32 -o $@

build/%-macos.o: src/%.c src/zip.h src/crc32_table.h $(CLI_HDR) Makefile | build
	$(CC) $(WARN) $(CFLAGS) -isysroot "$$(xcrun --show-sdk-path)" -mmacosx-version-min=11.0 -c $< -o $@

build/zedit.app/Contents/MacOS/zedit: src/macos.m $(MAC_OBJ) packaging/Info.plist | build
	mkdir -p build/zedit.app/Contents/MacOS
	$(OBJC) -Wall -Wextra -Werror $(CFLAGS) -fobjc-arc -isysroot "$$(xcrun --show-sdk-path)" -mmacosx-version-min=11.0 src/macos.m $(MAC_OBJ) -framework Cocoa -lobjc -o $@
	cp packaging/Info.plist build/zedit.app/Contents/Info.plist

build/zip-probe: tests/probe.c src/zip.c src/zip.h src/crc32_table.h | build
	$(CC) $(WARN) $(CFLAGS) -Isrc tests/probe.c src/zip.c -o $@

test: build/zip-probe
	python3 tests/test_zip.py build/zip-probe

test-sanitize: | build
	$(CC) $(WARN) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc tests/probe.c src/zip.c -o build/zip-probe-sanitize
	python3 tests/test_zip.py build/zip-probe-sanitize

clean:
	rm -rf build

build/gtk-smoke: tests/gtk_smoke.c src/gtk.c src/entry_list.c src/entry_list.h src/fast_view.c src/fast_view.h src/zip.c src/zip.h src/crc32_table.h $(CLI_SRC) $(CLI_HDR) Makefile | build
	$(CC) $(WARN) $(CFLAGS) -Isrc tests/gtk_smoke.c src/entry_list.c src/fast_view.c src/zip.c $(CLI_SRC) $(GTK_FLAGS) -o $@

build/win32-smoke.exe: tests/win32_smoke.c src/win32.c src/zip.c src/zip.h src/crc32_table.h $(CLI_SRC) $(CLI_HDR) Makefile | build
	$(WINCC) $(WARN) $(CFLAGS) -municode -Wl,--subsystem,windows tests/win32_smoke.c src/zip.c $(CLI_SRC) -lcomdlg32 -luser32 -lgdi32 -lshell32 -o $@

.PHONY: test-gtk test-windows
test-gtk: build/gtk-smoke
	xvfb-run -a python3 tests/gui_smoke.py build/gtk-smoke

test-windows: build/win32-smoke.exe
	xvfb-run -a python3 tests/gui_smoke.py build/win32-smoke.exe --wine

ZIP ?= ../angcheck/20230930.zip
build/gtk-bench: tests/gtk_bench.c src/gtk.c src/entry_list.c src/entry_list.h src/fast_view.c src/fast_view.h src/zip.c src/zip.h src/crc32_table.h $(CLI_SRC) $(CLI_HDR) Makefile | build
	$(CC) $(WARN) $(CFLAGS) tests/gtk_bench.c src/entry_list.c src/fast_view.c src/zip.c $(CLI_SRC) $(GTK_FLAGS) -o $@
.PHONY: benchmark
benchmark: build/gtk-bench
	xvfb-run -a ./build/gtk-bench "$(ZIP)" $(BENCH_ARGS)

build/fast-view-test: tests/fast_view_test.c src/fast_view.c src/fast_view.h | build
	$(CC) $(WARN) $(CFLAGS) tests/fast_view_test.c $(GTK_FLAGS) -o $@
.PHONY: test-fast-view test-fast-view-sanitize
test-fast-view: build/fast-view-test
	xvfb-run -a ./build/fast-view-test
test-fast-view-sanitize: | build
	$(CC) $(WARN) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer tests/fast_view_test.c $(GTK_FLAGS) -o build/fast-view-test-sanitize
	xvfb-run -a env ASAN_OPTIONS=detect_leaks=0 ./build/fast-view-test-sanitize

.PHONY: snapshot format-view
snapshot: build/fast-view-test
	xvfb-run -a env ZEDIT_VIEW_SCREENSHOT=build/fast-view.png ./build/fast-view-test
format-view:
	clang-format -i -style='{BasedOnStyle: LLVM, IndentWidth: 4, ColumnLimit: 100}' src/fast_view.c src/fast_view.h tests/fast_view_test.c tests/gtk_bench.c

# Install the host's executable; PREFIX defaults to the current user's home.
ifeq ($(DEFAULT),windows)
INSTALL_SOURCE := build/zedit.exe
INSTALL_NAME := zedit.exe
else ifeq ($(DEFAULT),macos)
INSTALL_SOURCE := build/zedit.app/Contents/MacOS/zedit
INSTALL_NAME := zedit
else
INSTALL_SOURCE := build/zedit
INSTALL_NAME := zedit
endif

.PHONY: install
install: $(INSTALL_SOURCE)
	$(INSTALL) -d "$(DESTDIR)$(BINDIR)"
	$(INSTALL) -m 755 "$(INSTALL_SOURCE)" "$(DESTDIR)$(BINDIR)/$(INSTALL_NAME)"

.PHONY: test-gtk-sanitize
test-gtk-sanitize: | build
	$(CC) $(WARN) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc tests/gtk_smoke.c src/entry_list.c src/fast_view.c src/zip.c $(CLI_SRC) $(GTK_FLAGS) -o build/gtk-smoke-sanitize
	xvfb-run -a env ASAN_OPTIONS=detect_leaks=0 python3 tests/gui_smoke.py build/gtk-smoke-sanitize

.PHONY: test-gtk-native
test-gtk-native: build/gtk-smoke
	xvfb-run -a python3 tests/gui_smoke.py build/gtk-smoke --native-text-view

.PHONY: test-vim
test-vim: build/zedit
	python3 tests/test_vim.py build/zedit

.PHONY: test-terminal
test-terminal: $(INSTALL_SOURCE)
	python3 tests/test_terminal.py $(INSTALL_SOURCE)
