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
 * VMSRT's other sources - the report is built in fixed buffers and
 * allocates nothing (below) - and nothing of the system but the standard
 * error stream, the call stack (Linux) and the way the process ends.
 */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE        /* dladdr (dlfcn.h): the names in the call stack of a report */
#endif
#include "vrt_int.h"

#include <stdio.h>
#include <stdlib.h>

#ifndef _WIN32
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

/* one line of the report */
typedef struct {
    char   b[384];
    size_t n;
} fline;

/*
* Function: fl_text
*
* Description: Appends the text t (terminated by a NUL) to the line l, as much
*              of it as still fits; the rest of a line that is too long is cut.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       l          fline *   -               IN/OUT
*       t          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a line of the report of a program error
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*
* Copyright: (C) Bruli, 2026
*
*/
static void fl_text(fline *l, const char *t)
{
    size_t k = vrt$$strlen(t), room = sizeof l->b - l->n;
    if (k > room) k = room;
    vrt$$move(l->b + l->n, t, k);
    l->n += k;
}

/*
* Function: fl_num
*
* Description: Appends v to the line l: in decimal for base 10, otherwise as 0x
*              and hexadecimal digits (no leading zeros). The digits are formed
*              here: the report uses no formatting routine of the C library.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       l          fline *       -               IN/OUT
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
*
* Copyright: (C) Bruli, 2026
*
*/
static void fl_num(fline *l, uint64_t v, unsigned int base)
{
    char d[24];
    size_t k = sizeof d;
    if (base != 10) fl_text(l, "0x");
    /* the digits from the right end of d, the last one first - at least
     * one, so 0 is written as 0 */
    do {
        d[--k] = "0123456789ABCDEF"[v % base];
        v /= base;
    } while (v != 0);
    /* into the line, as many as still fit */
    while (k < sizeof d && l->n < sizeof l->b) l->b[l->n++] = d[k++];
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
*       l          fline *       -               IN/OUT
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
static void fl_condition(fline *l, unsigned int c)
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
        fl_text(l, k_known[i].text);
    } else {
        fl_text(l, "%VRT-F-FATAL, condition ");
        fl_num(l, c, 16);
    }
}

/*
* Function: fl_out
*
* Description: Writes the line l and a line end to the standard error stream -
*              the default report, when the program has set no handler of its
*              own.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       l          fline *   const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a line of the default report
*   2026-12-12  Bruli       Claude       Moved from vm_zone.c into fatal.c: the wizard links movc.c without the zones
*
* Copyright: (C) Bruli, 2026
*
*/
static void fl_out(const fline *l)
{
    fprintf(stderr, "%.*s\n", (int) l->n, l->b);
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
* Side effects: None.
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
    fline l;
    l.n = 0;
    if (bits != 0 && !d) {
        fl_text(&l, "-VRT-I-FIELDS, no descriptor: the pointer to it is NULL");
    } else if (bits == 64) {
        const struct dsc64$descriptor *q = (const struct dsc64$descriptor *) d;
        fl_text(&l, "-VRT-I-FIELDS, a 64-bit descriptor: mbo ");
        fl_num(&l, q->dsc64$w_mbo, 10);
        fl_text(&l, ", mbmo ");
        fl_num(&l, (uint32_t) q->dsc64$l_mbmo, 16);
        fl_text(&l, ", length ");
        fl_num(&l, q->dsc64$q_length, 10);
        fl_text(&l, ", dtype ");
        fl_num(&l, q->dsc64$b_dtype, 10);
        fl_text(&l, ", class ");
        fl_num(&l, q->dsc64$b_class, 10);
        fl_text(&l, ", pointer ");
        fl_num(&l, (uint64_t) (uintptr_t) q->dsc64$pq_pointer, 16);
    } else if (bits != 0) {
        const struct dsc$descriptor *s = (const struct dsc$descriptor *) d;
        fl_text(&l, "-VRT-I-FIELDS, length ");
        fl_num(&l, s->dsc$w_length, 10);
        fl_text(&l, ", dtype ");
        fl_num(&l, s->dsc$b_dtype, 10);
        fl_text(&l, ", class ");
        fl_num(&l, s->dsc$b_class, 10);
        fl_text(&l, ", pointer ");
        fl_num(&l, (uint64_t) (uintptr_t) s->dsc$a_pointer, 16);
    }
    if (l.n) fl_out(&l);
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
static void report_stack(void)
{
#ifdef _WIN32
    fline l;
    l.n = 0;
    fl_text(&l, "-VRT-I-STACK, the call stack is in the crash dump of Windows Error Reporting");
    fl_out(&l);
#else
    stack_ips s;
    unsigned int i;
    s.n = 0;
    _Unwind_Backtrace(stack_one, &s);
    for (i = 0; i < s.n; i++) {
        fline l;
        Dl_info di;
        uint64_t ip = (uint64_t) (uintptr_t) s.ip[i];
        l.n = 0;
        fl_text(&l, "-VRT-I-FRAME, #");
        fl_num(&l, i, 10);
        fl_text(&l, " ");
        fl_num(&l, ip, 16);
        if (dladdr(s.ip[i], &di) && di.dli_fname) {
            /* the module by its name without the directories */
            const char *f = di.dli_fname, *base = f;
            while (*f) {
                if (*f == '/') base = f + 1;
                f++;
            }
            fl_text(&l, " ");
            fl_text(&l, base);
            fl_text(&l, "+");
            fl_num(&l, ip - (uint64_t) (uintptr_t) di.dli_fbase, 16);
            if (di.dli_sname && di.dli_saddr) {
                fl_text(&l, " (");
                fl_text(&l, di.dli_sname);
                fl_text(&l, "+");
                fl_num(&l, ip - (uint64_t) (uintptr_t) di.dli_saddr, 16);
                fl_text(&l, ")");
            }
        }
        fl_out(&l);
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
*               Through end_process: may end the process.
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
    fline l;
    if (__atomic_exchange_n(&g_fatal_entered, 1, __ATOMIC_ACQ_REL)) end_process();
    l.n = 0;
    fl_condition(&l, condition);
    fl_text(&l, " - ");
    fl_text(&l, routine);
    fl_text(&l, ": ");
    fl_text(&l, why);
    first.dsc$w_length = (unsigned short) l.n;
    first.dsc$b_dtype = DSC$K_DTYPE_T;
    first.dsc$b_class = DSC$K_CLASS_S;
    first.dsc$a_pointer = l.b;
    if (h) {
        h(&first, d, bits);
    } else {
        fl_out(&l);
        report_fields(d, bits);
        report_stack();
    }
    end_process();
}
