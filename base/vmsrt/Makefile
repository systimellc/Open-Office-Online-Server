# Copyright (C) Bruli, 2026
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License as published by the Free Software Foundation; either
# version 2.1 of the License, or (at your option) any later version.
#
# This library is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with this library; if not, see
# <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# VMSRT - OpenVMS runtime for Linux (core: zones, descriptors, STR$, MOVC,
# ASTs/event flags, $ENQ/$DEQ on libdlm, $CMKRNL/$CMEXEC).
# libvmsrt_farm.a: the same with $ENQ/$DEQ on the farm's own lock manager
# instead of libdlm (src/vrt_farm.h: an OpenVMS Cluster of servers that
# share nothing).
# Windows (core and farm): CMakeLists.txt.

CC      ?= gcc
CFLAGS  ?= -std=gnu11 -O2 -g -Wall -Wextra -Wno-unused-parameter
# override: the archive goes into nginx modules and shared libraries even when
# CFLAGS is given on the command line (make CFLAGS="$(dpkg-buildflags ...)")
override CFLAGS += -fPIC -pthread
CPPFLAGS = -Iinclude -Isrc
LDLIBS   = -ldlm -lpthread

SRCS = src/movc.c src/ots.c src/vm_zone.c src/fatal.c src/descrip.c src/str.c src/ast.c src/enq.c src/cmode.c
OBJS = $(SRCS:.c=.o)

# Core: zones, descriptors, STR$ -- no lock manager, no threads, no libdlm.
# For processes that already use libdlm_lt themselves (dlmbt, nginx):
# libvmsrt.so links the threaded libdlm, and both must not share a process.
CORE_SRCS = src/movc.c src/ots.c src/vm_zone.c src/fatal.c src/descrip.c src/str.c
CORE_OBJS = $(CORE_SRCS:.c=.o)

# The farm: connection manager, circuits, lock manager. With VRT_FARM_DLM,
# enq.c calls it through vrt_dlm.h instead of libdlm; every object of the
# farm library is built with that define, in objects of its own (.farm.o),
# so the libdlm build stays as it is.
FARM_SRCS = src/farm.c src/farm_lock.c src/farm_net.c src/farm_crypto.c
FARM_HDRS = src/vrt_farm.h src/vrt_sys.h src/vrt_dlm.h
FARM_OBJS = $(SRCS:.c=.farm.o) $(FARM_SRCS:.c=.farm.o)

all: libvmsrt.a libvmsrt.so libvmsrt_core.a libvmsrt_farm.a

libvmsrt_farm.a: $(FARM_OBJS)
	ar rcs $@ $^

src/%.farm.o: src/%.c src/vrt_int.h src/vrt_plat.h $(FARM_HDRS) include/*.h
	$(CC) $(CFLAGS) -DVRT_FARM_DLM $(CPPFLAGS) -c -o $@ $<
src/movc.farm.o: src/movc.c src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) $(CFLAGS) $(NOBUILTIN) $(CPPFLAGS) -c -o $@ $<

core: libvmsrt_core.a

libvmsrt.a: $(OBJS)
	ar rcs $@ $^

libvmsrt_core.a: $(CORE_OBJS)
	ar rcs $@ $^

libvmsrt.so: $(OBJS)
	$(CC) -shared -o $@ $^ $(LDLIBS)

src/%.o: src/%.c src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

# movc.c holds the routines that replace memmove/memset: the compiler must
# not turn their byte loops back into calls of exactly those functions
NOBUILTIN = -fno-builtin $(shell $(CC) -Werror -fno-tree-loop-distribute-patterns -E -x c - </dev/null >/dev/null 2>&1 && echo -fno-tree-loop-distribute-patterns)
src/movc.o: src/movc.c src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) $(CFLAGS) $(NOBUILTIN) $(CPPFLAGS) -c -o $@ $<

# check-syms: what VMSRT takes from outside itself.
#
# The operating system's interfaces, each on a list with its reason, what
# the compiler and the linker add (toolchain.txt), and nothing else. Every
# copy goes through LIB$MOVC5 or LIB$MOVC5_64 (movc.c), every allocation
# through a zone, every text VMSRT writes is put together by its own
# routines (fatal.c) - so no memory, string, formatting or parsing routine
# of the C library is called, and none is on a list.
#
# Two lists, because the core is what every program links and must not
# grow by what only the cluster needs:
#
#   calls.txt           the core (CORE_SRCS)
#   calls-cluster.txt   what the cluster's sources take beyond it: threads,
#                       signals, the lock manager, sockets
#
# The check takes every undefined name of the objects that is not defined
# by one of them, and fails for each that no list names - first for the
# core's objects and the core's list, then for all objects and both. A
# list of what is allowed: one of forbidden names only catches what
# somebody thought of. (The check used to look for eighteen forbidden
# names - memcpy, strlen, malloc and their kin - and missed the routines
# of stdio, getenv and strtol that VMSRT did call.)
#
# The objects are built into test/syms/ against the mock <libdlm.h>, with
# the same flags as the library, so the check also runs where libdlm is
# not installed and does not touch the real objects.
SYMS_OBJS  = $(SRCS:src/%.c=test/syms/%.o) $(FARM_SRCS:src/%.c=test/syms/%.o)
CORE_SYMS  = $(CORE_SRCS:src/%.c=test/syms/%.o)
CORE_LISTS = calls.txt toolchain.txt
SYMS_LISTS = $(CORE_LISTS) calls-cluster.txt
test/syms/%.o: src/%.c src/vrt_int.h src/vrt_plat.h include/*.h
	@mkdir -p test/syms
	$(CC) $(CFLAGS) $(CPPFLAGS) -Itest/mock -c -o $@ $<
test/syms/farm%.o: src/farm%.c src/vrt_int.h src/vrt_plat.h $(FARM_HDRS) include/*.h
	@mkdir -p test/syms
	$(CC) $(CFLAGS) -DVRT_FARM_DLM $(CPPFLAGS) -c -o $@ $<
test/syms/movc.o: src/movc.c src/vrt_int.h src/vrt_plat.h include/*.h
	@mkdir -p test/syms
	$(CC) $(CFLAGS) $(NOBUILTIN) $(CPPFLAGS) -c -o $@ $<

# $(1): the objects, $(2): the lists they are held to, $(3): what they are
# called in the messages
define SYMS_CHECK
	@sed 's/#.*//' $(2) | awk 'NF >= 2 { print $$1 }' | sort -u > test/syms/allowed
	@nm --defined-only $(1) | awk 'NF == 3 { print $$3 }' | sort -u > test/syms/own
	@nm -u $(1) | awk 'NF == 2 { sub(/@.*/, "", $$2); print $$2 }' | sort -u > test/syms/undefined
	@[ -s test/syms/allowed ] && [ -s test/syms/own ] && [ -s test/syms/undefined ] \
	    || { echo "check-syms: a list is empty - the check would pass for the wrong reason"; exit 1; }
	@comm -23 test/syms/undefined test/syms/own > test/syms/outside
	@bad=$$(comm -23 test/syms/outside test/syms/allowed); \
	if [ -n "$$bad" ]; then \
	    echo "check-syms: $(3) takes from outside itself what no list names ($(2)):"; \
	    echo "$$bad" | sed 's/^/    /'; exit 1; \
	fi; \
	echo "check-syms: $(3) takes $$(wc -l < test/syms/outside) names from outside VMSRT, each on a list with its reason; no other"
endef

check-syms: $(SYMS_OBJS) $(SYMS_LISTS)
	@noreason=$$(sed 's/#.*//' $(SYMS_LISTS) | awk 'NF == 1 { print $$1 }'); \
	if [ -n "$$noreason" ]; then echo "check-syms: listed without a reason:" $$noreason; exit 1; fi
	$(call SYMS_CHECK,$(CORE_SYMS),$(CORE_LISTS),the core)
	$(call SYMS_CHECK,$(SYMS_OBJS),$(SYMS_LISTS),VMSRT with the cluster's sources)

# ---- tests: DLM mock instead of libdlm, with sanitizers -------------------
# -fno-sanitize-recover: what the undefined-behaviour sanitizer finds ends
# the test with a failure, as an address error always did. Without it a
# finding is a line among a thousand lines of output and the test passes -
# which is how a word read through a pointer to an odd address (str.c,
# class VS) went unseen: the result was right on x86-64, and nothing failed.
SANITIZE  = -fsanitize=address,undefined -fno-sanitize-recover=undefined
TESTFLAGS = -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -pthread \
            $(SANITIZE) -fno-omit-frame-pointer
test/vrt_test: test/vrt_test.c test/dlm_mock.c $(SRCS) src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) $(TESTFLAGS) -Iinclude -Isrc -Itest/mock -o $@ \
	    test/vrt_test.c test/dlm_mock.c $(SRCS)

test/vrt_test_plain: test/vrt_test.c test/dlm_mock.c $(SRCS) src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) -std=gnu11 -O2 -g -Wall -pthread -Iinclude -Isrc -Itest/mock -o $@ \
	    test/vrt_test.c test/dlm_mock.c $(SRCS)

# portable test of the core (zones, descriptors, STR$, MOVC) - the same file
# runs on Windows (CMakeLists.txt)
test/vrt_core_test: test/vrt_core_test.c $(CORE_SRCS) src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) $(TESTFLAGS) -Iinclude -Isrc -o $@ test/vrt_core_test.c $(CORE_SRCS)

# The same test without a sanitizer. With one, movc.c is compiled to its C
# loops alone (the sanitizer has to see every access to memory); without
# one, on x86-64, long blocks are moved and filled by the processor's
# block instructions, REP MOVSB and REP STOSB - which is what the library
# runs, so it is what has to be tested. _lib links libvmsrt_core.a, the
# objects exactly as the library gets them; _O0 compiles everything
# unoptimised, where the compiler loads the registers of the two
# instructions from memory and movc.c's routines are not built into each
# other.
test/vrt_core_test_lib: test/vrt_core_test.c libvmsrt_core.a src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) -std=gnu11 -O2 -g -Wall -Wextra -Wno-unused-parameter -pthread -Iinclude -Isrc -o $@ \
	    test/vrt_core_test.c libvmsrt_core.a
test/vrt_core_test_O0: test/vrt_core_test.c $(CORE_SRCS) src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) -std=gnu11 -O0 -g -Wall -Wextra -Wno-unused-parameter $(NOBUILTIN) -pthread -Iinclude -Isrc -o $@ \
	    test/vrt_core_test.c $(CORE_SRCS)

# The Windows code paths of the core, compiled and run on Linux against
# test/winsim/windows.h, a small emulation of the Win32 calls they use
# (VirtualAlloc/VirtualFree/VirtualQuery, SRWLOCK, InitOnce, BCrypt).
# It checks our use of those calls, not Windows itself.
test/vrt_core_test_winsim: test/vrt_core_test.c $(CORE_SRCS) test/winsim/windows.h test/winsim/winsim.c src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) $(TESTFLAGS) -D_WIN32 -DVRT_WINSIM -Itest/winsim -Iinclude -Isrc -o $@ \
	    test/vrt_core_test.c test/winsim/winsim.c $(CORE_SRCS)

# OTS$MOVE3/MOVE5, STR$ANALYZE_SDESC_64, and that STR$ reads a 32-bit
# descriptor as one whatever its padding holds. Built twice, unoptimised and
# optimised: what a compiler leaves in a descriptor's padding differs
# between the two, and the test must pass with either.
test/ots_sdesc64_test_O0: test/ots_sdesc64_test.c $(CORE_SRCS) src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) -std=gnu11 -O0 -g -Wall $(SANITIZE) -fno-builtin -pthread -Iinclude -Isrc -o $@ \
	    test/ots_sdesc64_test.c $(CORE_SRCS)
test/ots_sdesc64_test_O2: test/ots_sdesc64_test.c $(CORE_SRCS) src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) -std=gnu11 -O2 -g -Wall $(SANITIZE) -fno-builtin -pthread -Iinclude -Isrc -o $@ \
	    test/ots_sdesc64_test.c $(CORE_SRCS)

# The farm. farm_test: several nodes in one process on loopback ports -
# the crypto against the published vectors, forming, locks across nodes,
# remastering, a crash, the quorum hang, a partition and CLUEXIT, joining
# and leaving (about a minute). vrt_test_farm: the whole $ENQ/$DEQ test of
# vrt_test.c with the farm's lock manager in place of the libdlm mock, the
# process a node of its own (test/farm_shim.c answers the mock's hooks).
FARM_TEST_SRCS = $(SRCS) $(FARM_SRCS)
test/farm_test: test/farm_test.c $(FARM_TEST_SRCS) $(FARM_HDRS) src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) $(TESTFLAGS) -DVRT_FARM_DLM -Iinclude -Isrc -o $@ test/farm_test.c $(FARM_TEST_SRCS)
test/vrt_test_farm: test/vrt_test.c test/farm_shim.c $(FARM_TEST_SRCS) $(FARM_HDRS) src/vrt_int.h src/vrt_plat.h include/*.h
	$(CC) $(TESTFLAGS) -DVRT_FARM_DLM -Iinclude -Isrc -o $@ test/vrt_test.c test/farm_shim.c $(FARM_TEST_SRCS)

test: test/vrt_test test/vrt_test_plain test/vrt_core_test test/vrt_core_test_lib test/vrt_core_test_O0 \
      test/vrt_core_test_winsim \
      test/ots_sdesc64_test_O0 test/ots_sdesc64_test_O2 test/farm_test test/vrt_test_farm check-syms
	./test/vrt_test_plain
	ASAN_OPTIONS=detect_leaks=0 ./test/vrt_test
	ASAN_OPTIONS=detect_leaks=0 ./test/vrt_test_farm
	ASAN_OPTIONS=detect_leaks=0 ./test/farm_test
	ASAN_OPTIONS=detect_leaks=0 ./test/vrt_core_test
	./test/vrt_core_test_lib
	./test/vrt_core_test_O0
	ASAN_OPTIONS=detect_leaks=0 ./test/vrt_core_test_winsim
	ASAN_OPTIONS=detect_leaks=0 ./test/ots_sdesc64_test_O0
	ASAN_OPTIONS=detect_leaks=0 ./test/ots_sdesc64_test_O2

clean:
	rm -f $(OBJS) $(FARM_OBJS) libvmsrt.a libvmsrt.so libvmsrt_core.a libvmsrt_farm.a \
	    test/vrt_test test/vrt_test_plain test/farm_test test/vrt_test_farm \
	    test/ots_sdesc64_test_O0 test/ots_sdesc64_test_O2 \
	      test/vrt_core_test test/vrt_core_test_lib test/vrt_core_test_O0 test/vrt_core_test_winsim
	rm -rf test/syms

.PHONY: all core test clean check-syms
