# Tickguard build.
#
#   make              build for this machine (Linux or another POSIX system)
#   make test         unit tests
#   make system-test  end-to-end tests, writes docs/verification-report.md (needs root for RT)
#   make qnx          cross-build for QNX 8 on aarch64 (Raspberry Pi 4/5). Needs the QNX SDP environment.
#   make qnx-check    compile-check the QNX back end against stub headers (no QNX needed)

CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -Wall -Wextra -Wpedantic -Wshadow
CPPFLAGS += -Iinclude -D_GNU_SOURCE
LDLIBS  += -lpthread -lrt -lm

BUILD   ?= build
COMMON  := src/common/stats.c src/common/ring.c src/common/pressure.c src/common/detector.c \
           src/common/util.c src/common/ipc_posix.c src/common/ipc_qnx.c

BINS := $(BUILD)/tg-sensor $(BUILD)/tg-monitor $(BUILD)/tg-supervisor
TESTS := $(patsubst tests/unit/%.c,$(BUILD)/tests/%,$(wildcard tests/unit/test_*.c))

.PHONY: all test system-test qnx qnx-check clean format

all: $(BINS)

$(BUILD)/tg-sensor: src/sensor/main.c $(COMMON) $(wildcard include/tg/*.h)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ src/sensor/main.c $(COMMON) $(LDLIBS)

$(BUILD)/tg-monitor: src/monitor/main.c $(COMMON) $(wildcard include/tg/*.h)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ src/monitor/main.c $(COMMON) $(LDLIBS)

$(BUILD)/tg-supervisor: src/supervisor/main.c src/supervisor/http.c src/supervisor/http.h $(COMMON) $(wildcard include/tg/*.h)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ src/supervisor/main.c src/supervisor/http.c $(COMMON) $(LDLIBS)

$(BUILD)/tests/%: tests/unit/%.c tests/unit/check.h $(COMMON) $(wildcard include/tg/*.h)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Itests/unit -o $@ $< $(COMMON) $(LDLIBS)

test: $(TESTS)
	@set -e; for t in $(TESTS); do $$t; done

system-test: all
	python3 tests/system_test.py

# QNX 8.0 cross build. Run `source ~/qnx800/qnxsdp-env.sh` first.
qnx:
	$(MAKE) BUILD=build-qnx CC="qcc -Vgcc_ntoaarch64le" CPPFLAGS="-Iinclude -D_QNX_SOURCE" LDLIBS="-lsocket -lm" all

# Compiles the QNX back end with stub headers, to catch typos without a QNX toolchain.
# It proves the code is well-formed C against the documented API. It does not prove it runs.
qnx-check:
	$(CC) -std=c11 -Wall -Wextra -Werror -fsyntax-only -D_GNU_SOURCE -D__QNX__ -Itests/qnx-stub -Iinclude src/common/ipc_qnx.c
	$(CC) -std=c11 -Wall -Wextra -Werror -fsyntax-only -D_GNU_SOURCE -D__QNX__ -D_QNX_SOURCE -Itests/qnx-stub -Iinclude src/common/ring.c
	@echo "QNX back end: syntax and types OK against stub headers"

format:
	clang-format -i src/*/*.c src/*/*.h include/tg/*.h tests/unit/*.c tests/unit/*.h

clean:
	rm -rf build build-qnx
