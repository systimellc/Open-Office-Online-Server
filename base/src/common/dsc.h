/*
 * Copyright (C) Bruli, 2026
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

/*
 * dsc.h - strings as VMS descriptors, and byte copies through LIB$MOVC5 and
 * LIB$MOVC5_64
 *
 * This file belongs to the base library that the WOPI server and the mail
 * client share (README.md of the base). Its examples come from the WOPI
 * server, where it was written; the rules are the same for both programs.
 *
 * Every string in a program built on it is a struct dsc$descriptor,
 * handled by the vmsrt STR$ routines at the place of use:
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
 * through LIB$MOVC5 (inside STR$) or LIB$MOVC5_64 (mem_move/mem_fill
 * below). Two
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
 *   64-bit strings     dsc64_get1/dsc64_free1 below and buf.h: one block
 *                      from LIB$GET_VM_64 in the owner's zone, described by
 *                      a 64-bit descriptor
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
 * fields. Whatever can be longer - a response body, a file's contents, a
 * tile's pixels, a frame of the editing worker, text LibreOffice returns -
 * is described by a 64-bit descriptor (struct dsc64$descriptor, DSC64$ in
 * the OpenVMS Calling Standard), whose length is a quadword, and goes from
 * function to function as that descriptor, by reference, exactly as a
 * string does. The section "data past 65535 bytes" below has the routines;
 * buf.h has the 64-bit string that grows.
 */
#ifndef WOPI_DSC_H
#define WOPI_DSC_H

#include <stddef.h>
#include <stdint.h>

#include "descrip.h"
#include "ssdef.h"
#include "stsdef.h"
#include "strdef.h"
#include "libdef.h"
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

/* appends v in decimal, or the bytes of a string as lower-case hex; STR$
 * status */
unsigned int dsc_append_u64(struct dsc$descriptor *d, uint64_t v);
unsigned int dsc_append_hex(struct dsc$descriptor *d, const struct dsc$descriptor *bytes);

/* decimal digits only, no sign, no overflow: 1 and *v; otherwise 0 */
int dsc_to_u64(const struct dsc$descriptor *s, uint64_t *v);

/* ---- a string's bytes, without handing out its pointer --------------------
 * A descriptor is passed by reference wherever a string goes from one
 * function to another: the length travels with the address, so the callee
 * cannot read or write past what the caller owns. Taking dsc$a_pointer out
 * of a descriptor and passing it on undoes that - the callee gets an address
 * and a length somebody typed next to it. The four routines below cover the
 * places where code used to do so for a whole string; dsc$a_pointer itself is
 * then left to three kinds of code:
 *   - the routines that implement strings (this file, text.c, buf.c);
 *   - a byte loop over ONE string inside ONE function, bounded by that
 *     string's dsc$w_length (parsers, validators);
 *   - a call into something that knows no descriptors - the operating
 *     system, LibreOfficeKit. Where such a callee takes the length
 *     (WriteFile, HTTP.sys), the descriptor's own length is passed with the
 *     pointer; where it wants a C string, the pointer is that of a string
 *     known to end in a NUL: a $DESCRIPTOR constant (a C literal ends in
 *     one, outside the counted length), or a copy made with dsc_nul
 *     (STR$CONCAT(&z, s, &dsc_nul, DSC_END)), or the UTF-16 copy that
 *     to_utf16 (lokworker.c) and dsc_to_w (winplat.c) make, which ends in
 *     a 16-bit NUL. */

/* Overwrite the bytes of s with zeros - for a secret (an access token, a
 * URL that carries one) before its memory goes back to STR$, which does not
 * clear what it frees. The string keeps its length; a null or empty string
 * is left alone. */
void dsc_wipe(struct dsc$descriptor *s);

/* 1 if a and b have the same length and the same bytes, taking the same
 * time whatever the bytes are (see mem_eq_ct) - for secrets and ids. The
 * lengths are not secret: differing ones return 0 at once. */
int dsc_eq_ct(const struct dsc$descriptor *a, const struct dsc$descriptor *b);

/* Store the bytes of src into dst from byte offset off (0-based), inside
 * dst's CURRENT length: nothing grows, nothing is allocated. Returns 1, or 0
 * - with dst untouched - if src would not fit there. For filling a string
 * that was sized beforehand (STR$GET1_DX) piece by piece, where appending
 * would copy the whole string for every piece. dst must be memory that may
 * be written - a class D string or a view of a buffer, never a constant. */
int dsc_put(struct dsc$descriptor *dst, size_t off, const struct dsc$descriptor *src);

/* The C string of a descriptor, for a callee that takes no length - the C
 * library's few system calls, the loader, LibreOfficeKit. Two forms, because
 * a string can end in a NUL in two ways, and each form CHECKS that it does
 * instead of trusting the caller's reading of the code:
 *
 *   dsc_z    for a string built to end in one: STR$CONCAT(&z, s, &dsc_nul,
 *            DSC_END), with_nul. The NUL is the last counted byte.
 *   dsc_zk   for a $DESCRIPTOR constant: the C literal behind it ends in a
 *            NUL that the length does not count. ONLY for such constants -
 *            the check reads the byte after the string, which exists for a
 *            literal and for nothing else (on any other string the address
 *            sanitizer of the tests reports that read).
 *
 * A string that fails the check is not passed on: the callee gets an empty
 * C string and fails in its own way (no such file, no such command) rather
 * than reading on through memory until it meets a zero. */
const char *dsc_z(const struct dsc$descriptor *z);
const char *dsc_zk(const struct dsc$descriptor *k);
/* The same check for UTF-16 text as Windows APIs take it (winutil.h: the
 * length of a wide descriptor counts its terminating NUL, constants
 * included, so one form covers both): the pointer if the last two counted
 * bytes are zero, else a pointer to an empty UTF-16 string. void *, because
 * wchar_t is not 16 bits everywhere this file is compiled; the Windows
 * files cast it (W(), winutil.h). */
const void *dsc_z16(const struct dsc$descriptor *w);

/* Copy the bytes of s into the block dst of cap bytes; returns how many were
 * copied, which is less than the length of s when the block is smaller. For
 * the few fixed-size fields that are not descriptors (a session's id). */
size_t dsc_copy_out(void *dst, size_t cap, const struct dsc$descriptor *s);

/* ---- bytes --------------------------------------------------------------- */
/* Copies and fills of any length: one LIB$MOVC5_64 call (vmsrt, MOVC5 for
 * data longer than a word, source and destination as 64-bit descriptors),
 * correct for overlapping ranges like MOVC5 itself. A fill is MOVC5 with a
 * source of length 0.                                                    */
void   mem_move(void *dst, const void *src, size_t n);
void   mem_fill(void *dst, unsigned char c, size_t n);
int    mem_eq(const void *a, const void *b, size_t n);
int    mem_eq_ct(const void *a, const void *b, size_t n);   /* constant time */
/* length of a NUL-terminated string an API handed over (argv, getenv) */
size_t z_len(const char *z);

/* ---- data past 65535 bytes: 64-bit descriptors (DSC64$) --------------------
 * A 32-bit descriptor's length is a word. Data that can be longer is NOT
 * passed as an address and a length next to it - that is the form the
 * descriptor exists to replace: the callee would have to believe a number
 * somebody typed beside a pointer. It is described by a 64-bit descriptor
 * and goes by reference, like every string:
 *
 *   struct dsc64$descriptor   dsc64$w_mbo = 1 and dsc64$l_mbmo = -1 mark the
 *                             form (descrip.h), dsc64$q_length and
 *                             dsc64$pq_pointer are the string
 *   constants                 $DESCRIPTOR64(name, "text"), or
 *                             $DESCRIPTOR64_A(name, array) for a byte array
 *                             (the pages in web_assets.h)
 *   views                     dsc64_view, dsc64_of, dsc64_part, dsc64_from_z:
 *                             class S, memory somebody else owns
 *   owned                     dsc64_get1 / dsc64_free1, and buf.h for the
 *                             one that grows: memory from LIB$GET_VM_64 in a
 *                             vmsrt zone - see "whose memory" below
 *
 * STR$ and a 64-bit descriptor. On OpenVMS every STR$ routine takes a
 * descriptor of either form and tells them apart by the two marks. vmsrt's
 * do not, and must not: on this port offset 4 of a 32-bit descriptor - where
 * the MBMO mark of the 64-bit form stands - is compiler padding, whose
 * content nothing defines (descrip.h, $IS_DESC64; str.c, src_of). A
 * one-character string with -1 left in its padding would be read as a
 * 64-bit descriptor. So here THE TYPE SAYS THE FORM, at compile time:
 *   - "struct dsc$descriptor *" is a 32-bit string, for STR$ and for the
 *     routines of this file and of text.h;
 *   - "struct dsc64$descriptor *" is 64-bit data, for the dsc64_ routines
 *     below and for buf.h. They read its fields themselves (or through
 *     STR$ANALYZE_SDESC_64, the one vmsrt routine that takes the 64-bit
 *     form, and verifies the marks);
 *   - the compiler refuses to pass one for the other. A piece of 64-bit
 *     data that is a string value becomes a 32-bit view through
 *     dsc64_text, and a string becomes 64-bit data through dsc64_of.
 * What STR$ does for strings, the dsc64_ routines below do for data:
 * dsc64_find for STR$POSITION, dsc64_eq for STR$COMPARE_EQL, dsc64_part
 * for a substring.
 *
 * Whose memory. A 64-bit string this program allocates comes from
 * LIB$GET_VM_64 in a zone and goes back through LIB$FREE_VM_64 - never from
 * the C library, and not from STR$ either, whose strings end at a word. The
 * reasons are the ones given for all memory above: vmsrt puts a checked
 * header and trailer around each block and verifies the zone (with
 * VRT_VM_CHECK=full at every call), so a write past the end of a body or a
 * pixel buffer is found by the allocator instead of quietly changing the
 * neighbour; and a zone goes back as a whole, so a request's or a worker
 * frame's large blocks cannot outlive it. Such a string is class S, not
 * class D: class D says "STR$ owns this", and STR$ checks a class D source
 * against ITS zone (and would refuse ours); class S says "the caller manages
 * the memory", which is the case - the owner frees it with the zone and
 * the length it was allocated with, both of which dsc64_free1 takes.
 *
 * Memory that is not ours (text LibreOfficeKit returns, an HTTP.sys request
 * body) gets a class S view and is never written or freed through it. */

/* a byte array as a 64-bit string constant - the form of $DESCRIPTOR64 for
 * data that is not a C literal: every byte of the array counts */
#define $DESCRIPTOR64_A(name, array) \
    struct dsc64$descriptor name = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, \
                                     sizeof(array), (char *) (array) }

/* "no such position" of dsc64_find */
#define DSC64_NONE UINT64_MAX

/* an empty 64-bit string, for variables and structure members before they
 * are given a view or memory */
void dsc64_init(struct dsc64$descriptor *d);

/* View of n bytes at p. SS$_NORMAL, or STR$_STRTOOLON - the view is then
 * empty - for a null pointer with a non-zero length. The ONE place an
 * address and a length are put together: where memory enters the program
 * (a block just read, an array, an API's answer). */
unsigned int dsc64_view(struct dsc64$descriptor *v, const void *p, size_t n);

/* View of a 32-bit string - for passing a string to a routine that takes
 * data of any length. Reads class S, D and Z strings, the classes used
 * here. */
void dsc64_of(struct dsc64$descriptor *v, const struct dsc$descriptor *s);

/* View of len bytes of s from byte offset off (0-based); both are clamped
 * to s, so the view never reaches outside it. */
void dsc64_part(struct dsc64$descriptor *v, const struct dsc64$descriptor *s, uint64_t off, uint64_t len);

/* The same as a 32-bit view, for a piece that is a string value (a name, a
 * number, a key) and goes on to STR$ or the routines here. off and len are
 * clamped to s; SS$_NORMAL, or STR$_STRTOOLON with an empty view when the
 * piece is longer than a 32-bit descriptor holds. */
unsigned int dsc64_text(struct dsc$descriptor *v, const struct dsc64$descriptor *s, uint64_t off, uint64_t len);

/* View of NUL-terminated text an API handed over (LibreOfficeKit: a
 * callback's payload, an answer of getCommandValues), without the NUL. The
 * text is measured here, once - there is no other way to learn its length -
 * and from then on its length travels with it. A null pointer gives an
 * empty view. */
void dsc64_from_z(struct dsc64$descriptor *v, const char *z);

/* 0-based offset of the first occurrence of what in s at or after offset
 * from, or DSC64_NONE - what STR$POSITION does for a 32-bit string. An
 * empty "what" is found at from, as STR$POSITION finds it; from past the
 * end finds nothing. */
uint64_t dsc64_find(const struct dsc64$descriptor *s, uint64_t from, const struct dsc$descriptor *what);

/* 1 if a and b have the same length and bytes - what STR$COMPARE_EQL == 0
 * says of two 32-bit strings */
int dsc64_eq(const struct dsc64$descriptor *a, const struct dsc64$descriptor *b);

/* Copy n bytes of s from offset off into dst. 1, or 0 - with dst untouched -
 * if s does not have them. For reading a fixed-size field (a header, a
 * number) out of data from outside; the check is here, so no caller reads
 * past the end by miscounting. */
int dsc64_get(void *dst, size_t n, const struct dsc64$descriptor *s, uint64_t off);

/* Store the bytes of src into dst from offset off, inside dst's length:
 * nothing grows. 1, or 0 with dst untouched if src does not fit there. dst
 * must be memory that may be written: dsc64_get1's, or a view of a block the
 * caller owns - never a constant. */
int dsc64_put(struct dsc64$descriptor *dst, uint64_t off, const struct dsc64$descriptor *src);

/* Fill s with the byte c - zeros before a secret's or a document's memory
 * goes back to its zone, which does not clear what it frees. */
void dsc64_fill(struct dsc64$descriptor *s, unsigned char c);

/* An owned 64-bit string of n bytes (n > 0) from LIB$GET_VM_64 in the zone;
 * the bytes are not initialised. A condition value: SS$_NORMAL, or the
 * status of LIB$GET_VM_64 - d is then empty. d must be empty before (init,
 * or freed): a string that still has memory is not overwritten, because
 * that would lose the block (LIB$_BADBLOADR is returned instead). */
unsigned int dsc64_get1(struct dsc64$descriptor *d, uint64_t n, unsigned int zone);

/* Gives the memory of dsc64_get1 back to the zone it came from, with the
 * length it was allocated with (LIB$FREE_VM_64 checks both against the
 * block's header), and empties d. An empty d is left alone, so clean-up
 * code need not test. Only for dsc64_get1's strings - never a view. */
unsigned int dsc64_free1(struct dsc64$descriptor *d, unsigned int zone);

/* zone memory: LIB$GET_VM / LIB$FREE_VM, NULL on failure. The size is kept
 * in front of the block, because LIB$FREE_VM needs it back. zfree of a
 * block freed before, overrun, or not from the zone is a program error and
 * ends the process (%DSC-F-BUGCHECK); zfree(zone, NULL) does nothing.  */
void *zalloc(unsigned int zone, size_t n);
void  zfree(unsigned int zone, void *p);

/* ---- checked descriptor parameters (coding standard 15) -------------------
 * Every function that takes a descriptor checks it at its head, before it
 * reads a field of it: its class, its data type and its length.
 *
 *   DSC_IN(d)       a string (32-bit) the function reads, or a class D
 *                   string it fills: d must be valid
 *   DSC64_IN(d)     the same for 64-bit data
 *   DSC_IN_OPT(d), DSC64_IN_OPT(d)
 *                   the same where the function accepts NULL for "none"
 *
 * A descriptor the function only receives - an uninitialised variable of
 * the caller that it makes into a view (dsc_view, dsc64_part, ...) - is an
 * output and is not checked: it has nothing to be valid yet. The header of
 * each function says which of its descriptors are which (IN, OUT, IN/OUT).
 *
 * Valid is:
 *   32-bit   data type T; class S, or class D. Class S: a length without a
 *            pointer is invalid. Class D: no pointer and length 0, or a
 *            pointer to a live string of STR$'s zone (STR$ANALYZE_SDESC
 *            checks the block's header and trailer).
 *   64-bit   the two marks of the form (MBO 1, MBMO -1), data type T,
 *            class S; a length without a pointer is invalid, and so is a
 *            length that would reach past the end of the address space.
 * Nothing else is a string of this program: a descriptor of another class
 * or type, a zeroed one, or a 64-bit one handed in where a string is
 * expected, is a fault of the caller.
 *
 * WHY a fault ends the process. An invalid descriptor is a bug or damaged
 * memory; nothing the function could return would make the result right,
 * and going on reads or writes through a length or a pointer that are not
 * what they claim. On OpenVMS the STR$ facility signals STR$_ILLSTRCLA for
 * such a descriptor, and an unhandled severe condition prints a traceback
 * and ends the image. dsc_fatal does the same: it writes what the
 * descriptor holds and the call stack (module and offset of every frame,
 * innermost first) and stops the process - on Windows with
 * RaiseFailFastException, so that Windows Error Reporting keeps a crash
 * dump where one is configured, elsewhere with a trap (a core dump).
 *
 * Where the report goes: to the output set with dsc_set_fatal_output,
 * line by line - the service sets its log (winplat.c), a worker its note
 * for the service (lokworker.c) - and to the standard error stream when
 * nothing was set (the tests). */
#if defined(_MSC_VER) && !defined(__clang__)
#define DSC_NORETURN __declspec(noreturn)
#else
#define DSC_NORETURN __attribute__((noreturn))
#endif

int dsc_ok(const struct dsc$descriptor *d);
int dsc64_ok(const struct dsc64$descriptor *d);

/* where the lines of a report go; NULL: the standard error stream.
 *
 * What a function that is set here has to bear in mind. It is called by the
 * code that found the fault, in that thread, with whatever the thread held
 * at that moment - for a segmentation fault from the handler of the signal
 * or of the exception (dsc_fault_init). So:
 *   - A lock the faulting thread may hold is tried and never waited for.
 *     The service's output only tries the lock of its log (winplat.c,
 *     fatal_to_log); a worker's takes none (lokworker.c, fatal_to_note).
 *   - It may use the program's strings and zones - a worker's builds its
 *     note with STR$ -, knowing that the fault may be in that very memory.
 *     A fault found while a report is written is not reported again: the
 *     process stops at once (report_begin in dsc.c).
 *   - It has to return. A report has ten seconds. The report of a program
 *     error that is still being written then is given up:
 *     "%DSC-F-NOREPORT, a fault report was not written within ten seconds
 *     ..." goes to the standard error stream - not to the output, which is
 *     what did not return -, and the process is ended without the rest of
 *     the report. (The report of a segmentation fault ends after the same
 *     time, without a line of its own: below.) A process that has found
 *     itself in a state its code cannot be in does not go on running in
 *     that state for the sake of its report. */
typedef void (*dsc_fatal_fn)(const struct dsc$descriptor *line);
void dsc_set_fatal_output(dsc_fatal_fn out);

/* The report and the end of the process. where: "file:line: parameter",
 * a constant the macros below make; d: the descriptor as it was passed;
 * bits: 32 or 64, the form the function expected. Does not return. As
 * every report of a program error - this one, dsc_bugcheck, blk_fatal,
 * VMSRT's own - it has ten seconds from its first line on (above). */
DSC_NORETURN void dsc_fatal(const struct dsc$descriptor *where, const void *d, int bits);

/* A segmentation fault gets the same kind of report: SIGSEGV or SIGBUS
 * (Linux), an access violation or in-page error nobody handled (Windows).
 * Its first line, "%DSC-F-ACCVIO, access violation: write to 0x...,
 * instruction at module+0x...", says what the instruction did to which
 * address and where the instruction is; the -DSC-I-FRAME lines are the
 * faulting thread's stack from that instruction on. Then the process ends
 * as it would have without the report - by the signal's default action
 * (a core dump), or through Windows Error Reporting with
 * STATUS_ACCESS_VIOLATION. Nothing is caught and survived: a write into a
 * guard page behind a zone's memory (vmsrt: every mapping it makes is
 * followed by one that allows no access) is a fault like any other, and
 * the report is there to find it. The lines are built without STR$ - the
 * fault may have come while this thread held a zone's lock - and go to
 * the output of dsc_set_fatal_output; should that output wait for such a
 * lock, the process is ended after ten seconds all the same.
 * dsc_fault_init sets the report up (the unhandled-exception filter, the
 * signal handlers); a program calls it at its start, and again after
 * starting a library that sets its own (LibreOffice). */
void dsc_fault_init(void);

/* the place of a check as one string literal: "src/x.c:123: name" */
#define DSC__STR(x) #x
#define DSC__LINE(x) DSC__STR(x)
#define DSC__FAIL(d, bits)                                                              \
    do {                                                                                \
        static const $DESCRIPTOR(dsc__where, __FILE__ ":" DSC__LINE(__LINE__) ": " #d); \
        dsc_fatal(&dsc__where, (const void *) (d), (bits));                             \
    } while (0)

#define DSC_IN(d)        do { if (!dsc_ok(d)) DSC__FAIL(d, 32); } while (0)
#define DSC_IN_OPT(d)    do { if ((d) && !dsc_ok(d)) DSC__FAIL(d, 32); } while (0)
#define DSC64_IN(d)      do { if (!dsc64_ok(d)) DSC__FAIL(d, 64); } while (0)
#define DSC64_IN_OPT(d)  do { if ((d) && !dsc64_ok(d)) DSC__FAIL(d, 64); } while (0)

/* ---- control blocks ------------------------------------------------------
 *
 * A descriptor is valid from the line that declares it: $DESCRIPTOR_D
 * makes an empty class D string there. A structure that holds descriptors
 * is not - C gives a local variable no value until somebody assigns one -
 * and until its _init routine has run, its descriptors are whatever the
 * stack held. A routine that frees or fills such a structure before that
 * hands STR$ garbage (test/twrite.c did: STR$FREE1_DX of a url_t nobody
 * had initialised, found by the STR$ checks only because the garbage
 * happened not to be a class D descriptor).
 *
 * OpenVMS has the answer in RMS: the FAB, the RAB, the NAM are control
 * blocks that begin with their block id (FAB$B_BID) and their block length
 * (FAB$B_BLN), set by the FAB's initialiser (cc$rms_fab, $FAB), and every
 * RMS service looks at both before it touches the block - a block that is
 * not what it claims is refused (RMS$_FAB, RMS$_BLN) before anything is
 * read through it. Here a structure that holds descriptors or other
 * control blocks is a control block in the same way:
 *
 *   - its first member is a blk_head: the block id (one of BLK$K_... below,
 *     the same for every block of that type) and the block length (sizeof
 *     the structure);
 *   - its _init routine sets the head first (blk_init), before the
 *     descriptors it holds are made empty;
 *   - every routine it is passed to checks the head before anything else
 *     (BLK_IN, BLK_IN_OPT - written at the head of each function by
 *     tools/fnheader.py, as DSC_IN is; an _init routine, which makes the
 *     block, is the one that does not check, and an array of blocks is
 *     checked element by element where an element is used);
 *   - a local variable of such a type goes through its _init routine
 *     before any other statement uses it (test/check_dsc.py);
 *   - a block that is given back has its head zeroed first (free_session),
 *     so that a pointer to it that somebody kept fails the next check.
 *
 * A head that is wrong is a program error, as an illegal descriptor class
 * is (README, coding standard 15): the block was never initialised, has
 * been overwritten, or is a block of another type, and nothing the routine
 * could do with it would be right. blk_fatal writes "%DSC-F-BADBLK" with
 * what the head holds and what it should hold, and the call stack, and
 * stops the process (dsc_fatal says how). OpenVMS returns RMS$_FAB to a
 * program that can still decide; here there is no such program - the
 * caller is this one, and the error is in its code.
 *
 * Why the length too: an id alone is two bytes that stack garbage matches
 * once in 65536; with the "must be zero" half and the length, which only
 * a block of exactly that type has, eight bytes have to agree - and the
 * test builds' pattern for uninitialised memory (0xFE...) never makes the
 * zero half. */
typedef struct blk_head {
    uint16_t bid;            /* block id, BLK$K_<type>                 */
    uint16_t mbz;            /* must be zero                           */
    uint32_t bln;            /* block length: sizeof the structure     */
} blk_head;

/* The block ids, one for each type of control block. Never 0: a head of
 * zeros - a static block nobody initialised - is no block.
 * The base library is shared by two programs, the WOPI server and the mail
 * client, and each has control blocks of its own. One list for all of them
 * would put every type of both programs into a header both compile; two
 * lists that both counted from 1 would give two types the same id, and a
 * block of one type would pass the check of the other wherever the two
 * met - in the base, which both call. So the ids are split in two ranges:
 *   1 .. 255         the base library's own types, in the list below;
 *   BLK$K_PROGRAM .. the program's types, numbered in a header of the
 *                    program from BLK$K_PROGRAM on (one list per program,
 *                    so its types do not share an id either).
 * The base never sees a program's block, and a program's block id can
 * never be one of the base's. Each type's header names its own id as
 * <type>_BID, which the macros below find by the type's name. */
enum {
    BLK$K_URL = 1,       /* url_t        url.h            */
    BLK$K_JSON_VAL,      /* json_val     json.h           */
    BLK$K_BUF,           /* buf          buf.h            */
    /* the contexts of the cryptography: not C structures but sets of
     * arrays with array descriptors (crypto/cr.h); the id is the type
     * kept in the head array of each context */
    BLK$K_HASH,          /* a digest       crypto/hash.c  */
    BLK$K_HMAC,          /* a MAC          crypto/hmac.c  */
    BLK$K_KDF,           /* a derivation   crypto/kdf.c   */
    BLK$K_AES,           /* an AES key     crypto/aes.c   */
    BLK$K_GCM,           /* a GCM key      crypto/gcm.c   */
    BLK$K_KRB,           /* a Kerberos key crypto/krb.c   */
    BLK$K_SHA3,          /* a sponge       crypto/sha3.c  */
    BLK$K_MLKEM,         /* ML-KEM work    crypto/mlkem.c */
    BLK$K_MLDSA,         /* ML-DSA work    crypto/mldsa.c */
    BLK$K_SLHDSA,        /* SLH-DSA work   crypto/slhdsa.c */
    BLK$K_LMS,           /* LMS, HSS work  crypto/lms.c   */
    BLK$K_XMSS,          /* XMSS work      crypto/xmss.c  */
    BLK$K_DRBG,          /* a Hash_DRBG    crypto/drbg.c  */
    BLK$K_HEALTH,        /* noise tests    crypto/health.c */
    BLK$K_NOISE,         /* a noise source crypto/noise.c */
    BLK$K_CHACHA,        /* a ChaCha20 key crypto/chacha.c */
    BLK$K_RC4,           /* an RC4 stream  crypto/rc4.c   */
    BLK$K_BN,            /* numbers modulo m crypto/bn.c  */
    BLK$K_RSA,           /* an RSA key     crypto/rsa.c   */
    BLK$K_CRTEST,        /* the self-test  crypto/cr_ctx.c */
    BLK$K_PROGRAM = 256  /* the first id of a program's own types */
};

/* the head of a new block: what it is and how long; mbz zero */
void blk_init(blk_head *h, unsigned int bid, size_t bln);
/* 1 if h is the head of a block of id bid and length bln */
int blk_ok(const blk_head *h, unsigned int bid, size_t bln);
/* The report and the end of the process (see above). where: "file:line:
 * parameter", a constant the macros make; h: the head as it was passed;
 * bid, bln: what it should have held. Does not return. */
DSC_NORETURN void blk_fatal(const struct dsc$descriptor *where, const blk_head *h, unsigned int bid, size_t bln);

/* ---- a program error that is no descriptor and no block -----------------
 * A broken invariant of the code itself - an algorithm id no table knows, an
 * output of the wrong size for what the caller asked, a state that cannot
 * occur if the code is right - is a program error like an invalid
 * descriptor (README, coding standard 15, and the base's README, "Program
 * errors and data errors"): it is not handled, and nothing is returned for a
 * caller to decide on. dsc_bugcheck writes "%DSC-F-BUGCHECK, program error
 * at file:line: why" and the call stack, and stops the process as dsc_fatal
 * does. The name is OpenVMS's: SS$_BUGCHECK is the condition of a check
 * inside the system that found something that cannot be.
 * Data errors - input from a server, a sender or a file that is not what it
 * should be - never come here: they are returned as a status. */
DSC_NORETURN void dsc_bugcheck(const struct dsc$descriptor *where, const struct dsc$descriptor *why);

/* cond true means the code is wrong: PROGRAM_ERROR_IF(n > HASH_MAX, "digest
 * longer than any algorithm's"). why is a string literal. */
#define PROGRAM_ERROR_IF(cond, why)                                                         \
    do {                                                                                    \
        if (cond) {                                                                         \
            static const $DESCRIPTOR(pe__where, __FILE__ ":" DSC__LINE(__LINE__));          \
            static const $DESCRIPTOR(pe__why, why);                                         \
            dsc_bugcheck(&pe__where, &pe__why);                                             \
        }                                                                                   \
    } while (0)

#define BLK__FAIL(b, type)                                                                \
    do {                                                                                  \
        static const $DESCRIPTOR(blk__where, __FILE__ ":" DSC__LINE(__LINE__) ": " #b);   \
        blk_fatal(&blk__where, (b) ? &(b)->blk : (const blk_head *) 0, type##_BID,       \
                  sizeof(type));                                                          \
    } while (0)

/* b: a pointer to a block of the named type - BLK_IN(u, url_t) */
#define BLK_IN(b, type)      do { if (!(b) || !blk_ok(&(b)->blk, type##_BID, sizeof(type))) BLK__FAIL(b, type); } \
                             while (0)
#define BLK_IN_OPT(b, type)  do { if ((b) && !blk_ok(&(b)->blk, type##_BID, sizeof(type))) BLK__FAIL(b, type); } \
                             while (0)

#endif
