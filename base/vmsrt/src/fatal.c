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
 * fatal.c - the report of a program error, and the end of the process
 *
 * A source of its own, not a part of vm_zone.c: every routine that finds a
 * program error (movc.c's LIB$MOVC5_64, str.c, descrip.c, enq.c) calls
 * vrt$$fatal, and a program that links one of them must not have to link
 * the zone allocator for it. The setup wizard links movc.c alone, for
 * LIB$MOVC5_64 (installer/wrapper/wopisetup.c, zero_out); with the report
 * in vm_zone.c it did not link at all. This source needs nothing of
 * VMSRT's other sources but the byte moves of movc.c - the report is built
 * in fixed buffers and allocates nothing (below) - and nothing of the
 * system but a write to the standard error stream, the call stack (Linux)
 * and the way the process ends.
 *
 * The lines of text. A message is put together here, byte by byte, in a
 * line of fixed size (vrt$$line: its text, its numbers in decimal or
 * hexadecimal), and handed to the system as it stands (write; WriteFile on
 * Windows). No routine of the C library formats, parses or buffers
 * anything for VMSRT's core. Up to the server's 1.0.1900 the line went out
 * through fprintf, and vm_zone.c formatted its own messages with snprintf
 * and vsnprintf - string routines of exactly the kind this library exists
 * to replace, with the C library's stream, its lock and its buffer between
 * VMSRT and the system. vm_zone.c builds its lines with the routines
 * below as well, and since the server's 1.0.1920 so do the cluster's
 * sources - the names of resources (enq.c), the farm's configuration, its
 * listing and its messages (farm.c, farm_lock.c) - so there is one place
 * where a number becomes text. Every call into the system that is left
 * stands on a list with its reason: calls.txt and calls-cluster.txt, which
 * "make check-syms" holds every object to on Linux, and the server's
 * test/os_calls.txt for the Windows programs.
 */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE        /* dladdr (dlfcn.h): the names in the call stack of a report */
#endif
#include "vrt_int.h"

#include <stdlib.h>         /* abort */

#ifndef _WIN32
#include <errno.h>
#include <unistd.h>         /* write */
#include <dlfcn.h>
#include <unwind.h>
#endif

/* ---- program errors: the report, and the end of the process ---------- */

/*
 * A descriptor that is not what a routine takes, a required argument that
 * is missing: errors of the PROGRAM, not of the data it works on
 * (vrt$routines.h, "program errors"). They are not answered with a status;
 * vrt$$fatal reports them and ends the process where they are found, so
 * that the call stack and a dump point at the code to be fixed.
 *
 * The report is built in place, in fixed buffers: it allocates nothing. A
 * report that asked a zone for memory would ask STR$'s zone - and a
 * damaged string of that zone may be the very error being reported.
 */
static vrt$fatal_handler g_fatal_handler;    /* the program's report; NULL: the one below */
static int               g_fatal_entered;    /* a second error during a report ends at once */

/* one line of the report: vrt$$line (vrt_int.h, "a line of text") */

/* the forms a number has in a line (line_digits) */
enum { DIGITS_DEC, DIGITS_HEX_UPPER, DIGITS_HEX_LOWER };

/*
* Function: vrt$$line_text
*
* Description: Appends the text t (terminated by a NUL) to the line l, as much
*              of it as still fits; the rest of a line that is too long is cut.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       l          vrt$$line *  -               IN/OUT
*       t          char *       const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a line of the report of a program error
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: no longer static (was fl_text): vm_zone.c builds its lines with it
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$line_text(vrt$$line *l, const char *t)
{
    vrt$$line_bytes(l, t, vrt$$strlen(t));
}

/*
* Function: vrt$$line_bytes
*
* Description: Appends the n bytes at t to the line l, as many of them as still
*              fit; the rest of a line that is too long is cut. For a text that
*              has a length and no NUL at its end - a descriptor's, a message
*              that was queued.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       l          vrt$$line *  -               IN/OUT
*       t          char *       const           IN
*       n          size_t       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       New: the body of vrt$$line_text, for a text with a length (farm_lock.c)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$line_bytes(vrt$$line *l, const char *t, size_t n)
{
    size_t k = n, room = sizeof l->b - l->n;
    if (k > room) k = room;
    vrt$$move(l->b + l->n, t, k);
    l->n += k;
}

/*
* Function: line_digits
*
* Description: Appends the digits of v to the line l in the form form - decimal
*              (DIGITS_DEC), hexadecimal in upper case (DIGITS_HEX_UPPER) or in
*              lower case (DIGITS_HEX_LOWER) - and at least min of them (zeros
*              in front). The digits are formed here: VMSRT uses no formatting
*              routine of the C library. Only these forms exist, chosen by name
*              and not by a number, so that no caller can ask for a base the
*              digit tables do not have; a form that is none of them is written
*              in decimal.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       l          vrt$$line *   -               IN/OUT
*       v          uint64_t      -               IN
*       form       int           -               IN
*       min        unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a number in a line of the report (as fl_num)
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: the digits apart from the 0x, with a least number of them
*   2026-12-28  Bruli       Claude       A third form, hexadecimal in lower case: the names of resources (enq.c)
*
* Copyright: (C) Bruli, 2026
*
*/
static void line_digits(vrt$$line *l, uint64_t v, int form, unsigned int min)
{
    /* 64 bits are at most 20 decimal digits; min is held to what d takes */
    char d[24];
    size_t k = sizeof d;
    unsigned int base = (form == DIGITS_HEX_UPPER || form == DIGITS_HEX_LOWER) ? 16 : 10;
    const char *digit = form == DIGITS_HEX_LOWER ? "0123456789abcdef" : "0123456789ABCDEF";
    if (min > sizeof d) min = sizeof d;
    /* Zeros first, with VMSRT's own fill: the digits are written over them
     * from the right, and the zeros a least number of digits needs in
     * front are then there already. (A loop that stored '0' byte by byte
     * was what this stood as for an hour: clang turned it into a call of
     * memset, and the check of the linked module said so.) */
    vrt$$fill(d, '0', sizeof d);
    /* the digits from the right end of d, the last one first - at least
     * one, so 0 is written as 0 */
    do {
        d[--k] = digit[v % base];
        v /= base;
    } while (v != 0);
    if (sizeof d - k < min) k = sizeof d - min;
    /* into the line, as many as still fit */
    while (k < sizeof d && l->n < sizeof l->b) l->b[l->n++] = d[k++];
}

/*
* Function: vrt$$line_num
*
* Description: Appends v to the line l: in decimal for base 10, otherwise as 0x
*              and hexadecimal digits (no leading zeros).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       l          vrt$$line *   -               IN/OUT
*       v          uint64_t      -               IN
*       base       unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a number in a line of the report
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: no longer static (was fl_num); the digits in line_digits
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$line_num(vrt$$line *l, uint64_t v, unsigned int base)
{
    if (base != 10) vrt$$line_text(l, "0x");
    line_digits(l, v, base != 10 ? DIGITS_HEX_UPPER : DIGITS_DEC, 1);
}

/*
* Function: vrt$$line_hex
*
* Description: Appends v to the line l in hexadecimal digits alone, at least
*              digits of them: the form OpenVMS writes after %X (flags %X0F).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       l          vrt$$line *   -               IN/OUT
*       v          uint64_t      -               IN
*       digits     unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: new, for the flags of LIB$SHOW_VM_ZONE (was %02X of vsnprintf)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$line_hex(vrt$$line *l, uint64_t v, unsigned int digits)
{
    line_digits(l, v, DIGITS_HEX_UPPER, digits);
}

/*
* Function: vrt$$line_hex_lower
*
* Description: Appends v to the line l in hexadecimal digits alone, in lower
*              case, at least digits of them: what printf wrote for %x (digits
*              1) and for %016llx (digits 16).
*
*              The names of resources are written so (enq.c): the group, the
*              resource domain and the hash of a parent's name in a name the
*              lock manager is given. The processes of a lock space - and of a
*              farm, where the name goes to the other nodes - know a resource
*              by that name, so it has to stay what printf made of it, letter
*              for letter. vrt$$line_hex is no substitute: its digits are upper
*              case.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       l          vrt$$line *   -               IN/OUT
*       v          uint64_t      -               IN
*       digits     unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       New: the names of resources, which snprintf formed (%x, %016llx)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$line_hex_lower(vrt$$line *l, uint64_t v, unsigned int digits)
{
    line_digits(l, v, DIGITS_HEX_LOWER, digits);
}

/*
* Function: vrt$$line_pad
*
* Description: Appends blanks to the line l until it is width bytes longer than
*              it was at from - the length the line had before a field was
*              written: the field stands left-aligned in a column of that
*              width, as printf's %-15s puts it. A field that is wider than its
*              column is not cut and gets no blank; blanks that do not fit the
*              line are left out, like every other byte.
*
*              The blanks are stored with VMSRT's own fill, not in a loop: a
*              compiler turns such a loop into a call of memset.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       l          vrt$$line *  -               IN/OUT
*       from       size_t       -               IN
*       width      size_t       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       New: the columns of VRT$FARM_SHOW, which snprintf made (%-15s)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$line_pad(vrt$$line *l, size_t from, size_t width)
{
    /* what the field took of its column; a from behind the line's end is a
     * column that starts there */
    size_t used = l->n > from ? l->n - from : 0;
    size_t k = used < width ? width - used : 0, room = sizeof l->b - l->n;
    if (k > room) k = room;
    vrt$$fill(l->b + l->n, ' ', k);
    l->n += k;
}

/*
* Function: vrt$$line_put
*
* Description: The line l as a string into out (cap bytes): its bytes and a NUL
*              behind them. 1 if it fits. 0 if it does not: out is then the
*              empty string, where it has room for one - a text is put whole or
*              not at all, never cut, because who reads it cannot tell a cut
*              text from a whole one.
*
*              For a text that is longer than a line and is put together from
*              lines in the caller's buffer: the farm's configuration and its
*              listing (farm.c).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       l          vrt$$line *  const           IN
*       out        char *       -               IN/OUT
*       cap        size_t       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       New: a text of several lines in a caller's buffer, which snprintf wrote
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$line_put(const vrt$$line *l, char *out, size_t cap)
{
    size_t n = l->n < sizeof l->b ? l->n : sizeof l->b;
    int fits = n < cap;
    if (!fits) n = 0;
    if (cap > 0) {
        vrt$$move(out, l->b, n);
        out[n] = '\0';
    }
    return fits;
}

/*
* Function: fl_condition
*
* Description: Appends the condition c to the line l in the form of an OpenVMS
*              message: facility, severity F (the process ends), name and text
*              - "%STR-F-ILLSTRCLA, illegal string class". The table holds the
*              conditions VMSRT ends a process with; another is written with
*              its value.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       l          vrt$$line *   -               IN/OUT
*       c          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the first words of the report, as OpenVMS writes a message
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*
* Copyright: (C) Bruli, 2026
*
*/
static void fl_condition(vrt$$line *l, unsigned int c)
{
    static const struct {
        unsigned int cond;
        const char  *text;
    } k_known[] = {
        { STR$_ILLSTRCLA,  "%STR-F-ILLSTRCLA, illegal string class" },
        { STR$_WRONUMARG,  "%STR-F-WRONUMARG, wrong number of arguments" },
        { LIB$_INVSTRDES,  "%LIB-F-INVSTRDES, invalid string descriptor" },
        { LIB$_BADBLOADR,  "%LIB-F-BADBLOADR, bad block address" },
        { LIB$_BADBLOSIZ,  "%LIB-F-BADBLOSIZ, bad block size" },
        { LIB$_BADTAGVAL,  "%LIB-F-BADTAGVAL, bad tag value" },
        { SS$_ACCVIO,      "%SYSTEM-F-ACCVIO, access violation" },
        { SS$_BADPARAM,    "%SYSTEM-F-BADPARAM, bad parameter value" },
        { SS$_UNSUPPORTED, "%SYSTEM-F-UNSUPPORTED, unsupported operation or function" },
    };
    size_t i = 0, n = sizeof k_known / sizeof k_known[0];
    while (i < n && k_known[i].cond != c) i++;
    if (i < n) {
        vrt$$line_text(l, k_known[i].text);
    } else {
        vrt$$line_text(l, "%VRT-F-FATAL, condition ");
        vrt$$line_num(l, c, 16);
    }
}

/*
* Function: vrt$$line_write
*
* Description: Writes the line l and a line end to the stream fd - 1: the
*              standard output, 2: the standard error stream - with the system
*              call, in one piece, so that lines of two threads or processes do
*              not run into each other. Nothing between the line and the
*              system: no stream of the C library, whose buffer comes from its
*              heap and whose lock the thread that is being reported on may
*              hold.
*
*              Linux: write, to the file descriptor fd, whichever it is; the
*              line end is LF. Windows: WriteFile, to the standard handle of
*              that number (GetStdHandle); the line end is CR LF, as the C
*              runtime's text streams wrote it. A process without that stream
*              - a service has none - writes nothing, and any other number is
*              no stream on Windows.
*
*              A write the system interrupted is taken up again; one it refuses
*              ends the attempt - there is nobody to report that to. The number
*              of attempts is bounded, so that a stream that takes nothing
*              cannot hold the end of the process up.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       l          vrt$$line *  const           IN
*       fd         int          -               IN
*
* Side effects: Writes files, pipes or devices (WriteFile, write).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a line of the default report
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: the system's write, not fprintf (was fl_out)
*   2026-12-28  Bruli       Claude       Windows: WriteFile to the standard handle, the line end CR LF
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$line_write(const vrt$$line *l, int fd)
{
    char out[sizeof l->b + 2];
    size_t n = l->n < sizeof l->b ? l->n : sizeof l->b, done = 0;
    int left = 16;
    vrt$$move(out, l->b, n);
#ifdef _WIN32
    {
        HANDLE h = NULL;
        if (fd == 1) h = GetStdHandle(STD_OUTPUT_HANDLE);
        if (fd == 2) h = GetStdHandle(STD_ERROR_HANDLE);
        out[n++] = '\r';
        out[n++] = '\n';
        /* no such stream: nothing to write to, and nothing is written */
        if (h == NULL || h == INVALID_HANDLE_VALUE) left = 0;
        while (done < n && left-- > 0) {
            DWORD w = 0;
            if (WriteFile(h, out + done, (DWORD) (n - done), &w, NULL) && w > 0) done += (size_t) w;
            else left = 0;
        }
    }
#else
    out[n++] = '\n';
    while (done < n && left-- > 0) {
        ssize_t w = write(fd, out + done, n - done);
        if (w > 0) done += (size_t) w;
        else if (w < 0 && errno != EINTR) left = 0;
    }
#endif
}

/*
* Function: report_fields
*
* Description: The fields of the descriptor d, of the form bits (32 or 64), in
*              a line of the default report - as they are, whatever they hold.
*              With bits 0 there is no descriptor to show (a missing argument),
*              and no line.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       d          void *    const           IN
*       bits       int       -               IN
*
* Side effects: Through vrt$$line_write: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the descriptor in the report of a program error
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*
* Copyright: (C) Bruli, 2026
*
*/
static void report_fields(const void *d, int bits)
{
    vrt$$line l;
    l.n = 0;
    if (bits != 0 && !d) {
        vrt$$line_text(&l, "-VRT-I-FIELDS, no descriptor: the pointer to it is NULL");
    } else if (bits == 64) {
        const struct dsc64$descriptor *q = (const struct dsc64$descriptor *) d;
        vrt$$line_text(&l, "-VRT-I-FIELDS, a 64-bit descriptor: mbo ");
        vrt$$line_num(&l, q->dsc64$w_mbo, 10);
        vrt$$line_text(&l, ", mbmo ");
        vrt$$line_num(&l, (uint32_t) q->dsc64$l_mbmo, 16);
        vrt$$line_text(&l, ", length ");
        vrt$$line_num(&l, q->dsc64$q_length, 10);
        vrt$$line_text(&l, ", dtype ");
        vrt$$line_num(&l, q->dsc64$b_dtype, 10);
        vrt$$line_text(&l, ", class ");
        vrt$$line_num(&l, q->dsc64$b_class, 10);
        vrt$$line_text(&l, ", pointer ");
        vrt$$line_num(&l, (uint64_t) (uintptr_t) q->dsc64$pq_pointer, 16);
    } else if (bits != 0) {
        const struct dsc$descriptor *s = (const struct dsc$descriptor *) d;
        vrt$$line_text(&l, "-VRT-I-FIELDS, length ");
        vrt$$line_num(&l, s->dsc$w_length, 10);
        vrt$$line_text(&l, ", dtype ");
        vrt$$line_num(&l, s->dsc$b_dtype, 10);
        vrt$$line_text(&l, ", class ");
        vrt$$line_num(&l, s->dsc$b_class, 10);
        vrt$$line_text(&l, ", pointer ");
        vrt$$line_num(&l, (uint64_t) (uintptr_t) s->dsc$a_pointer, 16);
    }
    if (l.n) vrt$$line_write(&l, 2);
}

#ifndef _WIN32
/* the return addresses of the call stack, innermost first */
typedef struct {
    void        *ip[48];
    unsigned int n;
} stack_ips;

/*
* Function: stack_one
*
* Description: Called by _Unwind_Backtrace for each frame of the call stack:
*              keeps its return address in the stack_ips at arg, and ends the
*              walk when there is no room for more.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       ctx        _Unwind_Context *  -               IN/OUT
*       arg        void *             -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the call stack of the report of a program error
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*
* Copyright: (C) Bruli, 2026
*
*/
static _Unwind_Reason_Code stack_one(struct _Unwind_Context *ctx, void *arg)
{
    stack_ips *s = (stack_ips *) arg;
    _Unwind_Reason_Code r = _URC_END_OF_STACK;
    if (s->n < sizeof s->ip / sizeof s->ip[0]) {
        s->ip[s->n++] = (void *) _Unwind_GetIP(ctx);
        r = _URC_NO_REASON;
    }
    return r;
}
#endif

/*
* Function: report_stack
*
* Description: The call stack, in lines of the default report: Linux each frame
*              with its address, the module and the offset in it, and the
*              symbol where there is one (an exported function; a static one
*              shows as module and offset, which addr2line turns into file and
*              line). Windows has the stack in the crash dump Windows Error
*              Reporting writes, and the line says so.
*
* Parameters:
*
*       None
*
* Side effects: Through vrt$$line_write: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the call stack of the report of a program error
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*
* Copyright: (C) Bruli, 2026
*
*/
static void report_stack(void)
{
#ifdef _WIN32
    vrt$$line l;
    l.n = 0;
    vrt$$line_text(&l, "-VRT-I-STACK, the call stack is in the crash dump of Windows Error Reporting");
    vrt$$line_write(&l, 2);
#else
    stack_ips s;
    unsigned int i;
    s.n = 0;
    _Unwind_Backtrace(stack_one, &s);
    for (i = 0; i < s.n; i++) {
        vrt$$line l;
        Dl_info di;
        uint64_t ip = (uint64_t) (uintptr_t) s.ip[i];
        l.n = 0;
        vrt$$line_text(&l, "-VRT-I-FRAME, #");
        vrt$$line_num(&l, i, 10);
        vrt$$line_text(&l, " ");
        vrt$$line_num(&l, ip, 16);
        if (dladdr(s.ip[i], &di) && di.dli_fname) {
            /* the module by its name without the directories */
            const char *f = di.dli_fname, *base = f;
            while (*f) {
                if (*f == '/') base = f + 1;
                f++;
            }
            vrt$$line_text(&l, " ");
            vrt$$line_text(&l, base);
            vrt$$line_text(&l, "+");
            vrt$$line_num(&l, ip - (uint64_t) (uintptr_t) di.dli_fbase, 16);
            if (di.dli_sname && di.dli_saddr) {
                vrt$$line_text(&l, " (");
                vrt$$line_text(&l, di.dli_sname);
                vrt$$line_text(&l, "+");
                vrt$$line_num(&l, ip - (uint64_t) (uintptr_t) di.dli_saddr, 16);
                vrt$$line_text(&l, ")");
            }
        }
        vrt$$line_write(&l, 2);
    }
#endif
}

/*
* Function: end_process
*
* Description: Ends the process after the report of a program error. Windows:
*              RaiseFailFastException - no handler of the program runs any
*              more, and Windows Error Reporting keeps a crash dump where one
*              is configured. Linux: abort, SIGABRT, a core dump where they are
*              enabled.
*
* Parameters:
*
*       None
*
* Side effects: Ends the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the end of the process after a program error
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*
* Copyright: (C) Bruli, 2026
*
*/
VRT$NORETURN static void end_process(void)
{
#ifdef _WIN32
    RaiseFailFastException(NULL, NULL, 0);
#endif
    /* Windows: only if the fail-fast came back, which it does not */
    abort();
}

/*
* Function: vrt$set_fatal_handler
*
* Description: VRT$SET_FATAL_HANDLER: the program's own report of a program
*              error (vrt$routines.h, "program errors"); NULL: VMSRT's default
*              report.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       handler    vrt$fatal_handler  -               IN
*
* Side effects: Changes g_fatal_handler.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a program can report the program errors VMSRT finds in its own log
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$set_fatal_handler(vrt$fatal_handler handler)
{
    __atomic_store_n(&g_fatal_handler, handler, __ATOMIC_RELEASE);
}

/*
* Function: vrt$$fatal
*
* Description: A program error found in the routine named routine: the
*              condition, what is wrong (why), and the descriptor d of the form
*              bits (32, 64, or 0 when the error is no descriptor). The first
*              line of the report is made here; the program's handler gets it
*              with the descriptor, or the default report writes it, the
*              descriptor's fields and the call stack to the standard error
*              stream. Then the process ends (end_process) - also if the
*              handler came back.
*
*              A second program error while the first is being reported - in
*              another thread, or in the handler itself - ends the process at
*              once: one report, the first error's.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       routine    char *        const           IN
*       condition  unsigned int  -               IN
*       why        char *        const           IN
*       d          void *        const           IN
*       bits       int           -               IN
*
* Side effects: Changes g_fatal_entered.
*               Through end_process, report_fields, report_stack,
*               vrt$$line_write: writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the report and the end of the process for every program error
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$fatal(const char *routine, unsigned int condition, const char *why, const void *d, int bits)
{
    vrt$fatal_handler h = __atomic_load_n(&g_fatal_handler, __ATOMIC_ACQUIRE);
    struct dsc$descriptor first;
    vrt$$line l;
    if (__atomic_exchange_n(&g_fatal_entered, 1, __ATOMIC_ACQ_REL)) end_process();
    l.n = 0;
    fl_condition(&l, condition);
    vrt$$line_text(&l, " - ");
    vrt$$line_text(&l, routine);
    vrt$$line_text(&l, ": ");
    vrt$$line_text(&l, why);
    first.dsc$w_length = (unsigned short) l.n;
    first.dsc$b_dtype = DSC$K_DTYPE_T;
    first.dsc$b_class = DSC$K_CLASS_S;
    first.dsc$a_pointer = l.b;
    if (h) {
        h(&first, d, bits);
    } else {
        vrt$$line_write(&l, 2);
        report_fields(d, bits);
        report_stack();
    }
    end_process();
}
