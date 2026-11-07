# vade build. `make help` lists the targets.
#
# MODE selects a build directory under build/ with its own flags:
#   release  optimized, hardened (default)
#   debug    no optimization
#   san      AddressSanitizer + UndefinedBehaviorSanitizer
#   cov      LLVM source-based coverage (clang)
#   fuzz     libFuzzer instrumentation (LLVM clang)

CC       ?= cc
MODE     ?= release
BUILD    := build/$(MODE)
UNAME_S  := $(shell uname -s)
PREFIX   ?= /usr/local

# Coverage, the static analyzer and fuzzing need LLVM clang, whatever CC is.
CLANG        ?= clang
CLANG_FORMAT ?= clang-format
CLANG_TIDY   ?= clang-tidy
COV_MIN      ?= 90
FUZZ_TIME    ?= 60

ifeq ($(UNAME_S),Darwin)
LLVM_PROFDATA ?= xcrun llvm-profdata
LLVM_COV      ?= xcrun llvm-cov
else
LLVM_PROFDATA ?= llvm-profdata
LLVM_COV      ?= llvm-cov
endif

# SQLite comes from the system by default. STATIC_SQLITE=1 links it statically:
# Homebrew's archive on macOS, libsqlite3.a from the system on Linux.
ifeq ($(STATIC_SQLITE),1)
ifeq ($(UNAME_S),Darwin)
SQLITE_PREFIX ?= $(shell brew --prefix sqlite 2>/dev/null)
SQLITE_CFLAGS ?= -isystem $(SQLITE_PREFIX)/include
SQLITE_LIBS   ?= $(SQLITE_PREFIX)/lib/libsqlite3.a -lz
else
SQLITE_LIBS   ?= -Wl,-Bstatic -lsqlite3 -Wl,-Bdynamic -lpthread -ldl
endif
endif
SQLITE_CFLAGS ?=
SQLITE_LIBS   ?= -lsqlite3

WARNINGS := -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes \
            -Wpointer-arith -Wcast-qual -Wwrite-strings -Wvla -Wformat=2 -Wundef \
            -Wimplicit-fallthrough
ifeq ($(WERROR),1)
WARNINGS += -Werror
endif

ifeq ($(MODE),release)
MODE_CFLAGS   := -O2 -g -fstack-protector-strong
MODE_CPPFLAGS := -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2
else ifeq ($(MODE),debug)
MODE_CFLAGS   := -O0 -g3
else ifeq ($(MODE),san)
SANITIZE      := -fsanitize=address,undefined -fno-sanitize-recover=all
MODE_CFLAGS   := -O1 -g -fno-omit-frame-pointer $(SANITIZE)
MODE_LDFLAGS  := $(SANITIZE)
else ifeq ($(MODE),cov)
MODE_CFLAGS   := -O0 -g -fprofile-instr-generate -fcoverage-mapping
MODE_LDFLAGS  := -fprofile-instr-generate
else ifeq ($(MODE),fuzz)
MODE_CFLAGS   := -O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer-no-link,address,undefined
MODE_LDFLAGS  := -fsanitize=address,undefined
else
$(error unknown MODE '$(MODE)': use release, debug, san, cov or fuzz)
endif

# POSIX.1-2008 everywhere; macOS hides parts of it, such as mkdtemp, without _DARWIN_C_SOURCE.
FEATURES := -D_XOPEN_SOURCE=700
ifeq ($(UNAME_S),Darwin)
FEATURES += -D_DARWIN_C_SOURCE
endif

ALL_CPPFLAGS := -Isrc $(FEATURES) $(MODE_CPPFLAGS) $(SQLITE_CFLAGS) $(CPPFLAGS)
ALL_CFLAGS   := -std=c11 $(WARNINGS) $(MODE_CFLAGS) $(CFLAGS)
ALL_LDFLAGS  := $(MODE_LDFLAGS) $(LDFLAGS)
LDLIBS       := $(SQLITE_LIBS) -lm

MAIN_SRCS := src/vade.c src/vade_sh.c
LIB_SRCS  := $(filter-out $(MAIN_SRCS),$(wildcard src/*.c))
TEST_SRCS := $(filter-out tests/fuzz_%.c,$(wildcard tests/*.c))
LIB_OBJS  := $(LIB_SRCS:%.c=$(BUILD)/%.o)
TEST_OBJS := $(TEST_SRCS:%.c=$(BUILD)/%.o)
ALL_OBJS  := $(LIB_OBJS) $(TEST_OBJS) $(MAIN_SRCS:%.c=$(BUILD)/%.o) \
             $(BUILD)/tests/fuzz_analyze.o $(BUILD)/tests/fuzz_main.o
FORMAT_FILES := $(wildcard src/*.[ch] tests/*.[ch])

# Rebuild everything in this MODE when the compiler or flags change.
FLAGS_STAMP := $(BUILD)/.flags
FLAGS_NOW   := $(CC) $(ALL_CPPFLAGS) $(ALL_CFLAGS) $(ALL_LDFLAGS) $(LDLIBS)

# malloc_context_size keeps ASan's stack table under 65536 ids. On macOS, growing
# the table past that inside a forked child kills the child with SIGKILL.
ASAN_OPTIONS  ?= abort_on_error=1:strict_string_checks=1:malloc_context_size=5
UBSAN_OPTIONS ?= print_stacktrace=1:halt_on_error=1
export ASAN_OPTIONS UBSAN_OPTIONS

.PHONY: all help test check coverage coverage-report fuzz fuzz-run fuzz-replay analyze \
        format format-check tidy install uninstall clean FORCE

all: $(BUILD)/vade $(BUILD)/vade-sh

help:
	@echo 'make                 build vade and vade-sh into build/release'
	@echo 'make test            unit and CLI tests under ASan + UBSan'
	@echo 'make coverage        tests with coverage report, fails under COV_MIN% lines'
	@echo 'make fuzz            libFuzzer run of the command analyzer (LLVM clang)'
	@echo 'make analyze         clang static analyzer'
	@echo 'make tidy            clang-tidy'
	@echo 'make format          clang-format in place; format-check only checks'
	@echo 'make install         install into PREFIX (default /usr/local)'
	@echo 'options: MODE=release|debug|san|cov|fuzz  WERROR=1  STATIC_SQLITE=1'

$(FLAGS_STAMP): FORCE
	@mkdir -p $(@D)
	@echo '$(FLAGS_NOW)' | cmp -s - $@ || echo '$(FLAGS_NOW)' > $@

$(BUILD)/%.o: %.c $(FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) $(ALL_CPPFLAGS) $(ALL_CFLAGS) -MMD -MP -c -o $@ $<

$(BUILD)/libvade.a: $(LIB_OBJS)
	$(AR) rcs $@ $^

$(BUILD)/vade: $(BUILD)/src/vade.o $(BUILD)/libvade.a
	$(CC) $(ALL_LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/vade-sh: $(BUILD)/src/vade_sh.o $(BUILD)/libvade.a
	$(CC) $(ALL_LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/vade_test: $(TEST_OBJS) $(BUILD)/libvade.a
	$(CC) $(ALL_LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/fuzz_replay: $(BUILD)/tests/fuzz_analyze.o $(BUILD)/tests/fuzz_main.o $(BUILD)/libvade.a
	$(CC) $(ALL_LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/fuzz_analyze: $(BUILD)/tests/fuzz_analyze.o $(BUILD)/libvade.a
	$(CC) $(ALL_LDFLAGS) -fsanitize=fuzzer -o $@ $^ $(LDLIBS)

# Tests ------------------------------------------------------------------------

test:
	$(MAKE) MODE=san check

check: $(BUILD)/vade $(BUILD)/vade-sh $(BUILD)/vade_test $(BUILD)/fuzz_replay
	$(BUILD)/vade_test
	$(BUILD)/fuzz_replay tests/corpus/*
	sh tests/cli_test.sh $(BUILD)

# Coverage ---------------------------------------------------------------------

PROFILE_DIR := $(CURDIR)/$(BUILD)/profraw
COV_BINS    := $(BUILD)/vade_test -object $(BUILD)/vade -object $(BUILD)/vade-sh
COV_ARGS     = $(COV_BINS) -instr-profile=$(BUILD)/vade.profdata $(CURDIR)/src

coverage:
	$(MAKE) MODE=cov CC=$(CLANG) coverage-report

coverage-report: $(BUILD)/vade $(BUILD)/vade-sh $(BUILD)/vade_test
	@rm -rf $(PROFILE_DIR) && mkdir -p $(PROFILE_DIR)
	LLVM_PROFILE_FILE='$(PROFILE_DIR)/%p-%m.profraw' $(BUILD)/vade_test
	LLVM_PROFILE_FILE='$(PROFILE_DIR)/%p-%m.profraw' sh tests/cli_test.sh $(BUILD)
	$(LLVM_PROFDATA) merge -sparse -o $(BUILD)/vade.profdata $(PROFILE_DIR)/*.profraw
	$(LLVM_COV) report $(COV_ARGS)
	$(LLVM_COV) show $(COV_ARGS) -format=html -output-dir=$(BUILD)/html -show-branches=count
	$(LLVM_COV) export $(COV_ARGS) -format=lcov > $(BUILD)/lcov.info
	@pct=$$($(LLVM_COV) export $(COV_ARGS) -summary-only | grep -o '"lines":{[^}]*}' | tail -1 \
	      | grep -o '"percent":[0-9.]*' | cut -d: -f2); \
	echo "line coverage $$pct%, minimum $(COV_MIN)%; report in $(BUILD)/html/index.html"; \
	awk -v p="$$pct" -v m="$(COV_MIN)" 'BEGIN { exit !(p + 0 >= m + 0) }'

# Fuzzing ----------------------------------------------------------------------

fuzz:
	$(MAKE) MODE=fuzz CC=$(CLANG) fuzz-run

fuzz-run: $(BUILD)/fuzz_analyze
	@mkdir -p $(BUILD)/corpus
	$(BUILD)/fuzz_analyze -max_total_time=$(FUZZ_TIME) -max_len=4096 -artifact_prefix=$(BUILD)/ $(BUILD)/corpus tests/corpus

fuzz-replay: $(BUILD)/fuzz_replay
	$(BUILD)/fuzz_replay tests/corpus/*

# Static checks ----------------------------------------------------------------

analyze:
	@set -e; for f in $(LIB_SRCS) $(MAIN_SRCS); do \
	  echo "analyze $$f"; \
	  $(CLANG) --analyze -Xanalyzer -analyzer-output=text -Xclang -analyzer-werror \
	    $(ALL_CPPFLAGS) -std=c11 -o /dev/null $$f; \
	done

tidy:
	$(CLANG_TIDY) --quiet $(LIB_SRCS) $(MAIN_SRCS) -- $(ALL_CPPFLAGS) -std=c11

format:
	$(CLANG_FORMAT) -i $(FORMAT_FILES)

format-check:
	$(CLANG_FORMAT) --dry-run --Werror $(FORMAT_FILES)

# Install ----------------------------------------------------------------------

install: all
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 $(BUILD)/vade $(BUILD)/vade-sh $(DESTDIR)$(PREFIX)/bin/

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/vade $(DESTDIR)$(PREFIX)/bin/vade-sh

clean:
	rm -rf build

FORCE:

-include $(ALL_OBJS:.o=.d)
