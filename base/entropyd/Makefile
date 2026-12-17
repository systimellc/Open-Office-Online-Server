# Copyright (C) Bruli, 2026
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, version 3.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: GPL-3.0-only

# Linux and macOS build of the entropy daemon (Windows: projects/entropyd.vcxproj).
#
#   make          build/entropyd, the daemon, optimised; build/ea, the
#                 SP 800-90B estimator for the assessment (README.md)
#   make check    the daemon's calls of the C library (check-syms); the
#                 daemon again with AddressSanitizer and
#                 UndefinedBehaviorSanitizer, entd_test against it with the
#                 zones' full checks; the base library's tests and source
#                 checks (../test), which cover the daemon's sources
#   make install  the daemon to /usr/local/sbin, the systemd unit (Linux) or
#                 the launchd job (macOS)

CC      ?= cc
WARN     = -Wall -Wextra -Wno-unused-parameter
SAN     ?= -fsanitize=address,undefined -fno-omit-frame-pointer
B        = build
INC      = -I../src/common -I../src/crypto -I../vmsrt/include -I../vmsrt/src -Isrc

# the library's code as the daemon needs it: the descriptor and crypto
# primitives, the hashes, the DRBG, the health tests and the noise source
LIB      = $(wildcard ../src/common/*.c) $(wildcard ../src/crypto/*.c)
VMSRT    = ../vmsrt/src/vm_zone.c ../vmsrt/src/fatal.c ../vmsrt/src/descrip.c ../vmsrt/src/str.c ../vmsrt/src/movc.c
DAEMON   = src/entropyd.c src/pool.c src/ntp.c src/proto.c src/entc.c src/plat_posix.c
TESTED   = src/pool.c src/ntp.c src/proto.c src/entc.c src/plat_posix.c
HDRS     = $(wildcard src/*.h) $(wildcard ../src/common/*.h) $(wildcard ../src/crypto/*.h)

# no builtins: compilers would turn byte loops into the C library's memcpy
# and memset, the very calls the code avoids (../test/Makefile)
NOBUILTIN = -fno-builtin $(shell $(CC) -Werror -fno-tree-loop-distribute-patterns -E -x c - </dev/null >/dev/null 2>&1 && echo -fno-tree-loop-distribute-patterns)
POISON   = $(shell $(CC) -Werror -ftrivial-auto-var-init=pattern -E -x c - </dev/null >/dev/null 2>&1 && echo -ftrivial-auto-var-init=pattern)
HARDEN_C = -fstack-protector-strong -D_FORTIFY_SOURCE=2 -fPIE
HARDEN   = $(HARDEN_C) -pie
RELEASE  = -std=gnu11 -O2 -g $(WARN) $(NOBUILTIN) $(HARDEN)
TEST     = -std=gnu11 -O1 -g $(WARN) $(NOBUILTIN) $(POISON) $(SAN)

all: $(B)/entropyd $(B)/ea

$(B) $(B)/san:
	mkdir -p $@

$(B)/entropyd: $(DAEMON) $(LIB) $(VMSRT) $(HDRS) | $(B)
	$(CC) $(RELEASE) $(INC) -pthread -o $@ $(DAEMON) $(LIB) $(VMSRT)

# the estimator: a test tool, C library allowed (tools/ea.c)
$(B)/ea: tools/ea.c | $(B)
	$(CC) -std=gnu11 -O2 $(WARN) -o $@ $< -lm

$(B)/san/entropyd: $(DAEMON) $(LIB) $(VMSRT) $(HDRS) | $(B)/san
	$(CC) $(TEST) $(INC) -pthread -o $@ $(DAEMON) $(LIB) $(VMSRT)

$(B)/san/entd_test: test/entd_test.c ../test/test_common.h $(TESTED) $(LIB) $(VMSRT) $(HDRS) | $(B)/san
	$(CC) $(TEST) $(INC) -pthread -o $@ test/entd_test.c $(TESTED) $(LIB) $(VMSRT)

# The daemon's own sources call nothing of the C library but the base
# library's few and the system calls calls.txt lists with their reasons:
# -O2 and -O0, gcc and clang where both are installed (../test/Makefile,
# check-syms, says why both levels).
LIBC_SO := $(shell $(CC) -print-file-name=libc.so.6)
check-syms: | $(B)
	@rm -rf $(B)/syms
	@mkdir -p $(B)/syms
	@nm -D --defined-only $(LIBC_SO) | awk '{print $$3}' | sed 's/@.*//' | sort -u > $(B)/syms/libc.names
	@for cc in $(CC) $$(command -v clang >/dev/null && echo clang); do for o in -O2 -O0; do \
	    d=$(B)/syms/$$(basename $$cc)$$o; mkdir -p $$d; \
	    nb="-fno-builtin"; [ $$cc = $(CC) ] && nb="$(NOBUILTIN)"; \
	    for f in $(DAEMON); do \
	        $$cc -std=gnu11 $$o $$nb $(HARDEN_C) $(INC) -c -o $$d/$$(basename $$f .c).o $$f || exit 1; done; \
	    python3 -I ../test/check_calls.py --platform linux --names $(B)/syms/libc.names --extra calls.txt $$d/*.o \
	        > $$d/calls.txt || { cat $$d/calls.txt; touch $(B)/syms/FAIL; }; \
	done; done; [ ! -e $(B)/syms/FAIL ] || exit 1
	@sed 's/^check_calls: /check-syms: /' $(B)/syms/$$(basename $(CC))-O2/calls.txt

check: all $(B)/san/entropyd $(B)/san/entd_test check-syms
	VRT_VM_CHECK=full,abort UBSAN_OPTIONS=halt_on_error=1 ./$(B)/san/entd_test ./$(B)/san/entropyd
	$(MAKE) -C ../test check

PREFIX ?= /usr/local
install: $(B)/entropyd
	install -d $(DESTDIR)$(PREFIX)/sbin
	install -m 0755 $(B)/entropyd $(DESTDIR)$(PREFIX)/sbin/entropyd
	@if [ "$$(uname)" = Darwin ]; then \
	    install -d $(DESTDIR)/Library/LaunchDaemons && \
	    install -m 0644 service/ch.bruli.entropyd.plist $(DESTDIR)/Library/LaunchDaemons/ && \
	    echo "then: sudo launchctl bootstrap system /Library/LaunchDaemons/ch.bruli.entropyd.plist"; \
	else \
	    install -d $(DESTDIR)/etc/systemd/system && \
	    install -m 0644 service/entropyd.service $(DESTDIR)/etc/systemd/system/ && \
	    echo "then: sudo systemctl daemon-reload && sudo systemctl enable --now entropyd"; \
	fi

clean:
	rm -rf $(B)

.PHONY: all check check-syms install clean
