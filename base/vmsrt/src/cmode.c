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
 * cmode.c - access modes, privileges, $CMKRNL / $CMEXEC, $SETPRV
 *
 * Linux has no VMS access modes; VMSRT emulates their observable rules
 * for a process:
 *   - the current mode is kept per thread (initially PSL$C_USER),
 *   - from user or supervisor mode, entering kernel mode requires CMKRNL
 *     and executive mode CMEXEC or CMKRNL; code already in executive or
 *     kernel mode needs neither, as on OpenVMS; the new mode is the more
 *     privileged of current and target mode,
 *   - while a thread runs in a mode, ASTs of less privileged modes are
 *     held back (ast.c); entering an inner mode from an outer one also
 *     blocks the interactive and termination signals,
 *   - an access violation or arithmetic trap inside the routine is
 *     returned as the condition value OpenVMS signals for it (SS$_ACCVIO,
 *     SS$_INTDIV, SS$_FLTOVF, SS$_OPCDEC ...) instead of a crash,
 *   - $SETPRV with authorised, permanent and current privileges, the
 *     executive/kernel-mode rules, SS$_IVSTSFLG and SS$_NOTALLPRIV.
 * This is an emulation of semantics, not a protection boundary: inner
 * modes run in the same address space with the same Linux credentials.
 *
 * Authorised privileges: all for euid 0, otherwise one per Linux group
 * "vms_<privilege>" the user belongs to (e.g. vms_cmkrnl, vms_syslck).
 */
#include "vrt_int.h"
#include <pthread.h>
#include <signal.h>
#include <setjmp.h>
#include <unistd.h>
#include <grp.h>
#include <ctype.h>
#include <stdio.h>

/*
 * Access mode, argument count and fault context are per thread: two
 * threads can be in different modes at the same time (as kernel threads
 * can on OpenVMS), and nested $CMKRNL/$CMEXEC calls save and restore them.
 */
static __thread unsigned int t_mode = PSL$C_USER;
static __thread unsigned int t_argc;
static __thread sigjmp_buf  *t_jmp;
static __thread int          t_fault_sig;
static __thread int          t_fault_code;     /* si_code of the fault */
static __thread void        *t_fault_addr;

/* authorised, permanent and current privileges, like AUTHPRIV in the UAF,
 * the permanent process privileges and the current (image) privileges on
 * OpenVMS; process-wide, hence the mutex */
static uint64_t       g_auth, g_perm, g_cur;
static pthread_once_t g_prv_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_prv_m = PTHREAD_MUTEX_INITIALIZER;

static const char *PRV_NAMES[] = {
    "cmkrnl", "cmexec", "sysnam", "grpnam", "allspool", "impersonate",
    "diagnose", "log_io", "group", "noacnt", "prmceb", "prmmbx", "pswapm",
    "altpri", "setprv", "tmpmbx", "world", "mount", "oper", "exquota",
    "netmbx", "volpro", "phy_io", "bugchk", "prmgbl", "sysgbl", "pfnmap",
    "shmem", "sysprv", "bypass", "syslck", "share", NULL
};

/*
* Function: prv_init
*
* Description: Privileges come from Linux groups named vms_<privilege>:
*              administrators grant them with the usual tools (usermod -aG
*              vms_cmkrnl user), and no separate authorization file is needed.
*              euid 0 holds every privilege, as SYSTEM does. Read once per
*              process, like the authorised privileges at login.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_auth, g_cur and g_perm.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void prv_init(void)
{
    gid_t groups[256];
    int n, i, k;
    if (geteuid() == 0) {
        g_auth = g_perm = g_cur = ~(uint64_t) 0;
        return;
    }
    n = getgroups(256, groups);
    for (k = 0; PRV_NAMES[k]; k++) {
        /* "vms_" + privilege name, assembled with MOVC like every string
         * copy; the longest name ("impersonate") leaves ample room, the
         * length check only guards against a future longer entry */
        char gname[32];
        struct group *g;
        size_t nl = vrt$$strlen(PRV_NAMES[k]);
        if (4 + nl + 1 > sizeof gname) continue;
        vrt$$move(gname, "vms_", 4);
        vrt$$move(gname + 4, PRV_NAMES[k], nl + 1);       /* + the NUL */
        g = getgrnam(gname);
        if (!g) continue;
        if (g->gr_gid == getegid()) { g_auth |= (uint64_t) 1 << k; continue; }
        for (i = 0; i < n; i++)
            if (groups[i] == g->gr_gid) { g_auth |= (uint64_t) 1 << k; break; }
    }
    g_perm = g_cur = g_auth;
}

/*
* Function: vrt$$has_priv
*
* Description: 1 if the process holds the privilege with bit number bit in its
*              current privilege mask, else 0. The mask is set up on first use
*              (prv_init) and read under its lock.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       bit        int       -               IN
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
int vrt$$has_priv(int bit)
{
    uint64_t c;
    pthread_once(&g_prv_once, prv_init);
    pthread_mutex_lock(&g_prv_m);
    c = g_cur;
    pthread_mutex_unlock(&g_prv_m);
    return (int) ((c >> bit) & 1);
}

/*
* Function: vrt$get_privs
*
* Description: The privilege mask which of the process: 0 current, 1
*              authorised, 2 permanent.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       which      int       -               IN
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
uint64_t vrt$get_privs(int which)
{
    uint64_t v;
    pthread_once(&g_prv_once, prv_init);
    pthread_mutex_lock(&g_prv_m);
    v = which == 1 ? g_auth : which == 2 ? g_perm : g_cur;
    pthread_mutex_unlock(&g_prv_m);
    return v;
}

/*
* Function: sys$setprv
*
* Description: $SETPRV following the System Services Reference Manual:
*                - enbflg and prmflg must be 0 or 1 (SS$_IVSTSFLG otherwise);
*                - "authorised" means in AUTHPRIV; SETPRV in AUTHPRIV authorises every
*                  privilege (that is what SETPRV is for);
*                - prmflg 0 changes the current privileges (CURPRIV): allowed are the
*                  authorised ones, any if the caller runs in executive or kernel mode,
*                  and any while SETPRV is enabled - the counterpart of an image
*                  installed with SETPRV, the third case the manual names;
*                - prmflg 1 changes the permanent privileges (PROCPRIV) as well: only
*                  authorised ones, or any from executive or kernel mode;
*                - prvprv: the manual only says "privileges previously possessed". We
*                  return the mask the call changes, CURPRIV for prmflg 0 and PROCPRIV
*                  for prmflg 1, so that a caller can restore exactly what it changed;
*                - SS$_NOTALLPRIV, a success status, when not every requested privilege
*                  could be enabled; the permitted ones are enabled nevertheless.
*              An image is the process here, so there is no image rundown that
*              would copy PROCPRIV back to CURPRIV.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       enbflg     char        -               IN
*       prvadr     uint64_t *  const           IN
*       prmflg     char        -               IN
*       prvprv     uint64_t *  -               OUT
*
* Side effects: Changes g_cur and g_perm.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$setprv(char enbflg, const uint64_t *prvadr, char prmflg,
                        uint64_t *prvprv)
{
    unsigned int status = SS$_NORMAL;
    int inner = t_mode <= PSL$C_EXEC;

    if ((enbflg != 0 && enbflg != 1) || (prmflg != 0 && prmflg != 1))
        return SS$_IVSTSFLG;
    pthread_once(&g_prv_once, prv_init);
    pthread_mutex_lock(&g_prv_m);
    if (prvprv) *prvprv = prmflg ? g_perm : g_cur;
    if (prvadr) {
        if (enbflg) {
            uint64_t auth = (g_auth & PRV$M_SETPRV) ? ~(uint64_t) 0 : g_auth;
            int any = inner || (!prmflg && (g_cur & PRV$M_SETPRV));
            uint64_t allowed = any ? *prvadr : (*prvadr & auth);
            if (allowed != *prvadr) status = SS$_NOTALLPRIV;
            g_cur |= allowed;
            if (prmflg) g_perm |= allowed;
        } else {
            g_cur &= ~*prvadr;
            if (prmflg) g_perm &= ~*prvadr;
        }
    }
    pthread_mutex_unlock(&g_prv_m);
    return status;
}

/*
* Function: vrt$$cur_mode
*
* Description: The access mode the calling thread runs in now (PSL$C_KERNEL ...
*              PSL$C_USER).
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$cur_mode(void)
{
    return t_mode;
}

/*
* Function: vrt$get_mode
*
* Description: The access mode the calling thread runs in (PSL$C_KERNEL ..
*              PSL$C_USER).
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$get_mode(void)
{
    return t_mode;
}

/*
* Function: vrt$$set_thread_mode
*
* Description: Sets the access mode of the calling thread (a mode beyond user
*              mode is user mode): an AST delivery thread runs each routine in
*              the AST's access mode.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       mode       unsigned int  -               IN
*
* Side effects: Changes t_mode.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$set_thread_mode(unsigned int mode)
{
    t_mode = mode > PSL$C_USER ? PSL$C_USER : mode;
}

/*
* Function: vrt$arg_count
*
* Description: The number of arguments of the $CMKRNL/$CMEXEC call the calling
*              thread is in.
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$arg_count(void)
{
    return t_argc;
}

/*
* Function: vrt$last_fault
*
* Description: The signal and the faulting address of the last fault that ended
*              an inner-mode call ($CMKRNL, $CMEXEC) on this thread, into sig
*              and addr (each optional). SS$_NORMAL, or SS$_NOMOREITEMS if no
*              such fault happened.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       sig        int *     -               OUT
*       addr       void **   -               OUT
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
unsigned int vrt$last_fault(int *sig, void **addr)
{
    if (sig) *sig = t_fault_sig;
    if (addr) *addr = t_fault_addr;
    return t_fault_sig ? SS$_NORMAL : SS$_NOMOREITEMS;
}

/*
 * Inside an inner-mode routine, SIGSEGV/SIGBUS/SIGFPE/SIGILL become a
 * condition value returned by $CMKRNL/$CMEXEC (SS$_ACCVIO ...). On OpenVMS
 * a fault in kernel mode without a condition handler crashes the system;
 * for an emulation in one process, returning the condition is the safe
 * choice: the caller learns what happened and the process stays alive.
 * Caution: whatever the routine changed before the fault is not undone,
 * and locks it held are still held.
 * Outside inner-mode calls the previous handler (or the default action)
 * runs, so the program's own handling and core dumps stay as they were. A
 * previous SIG_IGN gets the default action too: ignoring a real fault
 * would re-execute the faulting instruction forever (POSIX leaves it
 * undefined).
 */
/* ---- fault capture ------------------------------------------------- */
static struct sigaction g_old[NSIG];
static pthread_once_t   g_sig_once = PTHREAD_ONCE_INIT;
static const int        FAULT_SIGS[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, 0 };

/*
* Function: fault_handler
*
* Description: The handler of the fault signals (SIGSEGV, SIGBUS, SIGFPE,
*              SIGILL ...). Inside an inner-mode call it records the signal,
*              its code and the faulting address and leaves the routine with
*              siglongjmp, so that $CMKRNL/$CMEXEC return a fault status
*              instead of the process dying. Outside one it passes the signal
*              on to the handler that was installed before, or restores the
*              default action and raises the signal again.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       sig        int          -               IN
*       si         siginfo_t *  -               IN/OUT
*       uc         void *       -               IN/OUT
*
* Side effects: Changes t_fault_addr, t_fault_code and t_fault_sig.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void fault_handler(int sig, siginfo_t *si, void *uc)
{
    if (t_jmp) {
        t_fault_sig = sig;
        t_fault_code = si ? si->si_code : 0;
        t_fault_addr = si ? si->si_addr : NULL;
        siglongjmp(*t_jmp, sig);
    }
    /* not inside an inner-mode call: previous behaviour */
    if (g_old[sig].sa_flags & SA_SIGINFO) {
        if (g_old[sig].sa_sigaction) { g_old[sig].sa_sigaction(sig, si, uc); return; }
    } else if (g_old[sig].sa_handler != SIG_DFL && g_old[sig].sa_handler != SIG_IGN) {
        g_old[sig].sa_handler(sig);
        return;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

/*
* Function: sig_init
*
* Description: Installs fault_handler for every signal of FAULT_SIGS and keeps
*              the handlers it replaces (for fault_handler to pass on to).
*              SA_NODEFER keeps a signal deliverable while it is handled; the
*              handler is left by siglongjmp with the signal mask restored.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_old.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void sig_init(void)
{
    struct sigaction sa;
    int i;
    vrt$$fill(&sa, 0, sizeof sa);
    sa.sa_sigaction = fault_handler;
    /* the handler is left with siglongjmp, never by return: sigsetjmp(.., 1)
     * restores the signal mask, and SA_NODEFER keeps the signal deliverable
     * should the routine fault again on the way out */
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    for (i = 0; FAULT_SIGS[i]; i++)
        sigaction(FAULT_SIGS[i], &sa, &g_old[FAULT_SIGS[i]]);
}

/*
* Function: fault_status
*
* Description: The condition values OpenVMS signals for the same hardware
*              exceptions, told apart by si_code (values from SSDEF):
*                SIGFPE   integer divide by zero SS$_INTDIV, integer overflow SS$_INTOVF,
*                         floating divide by zero SS$_FLTDIV, overflow SS$_FLTOVF,
*                         underflow SS$_FLTUND, invalid operation SS$_FLTINV, inexact
*                         SS$_FLTINE, subscript range SS$_SUBRNG, otherwise SS$_HPARITH
*                         (the generic arithmetic trap of OpenVMS Alpha);
*                SIGILL   illegal addressing mode SS$_RADRMOD, any other reserved or
*                         privileged instruction SS$_OPCDEC (Linux reports the x86 #UD
*                         exception, e.g. ud2, as ILL_ILLOPN);
*                SIGBUS   misaligned access SS$_ALIGN, otherwise SS$_ACCVIO;
*                SIGSEGV  SS$_ACCVIO.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       sig        int       -               IN
*       code       int       -               IN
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
static unsigned int fault_status(int sig, int code)
{
    switch (sig) {
    case SIGSEGV:
        return SS$_ACCVIO;
    case SIGBUS:
        return code == BUS_ADRALN ? SS$_ALIGN : SS$_ACCVIO;
    case SIGFPE:
        switch (code) {
        case FPE_INTDIV: return SS$_INTDIV;
        case FPE_INTOVF: return SS$_INTOVF;
        case FPE_FLTDIV: return SS$_FLTDIV;
        case FPE_FLTOVF: return SS$_FLTOVF;
        case FPE_FLTUND: return SS$_FLTUND;
        case FPE_FLTINV: return SS$_FLTINV;
        case FPE_FLTRES: return SS$_FLTINE;
        case FPE_FLTSUB: return SS$_SUBRNG;
        default:         return SS$_HPARITH;
        }
    case SIGILL:
        return code == ILL_ILLADR ? SS$_RADRMOD : SS$_OPCDEC;
    default:
        return SS$_ROPRAND;
    }
}

/*
 * OpenVMS argument list: arglst[0] is the count, the arguments follow.
 * The routine is called with exactly that many arguments up to 16, so a
 * routine that reads its count (VRT$ARG_COUNT) sees the right number.
 * Every call goes through a pointer type with a full prototype (n
 * arguments of vms_arg_t): for a routine declared that way the call is
 * well defined in every C standard, C23 included. Two cases rely on the
 * calling convention (System V AMD64, AAPCS64) instead of the standard: a
 * routine declared with varargs, and 17..32 arguments, which are passed as
 * 32 (the callee ignores the surplus). Both are what OpenVMS code
 * written for CALLS/CALLG expects.
 */
/* ---- calling the routine with its argument list ---------------------- */
typedef vms_arg_t A;
typedef int (*F1)(A);
typedef int (*F2)(A, A);
typedef int (*F3)(A, A, A);
typedef int (*F4)(A, A, A, A);
typedef int (*F5)(A, A, A, A, A);
typedef int (*F6)(A, A, A, A, A, A);
typedef int (*F7)(A, A, A, A, A, A, A);
typedef int (*F8)(A, A, A, A, A, A, A, A);
typedef int (*F9)(A, A, A, A, A, A, A, A, A);
typedef int (*F10)(A, A, A, A, A, A, A, A, A, A);
typedef int (*F11)(A, A, A, A, A, A, A, A, A, A, A);
typedef int (*F12)(A, A, A, A, A, A, A, A, A, A, A, A);
typedef int (*F13)(A, A, A, A, A, A, A, A, A, A, A, A, A);
typedef int (*F14)(A, A, A, A, A, A, A, A, A, A, A, A, A, A);
typedef int (*F15)(A, A, A, A, A, A, A, A, A, A, A, A, A, A, A);
typedef int (*F16)(A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A);
typedef int (*F32)(A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
                   A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A);

/*
* Function: call_args
*
* Description: Calls the routine r with the n arguments of a (n <=
*              VRT$K_MAX_ARGS), each passed as a machine word - the call frame
*              of an OpenVMS argument list, made one case per argument count.
*              Returns what the routine returns.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       r          vrt$cm_rtn    -               IN
*       n          unsigned int  -               IN
*       a          A *           const           IN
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
static int call_args(vrt$cm_rtn r, unsigned int n, const A *a)
{
    switch (n) {
    case 0:  return ((int (*)(void)) r)();
    case 1 : return ((F1) r)(a[0]);
    case 2 : return ((F2) r)(a[0], a[1]);
    case 3 : return ((F3) r)(a[0], a[1], a[2]);
    case 4 : return ((F4) r)(a[0], a[1], a[2], a[3]);
    case 5 : return ((F5) r)(a[0], a[1], a[2], a[3], a[4]);
    case 6 : return ((F6) r)(a[0], a[1], a[2], a[3], a[4], a[5]);
    case 7 : return ((F7) r)(a[0], a[1], a[2], a[3], a[4], a[5], a[6]);
    case 8 : return ((F8) r)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    case 9 : return ((F9) r)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8]);
    case 10: return ((F10) r)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9]);
    case 11: return ((F11) r)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10]);
    case 12: return ((F12) r)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
    case 13: return ((F13) r)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12]);
    case 14: return ((F14) r)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
    case 15: return ((F15) r)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13], a[14]);
    case 16: return ((F16) r)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13], a[14], a[15]);
    default: {
        /* 17..32: pass the full maximum, zero-filled; surplus arguments
         * are ignored by the callee under the System V AMD64 / AAPCS64
         * conventions (the caller removes them from the stack) */
        A b[VRT$K_MAX_ARGS];
        vrt$$fill(b, 0, sizeof b);
        vrt$$move(b, a, n * sizeof(A));
        return ((F32) r)(b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
                         b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15],
                         b[16], b[17], b[18], b[19], b[20], b[21], b[22], b[23],
                         b[24], b[25], b[26], b[27], b[28], b[29], b[30], b[31]);
    }
    }
}

/*
* Function: change_mode
*
* Description: The common part of $CMKRNL and $CMEXEC: calls routin with the
*              argument list arglst (count first) in the more privileged of the
*              current mode and target. Moving inward from user or supervisor
*              mode needs CMKRNL or CMEXEC privilege. While the routine runs in
*              an inner mode the asynchronous signals are blocked, and a fault
*              inside it ends the routine (fault_handler) and becomes the
*              returned status. The thread's mode, argument count and fault
*              state are restored afterwards. Returns the routine's status,
*              SS$_ACCVIO for no routine, SS$_BADPARAM for too many arguments,
*              or the privilege failure.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       target     unsigned int  -               IN
*       routin     vrt$cm_rtn    -               IN
*       arglst     vms_arg_t *   const           IN
*
* Side effects: Changes t_argc, t_fault_addr, t_fault_code, t_fault_sig, t_jmp
*               and t_mode.
*               Through vrt$$mode_enter, vrt$$mode_leave: changes g_cnt;
*               signals events or other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int change_mode(unsigned int target, vrt$cm_rtn routin,
                                const vms_arg_t *arglst)
{
    unsigned int cur = t_mode, newmode, argc, status;
    unsigned int save_argc = t_argc;
    sigjmp_buf jb, *save_jmp = t_jmp;
    sigset_t blk, old;
    int entering, sig;

    if (!routin) return SS$_ACCVIO;
    argc = arglst ? (unsigned int) arglst[0] : 0;
    if (argc > VRT$K_MAX_ARGS) return SS$_BADPARAM;
    /*
     * The new mode is the more privileged of current and target: $CMEXEC
     * from kernel mode stays in kernel mode, as on OpenVMS. The privilege
     * is checked only when an outer mode (user, supervisor) moves inward;
     * code that already runs in executive mode may call $CMKRNL without
     * CMKRNL, as on OpenVMS ("while in executive mode, the process is
     * allowed to execute $CMKRNL").
     */
    newmode = target < cur ? target : cur;
    if (newmode < cur && cur > PSL$C_EXEC) {
        int ok = target == PSL$C_KERNEL ? vrt$$has_priv(PRV$V_CMKRNL)
                 : (vrt$$has_priv(PRV$V_CMEXEC) || vrt$$has_priv(PRV$V_CMKRNL));
        if (!ok) return SS$_NOPRIV;
    }
    pthread_once(&g_sig_once, sig_init);
    entering = cur >= PSL$C_SUPER && newmode <= PSL$C_EXEC;

    /*
     * Every change of mode is counted (ast.c): while this thread runs in
     * newmode, no AST of a less privileged mode is delivered, and running
     * ones have finished before the routine starts. Entering an inner mode
     * from an outer one also blocks the interactive and termination
     * signals, so Ctrl-C or SIGTERM cannot interrupt the routine half-way,
     * as user-mode interrupts cannot on OpenVMS. Pending signals are
     * delivered after the mask is restored.
     */
    vrt$$mode_enter(newmode);
    if (entering) {
        sigemptyset(&blk);
        sigaddset(&blk, SIGINT);
        sigaddset(&blk, SIGQUIT);
        sigaddset(&blk, SIGTSTP);
        sigaddset(&blk, SIGHUP);
        sigaddset(&blk, SIGTERM);
        sigaddset(&blk, SIGALRM);
        sigaddset(&blk, SIGUSR1);
        sigaddset(&blk, SIGUSR2);
        pthread_sigmask(SIG_BLOCK, &blk, &old);
    }
    t_mode = newmode;
    t_argc = argc;
    t_fault_sig = 0;
    t_fault_code = 0;
    t_fault_addr = NULL;
    sig = sigsetjmp(jb, 1);
    if (sig == 0) {
        t_jmp = &jb;
        status = (unsigned int) call_args(routin, argc, arglst ? arglst + 1 : NULL);
    } else {
        status = fault_status(sig, t_fault_code);
    }
    t_jmp = save_jmp;
    t_mode = cur;
    t_argc = save_argc;
    if (entering)
        pthread_sigmask(SIG_SETMASK, &old, NULL);
    vrt$$mode_leave(newmode);
    return status;
}

/*
* Function: sys$cmkrnl
*
* Description: $CMKRNL: calls routin with the argument list arglst in kernel
*              mode (see change_mode).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       routin     vrt$cm_rtn   -               IN
*       arglst     vms_arg_t *  const           IN
*
* Side effects: Through change_mode: changes g_cnt, t_argc, t_fault_addr,
*               t_fault_code, t_fault_sig, t_jmp and t_mode; signals events or
*               other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$cmkrnl(vrt$cm_rtn routin, const vms_arg_t *arglst)
{
    return change_mode(PSL$C_KERNEL, routin, arglst);
}

/*
* Function: sys$cmexec
*
* Description: $CMEXEC: calls routin with the argument list arglst in executive
*              mode (see change_mode).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       routin     vrt$cm_rtn   -               IN
*       arglst     vms_arg_t *  const           IN
*
* Side effects: Through change_mode: changes g_cnt, t_argc, t_fault_addr,
*               t_fault_code, t_fault_sig, t_jmp and t_mode; signals events or
*               other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$cmexec(vrt$cm_rtn routin, const vms_arg_t *arglst)
{
    return change_mode(PSL$C_EXEC, routin, arglst);
}

/*
* Function: sys$cmkrnl_64
*
* Description: $CMKRNL_64: the 64-bit form of $CMKRNL. Argument lists are of
*              machine words on this port, so it is the same call (see
*              change_mode).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       routin     vrt$cm_rtn   -               IN
*       arglst     vms_arg_t *  const           IN
*
* Side effects: Through change_mode: changes g_cnt, t_argc, t_fault_addr,
*               t_fault_code, t_fault_sig, t_jmp and t_mode; signals events or
*               other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$cmkrnl_64(vrt$cm_rtn routin, const vms_arg_t *arglst)
{
    return change_mode(PSL$C_KERNEL, routin, arglst);
}

/*
* Function: sys$cmexec_64
*
* Description: $CMEXEC_64: the 64-bit form of $CMEXEC. Argument lists are of
*              machine words on this port, so it is the same call (see
*              change_mode).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       routin     vrt$cm_rtn   -               IN
*       arglst     vms_arg_t *  const           IN
*
* Side effects: Through change_mode: changes g_cnt, t_argc, t_fault_addr,
*               t_fault_code, t_fault_sig, t_jmp and t_mode; signals events or
*               other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$cmexec_64(vrt$cm_rtn routin, const vms_arg_t *arglst)
{
    return change_mode(PSL$C_EXEC, routin, arglst);
}

VRT$UPPER(sys$cmkrnl,     SYS$CMKRNL);
VRT$UPPER(sys$cmexec,     SYS$CMEXEC);
VRT$UPPER(sys$cmkrnl_64,  SYS$CMKRNL_64);
VRT$UPPER(sys$cmexec_64,  SYS$CMEXEC_64);
VRT$UPPER(sys$setprv,     SYS$SETPRV);
VRT$UPPER(vrt$get_mode,   VRT$GET_MODE);
VRT$UPPER(vrt$arg_count,  VRT$ARG_COUNT);
VRT$UPPER(vrt$last_fault, VRT$LAST_FAULT);
VRT$UPPER(vrt$get_privs,  VRT$GET_PRIVS);
