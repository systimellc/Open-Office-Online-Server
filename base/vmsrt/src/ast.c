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
 * ast.c - asynchronous system traps and local event flags
 *
 * Delivery follows the OpenVMS rules for the four access modes
 * (kernel 0, executive 1, supervisor 2, user 3; lower = more privileged).
 * An AST of mode m is delivered only when
 *   - ASTs of mode m are enabled ($SETAST in mode m),
 *   - no AST of mode m is running (ASTs of one mode run one at a time, in
 *     the order they were queued),
 *   - no AST of a more privileged mode is running, and
 *   - no thread executes in a more privileged mode ($CMKRNL/$CMEXEC).
 * So a user-mode AST waits while the mainline is in executive or kernel
 * mode, an executive-mode AST is delivered while the mainline is in
 * executive mode, and a kernel-mode AST is delivered even while a user-mode
 * AST routine is running - as on OpenVMS, where the more privileged AST
 * interrupts the less privileged code.
 *
 * Why threads and not signals: on OpenVMS an AST interrupts the code at
 * any instruction. A POSIX signal handler could do the same, but it may
 * only call async-signal-safe functions (no malloc, no stdio, no locks),
 * which rules out nearly every real AST routine (I/O completion handling,
 * $ENQ completion, timers). One delivery thread per access mode keeps the
 * guarantees OpenVMS programs rely on: serial delivery within a mode, the
 * mode precedence above, $SETAST, and no less privileged AST while inner-
 * mode code runs. The one difference: the interrupted code keeps running
 * instead of being suspended. Data shared between an AST and the code it
 * interrupts must be protected with $SETAST(0)/$SETAST(1), which correct
 * OpenVMS code does anyway, because an AST can come between any two
 * instructions there as well.
 *
 * AST control blocks (ACBs), as on OpenVMS: every queued AST lives in an
 * ACB charged against the process's AST limit (ASTLM). $DCLAST allocates
 * one per call and returns SS$_EXQUOTA when the limit is reached and
 * SS$_INSFMEM when memory is exhausted - it never drops an AST silently.
 * Services that deliver ASTs later ($ENQ completion and blocking ASTs)
 * allocate their ACBs when the request is made, where the failure can still
 * be returned to the caller, so that the delivery itself cannot fail.
 * ASTLM is 1024 by default; VRT_ASTLM or VRT$SET_ASTLM change it (the
 * equivalent of the UAF quota). 0 means no limit - a VMSRT extension for
 * test and batch setups; OpenVMS has no unlimited ASTLM.
 *
 * Event flags: local clusters 0 and 1 (flags 0..63); EFN$C_ENF (128)
 * means "no event flag". Common event flag clusters are not supported.
 */
#include "vrt_int.h"
#include <pthread.h>
#include <signal.h>

#define NMODES       4                     /* PSL$C_KERNEL .. PSL$C_USER    */

/* ACB flags */
/*
 * QUEUED and RUNNING are separate, as on OpenVMS: an ACB leaves the queue
 * when its AST is delivered, so a new blocking event while the blocking AST
 * routine runs queues it again (and it is delivered once more afterwards),
 * while a second event before delivery is the same AST. The memory may only
 * go when the ACB is neither queued nor running.
 */
#define ACB_QUEUED   0x01u   /* on a queue                                  */
#define ACB_ONESHOT  0x02u   /* released after delivery ($DCLAST, completion) */
#define ACB_RELEASE  0x04u   /* owner gave it up while in use: release later */
#define ACB_CANCEL   0x08u   /* do not call the routine                     */
#define ACB_RUNNING  0x10u   /* its routine is being called                 */

struct vrt$$acb {
    vrt$$acb      *next;
    vrt$ast_rtn    rtn;
    vms_arg_t      prm;
    unsigned int   mode;
    unsigned int   flags;
    int            charged;       /* counted against ASTLM               */
};

/*
 * One lock for queues, enable bits, running ASTs and mode counts: the
 * delivery rule looks at all of them together, so they must change
 * together. g_work wakes the delivery threads, g_idle the threads that wait
 * for a running AST to finish.
 */
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_work = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  g_idle = PTHREAD_COND_INITIALIZER;
static vrt$$acb       *g_head[NMODES], *g_tail[NMODES];
static int             g_enabled[NMODES] = { 1, 1, 1, 1 };  /* $SETAST     */
static int             g_active[NMODES];   /* an AST of this mode runs     */
static int             g_cnt[NMODES];      /* threads inside $CMKRNL/$CMEXEC
                                              in this mode                 */
static unsigned int    g_astlm = 1024;     /* 0 = unlimited                */
static unsigned int    g_astcnt;           /* ACBs charged against ASTLM   */
static pthread_once_t  g_once = PTHREAD_ONCE_INIT;
static unsigned int    g_zone;

/* per thread: an AST delivery thread knows its mode (t_ast_mode) */
static __thread int          t_in_ast;
static __thread unsigned int t_ast_mode;

/* event flags */
static pthread_mutex_t g_efm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_efc = PTHREAD_COND_INITIALIZER;
static uint64_t        g_ef;               /* flags 0..63                  */
static int             g_wake;             /* $WAKE pending                */

/*
* Function: deliverable
*
* Description: g_m held: may an AST of mode m be delivered now?
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          unsigned int  -               IN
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
static int deliverable(unsigned int m)
{
    unsigned int k;
    if (!g_head[m] || !g_enabled[m] || g_active[m]) return 0;
    for (k = 0; k < m; k++)
        if (g_active[k] || g_cnt[k]) return 0;
    return 1;
}

/*
* Function: acb_uncharge
*
* Description: g_m held: return an ACB's charge against ASTLM
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       a          vrt$$acb *  -               IN/OUT
*
* Side effects: Changes g_astcnt.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void acb_uncharge(vrt$$acb *a)
{
    if (a->charged && g_astcnt) g_astcnt--;
    a->charged = 0;
}

/*
* Function: acb_free_locked
*
* Description: g_m held: give an ACB back to the zone and the quota
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       a          vrt$$acb *  -               IN/OUT
*
* Side effects: Through acb_uncharge, vrt$$zfree: changes g_astcnt,
*               g_default_once and g_reg; writes files, pipes or devices; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void acb_free_locked(vrt$$acb *a)
{
    acb_uncharge(a);
    vrt$$zfree(g_zone, a, sizeof *a);
}

/*
* Function: ast_thread
*
* Description: The thread that delivers the ASTs of one access mode (arg). It
*              waits until an AST of its mode may be delivered (deliverable:
*              one is queued, delivery is enabled for the mode, none of the
*              mode is running, and no more privileged mode has an AST running
*              or a thread inside $CMKRNL/$CMEXEC), takes it from the head of
*              the mode's queue and calls its routine in that mode, with the
*              queue's lock given up while the routine runs. A one-shot AST
*              stops counting against ASTLM when it is delivered; an AST that
*              was not queued again meanwhile is freed after its routine
*              returns. Never returns.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       arg        void *    -               IN/OUT
*
* Side effects: Changes g_active, g_head, g_tail, t_ast_mode and t_in_ast.
*               Signals events or other threads (pthread_cond_broadcast).
*               Through acb_free_locked, acb_uncharge, vrt$$set_thread_mode:
*               changes g_astcnt, g_default_once, g_reg and t_mode; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void *ast_thread(void *arg)
{
    unsigned int m = (unsigned int) (uintptr_t) arg;

    t_in_ast = 1;
    t_ast_mode = m;
    vrt$$set_thread_mode(m);              /* the routine runs in its mode */
    pthread_mutex_lock(&g_m);
    for (;;) {
        vrt$$acb *a;
        unsigned int fl;
        while (!deliverable(m))
            pthread_cond_wait(&g_work, &g_m);
        a = g_head[m];
        g_head[m] = a->next;
        if (!g_head[m]) g_tail[m] = NULL;
        a->next = NULL;
        g_active[m] = 1;
        a->flags = (a->flags & ~ACB_QUEUED) | ACB_RUNNING;
        fl = a->flags;
        /* as on OpenVMS, a delivered AST no longer counts against ASTLM:
         * the routine may declare the next one at once */
        if (fl & ACB_ONESHOT) acb_uncharge(a);
        pthread_mutex_unlock(&g_m);
        /* the lock is free while the routine runs: it may queue ASTs, set
         * event flags, call $SETAST, $ENQ or $CMKRNL */
        if (!(fl & ACB_CANCEL)) a->rtn(a->prm);
        pthread_mutex_lock(&g_m);
        g_active[m] = 0;
        a->flags &= ~ACB_RUNNING;
        /* queued again meanwhile (blocking AST): it stays for that delivery */
        if (!(a->flags & ACB_QUEUED) && (a->flags & (ACB_ONESHOT | ACB_RELEASE)))
            acb_free_locked(a);
        /* a finished AST can unblock less privileged modes and waiters */
        pthread_cond_broadcast(&g_work);
        pthread_cond_broadcast(&g_idle);
    }
    return NULL;
}

/*
* Function: ast_init
*
* Description: Starts AST delivery, once per process (pthread_once): reads the
*              AST limit from VRT_ASTLM (a malformed value is ignored rather
*              than read as 0, which would mean "no limit"), creates the
*              fixed-size zone of the AST control blocks and one detached
*              delivery thread per access mode. The threads are created with
*              every signal blocked, so that signals stay with the program's
*              own threads, where its handlers expect them.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_astlm and g_zone.
*               Starts threads (pthread_create).
*               Through vrt$$named_zone: changes g_default_once,
*               g_fatal_entered, g_named, g_reg, g_strzone_once and g_zones;
*               writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       VRT_ASTLM read with vrt$$env_number: no getenv, no strtoul; digits alone
*
* Copyright: (C) Bruli, 2026
*
*/
static void ast_init(void)
{
    pthread_attr_t a;
    sigset_t all, old;
    pthread_t t;
    uint64_t lim = 0;
    unsigned int m;

    /* a malformed value must not turn into 0 = "no limit": the limit is
     * changed only by a number that is digits and nothing else */
    if (vrt$$env_number("VRT_ASTLM", 0xFFFFFFFFu, &lim)) g_astlm = (unsigned int) lim;
    /* FIXED zone: every ACB has the same size, get and free are O(1), and
     * the blocks are checked like all zone memory */
    g_zone = vrt$$named_zone("VRT$AST_ZONE", LIB$K_VM_FIXED, (int) sizeof(vrt$$acb), 16);
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    /* signals stay with the mainline threads, where the program's handlers
     * (Ctrl-C, Ctrl-Y emulation) expect them, as on OpenVMS */
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);
    for (m = 0; m < NMODES; m++)
        pthread_create(&t, &a, ast_thread, (void *) (uintptr_t) m);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    pthread_attr_destroy(&a);
}

/* ================================================================== */
/* AST control blocks                                                 */
/* ================================================================== */
/*
* Function: vrt$$acb_alloc
*
* Description: An AST control block from the AST zone into *out, charged
*              against ASTLM before it is allocated. SS$_NORMAL, SS$_ACCVIO
*              without out, SS$_EXQUOTA when the limit is reached, SS$_INSFMEM
*              when there is no memory (the charge is given back).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       out        vrt$$acb **  -               OUT
*
* Side effects: Changes g_astcnt.
*               Through vrt$$zalloc: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$acb_alloc(vrt$$acb **out)
{
    vrt$$acb *a;

    if (!out) return SS$_ACCVIO;
    *out = NULL;
    pthread_once(&g_once, ast_init);
    pthread_mutex_lock(&g_m);
    if (g_astlm && g_astcnt >= g_astlm) {
        pthread_mutex_unlock(&g_m);
        return SS$_EXQUOTA;
    }
    g_astcnt++;                           /* charged before the allocation */
    pthread_mutex_unlock(&g_m);
    a = (vrt$$acb *) vrt$$zalloc(g_zone, sizeof *a);
    if (!a) {
        pthread_mutex_lock(&g_m);
        if (g_astcnt) g_astcnt--;
        pthread_mutex_unlock(&g_m);
        return SS$_INSFMEM;
    }
    a->charged = 1;
    *out = a;
    return SS$_NORMAL;
}

/*
* Function: vrt$$acb_queue
*
* Description: Queue an ACB the caller owns. An ACB that is already queued is
*              not queued twice: a second blocking event before the AST was
*              delivered is the same AST. One whose routine is running is
*              queued again and delivered after that routine returns. oneshot:
*              the ACB is released after delivery.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       a          vrt$$acb *    -               IN/OUT
*       rtn        vrt$ast_rtn   -               IN
*       prm        vms_arg_t     -               IN
*       mode       unsigned int  -               IN
*       oneshot    int           -               IN
*
* Side effects: Changes g_tail.
*               Signals events or other threads (pthread_cond_broadcast).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$acb_queue(vrt$$acb *a, vrt$ast_rtn rtn, vms_arg_t prm,
                    unsigned int mode, int oneshot)
{
    if (!a) return;
    if (mode > PSL$C_USER) mode = PSL$C_USER;
    pthread_mutex_lock(&g_m);
    if (a->flags & ACB_QUEUED) {
        pthread_mutex_unlock(&g_m);
        return;
    }
    a->rtn = rtn;
    a->prm = prm;
    a->mode = mode;
    a->flags = (a->flags & ACB_RUNNING) | ACB_QUEUED | (oneshot ? ACB_ONESHOT : 0);
    a->next = NULL;
    if (g_tail[mode]) g_tail[mode]->next = a;
    else g_head[mode] = a;
    g_tail[mode] = a;
    pthread_cond_broadcast(&g_work);
    pthread_mutex_unlock(&g_m);
}

/*
* Function: vrt$$acb_release
*
* Description: The owner no longer needs the ACB. If it is queued or its
*              routine is running, it is released when the delivery thread is
*              done with it; cancel: a queued AST is then not called (an AST
*              for a lock that no longer exists). A routine that is already
*              running is not interrupted.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       a          vrt$$acb *  -               IN/OUT
*       cancel     int         -               IN
*
* Side effects: Through acb_free_locked: changes g_astcnt, g_default_once and
*               g_reg; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$acb_release(vrt$$acb *a, int cancel)
{
    if (!a) return;
    pthread_mutex_lock(&g_m);
    if (a->flags & (ACB_QUEUED | ACB_RUNNING)) {
        a->flags |= ACB_RELEASE | (cancel ? ACB_CANCEL : 0);
    } else {
        acb_free_locked(a);
    }
    pthread_mutex_unlock(&g_m);
}

/*
* Function: vrt$$ast_queue
*
* Description: Queues a one-shot AST: the routine rtn with the parameter prm in
*              the access mode mode, in a new control block charged against
*              ASTLM. SS$_NORMAL, SS$_ACCVIO without a routine, or SS$_EXQUOTA
*              / SS$_INSFMEM from vrt$$acb_alloc.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       rtn        vrt$ast_rtn   -               IN
*       prm        vms_arg_t     -               IN
*       mode       unsigned int  -               IN
*
* Side effects: Through vrt$$acb_alloc, vrt$$acb_queue: changes g_astcnt,
*               g_default_once, g_reg, g_tail and t_zstatus; writes files,
*               pipes or devices; signals events or other threads; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$ast_queue(vrt$ast_rtn rtn, vms_arg_t prm, unsigned int mode)
{
    vrt$$acb *a;
    unsigned int s;
    if (!rtn) return SS$_ACCVIO;
    if (!VRT$OK(s = vrt$$acb_alloc(&a))) return s;
    vrt$$acb_queue(a, rtn, prm, mode, 1);
    return SS$_NORMAL;
}

/*
* Function: vrt$set_astlm
*
* Description: Changes the quota itself, as a new ASTLM in the UAF would. ACBs
*              already charged stay charged: a limit below the current count
*              stops only new ones, until enough ASTs have been delivered.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       limit      unsigned int    -               IN
*       previous   unsigned int *  -               OUT
*
* Side effects: Changes g_astlm.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$set_astlm(unsigned int limit, unsigned int *previous)
{
    pthread_once(&g_once, ast_init);
    pthread_mutex_lock(&g_m);
    if (previous) *previous = g_astlm;
    g_astlm = limit;
    pthread_mutex_unlock(&g_m);
    return SS$_NORMAL;
}

/*
* Function: vrt$$in_ast
*
* Description: 1 if the calling thread is an AST delivery thread running an AST
*              routine, else 0.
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
int vrt$$in_ast(void)
{
    return t_in_ast;
}

/* ================================================================== */
/* access modes                                                       */
/* ================================================================== */
/*
* Function: vrt$$mode_enter
*
* Description: A thread enters mode `mode` ($CMKRNL/$CMEXEC). First every
*              running AST of a less privileged mode must have finished - none
*              may run while code of a more privileged mode does - except the
*              AST that is calling (an AST routine may change mode itself).
*              Afterwards the count holds off the delivery of less privileged
*              ASTs until vrt$$mode_leave(). Nested calls count again; the
*              counts are symmetric. With several threads this waiting is real:
*              an AST routine must not wait for a thread that is about to enter
*              an inner mode - that thread waits for the AST. (On OpenVMS the
*              question does not arise: the AST interrupts the one mainline
*              that would enter the inner mode.)
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       mode       unsigned int  -               IN
*
* Side effects: Changes g_cnt.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$mode_enter(unsigned int mode)
{
    unsigned int k;
    int busy;

    if (mode > PSL$C_USER) return;
    pthread_once(&g_once, ast_init);
    pthread_mutex_lock(&g_m);
    for (;;) {
        busy = 0;
        for (k = mode + 1; k < NMODES; k++)
            if (g_active[k] && !(t_in_ast && t_ast_mode == k)) busy = 1;
        if (!busy) break;
        pthread_cond_wait(&g_idle, &g_m);
    }
    g_cnt[mode]++;
    pthread_mutex_unlock(&g_m);
}

/*
* Function: vrt$$mode_leave
*
* Description: A thread leaves the inner mode mode ($CMKRNL/$CMEXEC): the count
*              of threads inside that mode goes down and the delivery threads
*              waiting for it are woken. Nothing for a mode beyond user mode.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       mode       unsigned int  -               IN
*
* Side effects: Changes g_cnt.
*               Signals events or other threads (pthread_cond_broadcast).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$mode_leave(unsigned int mode)
{
    if (mode > PSL$C_USER) return;
    pthread_mutex_lock(&g_m);
    if (g_cnt[mode] > 0) g_cnt[mode]--;
    pthread_cond_broadcast(&g_work);
    pthread_mutex_unlock(&g_m);
}

/* ================================================================== */
/* $DCLAST, $SETAST                                                   */
/* ================================================================== */
/*
* Function: sys$dclast
*
* Description: As on OpenVMS, an AST cannot be more privileged than its caller:
*              the mode is maximized with the current mode (higher number =
*              less privileged). SS$_EXQUOTA: ASTLM reached; SS$_INSFMEM: no
*              memory for the ACB.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       astadr     vrt$ast_rtn   -               IN
*       astprm     vms_arg_t     -               IN
*       acmode     unsigned int  -               IN
*
* Side effects: Through vrt$$ast_queue: changes g_astcnt, g_default_once,
*               g_reg, g_tail and t_zstatus; writes files, pipes or devices;
*               signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$dclast(vrt$ast_rtn astadr, vms_arg_t astprm, unsigned int acmode)
{
    unsigned int cur = vrt$$cur_mode();
    if (!astadr) return SS$_ACCVIO;
    if (acmode > PSL$C_USER) return SS$_BADPARAM;
    return vrt$$ast_queue(astadr, astprm, acmode < cur ? cur : acmode);
}

/*
* Function: sys$setast
*
* Description: $SETAST works on the ASTs of the caller's access mode, as on
*              OpenVMS: $SETAST(0) in user mode does not hold off
*              executive-mode ASTs. It returns the previous state (SS$_WASSET /
*              SS$_WASCLR), so callers can restore it. Disabling waits for a
*              running AST of that mode: when $SETAST(0) returns, no AST
*              routine of the mode is active - the guarantee code relies on
*              when it protects shared data. An AST routine disabling its own
*              mode does not wait for itself.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       enbflg     char      -               IN
*
* Side effects: Signals events or other threads (pthread_cond_broadcast).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$setast(char enbflg)
{
    unsigned int m = vrt$$cur_mode();
    int was;

    if (m > PSL$C_USER) m = PSL$C_USER;
    pthread_once(&g_once, ast_init);
    pthread_mutex_lock(&g_m);
    was = g_enabled[m];
    if (enbflg) {
        g_enabled[m] = 1;
        pthread_cond_broadcast(&g_work);
    } else {
        if (!(t_in_ast && t_ast_mode == m))
            while (g_active[m]) pthread_cond_wait(&g_idle, &g_m);
        g_enabled[m] = 0;
    }
    pthread_mutex_unlock(&g_m);
    return was ? SS$_WASSET : SS$_WASCLR;
}

/* ================================================================== */
/* event flags                                                        */
/* ================================================================== */
/*
* Function: vrt$$efn_check
*
* Description: 0..63 are the two local clusters. 64..127 would be common event
*              flag clusters, which need $ASCEFC; without one, OpenVMS returns
*              SS$_UNASEFC, and so does this. EFN$C_ENF means "no event flag"
*              and is always valid.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       efn        unsigned int  -               IN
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
int vrt$$efn_check(unsigned int efn)
{
    if (efn == EFN$C_ENF || efn < 64) return 0;
    if (efn < 128) return SS$_UNASEFC;
    return SS$_ILLEFC;
}

/*
* Function: sys$setef
*
* Description: $SETEF: sets event flag efn and wakes every thread waiting for
*              event flags. Returns SS$_WASSET or SS$_WASCLR for the flag's
*              previous state, or the status of the flag number check.
*              EFN$C_ENF (no event flag) is accepted and reported as clear.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       efn        unsigned int  -               IN
*
* Side effects: Changes g_ef.
*               Signals events or other threads (pthread_cond_broadcast).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$setef(unsigned int efn)
{
    int s = vrt$$efn_check(efn), was;
    if (s) return (unsigned int) s;
    if (efn == EFN$C_ENF) return SS$_WASCLR;
    pthread_mutex_lock(&g_efm);
    was = (g_ef >> efn) & 1;
    g_ef |= (uint64_t) 1 << efn;
    pthread_cond_broadcast(&g_efc);
    pthread_mutex_unlock(&g_efm);
    return was ? SS$_WASSET : SS$_WASCLR;
}

/*
* Function: sys$clref
*
* Description: $CLREF: clears event flag efn. Returns SS$_WASSET or SS$_WASCLR
*              for the flag's previous state, or the status of the flag number
*              check; EFN$C_ENF is accepted and reported as clear.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       efn        unsigned int  -               IN
*
* Side effects: Changes g_ef.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$clref(unsigned int efn)
{
    int s = vrt$$efn_check(efn), was;
    if (s) return (unsigned int) s;
    if (efn == EFN$C_ENF) return SS$_WASCLR;
    pthread_mutex_lock(&g_efm);
    was = (g_ef >> efn) & 1;
    g_ef &= ~((uint64_t) 1 << efn);
    pthread_mutex_unlock(&g_efm);
    return was ? SS$_WASSET : SS$_WASCLR;
}

/*
* Function: sys$readef
*
* Description: returns the 32 flags of the cluster that contains efn, as
*              OpenVMS does
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       efn        unsigned int    -               IN
*       state      unsigned int *  -               OUT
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
unsigned int sys$readef(unsigned int efn, unsigned int *state)
{
    int s = vrt$$efn_check(efn), was;
    if (s) return (unsigned int) s;
    if (!state) return SS$_ACCVIO;
    pthread_mutex_lock(&g_efm);
    *state = efn >= 32 && efn < 64 ? (unsigned int) (g_ef >> 32)
                                   : (unsigned int) g_ef;
    was = efn < 64 ? (int) ((g_ef >> efn) & 1) : 0;
    pthread_mutex_unlock(&g_efm);
    return was ? SS$_WASSET : SS$_WASCLR;
}

/*
* Function: wait_mask
*
* Description: The mask applies to the cluster of efn (OpenVMS $WFLOR/$WFLAND).
*              Every $SETEF broadcasts and each waiter re-checks its own
*              condition: simple, no lost wakeups, and the number of waiters is
*              small.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       efn        unsigned int  -               IN
*       mask       uint32_t      -               IN
*       all        int           -               IN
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
static unsigned int wait_mask(unsigned int efn, uint32_t mask, int all)
{
    int s = vrt$$efn_check(efn);
    uint64_t m;
    if (s) return (unsigned int) s;
    if (efn == EFN$C_ENF) return SS$_NORMAL;
    m = efn >= 32 ? (uint64_t) mask << 32 : (uint64_t) mask;
    if (!m) return SS$_NORMAL;
    pthread_mutex_lock(&g_efm);
    while (all ? (g_ef & m) != m : (g_ef & m) == 0)
        pthread_cond_wait(&g_efc, &g_efm);
    pthread_mutex_unlock(&g_efm);
    return SS$_NORMAL;
}

/*
* Function: sys$waitfr
*
* Description: $WAITFR: waits until event flag efn is set. EFN$C_ENF returns at
*              once with SS$_NORMAL; an invalid flag number returns the status
*              of the check.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       efn        unsigned int  -               IN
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
unsigned int sys$waitfr(unsigned int efn)
{
    if (efn == EFN$C_ENF) return SS$_NORMAL;
    if (vrt$$efn_check(efn)) return (unsigned int) vrt$$efn_check(efn);
    return wait_mask(efn, 1u << (efn & 31), 0);
}

/*
* Function: sys$wflor
*
* Description: $WFLOR: waits until at least one of the flags in mask, of the
*              event flag cluster that efn names, is set.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       efn        unsigned int  -               IN
*       mask       unsigned int  -               IN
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
unsigned int sys$wflor(unsigned int efn, unsigned int mask)
{
    return wait_mask(efn, mask, 0);
}

/*
* Function: sys$wfland
*
* Description: $WFLAND: waits until all of the flags in mask, of the event flag
*              cluster that efn names, are set.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       efn        unsigned int  -               IN
*       mask       unsigned int  -               IN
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
unsigned int sys$wfland(unsigned int efn, unsigned int mask)
{
    return wait_mask(efn, mask, 1);
}

/*
* Function: sys$hiber
*
* Description: a $WAKE issued before $HIBER is remembered (one "wake pending"
*              bit), as on OpenVMS, so the usual "$WAKE from an AST, $HIBER in
*              the mainline" pattern has no race
*
* Parameters:
*
*       None
*
* Side effects: Changes g_wake.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$hiber(void)
{
    pthread_mutex_lock(&g_efm);
    while (!g_wake) pthread_cond_wait(&g_efc, &g_efm);
    g_wake = 0;
    pthread_mutex_unlock(&g_efm);
    return SS$_NORMAL;
}

/*
* Function: sys$wake
*
* Description: $WAKE for the calling process: sets the wake-up request that
*              $HIBER waits for and wakes every thread that waits. Another
*              process (pidadr or prcnam given) is not supported:
*              SS$_UNSUPPORTED.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       pidadr     unsigned int *    const           IN
*       prcnam     dsc$descriptor *  const           IN
*
* Side effects: Changes g_wake.
*               Signals events or other threads (pthread_cond_broadcast).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$wake(const unsigned int *pidadr,
                      const struct dsc$descriptor *prcnam)
{
    if ((pidadr && *pidadr) || prcnam) return SS$_UNSUPPORTED; /* other processes: later wave */
    pthread_mutex_lock(&g_efm);
    g_wake = 1;
    pthread_cond_broadcast(&g_efc);
    pthread_mutex_unlock(&g_efm);
    return SS$_NORMAL;
}

VRT$UPPER(sys$dclast, SYS$DCLAST);
VRT$UPPER(sys$setast, SYS$SETAST);
VRT$UPPER(vrt$set_astlm, VRT$SET_ASTLM);
VRT$UPPER(sys$setef,  SYS$SETEF);
VRT$UPPER(sys$clref,  SYS$CLREF);
VRT$UPPER(sys$readef, SYS$READEF);
VRT$UPPER(sys$waitfr, SYS$WAITFR);
VRT$UPPER(sys$wflor,  SYS$WFLOR);
VRT$UPPER(sys$wfland, SYS$WFLAND);
VRT$UPPER(sys$hiber,  SYS$HIBER);
VRT$UPPER(sys$wake,   SYS$WAKE);
