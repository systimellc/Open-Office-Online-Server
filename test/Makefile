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

# Linux test build of the portable WOPI core (not a product build; the
# product is built with Visual Studio, see WopiServer.sln).
#
#   make             testsrv, lokworker, unit
#   make check       unit tests, symbol check, end-to-end tests (needs
#                    LibreOffice, openssl, python3 with cryptography), built
#                    with AddressSanitizer and UndefinedBehaviorSanitizer
#   make check-tsan  the unit and end-to-end tests once more, built with
#                    ThreadSanitizer (into build-tsan)
#   make fuzz        the fuzz targets of fuzz/, each for FUZZ_SECONDS
#   make check-all   all three
#   make check-one ONE_SAMPLE=<file.one>
#                    the OneNote reader and revision-writer tests, on a
#                    section file written by OneNote (not in the repository)

CC      ?= gcc
WARN     = -Wall -Wextra -Wno-unused-parameter
CFLAGS  ?= -std=gnu11 -O1 -g $(WARN)
SAN     ?= -fsanitize=address,undefined -fno-omit-frame-pointer
INC      = -I../src/common -I../src/worker -I../src/one -I../base/src/common -I../base/vmsrt/include \
           -I../base/vmsrt/src
B        = build

VMSRT    = ../base/vmsrt/src/movc.c ../base/vmsrt/src/vm_zone.c ../base/vmsrt/src/fatal.c ../base/vmsrt/src/descrip.c ../base/vmsrt/src/str.c
# the server's modules, and the modules of the base library it shares with
# the mail client (base/src/common: descriptors, text, buffers, URLs, JSON)
COMMON   = $(wildcard ../src/common/*.c) $(wildcard ../base/src/common/*.c)
# OneNote reader + object model (pass one/two). Product code: pure vmsrt, no
# libc - checked by check-syms alongside src/common and src/worker. onemodel
# depends on onestore and onepkg (the server packaging); onestore depends
# only on dsc (mem_move/mem_eq), onepkg on onestore and dsc.
ONE      = ../src/one/onestore.c ../src/one/onepkg.c ../src/one/onemodel.c ../src/one/onerev.c ../src/one/onetoc.c \
           ../src/one/fsshttp.c
# the HTML of a section (the worker's OneNote view) needs buf.c and text.c,
# which the OneNote harnesses do not link: it goes into the worker only
ONEHTML  = ../src/one/onehtml.c
# All product code is compiled with -fno-builtin: without it, GCC turns
# byte loops into calls to the very functions the code avoids (at -O2 the
# loop of z_len() becomes a strlen() call). The Visual Studio projects do
# the same with clang-cl.
NOBUILTIN = -fno-builtin $(shell $(CC) -Werror -fno-tree-loop-distribute-patterns -E -x c - </dev/null >/dev/null 2>&1 && echo -fno-tree-loop-distribute-patterns)
# Locals that the code does not initialise are filled with a fixed pattern
# (GCC: 0xFE bytes) instead of whatever the stack happened to hold. A read of such
# a local then fails the same way on every run - a pointer faults, a length is
# absurd - where it otherwise depends on the stack's history and can pass for
# a long time: fetch_url()'s half-filled http_get passed every test, because
# that part of the stack held zeros in this build. The sanitizers do not
# report such reads (that would take MemorySanitizer). Test builds only;
# probed, because older compilers do not know the option. check-syms compiles
# on its own and is not affected.
POISON   = $(shell $(CC) -Werror -ftrivial-auto-var-init=pattern -E -x c - </dev/null >/dev/null 2>&1 && echo -ftrivial-auto-var-init=pattern)
PROD     = $(CFLAGS) $(NOBUILTIN) $(POISON)

all: $(B)/testsrv $(B)/lokworker $(B)/lokworker-deaf $(B)/lokworker-blank $(B)/unit $(B)/twrite $(B)/mockworker one-tools

$(B):
	mkdir -p $(B)

# vmsrt's movc.c must not be compiled back into memmove/memset calls
$(B)/movc_san.o: ../base/vmsrt/src/movc.c | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -c -o $@ $<
$(B)/movc.o: ../base/vmsrt/src/movc.c | $(B)
	$(CC) $(CFLAGS) $(NOBUILTIN) $(INC) -c -o $@ $<

VMSRT_REST = ../base/vmsrt/src/vm_zone.c ../base/vmsrt/src/fatal.c ../base/vmsrt/src/descrip.c ../base/vmsrt/src/str.c

$(B)/testsrv: $(COMMON) posix_plat.c testsrv.c $(VMSRT_REST) $(B)/movc_san.o ../src/common/*.h ../base/src/common/*.h | $(B)
	$(CC) $(PROD) $(SAN) $(INC) -pthread -o $@ $(COMMON) posix_plat.c testsrv.c $(VMSRT_REST) $(B)/movc_san.o

$(B)/unit: $(COMMON) posix_plat.c unit.c $(VMSRT_REST) $(B)/movc_san.o ../src/common/*.h ../base/src/common/*.h | $(B)
	$(CC) $(PROD) $(SAN) $(INC) -pthread -o $@ $(COMMON) posix_plat.c unit.c $(VMSRT_REST) $(B)/movc_san.o

# integration driver for the WOPI write protocol (drives the mock host)
$(B)/twrite: $(COMMON) posix_plat.c twrite.c $(VMSRT_REST) $(B)/movc_san.o ../src/common/*.h ../base/src/common/*.h | $(B)
	$(CC) $(PROD) $(SAN) $(INC) -pthread -o $@ $(COMMON) posix_plat.c twrite.c $(VMSRT_REST) $(B)/movc_san.o

# a LibreOffice-free stand-in for the edit worker, for the edit end-to-end
# test (speaks the wframe protocol; plain C, not product code). It fills
# memory with VMSRT's vrt$$fill, not memset: movc.c, and fatal.c for what
# movc.c reports
$(B)/mockworker: mockworker.c ../base/vmsrt/src/movc.c ../base/vmsrt/src/fatal.c | $(B)
	$(CC) -std=gnu11 -O1 -g $(WARN) $(NOBUILTIN) $(INC) -o $@ mockworker.c ../base/vmsrt/src/movc.c ../base/vmsrt/src/fatal.c

# the worker loads LibreOffice into its process: no sanitizers there
LOKDEP = ../base/src/common/dsc.c ../base/src/common/buf.c ../base/src/common/text.c ../base/src/common/json.c ../src/common/wframe.c ../src/common/font.c $(ONE) $(ONEHTML)
$(B)/lokworker: ../src/worker/lokworker.c ../src/worker/*.h $(LOKDEP) $(VMSRT_REST) $(B)/movc.o | $(B)
	$(CC) $(PROD) $(INC) -pthread -o $@ ../src/worker/lokworker.c $(LOKDEP) $(VMSRT_REST) $(B)/movc.o -ldl

# the worker as it behaves where LibreOffice tells the load-time view
# nothing and no view which areas changed (lokworker.c, edit_cb), as on
# the first Windows server: for e2e.py, deaf_checks and the page test
$(B)/lokworker-deaf: ../src/worker/lokworker.c ../src/worker/*.h $(LOKDEP) $(VMSRT_REST) $(B)/movc.o | $(B)
	$(CC) $(PROD) $(INC) -DWOPI_TEST_DEAF -pthread -o $@ ../src/worker/lokworker.c $(LOKDEP) $(VMSRT_REST) $(B)/movc.o -ldl

# the LibreOffice of Windows from 25.8 on: a workbook's tiles come back
# black (lokworker.c, sheet_drawn) - for e2e.py, blank_checks
$(B)/lokworker-blank: ../src/worker/lokworker.c ../src/worker/*.h $(LOKDEP) $(VMSRT_REST) $(B)/movc.o | $(B)
	$(CC) $(PROD) $(INC) -DWOPI_TEST_BLANK -pthread -o $@ ../src/worker/lokworker.c $(LOKDEP) $(VMSRT_REST) $(B)/movc.o -ldl

# pe_names.h is the part of the worker's Windows-only watch thread that reads
# a file format - names out of a loaded module's export directory. It is run
# here: clang compiles pe_names_dll.c for Windows (no SDK needed, the file
# includes nothing), lld-link makes a DLL of it (no import library needed,
# it imports nothing), llvm-readobj lists that DLL's exports as the second
# opinion, and pe_names_test reads the DLL as the loader lays it out and
# compares - then damages it and reads again (see pe_names_test.c). The
# export without a name and the forwarder are made on the linker's line.
$(B)/pe_names_test: pe_names_test.c ../src/worker/pe_names.h ../base/src/common/dsc.c ../base/src/common/dsc.h $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(PROD) $(SAN) $(INC) -o $@ pe_names_test.c ../base/src/common/dsc.c $(VMSRT_REST) $(B)/movc_san.o
check-pe: $(B)/pe_names_test
	@if command -v clang >/dev/null && command -v lld-link >/dev/null && command -v llvm-readobj >/dev/null; then \
	    clang --target=x86_64-pc-windows-msvc -O0 -ffreestanding -fno-stack-protector -funwind-tables \
	        -c -o $(B)/pe_names_dll.obj pe_names_dll.c && \
	    lld-link /nologo /dll /noentry /nodefaultlib /out:$(B)/pe_names.dll /implib:$(B)/pe_names_dll.lib \
	        /export:pe_stub_one /export:pe_stub_two /export:pe_by_number,@40,NONAME \
	        /export:pe_elsewhere=other_module.SomeFunction $(B)/pe_names_dll.obj && \
	    llvm-readobj --coff-exports $(B)/pe_names.dll > $(B)/pe_names.exports && \
	    UBSAN_OPTIONS=halt_on_error=1 $(B)/pe_names_test $(B)/pe_names.dll $(B)/pe_names.exports; \
	else \
	    echo "check-pe: SKIPPED - it needs clang, lld-link and llvm-readobj to make the DLL it reads"; \
	fi

# loop_call.h is how the worker has LibreOffice's main thread make its
# calls, on Windows - the path of every conversion there, written without
# a Windows to run it on. loop_call_test.c runs it against a stand-in for
# the windows, messages and events of Windows it uses (see that file).
# Twice: built like the other tests, and built with ThreadSanitizer,
# because the code shares memory between two threads without a lock and
# what orders them is exactly what that tool checks. The second build is
# skipped, and said to be, where the compiler has no ThreadSanitizer.
LOOPDEP = loop_call_test.c ../src/worker/loop_call.h ../base/src/common/dsc.c ../base/src/common/dsc.h
$(B)/loop_call_test: $(LOOPDEP) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(PROD) $(SAN) $(INC) -pthread -o $@ loop_call_test.c ../base/src/common/dsc.c $(VMSRT_REST) $(B)/movc_san.o
check-loop: $(B)/loop_call_test
	UBSAN_OPTIONS=halt_on_error=1 $(B)/loop_call_test
	@if $(CC) $(PROD) -fsanitize=thread -fno-omit-frame-pointer $(INC) -pthread -o $(B)/loop_call_tsan \
	        loop_call_test.c ../base/src/common/dsc.c $(VMSRT_REST) ../base/vmsrt/src/movc.c 2>$(B)/loop_call_tsan.log; then \
	    echo "the same with ThreadSanitizer:"; \
	    TSAN_OPTIONS=halt_on_error=1 $(B)/loop_call_tsan; \
	else \
	    echo "check-loop: the run with ThreadSanitizer SKIPPED - $(CC) cannot build with it here ($(B)/loop_call_tsan.log)"; \
	fi

# Web fonts (src/common/webfont.c): the reader of font files and the writer
# of the WOFF2 copies the pages of a OneNote view are given. The harness
# says what the module reads of a font file and writes its fonts as WOFF2
# files; webfont_check.py makes sample fonts that each say one thing the
# module has to tell apart (what a maker allows, weight and style, a map of
# symbols, CFF, a collection, a signature, names no page can carry), reads
# every WOFF2 file back with fontTools - another reader, which decodes the
# stream with the Brotli library (pip install brotli) - and compares table
# by table. Then the module on damaged copies of five of the samples, under
# the sanitizers. WEBFONT_DIRS=<directories> checks the font files of a
# machine the same way (make check-webfont WEBFONT_DIRS=/usr/share/fonts).
WEBFONT_SRC = ../src/common/webfont.c ../base/src/common/dsc.c ../base/src/common/buf.c ../base/src/common/text.c
WEBFONT_DIRS ?=

$(B)/webfont_test: webfont_test.c $(WEBFONT_SRC) ../src/common/webfont.h one_test.h $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ webfont_test.c $(WEBFONT_SRC) $(VMSRT_REST) $(B)/movc_san.o

check-webfont: $(B)/webfont_test
	rm -rf $(B)/webfont
	python3 -I webfont_check.py $(B)/webfont_test --samples $(B)/webfont
	for f in installable.ttf cff.otf three.ttc signed.ttf mac-names.ttf; do \
	    UBSAN_OPTIONS=halt_on_error=1 ./$(B)/webfont_test mutate $(B)/webfont/$$f 3000 || exit 1; \
	done
	[ -z "$(WEBFONT_DIRS)" ] || python3 -I webfont_check.py $(B)/webfont_test $(WEBFONT_DIRS)

# OneNote harnesses. src/one (onestore, onepkg, onemodel, onerev, onetoc) is product
# code (pure vmsrt, checked by check-syms); the one_*.c files are developer
# tools and tests that use libc to read a file and print. Built sanitized like
# the rest, with movc as the separately-built -fno-builtin object. A model-
# based tool links the model, dsc (mem_*/zalloc/dsc_view) and the vmsrt core.
ONE_LINK = $(ONE) ../base/src/common/dsc.c $(VMSRT_REST) $(B)/movc_san.o
ONE_HDR  = ../src/one/onestore.h ../src/one/onepkg.h ../src/one/onemodel.h ../src/one/onerev.h ../src/one/onetoc.h ../base/src/common/dsc.h

$(B)/one_dump: one_dump.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_dump.c $(ONE_LINK)
$(B)/one_html: one_html.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_html.c $(ONE_LINK)
$(B)/one_model_test: one_model_test.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_model_test.c $(ONE_LINK)
$(B)/one_edit_test: one_edit_test.c one_verify.h $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_edit_test.c $(ONE_LINK) -lm
$(B)/one_crc_test: one_crc_test.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_crc_test.c $(ONE_LINK)
$(B)/one_rev_test: one_rev_test.c one_verify.h $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_rev_test.c $(ONE_LINK)
$(B)/one_mutate_test: one_mutate_test.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_mutate_test.c $(ONE_LINK)
$(B)/one_pkg_edit_test: one_pkg_edit_test.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_pkg_edit_test.c $(ONE_LINK)
$(B)/one_new_test: one_new_test.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_new_test.c $(ONE_LINK)
$(B)/one_page_test: one_page_test.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_page_test.c $(ONE_LINK)
$(B)/one_outline_test: one_outline_test.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_outline_test.c $(ONE_LINK)
$(B)/one_change_test: one_change_test.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_change_test.c $(ONE_LINK)
$(B)/one_copy_mutate_test: one_copy_mutate_test.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_copy_mutate_test.c $(ONE_LINK)
$(B)/one_level_mutate_test: one_level_mutate_test.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_level_mutate_test.c $(ONE_LINK)
$(B)/one_set_text: one_set_text.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_set_text.c $(ONE_LINK)
$(B)/one_toc_test: one_toc_test.c $(ONE) ../base/src/common/dsc.c $(ONE_HDR) $(VMSRT_REST) $(B)/movc_san.o | $(B)
	$(CC) $(CFLAGS) $(SAN) $(NOBUILTIN) $(INC) -o $@ one_toc_test.c $(ONE_LINK)

# The OneNote tests. They need a section file that OneNote itself wrote: the
# format's checksums and counts are verified against what OneNote produced,
# and the edit test saves on top of a real page. Such a file is somebody's
# notebook and is not in the repository, so these are not part of "make
# check"; point ONE_SAMPLE at one. one_edit_test looks for the page title
# "Death Valley" (the sample "Unknown Register.one"); the other three run on
# any section.
#   one_crc_test     every transaction CRC in the file is reproduced
#   one_rev_test     the structure rules the writer must keep hold in the file
#   one_edit_test    edit, save as an appended revision, reopen, re-verify;
#                    then 100 more saves, until lists and log grow fragments
#   one_mutate_test  open/edit/save a damaged copy, ONE_MUTATE_ROUNDS times:
#                    no crash, no sanitizer report
# and the server packaging (onepkg.c): the sample re-written in it by
# one_pack.py - shuffled, with what a reader must pass over, every space a
# revision chain; and again with its pictures cut into fragments, wrapped
# in their FileDataStoreObject, named by the BLOB declaration only and
# without FileDataObject_GUID - must render to the very HTML of the desktop
# file, and a
# damaged copy of it must not crash the reader either. Both files are named
# section.one, because one_html heads a section with its file's name.
ONE_MUTATE_ROUNDS ?= 1000
check-one: one-tools $(B)/lokworker
	@[ -n "$(ONE_SAMPLE)" ] || { echo "check-one: set ONE_SAMPLE=<a .one section file written by OneNote>"; exit 1; }
	./$(B)/one_crc_test "$(ONE_SAMPLE)"
	./$(B)/one_rev_test "$(ONE_SAMPLE)"
	./$(B)/one_edit_test "$(ONE_SAMPLE)"
	UBSAN_OPTIONS=halt_on_error=1 ./$(B)/one_mutate_test "$(ONE_SAMPLE)" $(ONE_MUTATE_ROUNDS)
	@mkdir -p $(B)/one-native $(B)/one-pkg
	cp "$(ONE_SAMPLE)" $(B)/one-native/section.one
	python3 -I one_pack.py --shuffle --extras --split $(B)/one-native/section.one $(B)/one-pkg/section.one
	./$(B)/one_html $(B)/one-native/section.one > $(B)/one-native/section.html
	./$(B)/one_html $(B)/one-pkg/section.one > $(B)/one-pkg/section.html
	cmp $(B)/one-native/section.html $(B)/one-pkg/section.html
	python3 -I one_pack.py --fragment --wrap --blobref-null --no-guid $(B)/one-native/section.one $(B)/one-pkg/section.one
	./$(B)/one_html $(B)/one-pkg/section.one > $(B)/one-pkg/section.html
	cmp $(B)/one-native/section.html $(B)/one-pkg/section.html
	# and the view the worker makes (src/one/onehtml.c: the canvas, the ink
	# with its pens, which a desktop section declares read-only) - the first
	# argument, LibreOffice's directory, is not used for a section
	./$(B)/lokworker - $(B)/one-native/profile $(B)/one-native/section.one $(B)/one-native/view.html
	./$(B)/lokworker - $(B)/one-pkg/profile $(B)/one-pkg/section.one $(B)/one-pkg/view.html
	# alike but for what the editing page is told (data-g, data-o ...): only
	# a section in SharePoint's form can be changed there (one_doc_page_ids)
	for f in $(B)/one-native $(B)/one-pkg; do \
	    sed -E 's/ data-(g|o|k|c|t|p|l|s|i|b)="[^"]*"//g' $$f/view.html > $$f/view-plain.html; done
	cmp $(B)/one-native/view-plain.html $(B)/one-pkg/view-plain.html
	@echo "check-one: the packaged section renders as the desktop one, its pictures in every form"
	UBSAN_OPTIONS=halt_on_error=1 ./$(B)/one_mutate_test $(B)/one-pkg/section.one $(ONE_MUTATE_ROUNDS)
	./$(B)/one_pkg_edit_test $(B)/one-pkg/section.one --copies 3 --out $(B)/one-pkg/saved.one
	python3 -I one_pkg_check.py $(B)/one-pkg/section.one $(B)/one-pkg/saved.one

# Saving a section kept in SharePoint's form (onepkg.c, the writer), on a
# section of no one's notebook - one_pack.py's own sample, made here - so it
# runs in every "make check": edit, save, reopen and compare
# (one_pkg_edit_test), the shape of the saved file against its source
# (one_pkg_check.py), and the same damaged-copy run as for reading, which
# now edits and saves the packaged copies too. check-one does the same on
# ONE_SAMPLE packaged by one_pack.py, whose title OneNote keeps three times.
check-one-pkg: $(B)/one_pkg_edit_test $(B)/one_mutate_test
	@mkdir -p $(B)/one-pkg-edit
	python3 -I one_pack.py --sample $(B)/one-pkg-edit/sample.one
	./$(B)/one_pkg_edit_test $(B)/one-pkg-edit/sample.one --out $(B)/one-pkg-edit/saved.one
	python3 -I one_pkg_check.py $(B)/one-pkg-edit/sample.one $(B)/one-pkg-edit/saved.one
	python3 -I one_pack.py --sample --shuffle --extras --split --fragment $(B)/one-pkg-edit/sample2.one
	./$(B)/one_pkg_edit_test $(B)/one-pkg-edit/sample2.one --out $(B)/one-pkg-edit/saved2.one
	python3 -I one_pkg_check.py $(B)/one-pkg-edit/sample2.one $(B)/one-pkg-edit/saved2.one
	UBSAN_OPTIONS=halt_on_error=1 ./$(B)/one_mutate_test $(B)/one-pkg-edit/sample.one 300

# A new section through cobalt (onepkg.c, one_pkg_new_section): the request
# that makes one (one_new_test), what a host holds once it applied it -
# checked part by part against [MS-ONESTORE] 2.7 and [MS-ONE] (one_new_check.py)
# - and that section opened by the reader, as a packaged file and as the
# cobalt answer a host sends for it (one_html: a section with no page).
NEW_NAME    = Neuer Abschnitt ä.one
NEW_TIME    = 134415504000000000
NEW_COLOUR  = 0x00E4A88A
check-one-new: $(B)/one_new_test $(B)/one_html
	@mkdir -p $(B)/one-new
	./$(B)/one_new_test --name "$(NEW_NAME)" --out $(B)/one-new/request.bin
	python3 -I one_new_check.py $(B)/one-new/request.bin $(B)/one-new/section.one "$(NEW_NAME)" $(NEW_TIME) $(NEW_COLOUR)
	python3 -I -c 'import sys; sys.path.insert(0, "."); import one_pack; open(sys.argv[2], "wb").write(one_pack.cobalt_answer(open(sys.argv[1], "rb").read()))' $(B)/one-new/section.one $(B)/one-new/answer.bin
	./$(B)/one_html $(B)/one-new/section.one > $(B)/one-new/section.html
	./$(B)/one_html $(B)/one-new/answer.bin > $(B)/one-new/answer.html
	@grep -q 'nb-section' $(B)/one-new/section.html && grep -q 'nb-section' $(B)/one-new/answer.html && \
	    echo "check-one-new: the new section opens, packaged and through cobalt"

# A new page through cobalt (onepkg.c, one_pkg_new_page): the request
# one_page_test writes for the sample section (two pages) and for a section
# just made (check-one-new's, no page series yet), each applied as a host
# applies it and read back (one_page_check.py: the root space's new revision,
# the page's cell, one page more with its title, the others unchanged).
PAGE_TITLE  = Neue Seite ä
COBALT_OF   = python3 -I -c 'import sys; sys.path.insert(0, "."); import one_pack; open(sys.argv[2], "wb").write(one_pack.cobalt_answer(open(sys.argv[1], "rb").read()))'
check-one-page: check-one-new $(B)/one_page_test $(B)/one_html
	@mkdir -p $(B)/one-page
	python3 -I one_pack.py --sample $(B)/one-page/section.one
	$(COBALT_OF) $(B)/one-page/section.one $(B)/one-page/answer.bin
	./$(B)/one_page_test --in $(B)/one-page/answer.bin --out $(B)/one-page/request.bin --title "$(PAGE_TITLE)"
	python3 -I one_page_check.py ./$(B)/one_html $(B)/one-page/section.one $(B)/one-page/request.bin "$(PAGE_TITLE)" $(B)/one-page/after.one
	$(COBALT_OF) $(B)/one-new/section.one $(B)/one-page/new-answer.bin
	./$(B)/one_page_test --in $(B)/one-page/new-answer.bin --out $(B)/one-page/new-request.bin --title "$(PAGE_TITLE)"
	python3 -I one_page_check.py ./$(B)/one_html $(B)/one-new/section.one $(B)/one-page/new-request.bin "$(PAGE_TITLE)" $(B)/one-page/new-after.one
	@echo "check-one-page: a page is added to a section with pages and to one just made"

# A new outline on a page (onepkg.c, one_pkg_new_outline): text typed on an
# empty place of a page or dropped onto it. The request is made from the
# sample section's cobalt answer for its first page and for its second,
# applied as a host does, and the section read back (one_outline_check.py);
# then for the page a new section's request just added (no element yet:
# the page node gets its ElementChildNodes).
OUTLINE_TEXT = Dropped text ä|second line||after an empty one
check-one-outline: check-one-page $(B)/one_outline_test $(B)/one_html
	@mkdir -p $(B)/one-outline
	./$(B)/one_outline_test --in $(B)/one-page/answer.bin --out $(B)/one-outline/request1.bin --page 1 --text "$(OUTLINE_TEXT)"
	python3 -I one_outline_check.py ./$(B)/one_html $(B)/one-page/section.one $(B)/one-outline/request1.bin 1 "$(OUTLINE_TEXT)" $(B)/one-outline/after1.one
	./$(B)/one_outline_test --in $(B)/one-page/answer.bin --out $(B)/one-outline/request2.bin --page 2 --text "$(OUTLINE_TEXT)"
	python3 -I one_outline_check.py ./$(B)/one_html $(B)/one-page/section.one $(B)/one-outline/request2.bin 2 "$(OUTLINE_TEXT)" $(B)/one-outline/after2.one
	$(COBALT_OF) $(B)/one-page/new-after.one $(B)/one-outline/new-answer.bin
	./$(B)/one_outline_test --in $(B)/one-outline/new-answer.bin --out $(B)/one-outline/request3.bin --page 1 --text "$(OUTLINE_TEXT)"
	python3 -I one_outline_check.py ./$(B)/one_html $(B)/one-page/new-after.one $(B)/one-outline/request3.bin 1 "$(OUTLINE_TEXT)" $(B)/one-outline/after3.one
	@echo "check-one-outline: an outline is added to a page with content, to another, and to a page with nothing but its title"

# Changes to a page (onepkg.c, "changes to a page"): a new outline with
# styles, formatted runs, lists and levels on the sample section's first
# page; that outline rewritten, its first paragraph kept; a picture with a
# web version; the picture taken away again; on the second page the sample's
# ink taken away and three strokes drawn, then one of them moved - each
# request made on the section the one before left (its cobalt answer),
# applied as a host does, and the page read back by the server's own view
# (one_change_check.py). And a page copied (onepkg.c, one_pkg_copy_page;
# one_copy_check.py): into a section just made and into its own, a page
# with ink, a page with versions, a page named by a GUID with that GUID and
# with a new one - and as the service has the worker do it
# (one_copy_worker_check.py); and with the section the page is in or the
# one it goes to damaged, 3000 times each of three pairs
# (one_copy_mutate_test: no crash, no sanitizer report). And pages made
# subpages and pages again (onepkg.c, one_pkg_page_level;
# one_level_check.py), in a section of five pages the writer itself made -
# a page added four times to the one-page section of check-one-page, as the
# sample has no copies of its pages' metadata -: each request on the section
# the one before left; what the writer refuses, with its reason; the same
# in the sample as a section SharePoint keeps (one_pack.py --kept), where
# a page series lists two copies of a page's metadata and a copy of a page
# it names no more; refused where two pages of a series, or a page and a
# copy the series before it lists, have one GUID. And a page taken out of
# a series it shares (onepkg.c, one_pkg_page_out; one_pageout_check.py): a
# page with subpages, which the series before takes; subpages, one after
# the other down to a section of one page; a subpage whose series lists two
# copies of its metadata; and what is refused. With the section damaged,
# 3000 times each of three sections, a level changed or a page taken out in
# turn (one_level_mutate_test).
APPLY_OF    = python3 -I -c 'import sys; sys.path.insert(0, "."); import one_pack; how, new = one_pack.cobalt_apply(open(sys.argv[1], "rb").read(), open(sys.argv[2], "rb").read()); how == "applied" or sys.exit("not applied: " + how); open(sys.argv[3], "wb").write(new)'
# $(call LEVEL,<section before>,<section after>,<page>,<in|out>,<the levels afterwards>):
# a page of one-change/<before>.one a level deeper or less deep, checked
LEVEL       = $(COBALT_OF) $(B)/one-change/$(1).one $(B)/one-change/$(1)-answer.bin && \
	./$(B)/one_change_test --in $(B)/one-change/$(1)-answer.bin --out $(B)/one-change/$(2).bin --op level --page $(3) $(if $(filter out,$(4)),--back) && \
	python3 -I one_level_check.py ./$(B)/lokworker $(B)/one-change/$(1).one $(B)/one-change/$(2).bin $(3) $(4) $(5) $(B)/one-change/$(2).one
# $(call NO_LEVEL,<section>,<page>,<in|out>,<the writer's reason, a part of it>):
# the request refused, nothing made, for that reason
NO_LEVEL    = ./$(B)/one_change_test --in $(B)/one-change/$(1)-answer.bin --out $(B)/one-change/level-none.bin --op level --page $(2) $(if $(filter out,$(3)),--back) > $(B)/one-change/level-none.txt; \
	grep -q "level status 2: .*$(4)" $(B)/one-change/level-none.txt && grep -q "ALL CHECKS PASSED" $(B)/one-change/level-none.txt && \
	echo "  ok   page $(2) of $(1) $(3): refused ($(4))"
# $(call PAGEOUT,<section before>,<section after>,<page>,<the levels afterwards>):
# a page of one-change/<before>.one taken out of the page series it shares,
# checked (one_pageout_check.py)
PAGEOUT     = $(COBALT_OF) $(B)/one-change/$(1).one $(B)/one-change/$(1)-answer.bin && \
	./$(B)/one_change_test --in $(B)/one-change/$(1)-answer.bin --out $(B)/one-change/$(2).bin --op pageout --page $(3) && \
	python3 -I one_pageout_check.py ./$(B)/lokworker $(B)/one-change/$(1).one $(B)/one-change/$(2).bin $(3) $(4) $(B)/one-change/$(2).one
# $(call NO_PAGEOUT,<section>,<page>,<the writer's reason, a part of it>):
# the request refused, nothing made, for that reason
NO_PAGEOUT  = ./$(B)/one_change_test --in $(B)/one-change/$(1)-answer.bin --out $(B)/one-change/pageout-none.bin --op pageout --page $(2) > $(B)/one-change/pageout-none.txt; \
	grep -q "pageout status 2: .*$(3)" $(B)/one-change/pageout-none.txt && grep -q "ALL CHECKS PASSED" $(B)/one-change/pageout-none.txt && \
	echo "  ok   page $(2) of $(1): not taken out ($(3))"
# $(SWAP_GUID) in.one out.one <text> <text>: the sample's GUID made of the
# first text (one_pack.py: hashlib.md5) replaced by the one of the second -
# two pages, or a page and a copy, under one GUID
SWAP_GUID   = python3 -I -c 'import sys, hashlib; d = open(sys.argv[1], "rb").read(); a, b = (hashlib.md5(t.encode()).digest() for t in sys.argv[3:5]); a in d or sys.exit("no such GUID in " + sys.argv[1]); open(sys.argv[2], "wb").write(d.replace(a, b))'
check-one-change: check-one-page $(B)/one_change_test $(B)/one_copy_mutate_test $(B)/one_level_mutate_test $(B)/lokworker
	@mkdir -p $(B)/one-change
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --out $(B)/one-change/rich.bin --op rich --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-page/section.one $(B)/one-change/rich.bin rich 1 $(B)/one-change/rich.one
	$(COBALT_OF) $(B)/one-change/rich.one $(B)/one-change/rich-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/rich-answer.bin --out $(B)/one-change/rewrite.bin --op rewrite --page 1 \
	    --author "Second Editor"
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/rich.one $(B)/one-change/rewrite.bin rewrite 1 $(B)/one-change/rewrite.one
	$(COBALT_OF) $(B)/one-change/rewrite.one $(B)/one-change/rewrite-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/rewrite-answer.bin --out $(B)/one-change/picture.bin --op picture --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/rewrite.one $(B)/one-change/picture.bin picture 1 $(B)/one-change/picture.one
	./$(B)/one_change_test --in $(B)/one-change/rewrite-answer.bin --out $(B)/one-change/picture-in.bin --op picture-in --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/rewrite.one $(B)/one-change/picture-in.bin picture-in 1 $(B)/one-change/picture-in.one
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --out $(B)/one-change/align.bin --op align --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-page/section.one $(B)/one-change/align.bin align 1 $(B)/one-change/align.one
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --out $(B)/one-change/space.bin --op space --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-page/section.one $(B)/one-change/space.bin space 1 $(B)/one-change/space.one
	$(COBALT_OF) $(B)/one-page/after.one $(B)/one-change/paged-answer.bin
	python3 -I one_pack.py --sample --history --shuffle --extras $(B)/one-change/history.one
	python3 -I one_version_check.py ./$(B)/lokworker $(B)/one-page/section.one $(B)/one-change/history.one
	$(COBALT_OF) $(B)/one-change/history.one $(B)/one-change/history-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/history-answer.bin --out $(B)/one-change/unversion.bin --op unversion --page 1 --version 1
	python3 -I one_unversion_check.py ./$(B)/lokworker $(B)/one-change/history.one $(B)/one-change/unversion.bin 1 1 $(B)/one-change/unversion.one
	$(COBALT_OF) $(B)/one-change/unversion.one $(B)/one-change/unversion-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/unversion-answer.bin --out $(B)/one-change/unversion-last.bin --op unversion --page 1 --version 0
	python3 -I one_unversion_check.py ./$(B)/lokworker $(B)/one-change/unversion.one $(B)/one-change/unversion-last.bin 1 0 $(B)/one-change/unversion-last.one
	./$(B)/one_change_test --in $(B)/one-change/paged-answer.bin --out $(B)/one-change/unpage.bin --op unpage --page 3
	python3 -I one_unpage_check.py ./$(B)/one_html $(B)/one-page/after.one $(B)/one-change/unpage.bin 3 $(B)/one-change/unpage.one
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --out $(B)/one-change/tags.bin --op tags --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-page/section.one $(B)/one-change/tags.bin tags 1 $(B)/one-change/tags.one
	$(COBALT_OF) $(B)/one-change/tags.one $(B)/one-change/tags-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/tags-answer.bin --out $(B)/one-change/tags-rewrite.bin --op tags-rewrite --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/tags.one $(B)/one-change/tags-rewrite.bin tags-rewrite 1 $(B)/one-change/tags-rewrite.one
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --out $(B)/one-change/longest.bin --op longest --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-page/section.one $(B)/one-change/longest.bin longest 1 $(B)/one-change/longest.one
	python3 -I one_pack.py --sample --nested $(B)/one-change/nest.one
	$(COBALT_OF) $(B)/one-change/nest.one $(B)/one-change/nest-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/nest-answer.bin --out $(B)/one-change/nested.bin --op nested --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/nest.one $(B)/one-change/nested.bin nested 1 $(B)/one-change/nested.one
	./$(B)/one_change_test --in $(B)/one-change/rewrite-answer.bin --out $(B)/one-change/link.bin --op link --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/rewrite.one $(B)/one-change/link.bin link 1 $(B)/one-change/link.one
	$(COBALT_OF) $(B)/one-change/link.one $(B)/one-change/link-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/link-answer.bin --out $(B)/one-change/settext.bin --op settext --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/link.one $(B)/one-change/settext.bin settext 1 $(B)/one-change/settext.one
	$(COBALT_OF) $(B)/one-change/picture.one $(B)/one-change/picture-answer.bin
	python3 -I one_pack.py --sample --ext-open $(B)/one-change/lost.one
	$(COBALT_OF) $(B)/one-change/lost.one $(B)/one-change/lost-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/lost-answer.bin --out $(B)/one-change/refile.bin --op refile --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/lost.one $(B)/one-change/refile.bin refile 1 $(B)/one-change/refile.one
	$(COBALT_OF) $(B)/one-change/refile.one $(B)/one-change/refile-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/refile-answer.bin --out $(B)/one-change/remove-lost.bin --op remove --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/refile.one $(B)/one-change/remove-lost.bin remove 1 $(B)/one-change/remove-lost.one
	./$(B)/one_change_test --in $(B)/one-change/picture-answer.bin --out $(B)/one-change/remove.bin --op remove --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/picture.one $(B)/one-change/remove.bin remove 1 $(B)/one-change/remove.one
	./$(B)/one_change_test --in $(B)/one-change/picture-answer.bin --out $(B)/one-change/move.bin --op move --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/picture.one $(B)/one-change/move.bin move 1 $(B)/one-change/move.one
	$(COBALT_OF) $(B)/one-change/move.one $(B)/one-change/move-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/move-answer.bin --out $(B)/one-change/move-outline.bin --op move-outline --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/move.one $(B)/one-change/move-outline.bin move-outline 1 $(B)/one-change/move-outline.one
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --out $(B)/one-change/first.bin --op rewrite-first --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-page/section.one $(B)/one-change/first.bin rewrite-first 1 $(B)/one-change/first.one
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --out $(B)/one-change/ink.bin --op ink --page 2
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-page/section.one $(B)/one-change/ink.bin ink 2 $(B)/one-change/ink.one
	$(COBALT_OF) $(B)/one-change/ink.one $(B)/one-change/ink-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/ink-answer.bin --out $(B)/one-change/ink-move.bin --op ink-move --page 2
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/ink.one $(B)/one-change/ink-move.bin ink-move 2 $(B)/one-change/ink-move.one
	$(COBALT_OF) $(B)/one-change/ink-move.one $(B)/one-change/ink-move-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/ink-move-answer.bin --out $(B)/one-change/arrange.bin --op arrange --page 2
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/ink-move.one $(B)/one-change/arrange.bin arrange 2 $(B)/one-change/arrange.one
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --out $(B)/one-change/table.bin --op table --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-page/section.one $(B)/one-change/table.bin table 1 $(B)/one-change/table.one
	$(COBALT_OF) $(B)/one-change/table.one $(B)/one-change/table-answer.bin
	./$(B)/one_change_test --in $(B)/one-change/table-answer.bin --out $(B)/one-change/table-keep.bin --op table-keep --page 1
	python3 -I one_change_check.py ./$(B)/lokworker $(B)/one-change/table.one $(B)/one-change/table-keep.bin table-keep 1 $(B)/one-change/table-keep.one
	./$(B)/one_change_test --in $(B)/one-page/new-answer.bin --from $(B)/one-change/picture.one --out $(B)/one-change/copy.bin --op copy --page 1
	python3 -I one_copy_check.py ./$(B)/one_html $(B)/one-new/section.one $(B)/one-change/copy.bin $(B)/one-change/picture.one 1 $(B)/one-change/copy.one new
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --out $(B)/one-change/copy-same.bin --op copy --page 1
	python3 -I one_copy_check.py ./$(B)/one_html $(B)/one-page/section.one $(B)/one-change/copy-same.bin $(B)/one-page/section.one 1 $(B)/one-change/copy-same.one new
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --from $(B)/one-change/ink-answer.bin --out $(B)/one-change/copy-ink.bin --op copy --page 2
	python3 -I one_copy_check.py ./$(B)/one_html $(B)/one-page/section.one $(B)/one-change/copy-ink.bin $(B)/one-change/ink.one 2 $(B)/one-change/copy-ink.one new
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --from $(B)/one-change/history.one --out $(B)/one-change/copy-history.bin --op copy --page 1
	python3 -I one_copy_check.py ./$(B)/one_html $(B)/one-page/section.one $(B)/one-change/copy-history.bin $(B)/one-change/history.one 1 $(B)/one-change/copy-history.one new
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --from $(B)/one-page/after.one --out $(B)/one-change/copy-keep.bin --op copy --page 3 --keep
	python3 -I one_copy_check.py ./$(B)/one_html $(B)/one-page/section.one $(B)/one-change/copy-keep.bin $(B)/one-page/after.one 3 $(B)/one-change/copy-keep.one kept
	./$(B)/one_change_test --in $(B)/one-page/answer.bin --from $(B)/one-change/paged-answer.bin --out $(B)/one-change/copy-new.bin --op copy --page 3
	python3 -I one_copy_check.py ./$(B)/one_html $(B)/one-page/section.one $(B)/one-change/copy-new.bin $(B)/one-page/after.one 3 $(B)/one-change/copy-new.one new
	python3 -I one_copy_worker_check.py ./$(B)/lokworker $(B)/one-page/section.one $(B)/one-change/picture.one
	UBSAN_OPTIONS=halt_on_error=1 ./$(B)/one_copy_mutate_test $(B)/one-change/rich-answer.bin $(B)/one-page/answer.bin 3000
	UBSAN_OPTIONS=halt_on_error=1 ./$(B)/one_copy_mutate_test $(B)/one-page/answer.bin $(B)/one-change/rich.one 3000
	UBSAN_OPTIONS=halt_on_error=1 ./$(B)/one_copy_mutate_test $(B)/one-page/answer.bin $(B)/one-change/ink-answer.bin 3000
	cp $(B)/one-page/new-after.one $(B)/one-change/pages1.one
	for i in 2 3 4 5; do p=$$((i - 1)); \
	    $(COBALT_OF) $(B)/one-change/pages$$p.one $(B)/one-change/pages$$p-answer.bin && \
	    ./$(B)/one_change_test --in $(B)/one-change/pages$$p-answer.bin --out $(B)/one-change/pages$$i.bin --op newpage --title "Page $$i" > /dev/null && \
	    $(APPLY_OF) $(B)/one-change/pages$$p.one $(B)/one-change/pages$$i.bin $(B)/one-change/pages$$i.one || exit 1; \
	done
	$(call LEVEL,pages5,level1,2,in,12111)
	$(call LEVEL,level1,level2,3,in,12211)
	$(call LEVEL,level2,level3,3,in,12311)
	$(call LEVEL,level3,level4,3,out,12211)
	$(call LEVEL,level4,level5,2,out,11211)
	$(call LEVEL,level5,level6,5,in,11212)
	$(call LEVEL,level6,level7,4,in,11222)
	$(call LEVEL,level7,level8,5,in,11223)
	$(call LEVEL,level8,level9,2,in,12223)
	$(call LEVEL,level9,level10,3,out,12123)
	$(COBALT_OF) $(B)/one-change/level10.one $(B)/one-change/level10-answer.bin
	@$(call NO_LEVEL,level8,1,in,first page has no page before it)
	@$(call NO_LEVEL,level8,1,out,cannot go further)
	@$(call NO_LEVEL,level8,5,in,cannot go further)
	@$(call NO_LEVEL,level8,3,in,two levels below the page before it)
	@$(call NO_LEVEL,level8,4,out,the page after it would be two levels below it)
	@$(call NO_LEVEL,level10,4,in,two levels below the page before it)
	@$(call NO_LEVEL,paged,2,in,where this writer changes it)
	python3 -I one_pack.py --sample --kept $(B)/one-change/kept.one
	$(call LEVEL,kept,kept1,3,in,123)
	$(call LEVEL,kept1,kept2,3,out,122)
	$(call LEVEL,kept2,kept3,3,out,121)
	$(call LEVEL,kept3,kept4,3,in,122)
	$(call LEVEL,kept4,kept5,2,out,112)
	$(call LEVEL,kept5,kept6,2,in,122)
	$(SWAP_GUID) $(B)/one-change/kept.one $(B)/one-change/twice.one "entity three" "entity two"
	$(SWAP_GUID) $(B)/one-change/kept.one $(B)/one-change/clash.one "entity three" "entity one"
	$(SWAP_GUID) $(B)/one-change/kept5.one $(B)/one-change/stale.one "entity gone" "entity two"
	for s in twice clash stale; do $(COBALT_OF) $(B)/one-change/$$s.one $(B)/one-change/$$s-answer.bin || exit 1; done
	@$(call NO_LEVEL,twice,3,in,whose level a copy says cannot be told)
	@$(call NO_LEVEL,twice,2,out,whose level a copy says cannot be told)
	@$(call NO_LEVEL,clash,2,out,is not one this writer declares anew)
	@$(call NO_LEVEL,stale,2,in,whose level a copy says cannot be told)
	$(call PAGEOUT,level8,out1,2,1223)
	$(call PAGEOUT,out1,out2,3,123)
	$(call PAGEOUT,out2,out3,3,12)
	$(call PAGEOUT,out3,out4,2,1)
	$(call PAGEOUT,level3,out5,3,1211)
	$(call PAGEOUT,kept,out6,3,12)
	$(call PAGEOUT,kept,out7,2,12)
	@$(call NO_PAGEOUT,level3,2,would be two levels below the page before it)
	@$(call NO_PAGEOUT,level3,1,first page has subpages)
	@$(call NO_PAGEOUT,level3,4,alone in its page series)
	@$(call NO_PAGEOUT,twice,3,cannot be told)
	@$(call NO_PAGEOUT,paged,2,does not say its GUID)
	UBSAN_OPTIONS=halt_on_error=1 ./$(B)/one_level_mutate_test $(B)/one-change/level8-answer.bin 3000
	UBSAN_OPTIONS=halt_on_error=1 ./$(B)/one_level_mutate_test $(B)/one-change/level3-answer.bin 3000
	UBSAN_OPTIONS=halt_on_error=1 ./$(B)/one_level_mutate_test $(B)/one-change/kept4-answer.bin 3000
	@echo "check-one-change: a formatted outline added, rewritten, a picture added (in an outline of its own, and in the outline) and taken away again, the picture and the outline moved; the sample's outline rewritten; ink drawn in place of the sample's, a stroke moved, the ink sent to the back; an outline with a table, rewritten with the table kept; links of both forms, and a paragraph's text changed with its runs following; a picture OneNote for Windows does not find repaired; paragraphs centred and at the right, and with room around their lines; a page taken out of the section; a page's versions listed and each read, and taken off the page's history, the older and then the last; a page copied into another section and into its own, with its pictures, its ink, without its versions, under the GUID it is named by or a new one, and by the worker as the service asks for it; pages made subpages and pages again, level by level, with their page series and the section's copies of their metadata, and what is refused; a subpage and a page with subpages taken out of the section, the series written anew without them; note tags written, read back, ticked and kept; a paragraph before those below it, one two levels in; the longest paragraph a change may say"

one-tools: $(B)/one_dump $(B)/one_html $(B)/one_model_test $(B)/one_edit_test $(B)/one_crc_test $(B)/one_rev_test $(B)/one_mutate_test $(B)/one_toc_test $(B)/one_pkg_edit_test $(B)/one_set_text $(B)/one_new_test $(B)/one_page_test $(B)/one_outline_test $(B)/one_change_test $(B)/one_copy_mutate_test $(B)/one_level_mutate_test

# Product code (src/common, src/worker, src/one, and the base library's
# modules in base/src/common) calls nothing of the C library but the few
# system calls the base library's check_calls.py and calls-linux.txt list
# with their reasons - no memory
# or string function, nothing that allocates (dsc.h, "Memory"): every name
# the C library exports counts, so also one nobody thought of. Checked at
# -O2 (release build: the optimiser turns byte loops into library calls
# unless -fno-builtin) and at -O0 (debug build: without optimisation,
# structure copies over 32 bytes and aggregate initialisers become
# memcpy/memset calls whatever -fno-builtin says), with gcc and clang where
# both are installed. (Up to 0.30.540 this was a list of forbidden names:
# memcpy, malloc, strlen and the like.)
LIBC_SO := $(shell $(CC) -print-file-name=libc.so.6)
check-syms: | $(B)
	@rm -rf $(B)/syms
	@mkdir -p $(B)/syms
	@nm -D --defined-only $(LIBC_SO) | awk '{print $$3}' | sed 's/@.*//' | sort -u > $(B)/syms/libc.names
	@for cc in $(CC) $$(command -v clang >/dev/null && echo clang); do for o in -O2 -O0; do \
	    d=$(B)/syms/$$(basename $$cc)$$o; mkdir -p $$d; \
	    nb="-fno-builtin"; [ $$cc = $(CC) ] && nb="$(NOBUILTIN)"; \
	    for f in $(COMMON) ../src/worker/lokworker.c $(ONE) $(ONEHTML); do \
	        $$cc -std=gnu11 $$o $$nb $(INC) -c -o $$d/$$(basename $$f .c).o $$f || exit 1; done; \
	    python3 -I ../base/test/check_calls.py --platform linux --names $(B)/syms/libc.names \
	        --extra calls-linux.txt $$d/*.o > $$d/calls.txt \
	        || { cat $$d/calls.txt; touch $(B)/syms/FAIL; }; \
	done; done; [ ! -e $(B)/syms/FAIL ] || exit 1
	@sed 's/^check_calls: /check-syms: /' $(B)/syms/$$(basename $(CC))-O2/calls.txt
	@echo "check-syms: src/common, src/worker, src/one and base/src/common use no C library memory/string functions (-O2, -O0)"

# check_stamp.py: version numbers for every build - the stamping script
# (tools/Set-BuildVersion.ps1) applied to a copy of version.h, the guard of
# the package (tools/Test-BuildStamp.ps1), the source archive
# (tools/mkarchive.py, run on the last commit), and what an upgrade relies
# on in the package (installer/wix) - see the file's header.
#
# What watches memory in these runs (tdsc.h has the long version): the
# sanitizers see the stack, globals and malloc memory - the last is the test
# harness's, the product has none. The product's memory comes from the zones
# of the runtime, which check themselves: unit.c and e2e.py switch on
# VRT_VM_CHECK=full,abort, and unit, twrite and every server count what the
# zones still hold when they end. UndefinedBehaviorSanitizer only prints by
# default; halt_on_error makes the unit run fail, and e2e.py reads the logs
# of the servers.
# The checks of the coding standards are the base library's, which the
# server shares with the mail client (base/test, base/tools); where they
# look and the server's exceptions, each with its reason, are in
# ../standards.json (base/tools/standards.py says what that file is).
#
# check_dsc.py: how strings are passed - by descriptor, by reference. It
# reads the sources of src/ and fails where the pointer and the length of
# one descriptor are passed side by side to anything but the system or the
# string routines, where a string constant is a C array, and where a
# function of ours takes a C string without being listed in standards.json
# with the reason (dsc.h, "a string's bytes, without handing out its
# pointer").
#
# check_jumps.py: the jumps (README, "Coding standards", rule 17). It reads
# the sources of src/ and fails where a goto leads to a label
# above it, and where a label is left that no goto leads to; in the sources
# that have been brought to the whole rule ("strict" in standards.json) also on a
# continue, on a break out of a loop, and on an early return that has not
# been counted.
#
# check_projects.py: the Visual Studio projects against the sources - a
# source file the Makefile compiles and no project names is found here
# instead of by the linker on Windows.
# mk_selftest_docs.py --check: the workbook and the presentation of the
# self-test, which are in the source as bytes (selftest_docs.h), are the
# ones that script makes. That LibreOffice converts them is seen by e2e.py,
# whose first server runs the self-test with the real worker.
# check_es5.py: the script of a presentation's page (web/slides.js) is
# ECMAScript 5 and uses nothing Internet Explorer 11 lacks - the browser of
# the Skype for Business client, which shows it in a meeting -, and so is
# OneNote's (web/onenote.js).
# jsheader.py --check: the scripts of the pages (web/*.js) are documented
# like the program (README, "Coding standards", rule 22): every function
# that has a name carries its header, the parts of it the tool derives -
# the parameters, their directions, the variables the function changes -
# still say what the function does, the parts written by hand are there,
# and every variable of a script's state is declared with a comment. A
# function changed without "python3 -I tools/jsheader.py --write" (from the
# root) afterwards fails here. It reads the scripts with Node.js and acorn,
# as check_es5.py does, and passes with a word where they are not installed.
# mk_license.py --check: the licence page of the package's dialogs
# (installer/license.rtf) is COPYING, line for line, behind the lines that
# say which part of the programs has another licence. What a person
# accepts at an installation is then the text the sources carry.
# mk_web_assets.py --check: the files of the editor's page (web/) are in the
# program as bytes too (web_assets.h), and the bytes are the files'. A page
# changed in web/ and not written into the header again would be served by
# no build, and would be tested by none: e2e.py compares what the server
# sends with the files.
# mk_lang.py --check: the texts of the pages (lang/*.lang) - every
# catalog keeps the rules (placeholders, markup), every text the program
# names is in the catalog and every text of the catalog is named, and the
# header, the string tables of the language DLLs, the list of languages the
# projects build and the package's components are what the catalogs make.
# (e2e.py runs it again with --blobs: what a language DLL would give, for
# its servers to read - posix_plat.c, plat_ui_load.)
# check_buffers.py: no raw access to memory (README, "Coding standards",
# rule 21). It compiles the sources of src/ with clang's
# -Wunsafe-buffer-usage, which names every subscript and every piece of
# pointer arithmetic, and fails on any in the sources that have been brought
# to the rule ("strict" in standards.json) and on the pragma that switches
# the warning off anywhere but in the accessors (dscacc.h); what the other
# sources still have it counts.
# fnheader.py --check: every function carries its header (coding standard
# 3) and every descriptor it reads is checked at its head (standard 15), and
# the parts of the header the script derives - parameters, directions, side
# effects - still say what the function does. A function changed without
# "python3 -I base/tools/fnheader.py --config standards.json --write" (from
# the root) afterwards fails here. The base library's own functions are
# read, not written: its run keeps their headers.
# The entropy daemon (base/entropyd), as its own Makefile builds it for
# Linux: e2e.py runs the test server against it (entropyd_checks - where the
# server's random bytes come from). The daemon's own tests are its own:
# make -C ../base/entropyd check.
entropyd:
	$(MAKE) --no-print-directory -C ../base/entropyd build/entropyd

check: all entropyd check-syms check-pe check-loop check-webfont check-one-pkg check-one-new check-one-page check-one-outline check-one-change
	python3 -I ../tools/mk_selftest_docs.py --check
	python3 -I ../tools/mk_onetags.py --check
	python3 -I ../tools/mk_license.py --check
	python3 -I ../tools/mk_web_assets.py --check
	python3 -I ../tools/mk_lang.py --check
	python3 -I check_es5.py
	python3 -I ../tools/jsheader.py --check
	UBSAN_OPTIONS=halt_on_error=1 ./$(B)/unit
	CC="$(CC)" python3 -I check_stamp.py
	python3 -I check_projects.py
	python3 -I ../base/test/check_dsc.py --config ../standards.json
	python3 -I ../base/test/check_jumps.py --config ../standards.json
	python3 -I check_buffers.py
	python3 -I ../base/tools/fnheader.py --config ../standards.json --check
	python3 -I e2e.py

# The same tests under ThreadSanitizer, which cannot be combined with
# AddressSanitizer: a second build of everything, into a directory of its
# own, and e2e.py told to take its programs from there. A data race that
# ThreadSanitizer sees makes the server exit with 66 and leaves a report in
# its log; e2e.py fails on either. About two minutes, the build included.
TSAN_B = build-tsan
check-tsan: entropyd
	$(MAKE) --no-print-directory B=$(TSAN_B) SAN="-fsanitize=thread -fno-omit-frame-pointer" all
	./$(TSAN_B)/unit
	WOPI_TEST_BUILD=$(CURDIR)/$(TSAN_B) python3 -I e2e.py

# The end-to-end tests with warm workers in every server, as a service has
# them by default (README, "Warm workers"): every document of the run is
# opened by a LibreOffice that was started before it was asked for. The
# ordinary run has them in warm_checks only. About as long as e2e.py.
check-warm:
	WOPI_WARM=3 WOPI_WARM_PCT=10 python3 -I e2e.py

# The fuzz targets (fuzz/fuzz.h says what they are for). Each target is
# built from all of the product code, with AddressSanitizer and
# UndefinedBehaviorSanitizer - the latter made fatal, so that a finding
# ends the run - and with the compiler's coverage hooks, which is what
# lets the driver see that an input reached something new:
#
#   make fuzz                      every target for FUZZ_SECONDS (20)
#   make fuzz FUZZ_SECONDS=600     a longer run
#   make fuzz FUZZ_TARGETS=json    one target
#   make fuzz FUZZER=libfuzzer     with clang's libFuzzer in place of
#                                  fuzz/driver.c, where it is installed
#
# A run starts from the seeds in fuzz/corpus/<target> and from what earlier
# runs found (kept in $(FUZZ_CORPUS)/<target>, by default
# $(B)/fuzz/corpus, so a second run goes on where the first one stopped;
# the nightly pipeline, azure-pipelines-nightly.yml, points it at a
# directory that outlives its workspace). A finding ends make with an
# error; its input is in $(B)/fuzz/ and the command to run it again is
# printed.
# libFuzzer is clang's and often not installed; GCC has no counterpart.
# Hence the driver of our own - less clever, but there.
FUZZ_TARGETS ?= url json text viewer policy wframe lang onepkg cobalt fsshttp
FUZZ_SECONDS ?= 20
# the longest input: 1024 bytes reach everything but the checks of a length;
# the viewer has one at 2048 bytes (VSRC_MAX); a packaged OneNote section
# is a few kilobytes at the least (its seed: 4 KiB); a cobalt answer carries
# the same package, and its seeds are 8 KiB and more
FUZZ_LEN     ?= 1024
FUZZ_LEN_viewer = 2304
FUZZ_LEN_onepkg = 8192
FUZZ_LEN_cobalt = 12288
FUZZER       ?= driver
FB            = $(B)/fuzz
FUZZ_CORPUS  ?= $(FB)/corpus
ifeq ($(FUZZER),libfuzzer)
FUZZ_CC   = clang
FUZZ_COV  = -fsanitize=fuzzer-no-link
FUZZ_LINK = -fsanitize=fuzzer
FUZZ_DRV  =
else
FUZZ_CC   = $(CC)
FUZZ_COV  = -fsanitize-coverage=trace-pc,trace-cmp
FUZZ_LINK =
FUZZ_DRV  = $(FB)/driver.o
endif
FUZZ_BASE  = -std=gnu11 -O1 -g $(WARN) -fno-builtin -fsanitize=address,undefined -fno-sanitize-recover=undefined \
             -fno-omit-frame-pointer $(INC) -I. -Ifuzz
FUZZ_FLAGS = $(FUZZ_BASE) $(FUZZ_COV)
FUZZ_SRC   = $(COMMON) posix_plat.c $(VMSRT) $(ONE)
# Coverage is recorded where it tells the search something: in the product
# code and the STR$ routines. Not in the byte loops of movc.c, in the
# allocator, which run the same way whatever the input says, and in the
# report of a program error (fatal.c), which ends the process, and not in
# the targets themselves - their second implementations would count every
# finding twice and cost as much again. Each recorded block is a call into
# the driver.
FUZZ_NOCOV = movc vm_zone fatal

$(FB):
	mkdir -p $(FB)

# the driver itself is not instrumented for coverage: it is not what is
# being explored. It sees the base library's headers for one declaration,
# mem_fill (dsc.h), which it calls instead of memset.
$(FB)/driver.o: fuzz/driver.c ../base/src/common/dsc.h | $(FB)
	$(CC) -std=gnu11 -O2 -g $(WARN) -fsanitize=address,undefined -I../base/src/common -I../base/vmsrt/include -c -o $@ $<

# the product code once, for all targets
$(FB)/product.a: $(FUZZ_SRC) ../src/common/*.h ../base/src/common/*.h ../src/one/*.h | $(FB)
	@rm -rf $(FB)/obj && mkdir -p $(FB)/obj
	@for f in $(FUZZ_SRC); do b=$$(basename $$f .c); flags="$(FUZZ_FLAGS)"; \
	    case " $(FUZZ_NOCOV) " in *" $$b "*) flags="$(FUZZ_BASE)";; esac; \
	    $(FUZZ_CC) $$flags -c -o $(FB)/obj/$$b.o $$f || exit 1; done
	@rm -f $@ && ar rcs $@ $(FB)/obj/*.o

$(FB)/fuzz_%: fuzz/fuzz_%.c fuzz/fuzz.h tdsc.h $(FB)/product.a $(FUZZ_DRV)
	$(FUZZ_CC) $(FUZZ_BASE) $(FUZZ_LINK) -pthread -o $@ $< $(FUZZ_DRV) $(FB)/product.a

fuzz: $(foreach t,$(FUZZ_TARGETS),$(FB)/fuzz_$(t))
	@for t in $(FUZZ_TARGETS); do \
	    echo "== fuzz $$t ($(FUZZ_SECONDS) s)"; mkdir -p $(FUZZ_CORPUS)/$$t; \
	    dict=; [ -f fuzz/dict/$$t.dict ] && dict="-dict=fuzz/dict/$$t.dict"; \
	    seeds=; [ -d fuzz/corpus/$$t ] && seeds=fuzz/corpus/$$t; \
	    len=$(FUZZ_LEN); [ $$t = viewer ] && len=$(FUZZ_LEN_viewer); [ $$t = onepkg ] && len=$(FUZZ_LEN_onepkg); \
	    [ $$t = cobalt ] && len=$(FUZZ_LEN_cobalt); \
	    $(FB)/fuzz_$$t -max_total_time=$(FUZZ_SECONDS) -max_len=$$len -artifact_prefix=$(FB)/$$t- $$dict \
	        $(FUZZ_CORPUS)/$$t $$seeds 2>$(FB)/$$t.log; rc=$$?; \
	    grep -E '^(#[0-9]+.*done|nothing found|FUZZ:|Done )' $(FB)/$$t.log; \
	    if [ $$rc -ne 0 ]; then echo "fuzz $$t: FAILED - see $(FB)/$$t.log"; tail -40 $(FB)/$$t.log; exit 1; fi; \
	done

check-all: check check-tsan check-warm fuzz

clean:
	rm -rf $(B) $(TSAN_B)

.PHONY: all one-tools entropyd check check-one check-one-pkg check-one-new check-syms check-pe check-loop check-webfont check-tsan check-warm check-all fuzz clean
