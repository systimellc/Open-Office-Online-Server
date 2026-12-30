# Copyright (C) Bruli, 2026
#
# This program is free software: you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the Free
# Software Foundation, version 3.
#
# This program is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
# or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
# for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: GPL-3.0-only

# Linux test build of the base library (not a product build: the programs
# that use the library build it with Visual Studio on Windows).
#
#   make             the test programs
#   make check       the tests with AddressSanitizer and
#                    UndefinedBehaviorSanitizer and the zones' full checks,
#                    then the source checks of the coding standards and the
#                    symbol checks (gcc and clang, -O2 and -O0), and the
#                    cryptography compiled for Windows

CC      ?= gcc
WARN     = -Wall -Wextra -Wno-unused-parameter
CFLAGS  ?= -std=gnu11 -O1 -g $(WARN)
SAN     ?= -fsanitize=address,undefined -fno-omit-frame-pointer
INC      = -I../src/common -I../src/crypto -I../vmsrt/include -I../vmsrt/src
B        = build

BASE     = $(wildcard ../src/common/*.c) $(wildcard ../src/crypto/*.c)
HDRS     = $(wildcard ../src/common/*.h) $(wildcard ../src/crypto/*.h)
VMSRT_REST = ../vmsrt/src/vm_zone.c ../vmsrt/src/fatal.c ../vmsrt/src/descrip.c ../vmsrt/src/str.c

# All library code is compiled with -fno-builtin: without it, compilers
# turn byte loops into calls to the very functions the code avoids (the
# WOPI server's README, "Strings and memory"). The Visual Studio projects do
# the same with clang-cl.
NOBUILTIN = -fno-builtin $(shell $(CC) -Werror -fno-tree-loop-distribute-patterns -E -x c - </dev/null >/dev/null 2>&1 && echo -fno-tree-loop-distribute-patterns)
# Uninitialised locals filled with a pattern in the test builds, so that a
# read of one fails the same way every run (the WOPI server's test/Makefile
# has the story); probed, because older compilers lack the option.
POISON   = $(shell $(CC) -Werror -ftrivial-auto-var-init=pattern -E -x c - </dev/null >/dev/null 2>&1 && echo -ftrivial-auto-var-init=pattern)
PROD     = $(CFLAGS) $(NOBUILTIN) $(POISON)

all: $(B)/crypto_test $(B)/pqc_test $(B)/rng_test $(B)/rsa_test $(B)/rsa_test_o2

$(B):
	mkdir -p $(B)

# vmsrt's movc.c must not be compiled back into memmove/memset calls
$(B)/movc_san.o: ../vmsrt/src/movc.c | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -c -o $@ $<

$(B)/crypto_test: $(BASE) $(HDRS) crypto_test.c test_common.h $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(PROD) $(SAN) $(INC) -pthread -o $@ $(BASE) crypto_test.c $(VMSRT_REST) $(B)/movc_san.o

$(B)/pqc_test: $(BASE) $(HDRS) pqc_test.c test_common.h $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(PROD) $(SAN) $(INC) -pthread -o $@ $(BASE) pqc_test.c $(VMSRT_REST) $(B)/movc_san.o

$(B)/rng_test: $(BASE) $(HDRS) rng_test.c test_common.h $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(PROD) $(SAN) $(INC) -pthread -o $@ $(BASE) rng_test.c $(VMSRT_REST) $(B)/movc_san.o

# RSA twice: with the sanitizers, as the others, on the part of the vectors
# mk_rsa_vectors.py --quick keeps; and optimised without them on all of the
# vectors - a private operation of 4096 bits takes a second and a half
# under AddressSanitizer, and Wycheproof's files hold hundreds. The zones'
# full checks run in both.
$(B)/rsa_test: $(BASE) $(HDRS) rsa_test.c test_common.h $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(PROD) $(SAN) $(INC) -pthread -o $@ $(BASE) rsa_test.c $(VMSRT_REST) $(B)/movc_san.o

$(B)/rsa_test_o2: $(BASE) $(HDRS) rsa_test.c test_common.h $(VMSRT_REST) ../vmsrt/src/movc.c | $(B)
	$(CC) -std=gnu11 -O2 -g $(WARN) $(NOBUILTIN) $(POISON) $(INC) -pthread -o $@ $(BASE) rsa_test.c $(VMSRT_REST) ../vmsrt/src/movc.c

# The library calls nothing of the C library but the few system calls
# check_calls.py lists with their reasons (dsc.c's report of a fault): every
# name the C library exports counts. -O2 for the optimiser's library calls,
# -O0 for the memcpy/memset an unoptimised build makes of structure copies
# and aggregate initialisers; gcc and clang where both are installed.
LIBC_SO := $(shell $(CC) -print-file-name=libc.so.6)
check-syms: | $(B)
	@rm -rf $(B)/syms
	@mkdir -p $(B)/syms
	@nm -D --defined-only $(LIBC_SO) | awk '{print $$3}' | sed 's/@.*//' | sort -u > $(B)/syms/libc.names
	@for cc in $(CC) $$(command -v clang >/dev/null && echo clang); do for o in -O2 -O0; do \
	    d=$(B)/syms/$$(basename $$cc)$$o; mkdir -p $$d; \
	    nb="-fno-builtin"; [ $$cc = $(CC) ] && nb="$(NOBUILTIN)"; \
	    for f in $(BASE); do \
	        $$cc -std=gnu11 $$o $$nb $(INC) -c -o $$d/$$(basename $$f .c).o $$f || exit 1; done; \
	    python3 -I check_calls.py --platform linux --names $(B)/syms/libc.names $$d/*.o > $$d/calls.txt \
	        || { cat $$d/calls.txt; touch $(B)/syms/FAIL; }; \
	done; done; [ ! -e $(B)/syms/FAIL ] || exit 1
	@sed 's/^check_calls: /check-syms: /' $(B)/syms/$$(basename $(CC))-O2/calls.txt
	@echo "check-syms: src/common and src/crypto use no C library memory/string functions (-O2, -O0)"

# The cryptography is pure computation and has to compile for Windows as it
# is: clang for the MSVC target (the toolset the Visual Studio projects use,
# ClangCL), freestanding - no Windows SDK and no C runtime headers are
# needed or allowed. Every symbol the objects leave undefined must be
# defined by one of them, be one of the base library's own (dsc.c), or be
# the compiler's stack probe: a call into
# a C runtime would show up here, before a Windows build finds it.
WIN_OK = mem_move mem_fill dsc64_of dsc_ok dsc64_ok dsc_fatal dsc_bugcheck \
         lib$$create_vm_zone lib$$get_vm lib$$free_vm __chkstk
check-win: | $(B)
	@if command -v clang >/dev/null && command -v llvm-nm >/dev/null; then \
	    mkdir -p $(B)/win && \
	    for f in ../src/crypto/*.c; do \
	        clang --target=x86_64-pc-windows-msvc -ffreestanding -fno-builtin -std=gnu11 -O2 -Wall -Wextra \
	            -Wno-unused-parameter $(INC) -c -o $(B)/win/$$(basename $$f .c).obj $$f || exit 1; done; \
	    llvm-nm --defined-only $(B)/win/*.obj | awk 'NF==3 {print $$3}' | sort -u > $(B)/win/defined.txt; \
	    bad=$$(llvm-nm --undefined-only $(B)/win/*.obj | awk 'NF==2 {print $$2}' | sort -u | \
	           grep -v -x -F -f $(B)/win/defined.txt | grep -v -x -F $(foreach s,$(WIN_OK),-e '$(s)')); \
	    if [ -n "$$bad" ]; then echo "check-win: calls outside the base library: $$bad"; exit 1; fi; \
	    echo "check-win: src/crypto compiles for Windows (clang, MSVC target), AES-NI path included, and calls only the base library"; \
	else \
	    echo "check-win: SKIPPED - it needs clang and llvm-nm"; \
	fi

# check_dsc.py, check_jumps.py, fnheader.py --check: the coding standards
# the WOPI server's README lists (rules 3 to 8, 15, 17, 19), on the base's
# sources; check_crypto_mem.py: the memory model of the cryptography
# (src/crypto/cr.h).
# The constant-time check (ct_test.c): Valgrind's memcheck over the
# cryptography with the secrets marked undefined - no sanitizers, which do
# not run under Valgrind. The control (a branch and an index on a secret)
# must be reported; the test must not be, built by $(CC) and by clang where
# it is installed, at -O1, -O2 and -O3 - an optimiser may make a branch of
# a mask (clang -O3 did, before cr_barrier). -DCR_CT_CHECK turns the
# library's cr_declassify into Valgrind's "defined": the few results that
# are told by design (rsa.c: the verdict on a key, the fault check).
# Without Valgrind: said, not failed.
CT_SRC = $(BASE) ct_test.c $(VMSRT_REST) ../vmsrt/src/movc.c
check-ct: $(BASE) $(HDRS) ct_test.c test_common.h | $(B)
	@if command -v valgrind >/dev/null; then \
	    mkdir -p $(B)/ct; \
	    $(CC) -std=gnu11 -O1 -g $(NOBUILTIN) -DCR_CT_CHECK $(INC) -pthread -o $(B)/ct/control $(CT_SRC) || exit 1; \
	    if valgrind -q --error-exitcode=1 ./$(B)/ct/control --control >/dev/null 2>&1; then \
	        echo "check-ct: Valgrind did not see the control's secret branch - the check proves nothing here"; exit 1; fi; \
	    for cc in $(CC) $$(command -v clang >/dev/null && echo clang); do for o in -O1 -O2 -O3; do \
	        nb="-fno-builtin"; [ $$cc = $(CC) ] && nb="$(NOBUILTIN)"; \
	        x=$(B)/ct/$$(basename $$cc)$$o; \
	        $$cc -std=gnu11 $$o -g $$nb -DCR_CT_CHECK $(INC) -pthread -o $$x $(CT_SRC) || exit 1; \
	        valgrind -q --error-exitcode=1 ./$$x >$$x.log 2>&1 || { cat $$x.log; echo "check-ct: $$cc $$o"; exit 1; }; \
	    done; done; \
	    echo "check-ct: no branch and no index on a secret, $(CC) and clang at -O1 .. -O3 (Valgrind memcheck: ChaCha20-Poly1305,"; \
	    echo "          RC4, rc4-hmac, AES, GCM, CBC, HMAC, SHA-2, SHA-3, ML-KEM-768 encapsulation and decapsulation,"; \
	    echo "          RSA key loading, signing, PKCS #1 v1.5 decryption with implicit rejection, OAEP decryption)"; \
	else echo "check-ct: Valgrind not installed - the constant-time check did not run"; fi

# The signing script (tools/Sign-WopiFiles.ps1) runs on Windows, with
# signtool and a certificate of the certificate store. sign_test.py runs
# what it does with them - which files go to signtool in how many runs,
# what happens when a run leaves a file, when a timestamp server is down,
# when the key cannot be used - under PowerShell 7, with a stand-in for
# signtool that writes down its runs (sign_tool.py, sign_stubs.ps1). A run
# is a process, and a process is what a USB token asks its PIN for: the
# number of runs is the number of PIN prompts.
# Without PowerShell: said, not failed. PWSH names it where it is not on
# the PATH.
PWSH ?= pwsh
check-sign:
	@if command -v $(PWSH) >/dev/null; then python3 -I sign_test.py $(PWSH); \
	else echo "check-sign: PowerShell ($(PWSH)) not installed - the test of tools/Sign-WopiFiles.ps1 did not run"; fi

check: all check-syms check-win check-ct check-sign
	python3 -I mk_crypto_vectors.py > $(B)/crypto_vectors.txt
	VRT_VM_CHECK=full,abort UBSAN_OPTIONS=halt_on_error=1 ./$(B)/crypto_test $(B)/crypto_vectors.txt
	VRT_VM_CHECK=full,abort UBSAN_OPTIONS=halt_on_error=1 ./$(B)/crypto_test $(B)/crypto_vectors.txt --portable
	python3 -I mk_pqc_vectors.py > $(B)/pqc_vectors.txt
	VRT_VM_CHECK=full,abort UBSAN_OPTIONS=halt_on_error=1 ./$(B)/pqc_test $(B)/pqc_vectors.txt
	python3 -I mk_rng_vectors.py > $(B)/rng_vectors.txt
	VRT_VM_CHECK=full,abort UBSAN_OPTIONS=halt_on_error=1 ./$(B)/rng_test $(B)/rng_vectors.txt
	python3 -I mk_rsa_vectors.py > $(B)/rsa_vectors.txt
	python3 -I mk_rsa_vectors.py --quick $(B)/rsa_vectors.txt > $(B)/rsa_quick.txt
	VRT_VM_CHECK=full,abort ./$(B)/rsa_test_o2 $(B)/rsa_vectors.txt
	VRT_VM_CHECK=full,abort UBSAN_OPTIONS=halt_on_error=1 ./$(B)/rsa_test $(B)/rsa_quick.txt
	python3 -I check_dsc.py
	python3 -I check_jumps.py
	python3 -I check_crypto_mem.py
	python3 -I ../tools/fnheader.py --check

clean:
	rm -rf $(B)

.PHONY: all check check-syms check-win check-ct check-sign clean
