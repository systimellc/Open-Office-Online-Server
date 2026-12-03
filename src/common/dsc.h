/*
 * Copyright (C) Bruli, 2026
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see
 * <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/*
 * dsc.h - strings as VMS descriptors, and byte copies through LIB$MOVC5
 *
 * Every string in the WOPI server is a struct dsc$descriptor, handled by
 * the vmsrt STR$ routines at the place of use:
 *
 *   string constants   static const $DESCRIPTOR(name, "text") - class S;
 *                      constants used in several places of a file are
 *                      declared at its top, the others in the function
 *                      that uses them
 *   owned strings      class D, owned by STR$: $DESCRIPTOR_D(name) for
 *                      variables, dsc_init() for structure members;
 *                      STR$COPY_DX, STR$COPY_R, STR$APPEND, STR$CONCAT,
 *                      STR$TRANSLATE ...; released with STR$FREE1_DX
 *   views              class S descriptors pointing into other memory (a
 *                      request buffer, another string): $DESCRIPTOR_S, or
 *                      dsc_view()/dsc_part() at run time. A view is never
 *                      a STR$ destination - STR$ would store into the
 *                      memory it points to (class S: copy and blank pad).
 *   comparisons        STR$COMPARE_EQL (0 = same length and bytes);
 *                      STR$CASE_BLIND_COMPARE only against ASCII constants
 *                      and only together with a length check, because it
 *                      pads the shorter string with blanks ("ab" equals
 *                      "ab ") and folds the DEC Multinational set. Against
 *                      an ASCII constant the folding cannot make a
 *                      difference: bytes >= 0x80 fold to bytes >= 0x80.
 *   positions          STR$POSITION and STR$FIND_FIRST_IN_SET count from 1
 *                      and return 0 for "not found", as on OpenVMS. Byte
 *                      loops over dsc$a_pointer count from 0, as C does;
 *                      every conversion between the two is written out.
 *   status             STR$ routines return condition values, tested with
 *                      $VMS_STATUS_SUCCESS. They are checked wherever the
 *                      result decides what the server does or sends. Text
 *                      that only goes into a log line may come out shorter
 *                      when memory runs out; that is the only status
 *                      ignored. A failed STR$ call leaves its destination
 *                      as it was.
 *
 * Text that Windows APIs need as NUL-terminated UTF-16 is kept in class D
 * descriptors as well (src/win/winutil.h), so vmsrt's guard checks on
 * STR$ memory cover it.
 *
 * The routines below exist only where STR$ has no counterpart: views,
 * number conversions, a search from the end. Everything else is STR$.
 *
 * No C library string or memory function is used anywhere: copies go
 * through LIB$MOVC5 (inside STR$, or mem_move/mem_fill below). Two
 * constructs are avoided as well, because compilers implement them with
 * memcpy/memset calls even under -fno-builtin when they do not optimise
 * (Debug builds; clang's fast instruction selector): copying a structure
 * larger than 32 bytes by assignment, and zero-initialising an aggregate
 * ("= { 0 }"). The symbol checks run at -O0 and -O2.
 *
 * Memory
 *
 * Everything the program allocates comes from vmsrt:
 *
 *   strings            class D descriptors, allocated, grown and freed by
 *                      STR$ (STR$GET1_DX, STR$COPY_DX ..., STR$FREE1_DX)
 *   blocks             zalloc/zfree below: LIB$GET_VM / LIB$FREE_VM in a
 *                      zone, the size kept in front of the block
 *   byte buffers       buf.h: one growing block of zalloc memory
 *   requests           every request thread has a zone of its own
 *                      (app_new_zone), a request's scratch strings come
 *                      from a pool and go back in rq_end (app.h)
 *   the editing worker one zone, reset after every frame it answers
 *                      (lokworker.c, edit_loop): nothing a frame allocated
 *                      can outlive it - a tile buffer once did, 262 KB a
 *                      tile, until the job's memory limit ended the worker
 *
 * vmsrt takes the memory of its zones from the system (mmap,
 * VirtualAlloc), never from malloc, and checks them: with
 * VRT_VM_CHECK=full, which the tests run with, the whole zone at every
 * LIB$GET_VM and LIB$FREE_VM (an overrun by one byte is found); and the
 * tests count what the zones still hold when a program ends. Why one
 * allocator, and that one:
 *
 *   - a block goes back the way it came; there is no second allocator a
 *     pointer could be handed to by mistake;
 *   - a damaged block is found by the allocator that knows its shape, at
 *     the next call, instead of somewhere else later;
 *   - the program's memory is not the C library's heap, which LibreOffice
 *     (in the worker) and the system's libraries allocate from: a fault of
 *     theirs that damages that heap does not damage our strings, and a
 *     fault of ours shows up in a zone check instead of in their heap;
 *   - a zone is given back as a whole (a request's, a worker frame's), so
 *     a path that forgets a block loses it for one request, not for the
 *     life of the service.
 *
 * The C library is not called for memory or strings - nor for anything
 * else but a few system calls (open, read, write, the clock, a mutex,
 * loading LibreOffice, _exit). test/check_calls.py lists those with the
 * reason for each, and fails the build for every other function of the C
 * library: every name the C library exports (Linux), every function its
 * headers declare (Windows, wincheck.sh), in optimised and unoptimised
 * objects. A list of forbidden names, which the checks had up to 0.30.540,
 * only catches what somebody thought of.
 *
 * Memory that is not the program's, and how it goes back:
 *
 *   LibreOffice        strings LibreOfficeKit returns (getCommandValues,
 *                      getTextSelection, getError): given back with its own
 *                      freeError (lokworker.c, LO_FREE) - its C library's
 *                      memory, which on Windows need not be anybody else's.
 *                      Pixels are painted into zone memory of the worker.
 *   Windows            an API that allocates for its caller gets the
 *                      memory back through its own function, in the
 *                      function that received it, on every path; what is
 *                      kept is copied into STR$ memory first:
 *                        ConvertStringSecurityDescriptorToSecurityDescriptorW
 *                        ConvertSidToStringSidW            LocalFree
 *                        SHGetKnownFolderPath              CoTaskMemFree
 *                        GetAddrInfoW                      FreeAddrInfoW
 *                        SysAllocString (BSTRs for COM)    SysFreeString
 *                      Where an API can write into the caller's memory
 *                      instead, it does: CryptEncodeObjectEx (setup.c,
 *                      encode_ext - it allocated with LocalAlloc up to
 *                      0.30.540), the requests of HTTP.sys (httpsys.c),
 *                      the attribute lists of CreateProcess (sandbox.c,
 *                      editworker.c), token information (sandbox.c).
 *   the system         the loader (LoadLibraryExW, dlopen), the C runtime's
 *                      start-up code on Windows, and the stacks of threads
 *                      allocate for themselves; the program hands them
 *                      nothing of its own to free.
 *
 * The stack: a function that a request runs keeps no buffer of more than
 * a few kilobytes on it; larger ones come from a zone (app.c,
 * fontlist_read: 32 KB until 0.30.550). The frames above 4 KB that remain
 * belong to command-line parts of the setup (setup.c: install, the
 * self-test client), run once in a main thread, and to the worker's watch
 * thread, whose look at a hung main thread walks that thread's stack
 * (lokworker.c, watch_look) - threads with the default 1 MB stack and no
 * recursion.
 *
 * A descriptor holds at most 65535 bytes (dsc$w_length is a word). That
 * is the limit for every single string value - names, URLs, tokens, JSON
 * fields. Response bodies and file contents can be larger; they are byte
 * buffers (buf.h), assembled from descriptors.
 */
#ifndef WOPI_DSC_H
#define WOPI_DSC_H

#include <stddef.h>
#include <stdint.h>

#include "descrip.h"
#include "ssdef.h"
#include "stsdef.h"
#include "strdef.h"
#include "str$routines.h"
#include "lib$routines.h"

#define DSC_MAX 65535u

/* ends the source list of STR$CONCAT (vmsrt: C has no argument count, so
 * the list is terminated by a null pointer of the parameter's type) */
#define DSC_END ((const struct dsc$descriptor *) 0)

/* one NUL byte: STR$CONCAT(&z, s, &dsc_nul, DSC_END) makes the
 * NUL-terminated copy a C API needs, in STR$ memory */
extern const struct dsc$descriptor dsc_nul;

/* ---- what STR$ has no routine for ---------------------------------------- */

/* an empty class D string, for structure members and array elements
 * (variables are declared with $DESCRIPTOR_D) */
void dsc_init(struct dsc$descriptor *d);

/* class S view of n bytes at p - the run-time form of $DESCRIPTOR_S.
 * SS$_NORMAL, or STR$_STRTOOLON when n does not fit the length word (the
 * view is then empty). */
unsigned int dsc_view(struct dsc$descriptor *v, const void *p, size_t n);

/* class S view of len bytes of s from byte offset off (0-based, like a C
 * index); both are clamped to s */
void dsc_part(struct dsc$descriptor *v, const struct dsc$descriptor *s, size_t off, size_t len);

/* the last c in s: 1-based position as STR$POSITION counts, 0 if none */
int dsc_rposition(const struct dsc$descriptor *s, char c);

/* appends v in decimal, or n bytes as lower-case hex; STR$ status */
unsigned int dsc_append_u64(struct dsc$descriptor *d, uint64_t v);
unsigned int dsc_append_hex(struct dsc$descriptor *d, const unsigned char *p, size_t n);

/* decimal digits only, no sign, no overflow: 1 and *v; otherwise 0 */
int dsc_to_u64(const struct dsc$descriptor *s, uint64_t *v);

/* ---- bytes --------------------------------------------------------------- */
/* Copies of any length through LIB$MOVC5, in pieces of at most 65535 bytes,
 * correct for overlapping ranges like MOVC5 itself. A fill is MOVC5 with
 * a source length of 0.                                                  */
void   mem_move(void *dst, const void *src, size_t n);
void   mem_fill(void *dst, unsigned char c, size_t n);
int    mem_eq(const void *a, const void *b, size_t n);
int    mem_eq_ct(const void *a, const void *b, size_t n);   /* constant time */
/* length of a NUL-terminated string an API handed over (argv, getenv) */
size_t z_len(const char *z);

/* zone memory: LIB$GET_VM / LIB$FREE_VM, NULL on failure. The size is kept
 * in front of the block, because LIB$FREE_VM needs it back.            */
void *zalloc(unsigned int zone, size_t n);
void  zfree(unsigned int zone, void *p);

#endif
