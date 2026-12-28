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
 * movc.c - LIB$MOVC3, LIB$MOVC5 and LIB$MOVC5_64, and the copy/fill/compare
 * helpers the rest of VMSRT uses instead of memcpy, memmove, memset and
 * memcmp.
 *
 * LIB$MOVC3    length, source, destination
 * LIB$MOVC5    source-length, source, fill, destination-length, destination
 * LIB$MOVC5_64 source, fill, destination - both 64-bit descriptors
 *
 * They are the RTL forms of the VAX MOVC3/MOVC5 instructions:
 *   - all arguments are passed by reference, lengths are unsigned words
 *     (0..65535), as in the OpenVMS RTL Library (LIB$) manual;
 *   - MOVC5 copies min(source-length, destination-length) bytes and fills
 *     the rest of the destination with the fill byte - any byte the caller
 *     names, a blank as readily as a zero; a source length of 0 makes it a
 *     pure fill, which is how VAX code cleared memory;
 *   - overlap: the result is as if the whole source had been read before
 *     the first destination byte is written. The VAX architecture
 *     guarantees this for MOVC3/MOVC5, so they are memmove, not memcpy.
 *
 * LIB$MOVC5_64 is MOVC5 for data longer than a word can count. Its source
 * and destination are 64-bit descriptors (DSC64$, class S, Z or SD), not
 * an address with a quadword length beside it: the length travels with the
 * address, as for every string in VMSRT, and a caller cannot hand over a
 * length that belongs to another buffer. OpenVMS has no routine of that
 * name - it is a VMSRT extension, named after the routine it extends in
 * the pattern of LIB$GET_VM_64, the one exception to the rule that
 * extensions are called VRT$. MOVC5 has not been a machine instruction
 * since the VAX; Alpha, Itanium and x86 run it as a routine, and so does
 * this one, so taking the lengths from 64-bit descriptors costs nothing
 * but the type.
 *
 * ONE routine does the work: movc_core, the move of LIB$MOVC5_64.
 * LIB$MOVC5_64 checks the descriptors its caller gives and calls it;
 * LIB$MOVC3 and LIB$MOVC5 make 64-bit descriptors of their addresses and
 * lengths and call it, as the helpers vrt$$move and vrt$$fill do.
 * Addresses and lengths are checked in one place, the direction of an
 * overlapping move is decided in one place, and one piece of code moves
 * and fills (move_fill below) - there is no second copy of it that would
 * have to be kept the same. (A descriptor the caller of LIB$MOVC5_64 got
 * wrong is a program error and ends the process; an address LIB$MOVC3 or
 * LIB$MOVC5 was given is an argument, and answered with a status - which
 * is why the check of the descriptors stands apart.) (Before LIB$MOVC5_64
 * existed, a copy longer than 65535 bytes was cut into LIB$MOVC5 pieces,
 * and with overlapping ranges the ORDER of the pieces decided whether the
 * result was right - a rule every caller that cut had to get right.) What
 * it costs: LIB$MOVC3 and LIB$MOVC5 make two descriptors on their stack
 * for every call and movc_core checks them - measured, 3 time-stamp
 * ticks a call as clang compiles it and up to 8 as GCC does (1 to 4
 * nanoseconds), as much as a move of a few bytes takes itself. It is paid
 * for having one routine.
 *
 * How the bytes are moved (move_fill). The routine is C: which way a move
 * runs when source and destination overlap, what is filled, and with
 * what, is decided there in plain sight. For the work itself the x86-64
 * processor has two instructions - REP MOVSB moves a block of bytes, REP
 * STOSB stores one byte into every byte of a block - and it runs both many
 * bytes at a time. They are written as inline assembler (block_move,
 * block_fill): one instruction each, no label and no jump, with what the
 * compiler has to be told about them explained where they stand. A block
 * that is short, lies close to its source, or has to be moved highest byte
 * first is moved by a loop in C instead; the limits, and the measurements
 * behind them, are at MOVC_SHORT and MOVC_NEAR.
 *
 * In a build that cannot use the two instructions the loops do all of it:
 *   - for a processor that is not an x86-64;
 *   - with a compiler that has no GNU inline assembler (cl.exe has no
 *     inline assembler at all for x64; GCC, clang and clang-cl have it);
 *   - with AddressSanitizer, ThreadSanitizer or MemorySanitizer: they see
 *     the memory a C statement reads and writes, not what an assembler
 *     instruction does, and the tests count on them to catch a copy that
 *     runs past its buffer;
 *   - when VRT_MOVC_PORTABLE is defined, to rule the instructions out
 *     when a fault is looked for.
 * vrt$$movc_asm says which of the two a build has.
 *
 * Why VMSRT copies through these routines: VMSRT itself, and programs
 * built on it such as the WOPI server, copy strings with LIB$MOVC5 and
 * data with LIB$MOVC5_64, so the same code - with the same overlap rule -
 * is used everywhere, and the C library's memory functions are not needed
 * at all.
 * The loops of this file - move_fill's, the comparisons and searches
 * further down - are plain C, a byte at a time; the file is compiled with
 * -fno-builtin (and, for GCC, -fno-tree-loop-distribute-patterns) so that
 * the compiler does not turn them back into calls to memmove or memset
 * (both GCC and clang do so for the fill loop without it). "make
 * check-syms" and the CTest check-syms test verify that no object of the
 * library refers to those functions. What a compiler makes of a loop
 * beyond that is its own affair: clang at -O2 moves 16 bytes with one
 * instruction where it has checked, at run time, that the result is the
 * same.
 */
#include "vrt_int.h"

/*
 * Whether this build has the two block instructions (the file comment says
 * when it has not). MOVC_SANITIZED: a sanitizer that follows every access
 * to memory is compiled in - GCC says so with a macro, clang is asked with
 * __has_feature, in an #if of its own because a compiler that does not
 * know __has_feature cannot read a line that calls it. __ILP32__ together
 * with __x86_64__ is the x32 ABI: x86-64 instructions, but addresses and
 * lengths of 32 bits in registers of 64, which the two instructions use in
 * full.
 */
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define MOVC_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define MOVC_SANITIZED 1
#endif
#endif
#if defined(__x86_64__) && !defined(__ILP32__) && (defined(__GNUC__) || defined(__clang__)) && \
    !defined(MOVC_SANITIZED) && !defined(VRT_MOVC_PORTABLE)
#define MOVC_X64 1
#endif

/*
 * When a move or a fill is left to the processor's block instruction, and
 * when a loop takes it a byte at a time. Both limits are about speed
 * alone: either way leaves the same bytes.
 *
 * The figures below are time-stamp ticks for one call of a function that
 * holds the instruction, or the loop as GCC compiles it, and nothing else
 * (the call itself is 1 or 2 of them). They come from the one processor at
 * hand, a Xeon that reports "enhanced REP MOVSB/STOSB", "fast short REP
 * MOV" and "fast short REP STOSB" (CPUID leaf 7: EBX bit 9 and EDX bit 4;
 * its subleaf 1: EAX bit 11). Other processors will give other figures.
 *
 * MOVC_SHORT - fewer bytes than this are moved, or filled, by the loop.
 * A block instruction has to get going before its first byte, and how long
 * that takes is the processor's affair. Here REP MOVSB took 6 ticks for
 * anything from 1 to 128 bytes and REP STOSB 5, where the loop took 3 for
 * 4 bytes, 4 for 8, 6 for 12, 17 for 16 and 21 for 31: on this processor
 * the loop is the better one up to 12 bytes only. But a quick start for
 * short blocks is what the two "fast short" features are, and Intel has
 * built the first of them only since its Ice Lake processors (Optimization
 * Reference Manual, "Fast Short REP MOVSB"). What older processors take
 * for a short block could not be measured - none is at hand. 32 is a guess
 * between the two: the loop keeps the lengths at which a slow start would
 * cost most, and a processor like the one measured gives away up to 15
 * ticks a call between 13 and 31 bytes.
 *
 * MOVC_NEAR - a source and a destination closer together than this, the
 * size of a cache line, are moved by the loop whatever the length. REP
 * MOVSB is quick when the processor can move whole blocks at a time
 * ("fast-string operation", Intel SDM volume 1, 7.3.9.3), and whether it
 * does depends on conditions that Intel leaves to each processor; the
 * distance between source and destination is one of those the manual
 * names. Measured here:
 *   - destination 4 to 63 bytes above the source (the move is then no
 *     longer than that): 48 to 64 ticks for 4 to 31 bytes, where the loop
 *     took 5 to 21; from 64 bytes apart on, 14;
 *   - destination 1 to 63 bytes below the source: 500 ticks for 1024
 *     bytes and 2200 for 4096, where the loop took 420 and 1600 - the
 *     processor then goes a byte at a time itself; from 64 bytes apart
 *     on, 30 and 43.
 * In the second case REP MOVSB was slow from 512 bytes on only; up to 384
 * it took 12 to 30 ticks, where the loop took 20 to 170. The rule gives
 * that away to stay one comparison, and because this is where processors
 * differ: within a cache line of each other, the loop is what all of them
 * run alike.
 */
#define MOVC_SHORT 32
#define MOVC_NEAR  64

/*
* Function: block_move
*
* Description: Moves the n bytes at s to d, the lowest byte first, with the
*              processor's block move: one instruction of x86-64 assembler, REP
*              MOVSB. For source and destination of which move_fill has made
*              sure that this order is right (the destination does not begin
*              inside the source). A build without the instruction (the file
*              comment lists them) has the loop it stands for instead.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       d          unsigned char *  -               IN/OUT
*       s          unsigned char *  const           IN
*       n          size_t           -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the processor's block move, REP MOVSB (x86-64 inline assembler)
*
* Copyright: (C) Bruli, 2026
*
*/
static void block_move(unsigned char *d, const unsigned char *s, size_t n)
{
#ifdef MOVC_X64
    /*
     * REP MOVSB - "repeat: move string, bytes". One instruction that is a
     * whole loop; written out in C it is
     *
     *     while (rcx != 0) { *rdi = *rsi; rdi++; rsi++; rcx--; }
     *
     * The instruction has no operands to write down: it works with three
     * registers of the processor that are fixed by its definition -
     *
     *     RSI   the address of the next byte to read    ("source index")
     *     RDI   the address of the next byte to write   ("destination index")
     *     RCX   the number of bytes still to move       ("count")
     *
     * - and when it is done RCX is 0 and RSI and RDI stand behind the last
     * byte moved. It changes no other register and none of the flags.
     *
     * The processor does not really go a byte at a time. Where it can tell
     * that the result is the same it moves many bytes in one step and
     * sees to their alignment itself ("fast-string operation", Intel SDM
     * volume 1, 7.3.9.3). That is why the instruction for BYTES is the
     * one to use, and not its relatives that move words, longwords or
     * quadwords: the code asks for nothing wider than a byte at any
     * address, and still gets the wide moves.
     *
     * What the three lines behind the instruction tell the compiler, which
     * does not know what an instruction in a string does:
     *
     *   : "+D"(d), "+S"(s), "+c"(n)
     *       Before the instruction, put d into RDI, s into RSI and n into
     *       RCX (the letters D, S and c name these registers). The "+"
     *       says that the instruction also CHANGES them: afterwards they
     *       no longer hold d, s and n, and the compiler must not use them
     *       as if they did.
     *       On Windows RSI and RDI belong to the caller of a function and
     *       have to be handed back unchanged. Because they are named
     *       here, the compiler saves them on entry to the function this
     *       ends up in and restores them on return; on Linux they are free
     *       for any function to use.
     *   :
     *       (empty) Nothing that is only read.
     *   : "memory"
     *       The instruction reads and writes memory the compiler was not
     *       shown: it must have stored every value the move is to see,
     *       and must not count on a byte it read earlier being unchanged.
     *
     * __volatile__: the statement is there for what it does to memory. A
     * compiler that looked only at d, s and n, which nobody reads
     * afterwards, could take it for unused and drop it.
     *
     * The direction flag. REP MOVSB counts its addresses UP only while the
     * processor's direction flag is clear; with the flag set it counts
     * them down. Both calling conventions (System V and Microsoft x64)
     * promise that the flag is clear whenever a function is entered, and
     * nothing in VMSRT sets it - this file never does, see move_fill.
     *
     * A fault. The instruction reads exactly the n bytes at s and writes
     * exactly the n bytes at d, nothing beside them. If one of the two
     * ranges runs into memory that allows no access - the guard page
     * behind a zone's area - the processor stops the instruction there,
     * with RSI, RDI and RCX showing how far it came, and reports the
     * fault at that byte: the process ends as for any other access to
     * such memory, nothing in VMSRT catches it (the guard probes of
     * test/vrt_core_test.c run both instructions into a guard page).
     *
     * The instruction uses no stack. (Assembler that pushed or called
     * here would write over the compiler's own data: on Linux a function
     * may keep some below the stack pointer, in the "red zone".)
     */
    __asm__ __volatile__("rep movsb"
                         : "+D"(d), "+S"(s), "+c"(n)
                         :
                         : "memory");
#else
    size_t i;
    for (i = 0; i != n; i++) d[i] = s[i];
#endif
}

/*
* Function: block_fill
*
* Description: Stores the byte c into the n bytes at d with the processor's
*              block fill: one instruction of x86-64 assembler, REP STOSB. A
*              build without the instruction (the file comment lists them) has
*              the loop it stands for instead.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       d          unsigned char *  -               IN/OUT
*       c          unsigned char    -               IN
*       n          size_t           -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the processor's block fill, REP STOSB (x86-64 inline assembler)
*
* Copyright: (C) Bruli, 2026
*
*/
static void block_fill(unsigned char *d, unsigned char c, size_t n)
{
#ifdef MOVC_X64
    /*
     * REP STOSB - "repeat: store string, bytes". The sister of REP MOVSB
     * (block_move explains what is the same for both: the fixed
     * registers, the processor's wide steps, the direction flag, a fault,
     * the stack). In C it is
     *
     *     while (rcx != 0) { *rdi = al; rdi++; rcx--; }
     *
     * AL is the lowest byte of the register RAX: the byte to store. It is
     * whatever byte the caller of LIB$MOVC5 named as its fill - a blank
     * as readily as a zero - and the instruction stores it as it is.
     *
     *   : "+D"(d), "+c"(n)
     *       d into RDI and n into RCX; the instruction changes both.
     *   : "a"(c)
     *       c into AL ("a" names RAX; of a value one byte wide the
     *       compiler loads its lowest byte, which is all the instruction
     *       looks at). Only read: the register still holds c afterwards.
     *   : "memory"
     *       The instruction writes memory the compiler was not shown.
     */
    __asm__ __volatile__("rep stosb"
                         : "+D"(d), "+c"(n)
                         : "a"(c)
                         : "memory");
#else
    size_t i;
    for (i = 0; i != n; i++) d[i] = c;
#endif
}

/*
* Function: move_fill
*
* Description: The move and the fill of LIB$MOVC5_64, once its arguments are
*              checked: moves the n bytes at s to d as if all of them were read
*              before the first is written (d and s may overlap in either
*              direction), then stores the byte fill into the pad bytes behind
*              them. It decides how - highest byte first when the destination
*              begins inside the source, lowest byte first otherwise; the
*              processor's block instruction (block_move, block_fill) for what
*              is long and far apart, a byte loop for the rest - and is the
*              only place where that is decided.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       d          unsigned char *  -               IN/OUT
*       s          unsigned char *  const           IN
*       n          size_t           -               IN
*       pad        size_t           -               IN
*       fill       unsigned char    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: one routine moves and fills; long blocks by block instruction
*
* Copyright: (C) Bruli, 2026
*
*/
static void move_fill(unsigned char *d, const unsigned char *s, size_t n, size_t pad, unsigned char fill)
{
    /* How far the destination begins above the source, and how far below
     * it. The subtractions are unsigned and wrap around: of the two
     * numbers the one that does not apply is very large. (uintptr_t also
     * avoids comparing pointers into different objects, which C leaves
     * undefined.) */
    uintptr_t above = (uintptr_t) d - (uintptr_t) s;
    uintptr_t below = (uintptr_t) s - (uintptr_t) d;
    size_t i;

    /* The move. Nothing to do without source bytes (a pure fill: s may be
     * NULL then, and is not looked at) or when they are where they belong
     * already. */
    if (n != 0 && above != 0) {
        if (above < n) {
            /* The destination begins inside the source. Moving the lowest
             * byte first would write over source bytes that are still to
             * be read, so the highest byte goes first.
             * A loop, not REP MOVSB run downward with the direction flag
             * set (STD, REP MOVSB, CLD). The direction is one of the
             * conditions for the processor's wide steps: measured, it took
             * 130 ticks to begin a downward move and then went a byte at a
             * time, more slowly than this loop (2500 ticks for 4096 bytes
             * against 1900). And while the flag is set, whatever
             * interrupts the move depends on the system to clear it. */
            for (i = n; i != 0; i--) d[i - 1] = s[i - 1];
        } else if (n >= MOVC_SHORT && above >= MOVC_NEAR && below >= MOVC_NEAR) {
            /* The destination lies below the source, or at or behind its
             * end: the lowest byte first reads every source byte before
             * the move can reach it. Long and far apart: the processor's
             * block move. */
            block_move(d, s, n);
        } else {
            /* the same order, a byte at a time: short, or close together */
            for (i = 0; i != n; i++) d[i] = s[i];
        }
    }

    /* The fill, behind the bytes moved. After the move for a reason: when
     * the destination lies below the source and the two overlap, bytes
     * that are to be filled are source bytes, and now the move has read
     * them. */
    if (pad >= MOVC_SHORT) {
        block_fill(d + n, fill, pad);
    } else {
        for (i = 0; i != pad; i++) d[n + i] = fill;
    }
}

/*
* Function: sdesc64_ok
*
* Description: Is d a 64-bit descriptor LIB$MOVC5_64 may read: both marks (MBO
*              1, MBMO -1) and a class whose memory the caller manages (S, Z,
*              SD)? The marks are checked rather than trusted: memory that was
*              never made a 64-bit descriptor is not read as one, and a 32-bit
*              descriptor passed by mistake is refused - on this port its
*              offset 4 is padding, so it rarely carries the marks (see
*              $IS_DESC64 in descrip.h). Class D is refused as in
*              STR$ANALYZE_SDESC_64: STR$ makes no 64-bit dynamic strings, so
*              there is no zone such a string could be checked against.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-07  Bruli       Claude       New (the descriptors of LIB$MOVC5_64)
*   2026-12-11  Bruli       Claude       One expression, one exit: the marks, and only then the class
*
* Copyright: (C) Bruli, 2026
*
*/
static int sdesc64_ok(const struct dsc64$descriptor *d)
{
    /* the two marks first: without them the structure is no 64-bit
     * descriptor, and its class is not read (&& goes no further) */
    return d->dsc64$w_mbo == 1 && d->dsc64$l_mbmo == -1 &&
           (d->dsc64$b_class == DSC$K_CLASS_S || d->dsc64$b_class == DSC$K_CLASS_Z ||
            d->dsc64$b_class == DSC$K_CLASS_SD);
}

/*
* Function: movc_core
*
* Description: The copy and the fill of LIB$MOVC5_64 for descriptors that are
*              64-bit descriptors of class S, Z or SD (the callers saw to
*              that): copies min(source length, destination length) bytes of
*              the source to the destination, as if the whole source were read
*              before the first byte is written (overlap in either direction),
*              and fills the rest of the destination with the byte fill. A null
*              address with a length, or a range that runs past the end of the
*              address space, returns SS$_ACCVIO (OpenVMS would take that
*              access violation); a destination longer than the address space
*              can hold (a 32-bit build) returns LIB$_INVARG. Nothing is
*              written when a status other than SS$_NORMAL is returned.
*
*              LIB$MOVC3, LIB$MOVC5 and the helpers below call this core with
*              descriptors they made of an address and a length: what is wrong
*              with those is an argument the caller gave, answered with a
*              status as before. LIB$MOVC5_64 checks the descriptors its caller
*              gave first - what is wrong with them ends the process.
*
* Parameters:
*
*       Parameter    Datatype            const/volatile  Input/Output/Both
*       source       dsc64$descriptor *  const           IN
*       fill         char *              const           IN
*       destination  dsc64$descriptor *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-07  Bruli       Claude       New (MOVC5 for data longer than a word)
*   2026-12-11  Bruli       Claude       Moves and fills through move_fill; leaves early for errors only
*   2026-12-11  Bruli       Claude       The core of LIB$MOVC5_64, apart from its check of the caller's descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int movc_core(const struct dsc64$descriptor *source, const char *fill,
                              const struct dsc64$descriptor *destination)
{
    const unsigned char *s;
    unsigned char *d;
    uint64_t sl, dl, n;
    uintptr_t du, su;
    /* the destination descriptor is const: its bytes are written, not the
     * descriptor itself, as with MOVC5's destination address */
    sl = source->dsc64$q_length;
    s = (const unsigned char *) source->dsc64$pq_pointer;
    dl = destination->dsc64$q_length;
    d = (unsigned char *) destination->dsc64$pq_pointer;
    n = sl < dl ? sl : dl;
    /* a destination of length 0 is complete as it is: no address is looked
     * at, a null one is as good as any */
    if (dl != 0) {
        if (!d || (sl && !s)) return SS$_ACCVIO;
#if SIZE_MAX < UINT64_MAX
        /* a 32-bit build: no block can be this long. Only the destination
         * length is checked - the source is read for n <= destination
         * length bytes, so a longer source is merely cut, as MOVC5 cuts it */
        if (dl > (uint64_t) SIZE_MAX) return LIB$_INVARG;
#endif
        /* Neither range may run past the end of the address space. With a
         * length from a damaged descriptor the copy would otherwise wrap
         * around to address 0 and write over whatever lies there; checked
         * before anything is written, so a refusal leaves memory as it was.
         * (dl - 1 and n - 1: a range of length k at address a ends at
         * a + k - 1, which must not exceed UINTPTR_MAX.) move_fill counts
         * on this as well: it tells a destination that begins inside the
         * source by comparing a difference of addresses with n, which is
         * only right for ranges that do not wrap. */
        du = (uintptr_t) d;
        su = (uintptr_t) s;
        if (dl - 1 > (uint64_t) (UINTPTR_MAX - du)) return SS$_ACCVIO;
        if (n && n - 1 > (uint64_t) (UINTPTR_MAX - su)) return SS$_ACCVIO;
        /* the n bytes that are copied, then the dl - n bytes that are
         * filled with the caller's fill byte - in that order, which
         * move_fill keeps for overlapping ranges */
        move_fill(d, s, (size_t) n, (size_t) (dl - n), (unsigned char) *fill);
    }
    return SS$_NORMAL;
}

/*
* Function: desc64_check
*
* Description: Whether d, given to LIB$MOVC5_64, is a 64-bit descriptor of a
*              string of bytes: the two marks (MBO 1, MBMO -1), class S, Z or
*              SD, no length without a pointer, no range past the end of the
*              address space. What is not is a program error and ends the
*              process (vrt$$fatal) - the data type is not looked at: the
*              routine moves bytes, of any type.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*
* Side effects: Through vrt$$fatal: changes g_fatal_entered; writes files,
*               pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a descriptor LIB$MOVC5_64 does not take ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
static void desc64_check(const struct dsc64$descriptor *d)
{
    static const char k_rtn[] = "LIB$MOVC5_64";
    uint64_t len = d->dsc64$q_length;
    if (!sdesc64_ok(d))
        vrt$$fatal(k_rtn, LIB$_INVSTRDES, "no 64-bit string descriptor: the marks MBO 1 and MBMO -1, class S, Z or SD",
                   d, 64);
    if (len && !d->dsc64$pq_pointer) vrt$$fatal(k_rtn, SS$_ACCVIO, "a length without a pointer", d, 64);
    if (len && len - 1 > (uint64_t) (UINTPTR_MAX - (uintptr_t) d->dsc64$pq_pointer))
        vrt$$fatal(k_rtn, SS$_ACCVIO, "a string that would reach past the end of the address space", d, 64);
}

/*
* Function: lib$movc5_64
*
* Description: LIB$MOVC5_64 source, fill, destination: LIB$MOVC5 for data of
*              any length, source and destination given as 64-bit descriptors
*              (their lengths are quadwords). Copies min(source length,
*              destination length) bytes of the source to the destination, as
*              if the whole source were read before the first byte is written
*              (overlap in either direction), and fills the rest of the
*              destination with the byte fill (0 zeroes it). A source of length
*              0 is a pure fill. A missing argument returns LIB$_WRONUMARG, as
*              the LIB$ routines of OpenVMS do. A descriptor that is there but
*              is no 64-bit descriptor of class S, Z or SD, has a length
*              without a pointer or reaches past the end of the address space
*              is a program error: it ends the process (desc64_check,
*              vrt$$fatal). A destination longer than the address space can
*              hold (a 32-bit build) returns LIB$_INVARG, and nothing is
*              written. Every copy and fill of VMSRT ends in movc_core, which
*              alone calls move_fill.
*
* Parameters:
*
*       Parameter    Datatype            const/volatile  Input/Output/Both
*       source       dsc64$descriptor *  const           IN
*       fill         char *              const           IN
*       destination  dsc64$descriptor *  const           IN
*
* Side effects: Through desc64_check: changes g_fatal_entered; writes files,
*               pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-07  Bruli       Claude       New (MOVC5 for data longer than a word)
*   2026-12-11  Bruli       Claude       Moves and fills through move_fill; leaves early for errors only
*   2026-12-11  Bruli       Claude       A descriptor it does not take ends the process; the move is movc_core
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$movc5_64(const struct dsc64$descriptor *source, const char *fill,
                          const struct dsc64$descriptor *destination)
{
    if (!source || !fill || !destination) return LIB$_WRONUMARG;
    desc64_check(source);
    desc64_check(destination);
    return movc_core(source, fill, destination);
}

/*
* Function: view64
*
* Description: Makes v a class S 64-bit descriptor of the n bytes at p, field
*              by field: an initialiser of the whole structure may be compiled
*              into a call of memset or memcpy without optimisation, a C
*              library function this file must not refer to.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  -               OUT
*       p          void *              const           IN
*       n          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-07  Bruli       Claude       New (the descriptors of vrt$$move and vrt$$fill)
*
* Copyright: (C) Bruli, 2026
*
*/
static void view64(struct dsc64$descriptor *v, const void *p, uint64_t n)
{
    v->dsc64$w_mbo = 1;
    v->dsc64$b_dtype = DSC$K_DTYPE_T;
    v->dsc64$b_class = DSC$K_CLASS_S;
    v->dsc64$l_mbmo = -1;
    v->dsc64$q_length = n;
    /* descriptors carry a non-const pointer; a source is never written */
    v->dsc64$pq_pointer = (char *) p;
}

/*
* Function: lib$movc5
*
* Description: LIB$MOVC5: copies min(srclen, dstlen) bytes of src to dst and
*              fills the rest of dst with the byte fill; lengths are unsigned
*              words, all arguments by reference, overlapping source and
*              destination copied correctly. It has no code of its own for
*              that: it describes source and destination with 64-bit
*              descriptors and calls movc_core, the copy and fill of
*              LIB$MOVC5_64 - not LIB$MOVC5_64 itself, whose check of a
*              caller's descriptors has nothing to find in two this routine has
*              just made. A missing length or fill returns LIB$_WRONUMARG here;
*              the rest is movc_core's answer - SS$_NORMAL also for a
*              destination length of 0, SS$_ACCVIO for a NULL address with a
*              length.
*
* Parameters:
*
*       Parameter           Datatype          const/volatile  Input/Output/Both
*       source_length       unsigned short *  const           IN
*       source              void *            const           IN
*       fill                char *            const           IN
*       destination_length  unsigned short *  const           IN
*       destination         void *            -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Calls LIB$MOVC5_64 instead of copying and filling itself
*   2026-12-11  Bruli       Claude       Calls movc_core: the descriptors it made itself need no check as a caller's
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$movc5(const unsigned short *source_length, const void *source,
                       const char *fill, const unsigned short *destination_length,
                       void *destination)
{
    struct dsc64$descriptor s, d;
    if (!source_length || !fill || !destination_length) return LIB$_WRONUMARG;
    /* a word length is a quadword length: nothing is cut or checked here */
    view64(&s, source, *source_length);
    view64(&d, destination, *destination_length);
    return movc_core(&s, fill, &d);
}

/*
* Function: lib$movc3
*
* Description: LIB$MOVC3: copies length bytes of source to destination; the
*              length is an unsigned word, all arguments by reference,
*              overlapping source and destination copied correctly. MOVC3 is
*              MOVC5 with a destination as long as the source, so that nothing
*              is filled: the routine describes both with 64-bit descriptors of
*              that one length and calls movc_core, the copy and fill of
*              LIB$MOVC5_64 (as LIB$MOVC5 does, and for the same reason). A
*              missing length returns LIB$_WRONUMARG here; the rest is
*              movc_core's answer - SS$_NORMAL also for a length of 0,
*              SS$_ACCVIO for a NULL address with a length.
*
* Parameters:
*
*       Parameter    Datatype          const/volatile  Input/Output/Both
*       length       unsigned short *  const           IN
*       source       void *            const           IN
*       destination  void *            -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Calls LIB$MOVC5_64 instead of copying itself
*   2026-12-11  Bruli       Claude       Calls movc_core: the descriptors it made itself need no check as a caller's
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$movc3(const unsigned short *length, const void *source,
                       void *destination)
{
    /* movc_core wants a fill byte; with equal lengths it never uses it */
    static const char nofill = 0;
    struct dsc64$descriptor s, d;
    if (!length) return LIB$_WRONUMARG;
    view64(&s, source, *length);
    view64(&d, destination, *length);
    return movc_core(&s, &nofill, &d);
}

/* ---- internal helpers for lengths of any size ---------------------- */
/*
 * Zone blocks and arrays can be larger than 65535 bytes. The helpers below
 * used to split such work into word-sized LIB$MOVC5 calls and order the
 * pieces themselves; now each describes its memory with 64-bit descriptors
 * and makes one movc_core call, which keeps the overlap rule in
 * move_fill() alone. The status is not looked at: the callers move within
 * blocks they own, and the only refusals - a null address, a range past
 * the end of the address space - write nothing, which is what these
 * helpers did with them before as well.
 */

/*
* Function: vrt$$move
*
* Description: Copies n bytes from s to d, correctly also when the two overlap
*              - what VMSRT uses instead of memmove and memcpy.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       dst        void *    -               IN/OUT
*       src        void *    const           IN
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-07  Bruli       Claude       One LIB$MOVC5_64 call with 64-bit descriptors, not 65535-byte pieces
*   2026-12-11  Bruli       Claude       Nothing to move is a branch, not an early return
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$move(void *dst, const void *src, size_t n)
{
    static const char nofill = 0;
    struct dsc64$descriptor s, d;
    /* no bytes, or a block onto itself: there is nothing to move */
    if (n != 0 && (uintptr_t) dst != (uintptr_t) src) {
        /* source and destination of the same length: a plain copy, nothing
         * filled */
        view64(&s, src, (uint64_t) n);
        view64(&d, dst, (uint64_t) n);
        (void) movc_core(&s, &nofill, &d);
    }
}

/*
* Function: vrt$$fill
*
* Description: Stores the byte c into the n bytes at d - what VMSRT uses
*              instead of memset.
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       dst        void *         -               IN/OUT
*       c          unsigned char  -               IN
*       n          size_t         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-07  Bruli       Claude       One LIB$MOVC5_64 call with 64-bit descriptors, not 65535-byte pieces
*   2026-12-11  Bruli       Claude       Nothing to fill is a branch, not an early return
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$fill(void *dst, unsigned char c, size_t n)
{
    struct dsc64$descriptor none, d;
    const char f = (char) c;
    if (n != 0) {
        /* a source of length 0: MOVC5's pure fill, as VAX code cleared
         * memory */
        view64(&none, NULL, 0);
        view64(&d, dst, (uint64_t) n);
        (void) movc_core(&none, &f, &d);
    }
}

/*
* Function: vrt$$movc_asm
*
* Description: 1 if this build moves and fills long blocks with the processor's
*              block instructions (block_move and block_fill are x86-64
*              assembler), 0 if with C loops alone (another processor, a
*              compiler without GNU inline assembler, a build with a sanitizer,
*              VRT_MOVC_PORTABLE). For the tests: both leave the same bytes, so
*              a test cannot see which of the two it has tested unless it is
*              told.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New (block instructions or C loops: which a build has)
*   2026-12-11  Bruli       Claude       One return, whichever way the file was compiled
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$movc_asm(void)
{
#ifdef MOVC_X64
    int block_instructions = 1;
#else
    int block_instructions = 0;
#endif
    return block_instructions;
}

/*
* Function: vrt$$bcmp
*
* Description: memcmp semantics: <0, 0, >0 by the first differing byte,
*              unsigned
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          void *    const           IN
*       b          void *    const           IN
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The loop ends by its condition; one result, one exit
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$bcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = (const unsigned char *) a, *q = (const unsigned char *) b;
    size_t i = 0;
    int order = 0;
    /* to the first byte that differs: it decides. None: the blocks are
     * equal. */
    while (i < n && p[i] == q[i]) i++;
    if (i < n) order = p[i] < q[i] ? -1 : 1;
    return order;
}

/*
* Function: vrt$$bfind
*
* Description: memchr semantics: first byte equal to (unsigned char) c, or NULL
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       s          void *    const           IN
*       c          int       -               IN
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The loop ends by its condition; one exit
*
* Copyright: (C) Bruli, 2026
*
*/
const void *vrt$$bfind(const void *s, int c, size_t n)
{
    const unsigned char *p = (const unsigned char *) s;
    size_t i = 0;
    /* to the first byte that is c, or to the end */
    while (i < n && p[i] != (unsigned char) c) i++;
    return i < n ? p + i : NULL;
}

/*
* Function: vrt$$strlen
*
* Description: The length of the NUL-terminated string s - what VMSRT uses
*              instead of strlen, for the few C strings it is given
*              (environment variables, names).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       s          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
size_t vrt$$strlen(const char *s)
{
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

/*
* Function: vrt$$streq
*
* Description: 1 if the NUL-terminated strings a and b are equal, else 0 - what
*              VMSRT uses instead of strcmp(a, b) == 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          char *    const           IN
*       b          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$streq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/*
* Function: vrt$$contains
*
* Description: does s contain w anywhere (substring test, as strstr() was used
*              for the VRT_VM_CHECK=full,abort style option lists)
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       s          char *    const           IN
*       w          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The loop ends by its condition; one result, one exit
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$contains(const char *s, const char *w)
{
    size_t n = vrt$$strlen(w), m = vrt$$strlen(s), i = 0;
    int found = 0;
    /* at every place where w still fits, until it is found there - the
     * empty string at the first one, where nothing can differ */
    while (!found && i + n <= m) {
        found = vrt$$bcmp(s + i, w, n) == 0;
        i++;
    }
    return found;
}

VRT$UPPER(lib$movc3, LIB$MOVC3);
VRT$UPPER(lib$movc5, LIB$MOVC5);
VRT$UPPER(lib$movc5_64, LIB$MOVC5_64);
