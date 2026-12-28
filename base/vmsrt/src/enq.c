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
 * enq.c - $ENQ / $ENQW / $DEQ on the Linux distributed lock manager
 *
 * Every VMS lock is one DLM lock in the lockspace VMSRT (or VRT_LOCKSPACE /
 * VRT$SET_LOCKSPACE), requested with the 11-argument dlm_ls_lock().
 * Lock modes NL..EX are identical in both lock managers.
 *
 * Emulated OpenVMS semantics:
 *   - resource names are qualified by the UIC group (Linux gid) unless
 *     LCK$M_SYSTEM (needs SYSLCK), and by the resource domain (rsdm_id);
 *   - sub-locks (parid): the name is qualified by a hash of the parent's
 *     resource name, the parent must be granted, a parent with sub-locks
 *     cannot be dequeued (SS$_SUBLOCKS), DEQALL dequeues children first;
 *   - LKSB: status written on completion, lock id at queue time, 16-byte
 *     value block (LCK$M_VALBLK) read on grant, written on conversion
 *     or $DEQ from PW/EX; SS$_VALNOTVALID if the DLM marks it invalid;
 *   - completion ASTs / blocking ASTs go through the VMSRT AST threads,
 *     the event flag is cleared at request time and set on completion;
 *   - LCK$M_NOQUEUE: $ENQ returns SS$_NOTQUEUED in R0 if not granted;
 *   - LCK$M_SYNCSTS: SS$_SYNCH if the grant arrives within a short window
 *     (VRT_SYNCSTS_USEC, default 2000 us); no AST, no event flag then;
 *   - $DEQ of a waiting or converting lock cancels it (AST: SS$_ABORT),
 *     LCK$M_CANCEL cancels only the pending request (AST: SS$_CANCEL).
 * Not available with the Linux DLM: LCK$M_XVALBLK (user LVB is 32 bytes)
 * -> SS$_UNSUPPORTED; deadlock detection is that of the DLM.
 *
 * Why one VMS lock is exactly one DLM lock: the Linux DLM was modelled on
 * the OpenVMS lock manager (same six modes, compatibility matrix, value
 * blocks, conversion queue, blocking ASTs). Mapping 1:1 keeps the cluster
 * semantics where they belong - in the kernel - and lets processes using
 * VMSRT share resources with any other DLM user of the same lockspace.
 * What the DLM lacks is emulated around it, in the request, never with a
 * second lock manager in user space: name qualification, sub-locks,
 * LKSB, ASTs, event flags, SYNCSTS.
 *
 * Access modes. OpenVMS distinguishes two of them, and so does VMSRT:
 *   - the resource's access mode (rmode) qualifies the resource name: a
 *     user-mode and an executive-mode resource of the same name are
 *     different resources. It is the least privileged of the caller's mode
 *     and the acmode argument; a sub-lock takes its parent's and ignores
 *     both. The manual: acmode "does not affect the access mode associated
 *     with the lock or its blocking and completion ASTs".
 *   - the lock's access mode (lmode) is the mode of the caller of $ENQ. A
 *     lock of a more privileged mode than the caller's cannot be converted,
 *     dequeued or used as a parent from there (SS$_IVLOCKID); LCK$M_DEQALL
 *     dequeues the locks of the given mode (maximized with the caller's)
 *     and of the less privileged modes only.
 *   - the AST routines run "at the same access mode as the caller of
 *     $ENQ" (astmode): the caller of the request, new lock or conversion,
 *     that supplied them.
 * ASTs: the ACBs for the completion AST and for the blocking AST are
 * allocated when $ENQ accepts the request and charged against ASTLM, so
 * $ENQ returns SS$_EXQUOTA or SS$_INSFMEM up front and a granted or blocked
 * lock can always deliver its AST. A blocking AST that is still queued is
 * not queued a second time; one whose routine is running is queued again.
 */
#include "vrt_int.h"
#include "vrt_dlm.h"
#include <pthread.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>

#ifndef DLM_USER_LVB_LEN
#define DLM_USER_LVB_LEN 32
#endif
#ifndef DLM_RESNAME_MAXLEN
#define DLM_RESNAME_MAXLEN 64
#endif
#ifndef DLM_LOCKSPACE_LEN
#define DLM_LOCKSPACE_LEN 64
#endif
#ifndef DLM_SBF_VALNOTVALID
#define DLM_SBF_VALNOTVALID 0x02
#endif
#ifndef DLM_ECANCEL
#define DLM_ECANCEL 0x10001
#endif
#ifndef DLM_EUNLOCK
#define DLM_EUNLOCK 0x10002
#endif

/*
 * State of a lock as seen by this process. The DLM calls comp_ast() from
 * its own dispatch thread, possibly before dlm_ls_lock() has returned to
 * the requester. Who frees the vlock is therefore decided by flags:
 *   in_enq       the requester is still inside enq_common();
 *   sync_wait    the requester evaluates the completion itself ($ENQW,
 *                NOQUEUE, SYNCSTS) and frees or delivers;
 *   deq_waiting  $DEQ waits for the cancel of a pending request.
 * Whoever sees the lock last, with none of these set, frees it (lk_unused):
 * comp_ast(), the requester, or $DEQ - also $DEQ called from an AST
 * routine or another thread while the requester is still in enq_req().
 * drop() takes the lock out of the table once, whoever calls it first.
 */
enum { LS_WAIT = 1, LS_GRANTED, LS_CONVERT, LS_DEQ, LS_FREE };

typedef struct vlock {
    struct vlock   *hnext;
    uint32_t        lkid;
    int             state;
    int             gmode;            /* granted mode, -1 = none        */
    int             rqmode;
    struct dlm_lksb dl;
    /* the DLM's user value block is 32 bytes; the OpenVMS value block is
     * the first 16 (LCK$K_VALBLKLEN). VMSRT writes zeros into the rest and
     * ignores it when reading, so other DLM users of the lockspace may
     * keep their own data there without disturbing VMS programs */
    char            lvb[DLM_USER_LVB_LEN];
    struct _lksb   *ul;               /* caller's lock status block     */
    unsigned int    efn;
    vrt$ast_rtn     astadr;
    vrt$ast_rtn     blkast;
    vms_arg_t       astprm;
    unsigned int    rmode;            /* resource's access mode (name)  */
    unsigned int    lmode;            /* lock's access mode (owner)     */
    unsigned int    astmode;          /* mode the ASTs run in           */
    vrt$$acb       *cacb;             /* completion AST of the request  */
    vrt$$acb       *bacb;             /* blocking AST, armed with blkast */
    int             want_valblk;
    int             sync_wait;        /* requester evaluates completion */
    int             in_enq;
    int             deq_waiting;
    int             cancel_is_deq;
    int             completed;
    int             dropped;          /* out of the table (drop() done) */
    int             bast_pending;     /* blocked while converting       */
    unsigned int    final;
    uint32_t        parid;
    int             nsub;
    /* the qualified name as sent to the DLM; sub-locks of this lock use its
     * hash as their prefix */
    unsigned char   rlen;
    char            rname[DLM_RESNAME_MAXLEN];
} vlock;

/* lock ids come from the DLM; the table maps them to our state for $DEQ,
 * conversions and parent checks */
#define HBUCKETS 1024
static vlock          *g_tab[HBUCKETS];
static pthread_mutex_t g_lm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_lc = PTHREAD_COND_INITIALIZER;
static dlm_lshandle_t  g_ls;
static unsigned int    g_ls_status;
static pthread_once_t  g_ls_once = PTHREAD_ONCE_INIT;
static char            g_lsname[DLM_LOCKSPACE_LEN + 1];
static unsigned int    g_zone;
static long            g_sync_usec = 2000;

/* ================================================================== */
/*
* Function: tab_find
*
* Description: The lock with lock id lkid in the hash table of the process'
*              locks, or NULL (also for lkid 0, which is never a lock id).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lkid       uint32_t  -               IN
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
static vlock *tab_find(uint32_t lkid)
{
    vlock *v;
    if (!lkid) return NULL;
    for (v = g_tab[lkid % HBUCKETS]; v; v = v->hnext)
        if (v->lkid == lkid) return v;
    return NULL;
}

/*
* Function: tab_add
*
* Description: Puts the lock v at the head of its bucket in the hash table of
*              the process' locks.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          vlock *   -               OUT
*
* Side effects: Changes g_tab.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void tab_add(vlock *v)
{
    v->hnext = g_tab[v->lkid % HBUCKETS];
    g_tab[v->lkid % HBUCKETS] = v;
}

/*
* Function: tab_del
*
* Description: Takes the lock v out of the hash table of the process' locks;
*              nothing happens if it is not there.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          vlock *   -               IN/OUT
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
static void tab_del(vlock *v)
{
    vlock **pp;
    for (pp = &g_tab[v->lkid % HBUCKETS]; *pp; pp = &(*pp)->hnext)
        if (*pp == v) { *pp = v->hnext; return; }
}

/*
* Function: drop
*
* Description: remove from the table and release the parent's sub-lock count,
*              which is what lets the parent be dequeued again (SS$_SUBLOCKS)
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          vlock *   -               IN/OUT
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
static void drop(vlock *v)                  /* g_lm held                 */
{
    vlock *p;
    if (v->dropped) return;
    v->dropped = 1;
    p = tab_find(v->parid);
    tab_del(v);
    if (p && p->nsub > 0) p->nsub--;
}

/*
* Function: lk_unused
*
* Description: nobody else still looks at the lock (g_lm held)
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          vlock *   const           IN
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
static int lk_unused(const vlock *v)
{
    return !v->in_enq && !v->sync_wait && !v->deq_waiting;
}

/*
* Function: vl_free
*
* Description: release a lock's memory and its ACBs; a blocking AST that is
*              still queued is cancelled - its lock no longer exists
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          vlock *   -               IN/OUT
*
* Side effects: Through vrt$$acb_release, vrt$$zfree: changes g_astcnt,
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
static void vl_free(vlock *v)
{
    vrt$$acb_release(v->cacb, 1);
    vrt$$acb_release(v->bacb, 1);
    vrt$$zfree(g_zone, v, sizeof *v);
}

/*
* Function: map_errno
*
* Description: The OpenVMS condition value for an errno of the lock manager's
*              system calls: EINVAL is SS$_BADPARAM, ENOMEM SS$_INSFMEM, EAGAIN
*              SS$_NOTQUEUED, EDEADLK SS$_DEADLOCK, ENOENT SS$_IVLOCKID, EBUSY
*              SS$_CVTUNGRANT, EFAULT SS$_ACCVIO, EPERM and EACCES SS$_NOPRIV,
*              ETIMEDOUT SS$_TIMEOUT, ENODEV and ENOTCONN SS$_NOSUCHDEV,
*              anything else SS$_ABORT.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       e          int       -               IN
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
static unsigned int map_errno(int e)
{
    switch (e) {
    case EINVAL:    return SS$_BADPARAM;
    case ENOMEM:    return SS$_INSFMEM;
    case EAGAIN:    return SS$_NOTQUEUED;
    case EDEADLK:   return SS$_DEADLOCK;
    case ENOENT:    return SS$_IVLOCKID;
    case EBUSY:     return SS$_CVTUNGRANT;
    case EFAULT:    return SS$_ACCVIO;
    case EPERM:
    case EACCES:    return SS$_NOPRIV;
    case ETIMEDOUT: return SS$_TIMEOUT;
    case ENODEV:
    case ENOTCONN:  return SS$_NOSUCHDEV;
    default:        return SS$_ABORT;
    }
}

/*
* Function: fnv64
*
* Description: The Linux DLM has no parent locks. A sub-lock's resource name is
*              prefixed with a 64-bit hash of the parent's qualified name: the
*              same name under two different parents gives two resources, as on
*              OpenVMS, and every process's sub-locks of one parent resource
*              meet in the same child resource (sub-resources belong to the
*              resource, not to a lock). 16 hex digits keep the name within the
*              DLM's 64 bytes; two parents would have to collide in 64 bits to
*              share children.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          char *    const           IN
*       n          size_t    -               IN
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
static uint64_t fnv64(const char *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    while (n--) { h ^= (unsigned char) *p++; h *= 0x100000001b3ull; }
    return h;
}

/*
* Function: map_flags
*
* Description: The Linux DLM flags for the OpenVMS $ENQ flags f; the mapping is
*              1:1 for every flag both have, the others are handled by
*              enq_common or not at all.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          unsigned int  -               IN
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
static uint32_t map_flags(unsigned int f)
{
    uint32_t d = 0;
    if (f & LCK$M_VALBLK)    d |= DLM_LKF_VALBLK;
    if (f & LCK$M_CONVERT)   d |= DLM_LKF_CONVERT;
    if (f & LCK$M_NOQUEUE)   d |= DLM_LKF_NOQUEUE;
    if (f & LCK$M_QUECVT)    d |= DLM_LKF_QUECVT;
    if (f & LCK$M_NODLCKWT)  d |= DLM_LKF_NODLCKWT;
    if (f & LCK$M_NODLCKBLK) d |= DLM_LKF_NODLCKBLK;
    if (f & LCK$M_EXPEDITE)  d |= DLM_LKF_EXPEDITE;
    return d;
}

/* ================================================================== */
/*
* Function: ls_init
*
* Description: Once per process. An existing lockspace is opened first;
*              creating one usually needs privileges (the DLM control device),
*              so a process without them can still join a lockspace created by
*              an administrator or daemon. dlm_ls_pthread_init() starts
*              libdlm's dispatch thread, which calls comp_ast()/blk_ast()
*              asynchronously - the reason libvmsrt links the threaded libdlm.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_ls, g_ls_status, g_sync_usec and g_zone.
*               Through vrt$$named_zone: changes g_default_once,
*               g_fatal_entered, g_named, g_reg, g_strzone_once and g_zones;
*               writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       The settings read with vrt$$env_value and vrt$$env_number, not with getenv
*   2026-12-28  Bruli       Claude       A VRT_LOCKSPACE too long for a lock space: SS$_NOSUCHDEV, the DLM not asked
*
* Copyright: (C) Bruli, 2026
*
*/
static void ls_init(void)
{
    /* the name of the lock space: the one the program set, else the one of
     * the environment, else VMSRT's own */
    char env_name[DLM_LOCKSPACE_LEN + 1];
    const char *name = g_lsname;
    uint64_t usec = 0;
    int have = 0;
    if (!g_lsname[0]) {
        have = vrt$$env_value("VRT_LOCKSPACE", env_name, sizeof env_name);
        name = have == 1 ? env_name : "VMSRT";
    }
    /* 0..1 s; anything else would break the timespec arithmetic in enq_req
     * or stall SYNCSTS callers, and is ignored */
    if (vrt$$env_number("VRT_SYNCSTS_USEC", 1000000u, &usec)) g_sync_usec = (long) usec;
    g_zone = vrt$$named_zone("VRT$LOCK_ZONE", LIB$K_VM_FIXED, (int) sizeof(vlock), 64);
    if (have < 0) {
        /* A name in the environment that is longer than a lock space's can
         * be: no such lock space, as the DLM answered when it was handed the
         * name. Never VMSRT's own in its place - the program would share its
         * locks with processes it was told to keep apart from. */
        g_ls_status = SS$_NOSUCHDEV;
        return;
    }
    g_ls = dlm_open_lockspace(name);
    if (!g_ls) g_ls = dlm_create_lockspace(name, 0600);
    if (!g_ls) {
        g_ls_status = (errno == EPERM || errno == EACCES) ? SS$_NOPRIV : SS$_NOSUCHDEV;
        return;
    }
    if (dlm_ls_pthread_init(g_ls) != 0) {
        g_ls_status = SS$_ABORT;
        return;
    }
    g_ls_status = SS$_NORMAL;
}

/*
* Function: vrt$set_lockspace
*
* Description: Sets the name of the DLM lockspace the process' locks live in.
*              Only before the first $ENQ (SS$_BADCONTEXT after): switching
*              lockspaces under existing locks would leave lock ids that no
*              longer refer to anything. SS$_BADPARAM for an unreadable name,
*              SS$_IVBUFLEN for an empty or too long one.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  const           IN
*
* Side effects: Changes g_lsname.
*               Through str$analyze_sdesc: changes g_default_once,
*               g_fatal_entered, g_reg and g_strzone_once; writes files, pipes
*               or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A name descriptor STR$ does not read ends the process (was SS$_BADPARAM)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$set_lockspace(const struct dsc$descriptor *name)
{
    unsigned short len;
    char *p;
    /* a descriptor STR$ does not read is a program error: it ends the
     * process there (vrt$routines.h, "program errors"), so what comes back
     * is a name that was read */
    (void) str$analyze_sdesc(name, &len, &p);
    if (len == 0 || len > DLM_LOCKSPACE_LEN) return SS$_IVBUFLEN;
    if (g_ls) return SS$_BADCONTEXT;           /* already open           */
    vrt$$move(g_lsname, p, len);
    g_lsname[len] = '\0';
    return SS$_NORMAL;
}

/* ================================================================== */
/* callbacks from the DLM dispatch thread                             */
/* ================================================================== */
/*
* Function: lk_register
*
* Description: register a new lock under its lock id and write the id into the
*              LKSB; whichever comes first, the requester after dlm_ls_lock()
*              or comp_ast(), does it (g_lm held)
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          vlock *   -               IN/OUT
*
* Side effects: Through tab_add: changes g_tab.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void lk_register(vlock *v)
{
    /* already registered, or no id yet (only a request refused before the
     * DLM assigned one) */
    if (v->lkid || !v->dl.sb_lkid) return;
    v->lkid = v->dl.sb_lkid;
    if (v->ul) v->ul->lksb$l_lkid = v->lkid;
    tab_add(v);
}

/*
* Function: bast_release
*
* Description: deliver a blocking AST held back during a conversion (g_lm held)
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          vlock *   -               IN/OUT
*
* Side effects: Through vrt$$acb_queue: changes g_tail; signals events or other
*               threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void bast_release(vlock *v)
{
    if (!v->bast_pending) return;
    v->bast_pending = 0;
    if (v->state == LS_GRANTED && v->blkast && v->bacb)
        vrt$$acb_queue(v->bacb, v->blkast, v->astprm, v->astmode, 0);
}

/*
* Function: comp_ast
*
* Description: Completion from the DLM dispatch thread. The LKSB status,
*              granted mode and value block are updated under g_lm; event flag
*              and AST are delivered after the unlock, and only if the
*              requester is not evaluating the result itself (sync_wait). The
*              completion can arrive before dlm_ls_lock() has returned to the
*              requester. The lock is then registered here, so that the AST
*              routine finds the lock id in the LKSB and can $DEQ it - on
*              OpenVMS the id is in the LKSB before any AST is delivered.
*              -DLM_EUNLOCK is the completion of an asynchronous unlock. VMSRT never
*              issues one: $DEQ unlocks with dlm_ls_unlock_wait(), and a cancel
*              completes the cancelled request itself with -DLM_ECANCEL. Should
*              one arrive all the same, the lock is gone and is freed like any
*              other.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       arg        void *    -               IN/OUT
*
* Side effects: Signals events or other threads (pthread_cond_broadcast).
*               Through bast_release, lk_register, sys$setef, vl_free,
*               vrt$$acb_queue: changes g_astcnt, g_default_once, g_ef, g_reg,
*               g_tab and g_tail; writes files, pipes or devices; may end the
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
static void comp_ast(void *arg)
{
    vlock *v = (vlock *) arg;
    int st, deliver, dofree = 0;
    unsigned int vs, efn, mode;
    vrt$ast_rtn ast;
    vms_arg_t prm;
    vrt$$acb *acb = NULL;

    pthread_mutex_lock(&g_lm);
    st = v->dl.sb_status;
    if (st == -DLM_EUNLOCK) {
        v->state = LS_FREE;
        v->completed = 1;
        v->final = SS$_NORMAL;
        if (lk_unused(v)) {
            drop(v);
            dofree = 1;
        }
        pthread_cond_broadcast(&g_lc);
        pthread_mutex_unlock(&g_lm);
        if (dofree) vl_free(v);
        return;
    }
    lk_register(v);
    if (st == 0) {
        v->gmode = v->rqmode;
        v->state = LS_GRANTED;
        vs = SS$_NORMAL;
        if (v->want_valblk && v->ul) {
            vrt$$move(v->ul->lksb$b_valblk, v->lvb, LCK$K_VALBLKLEN);
            if (v->dl.sb_flags & DLM_SBF_VALNOTVALID) vs = SS$_VALNOTVALID;
        }
    } else {
        if (st == -EAGAIN)            vs = SS$_NOTQUEUED;
        else if (st == -EDEADLK)      vs = SS$_DEADLOCK;
        /* OpenVMS: a request removed by $DEQ completes with SS$_ABORT, one
         * removed by $DEQ/LCK$M_CANCEL with SS$_CANCEL */
        else if (st == -DLM_ECANCEL)  vs = v->cancel_is_deq ? SS$_ABORT : SS$_CANCEL;
        else                          vs = map_errno(-st);
        v->state = v->gmode >= 0 ? LS_GRANTED : LS_FREE;
    }
    v->cancel_is_deq = 0;
    v->final = vs;
    v->completed = 1;
    if (v->ul) v->ul->lksb$w_status = (unsigned short) vs;
    deliver = !v->sync_wait;
    ast = v->astadr;
    prm = v->astprm;
    efn = v->efn;
    mode = v->astmode;
    /*
     * Event flag and AST under g_lm (both locks are leaves for us, see
     * blk_ast), so that a blocking AST held back during the conversion
     * is queued after this completion AST, never before it. With sync_wait
     * the requester delivers both, in the same order (enq_req).
     */
    if (deliver) {
        acb = v->cacb;
        v->cacb = NULL;
        if (efn != EFN$C_ENF) sys$setef(efn);
        if (acb) vrt$$acb_queue(acb, ast, prm, mode, 1);
        bast_release(v);
    }
    if (v->state == LS_FREE && lk_unused(v)) {
        drop(v);
        dofree = 1;
    }
    pthread_cond_broadcast(&g_lc);
    pthread_mutex_unlock(&g_lm);
    if (dofree) vl_free(v);
}

/*
* Function: blk_ast
*
* Description: A blocking AST for a lock that is being dequeued or already gone
*              is not delivered: the routine would act on a lock id that no
*              longer exists. The manual: "locks that are converting to a new
*              mode, but that are not yet granted in the new mode, do not
*              receive blocking ASTs". The Linux DLM sends them to converting
*              locks as well; VMSRT holds such a one back and delivers it when
*              the conversion completes (comp_ast), granted or not, because the
*              lock then still blocks the other request. Dropping it instead
*              would be unsafe: the DLM does not repeat a blocking AST for the
*              same lock and mode unless the conversion is granted, so after a
*              failed or cancelled conversion the waiter could wait forever.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       arg        void *    -               IN/OUT
*
* Side effects: Through vrt$$acb_queue: changes g_tail; signals events or other
*               threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void blk_ast(void *arg)
{
    vlock *v = (vlock *) arg;
    /* queued under g_lm, so the lock (and its ACB) cannot go away
     * meanwhile; lock order g_lm -> AST lock, never the reverse */
    pthread_mutex_lock(&g_lm);
    if (v->blkast && v->bacb) {
        if (v->state == LS_GRANTED)
            vrt$$acb_queue(v->bacb, v->blkast, v->astprm, v->astmode, 0);
        else if (v->state == LS_CONVERT)
            v->bast_pending = 1;
    }
    pthread_mutex_unlock(&g_lm);
}

/* ================================================================== */
/* $ENQ / $ENQW                                                       */
/* ================================================================== */
/*
* Function: enq_req
*
* Description: cacbp / bacbp: ACBs allocated by enq_common() for the completion
*              and the blocking AST. Whatever this function attaches to the
*              lock it takes over (sets the pointer to NULL); enq_common()
*              releases what is left. rmode: the resource's access mode for a
*              new lock without parent, already computed by enq_common(); cur:
*              the caller's mode.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       wait       int               -               IN
*       efn        unsigned int      -               IN
*       lkmode     unsigned int      -               IN
*       lksb       _lksb *           -               IN/OUT
*       flags      unsigned int      -               IN
*       resnam     dsc$descriptor *  const           IN
*       parid      unsigned int      -               IN
*       astadr     vrt$ast_rtn       -               IN
*       astprm     vms_arg_t         -               IN
*       blkast     vrt$ast_rtn       -               IN
*       rmode      unsigned int      -               IN
*       rsdm_id    unsigned int      -               IN
*       cacbp      vrt$$acb **       -               IN/OUT
*       bacbp      vrt$$acb **       -               IN/OUT
*
* Side effects: Signals events or other threads (pthread_cond_broadcast).
*               Through bast_release, lk_register, str$analyze_sdesc,
*               sys$clref, sys$setef, vl_free and 3 more: changes g_astcnt,
*               g_default_once, g_ef, g_fatal_entered, g_reg, g_strzone_once,
*               g_tab, g_tail and 1 more; writes files, pipes or devices; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A resource name STR$ does not read ends the process (was SS$_BADPARAM)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int enq_req(int wait, unsigned int efn, unsigned int lkmode,
                            struct _lksb *lksb, unsigned int flags,
                            const struct dsc$descriptor *resnam,
                            unsigned int parid, vrt$ast_rtn astadr,
                            vms_arg_t astprm, vrt$ast_rtn blkast,
                            unsigned int rmode, unsigned int rsdm_id,
                            vrt$$acb **cacbp, vrt$$acb **bacbp)
{
    int sync = wait || (flags & (LCK$M_SYNCSTS | LCK$M_NOQUEUE));
    int convert = (flags & LCK$M_CONVERT) != 0, rc, e, granted, dofree = 0;
    unsigned int s, status = SS$_NORMAL, deliver = 1, setef = 1;
    uint32_t dflags;
    vlock *v;
    vrt$ast_rtn ast;
    vms_arg_t prm;
    unsigned int amode, cur = vrt$$cur_mode();
    vrt$$acb *acb = NULL;

    (void) s;
    /* the event flag is cleared at request time, as on OpenVMS, so a later
     * wait sees this request's completion */
    if (efn != EFN$C_ENF) sys$clref(efn);
    dflags = map_flags(flags);

    pthread_mutex_lock(&g_lm);
    if (convert) {
        v = tab_find(lksb->lksb$l_lkid);
        /* "the access mode associated with the lock being converted must be
         * equal to, or less privileged than, the access mode of the calling
         * process"; a more privileged lock is invisible from here */
        if (!v || v->lmode < cur) { pthread_mutex_unlock(&g_lm); return SS$_IVLOCKID; }
        if (v->state != LS_GRANTED) { pthread_mutex_unlock(&g_lm); return SS$_CVTUNGRANT; }
        /* OpenVMS writes the value block on a conversion only from PW or EX;
         * from lower modes the LKSB's block is not sent */
        if ((flags & LCK$M_VALBLK) && v->gmode >= LCK$K_PWMODE) {
            vrt$$fill(v->lvb, 0, sizeof v->lvb);
            vrt$$move(v->lvb, lksb->lksb$b_valblk, LCK$K_VALBLKLEN);
        }
        v->rqmode = (int) lkmode;
        v->state = LS_CONVERT;
        v->ul = lksb;
        v->efn = efn;
        /* the conversion's AST arguments replace the old ones, also when it
         * fails, as on OpenVMS; its ASTs run in the converting caller's
         * mode */
        v->astadr = astadr;
        v->astprm = astprm;
        v->blkast = blkast;
        v->astmode = cur;
        /* the conversion's own completion ACB; the blocking ACB stays
         * armed while blkast is given, and is disarmed without it */
        acb = v->cacb;
        v->cacb = *cacbp;
        *cacbp = NULL;
        if (blkast && !v->bacb) {
            v->bacb = *bacbp;
            *bacbp = NULL;
        } else if (!blkast && v->bacb) {
            *bacbp = v->bacb;             /* enq_common releases it */
            v->bacb = NULL;
        }
        v->want_valblk = (flags & LCK$M_VALBLK) != 0;
        v->completed = 0;
        v->sync_wait = sync;
        v->in_enq = 1;
        lksb->lksb$w_status = 0;
        pthread_mutex_unlock(&g_lm);
        vrt$$acb_release(acb, 0);         /* left over: cannot be queued */
        acb = NULL;
        rc = dlm_ls_lock(g_ls, lkmode, &v->dl, dflags, NULL, 0, 0, comp_ast, v,
                         blkast ? blk_ast : NULL, NULL);
        e = errno;
        pthread_mutex_lock(&g_lm);
        v->in_enq = 0;
        if (rc != 0) {
            /* refused at once: no completion will come. The lock is still
             * granted in its old mode - unless a $DEQ from another thread
             * took it meanwhile; that $DEQ waits for "completed". */
            if (v->state == LS_CONVERT) v->state = LS_GRANTED;
            v->sync_wait = 0;
            v->completed = 1;
            v->final = map_errno(e);
            acb = v->cacb;
            v->cacb = NULL;
            dofree = v->state == LS_FREE && lk_unused(v);
            if (dofree) drop(v);
            bast_release(v);
            pthread_cond_broadcast(&g_lc);
            pthread_mutex_unlock(&g_lm);
            vrt$$acb_release(acb, 0);
            if (dofree) vl_free(v);
            return map_errno(e);
        }
    } else {
        unsigned short rl;
        char *rn;
        vlock *par = NULL;
        size_t n;

        if (!resnam) { pthread_mutex_unlock(&g_lm); return SS$_ACCVIO; }
        /* A resource name that is no string STR$ reads is a program error
         * and ends the process there, with the lock manager's mutex held -
         * nothing in the report takes it (vrt$routines.h, "program
         * errors"). What comes back is a name that was read. */
        (void) str$analyze_sdesc(resnam, &rl, &rn);
        if (rl < 1 || rl > LCK$K_RESNAMLEN) { pthread_mutex_unlock(&g_lm); return SS$_IVBUFLEN; }
        if ((flags & LCK$M_SYSTEM) && !vrt$$has_priv(PRV$V_SYSLCK)) {
            pthread_mutex_unlock(&g_lm);
            return SS$_NOPRIV;
        }
        if (parid) {
            par = tab_find(parid);
            /*
             * A parent of a more privileged mode is invisible from here, as
             * for conversions. The manual's sentence reads the other way
             * round ("the access mode of the caller must be equal to, or
             * less privileged than the access mode associated with the
             * parent lock"); taken literally, user-mode code could queue
             * sub-locks on an executive-mode resource, which contradicts
             * acmode ("the least privileged access mode from which locks
             * can be queued on the resource"). VMSRT follows the rule that
             * keeps the resource modes consistent.
             */
            if (!par || par->lmode < cur) { pthread_mutex_unlock(&g_lm); return SS$_IVLOCKID; }
            if (par->state != LS_GRANTED && par->state != LS_CONVERT) {
                pthread_mutex_unlock(&g_lm);
                return SS$_PARNOTGRANT;
            }
        }
        v = (vlock *) vrt$$zalloc(g_zone, sizeof *v);
        if (!v) { pthread_mutex_unlock(&g_lm); return SS$_INSFMEM; }
        v->gmode = -1;
        v->rqmode = (int) lkmode;
        v->state = LS_WAIT;
        v->dl.sb_lvbptr = v->lvb;
        v->ul = lksb;
        v->efn = efn;
        v->astadr = astadr;
        v->astprm = astprm;
        v->blkast = blkast;
        v->rmode = par ? par->rmode : rmode;
        v->lmode = cur;
        v->astmode = cur;
        v->cacb = *cacbp;
        *cacbp = NULL;
        if (blkast) {
            v->bacb = *bacbp;
            *bacbp = NULL;
        }
        v->want_valblk = (flags & LCK$M_VALBLK) != 0;
        v->sync_wait = sync;
        v->in_enq = 1;
        v->parid = parid;
        /*
         * Name qualification as on OpenVMS: by UIC group (here the Linux
         * gid), so that different groups do not see each other's
         * resources; LCK$M_SYSTEM (needs SYSLCK) is system-wide; a resource
         * domain adds its id; a sub-lock is qualified by its parent instead
         * (see fnv64); and every name by the resource's access mode
         * (M0..M3; for a sub-lock it is the parent's, already part of the
         * hash, and kept only so that every name has the same shape).
         * The prefixes keep the name spaces disjoint; the longest qualified
         * name (group, domain, mode, 31 characters) is 54 bytes, within the
         * DLM's 64.
         *
         * The qualification, letter for letter what snprintf made of it
         * (the processes of a lock space, and the nodes of a farm, know a
         * resource by this name):
         *
         *   a sub-lock      P<hash of the parent's name, 16 digits>/M<mode>/
         *   system-wide     S[/D<domain>]/M<mode>/
         *   by group        G<gid>[/D<domain>]/M<mode>/
         *
         * hash, domain and gid in hexadecimal, lower case (%016llx, %x), the
         * mode in decimal (%u). At most 23 bytes: one letter, two numbers of
         * eight digits with "/D" between them, "/M", the mode's one digit
         * and a slash - or the letter, sixteen digits, "/M", the digit and
         * the slash.
         */
        {
            vrt$$line q;
            q.n = 0;
            if (par) {
                vrt$$line_text(&q, "P");
                vrt$$line_hex_lower(&q, fnv64(par->rname, par->rlen), 16);
            } else if (flags & LCK$M_SYSTEM) {
                vrt$$line_text(&q, "S");
            } else {
                vrt$$line_text(&q, "G");
                vrt$$line_hex_lower(&q, (unsigned int) getgid(), 1);
            }
            if (!par && rsdm_id) {
                vrt$$line_text(&q, "/D");
                vrt$$line_hex_lower(&q, rsdm_id, 1);
            }
            vrt$$line_text(&q, "/M");
            vrt$$line_num(&q, v->rmode, 10);
            vrt$$line_text(&q, "/");
            n = q.n;
            vrt$$move(v->rname, q.b, n);
        }
        vrt$$move(v->rname + n, rn, rl);
        v->rlen = (unsigned char) (n + rl);
        if (par) par->nsub++;
        /* status 0 = not yet complete; the lock id is written as soon as
         * the DLM has queued the request, before it is granted and before
         * any AST, as on OpenVMS (lk_register) */
        lksb->lksb$w_status = 0;
        lksb->lksb$l_lkid = 0;
        pthread_mutex_unlock(&g_lm);

        rc = dlm_ls_lock(g_ls, lkmode, &v->dl, dflags, v->rname, v->rlen, 0,
                         comp_ast, v, blkast ? blk_ast : NULL, NULL);
        e = errno;
        pthread_mutex_lock(&g_lm);
        v->in_enq = 0;
        if (rc != 0) {
            /* refused synchronously: no completion comes, nothing was
             * registered */
            if (par && par->nsub > 0) par->nsub--;
            pthread_mutex_unlock(&g_lm);
            vl_free(v);
            return map_errno(e);
        }
        lk_register(v);
    }
    /*
     * Gone before dlm_ls_lock() returned: refused asynchronously, or
     * granted and dequeued again by its own completion AST or another
     * thread. comp_ast() already delivered the result; the memory was left
     * to us because in_enq was set - or to a $DEQ still waiting for its
     * cancel.
     */
    if (v->state == LS_FREE && !v->sync_wait) {
        dofree = lk_unused(v);
        drop(v);
        pthread_mutex_unlock(&g_lm);
        if (dofree) vl_free(v);
        return SS$_NORMAL;
    }

    if (!sync) {
        pthread_mutex_unlock(&g_lm);
        return SS$_NORMAL;
    }

    /*
     * The Linux DLM always completes through the callback, even when the lock
     * is granted at once. $ENQW and NOQUEUE wait for that callback (NOQUEUE is
     * answered at once by the DLM, granted or -EAGAIN), so $ENQ can return
     * SS$_NOTQUEUED in R0 as OpenVMS does. SYNCSTS approximates "granted
     * synchronously" with a short window (VRT_SYNCSTS_USEC): granted within it
     * -> SS$_SYNCH, no AST, no event flag; otherwise the completion is
     * delivered later as usual. Either outcome is correct for OpenVMS code;
     * the window only decides which one. CLOCK_REALTIME is the condition
     * variable's clock; a clock step changes only the length of the window.
     */
    /* ---- synchronous evaluation (ENQW, NOQUEUE, SYNCSTS) -------------- */
    if (wait || (flags & LCK$M_NOQUEUE)) {
        while (!v->completed) pthread_cond_wait(&g_lc, &g_lm);
    } else {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += g_sync_usec * 1000L;
        ts.tv_sec += ts.tv_nsec / 1000000000L;
        ts.tv_nsec %= 1000000000L;
        while (!v->completed)
            if (pthread_cond_timedwait(&g_lc, &g_lm, &ts) != 0) break;
    }
    if (!v->completed) {                     /* not granted "immediately" */
        v->sync_wait = 0;
        pthread_mutex_unlock(&g_lm);
        return SS$_NORMAL;
    }
    granted = v->final == SS$_NORMAL || v->final == SS$_VALNOTVALID;
    if (granted && (flags & LCK$M_SYNCSTS)) {
        status = SS$_SYNCH;
        deliver = 0;
        setef = 0;
    /* not queued: no AST (the status is in R0). The manual does not say
     * what happens to the event flag; VMSRT sets it, so that a caller that
     * waits on it does not hang */
    } else if (v->final == SS$_NOTQUEUED) {
        status = SS$_NOTQUEUED;
        deliver = 0;
    }
    v->sync_wait = 0;
    ast = v->astadr;
    prm = v->astprm;
    amode = v->astmode;
    acb = v->cacb;                        /* delivered or given back */
    v->cacb = NULL;
    /* as in comp_ast: event flag, completion AST, then a held-back
     * blocking AST, all under g_lm */
    if (setef && efn != EFN$C_ENF) sys$setef(efn);
    if (deliver && acb) {
        vrt$$acb_queue(acb, ast, prm, amode, 1);
        acb = NULL;
    }
    bast_release(v);
    /* cancelled or dequeued: a $DEQ still waiting for the cancel frees it */
    if (v->state == LS_FREE) {
        dofree = lk_unused(v);
        drop(v);
    }
    pthread_mutex_unlock(&g_lm);
    vrt$$acb_release(acb, 0);             /* SS$_SYNCH, SS$_NOTQUEUED */
    if (dofree) vl_free(v);
    return status;
}

/*
* Function: enq_common
*
* Description: Argument checks first, then the ACBs (the only point where an
*              AST quota or memory shortage can still be reported to the
*              caller), then the request (enq_req). ACBs that the request did
*              not take over are released here.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       wait       int               -               IN
*       efn        unsigned int      -               IN
*       lkmode     unsigned int      -               IN
*       lksb       _lksb *           -               IN/OUT
*       flags      unsigned int      -               IN
*       resnam     dsc$descriptor *  const           IN
*       parid      unsigned int      -               IN
*       astadr     vrt$ast_rtn       -               IN
*       astprm     vms_arg_t         -               IN
*       blkast     vrt$ast_rtn       -               IN
*       acmode     unsigned int      -               IN
*       rsdm_id    unsigned int      -               IN
*
* Side effects: Through enq_req, vrt$$acb_alloc, vrt$$acb_release: changes
*               g_astcnt, g_default_once, g_ef, g_fatal_entered, g_reg,
*               g_strzone_once, g_tab, g_tail and 1 more; writes files, pipes
*               or devices; signals events or other threads; may end the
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
static unsigned int enq_common(int wait, unsigned int efn, unsigned int lkmode,
                               struct _lksb *lksb, unsigned int flags,
                               const struct dsc$descriptor *resnam,
                               unsigned int parid, vrt$ast_rtn astadr,
                               vms_arg_t astprm, vrt$ast_rtn blkast,
                               unsigned int acmode, unsigned int rsdm_id)
{
    vrt$$acb *cacb = NULL, *bacb = NULL;
    unsigned int s;

    if (!lksb) return SS$_ACCVIO;
    if (lkmode > LCK$K_EXMODE) return SS$_BADPARAM;
    if ((s = (unsigned int) vrt$$efn_check(efn)) != 0) return s;
    if (flags & LCK$M_XVALBLK) return SS$_UNSUPPORTED;
    /* the DLM accepts EXPEDITE only for NL requests */
    if ((flags & LCK$M_EXPEDITE) && lkmode != LCK$K_NLMODE) return SS$_UNSUPPORTED;
    /* the resource's mode: the least privileged of acmode and the caller's
     * mode, so that no caller creates a resource more privileged than
     * itself (a sub-lock's is replaced by its parent's in enq_req) */
    if (acmode > PSL$C_USER) acmode = PSL$C_USER;
    if (acmode < vrt$$cur_mode()) acmode = vrt$$cur_mode();
    pthread_once(&g_ls_once, ls_init);
    if (!VRT$OK(g_ls_status)) return g_ls_status;
    if (astadr && !VRT$OK(s = vrt$$acb_alloc(&cacb))) return s;
    if (blkast && !VRT$OK(s = vrt$$acb_alloc(&bacb))) {
        vrt$$acb_release(cacb, 0);
        return s;
    }
    s = enq_req(wait, efn, lkmode, lksb, flags, resnam, parid, astadr,
                astprm, blkast, acmode, rsdm_id, &cacb, &bacb);
    vrt$$acb_release(cacb, 0);
    vrt$$acb_release(bacb, 1);
    return s;
}

/*
* Function: sys$enq
*
* Description: $ENQ: queues a request for a lock on the resource resnam, or a
*              conversion of the lock in lksb, and returns without waiting for
*              it to be granted; completion is reported by event flag efn, the
*              status block lksb and the AST astadr (see enq_common).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       efn        unsigned int      -               IN
*       lkmode     unsigned int      -               IN
*       lksb       _lksb *           -               IN/OUT
*       flags      unsigned int      -               IN
*       resnam     dsc$descriptor *  const           IN
*       parid      unsigned int      -               IN
*       astadr     vrt$ast_rtn       -               IN
*       astprm     vms_arg_t         -               IN
*       blkast     vrt$ast_rtn       -               IN
*       acmode     unsigned int      -               IN
*       rsdm_id    unsigned int      -               IN
*
* Side effects: Through enq_common: changes g_astcnt, g_default_once, g_ef,
*               g_fatal_entered, g_reg, g_strzone_once, g_tab, g_tail and 1
*               more; writes files, pipes or devices; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$enq(unsigned int efn, unsigned int lkmode, struct _lksb *lksb,
                     unsigned int flags, const struct dsc$descriptor *resnam,
                     unsigned int parid, vrt$ast_rtn astadr, vms_arg_t astprm,
                     vrt$ast_rtn blkast, unsigned int acmode,
                     unsigned int rsdm_id)
{
    return enq_common(0, efn, lkmode, lksb, flags, resnam, parid, astadr,
                      astprm, blkast, acmode, rsdm_id);
}

/*
* Function: sys$enqw
*
* Description: $ENQW: as $ENQ, but waits until the request is granted or has
*              failed (see enq_common).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       efn        unsigned int      -               IN
*       lkmode     unsigned int      -               IN
*       lksb       _lksb *           -               IN/OUT
*       flags      unsigned int      -               IN
*       resnam     dsc$descriptor *  const           IN
*       parid      unsigned int      -               IN
*       astadr     vrt$ast_rtn       -               IN
*       astprm     vms_arg_t         -               IN
*       blkast     vrt$ast_rtn       -               IN
*       acmode     unsigned int      -               IN
*       rsdm_id    unsigned int      -               IN
*
* Side effects: Through enq_common: changes g_astcnt, g_default_once, g_ef,
*               g_fatal_entered, g_reg, g_strzone_once, g_tab, g_tail and 1
*               more; writes files, pipes or devices; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$enqw(unsigned int efn, unsigned int lkmode, struct _lksb *lksb,
                      unsigned int flags, const struct dsc$descriptor *resnam,
                      unsigned int parid, vrt$ast_rtn astadr, vms_arg_t astprm,
                      vrt$ast_rtn blkast, unsigned int acmode,
                      unsigned int rsdm_id)
{
    return enq_common(1, efn, lkmode, lksb, flags, resnam, parid, astadr,
                      astprm, blkast, acmode, rsdm_id);
}

/* ================================================================== */
/* $DEQ                                                               */
/* ================================================================== */
/*
* Function: deq_one
*
* Description: $DEQ is synchronous, as on OpenVMS: when it returns, the lock is
*              gone. A parent with sub-locks is refused (SS$_SUBLOCKS). A
*              request that is still waiting or converting is cancelled first;
*              the requester's AST gets SS$_ABORT. If the DLM grants it just
*              before the cancel arrives (EBUSY), the grant is awaited and the
*              granted lock dequeued: the requester sees its completion, then
*              the lock is gone. The value block is written only from PW or EX
*              (which also clears an invalid mark, in the DLM as on OpenVMS);
*              LCK$M_INVVALBLK marks it invalid, so the next holder sees
*              SS$_VALNOTVALID, and is likewise ignored below PW. A lock of a
*              more privileged mode than `mode` (the caller's) cannot be
*              dequeued from there: SS$_IVLOCKID, as if it did not exist.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       lkid       uint32_t      -               IN
*       valblk     void *        const           IN
*       flags      unsigned int  -               IN
*       mode       unsigned int  -               IN
*
* Side effects: Signals events or other threads (pthread_cond_broadcast).
*               Through vl_free: changes g_astcnt, g_default_once and g_reg;
*               writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int deq_one(uint32_t lkid, const void *valblk, unsigned int flags,
                            unsigned int mode)
{
    vlock *v;
    uint32_t dflags = 0;
    int rc, e;

    pthread_mutex_lock(&g_lm);
    v = tab_find(lkid);
    if (!v || v->state == LS_DEQ || v->state == LS_FREE || v->lmode < mode) {
        pthread_mutex_unlock(&g_lm);
        return SS$_IVLOCKID;
    }
    if (v->nsub > 0) { pthread_mutex_unlock(&g_lm); return SS$_SUBLOCKS; }
    if (v->state == LS_WAIT || v->state == LS_CONVERT) {
        /* dequeue a pending request: cancel it, requester gets SS$_ABORT */
        v->cancel_is_deq = 1;
        v->completed = 0;
        v->deq_waiting = 1;
        pthread_mutex_unlock(&g_lm);
        rc = dlm_ls_unlock(g_ls, lkid, DLM_LKF_CANCEL, &v->dl, v);
        e = errno;
        pthread_mutex_lock(&g_lm);
        /* cancelled (the completion follows) or granted meanwhile (EBUSY:
         * the grant's completion follows or has arrived): either way wait
         * for it, so that no completion runs on a freed lock */
        if (rc == 0 || e == EBUSY)
            while (!v->completed) pthread_cond_wait(&g_lc, &g_lm);
        v->deq_waiting = 0;
        v->cancel_is_deq = 0;
        if (rc != 0 && e != EBUSY) {
            pthread_mutex_unlock(&g_lm);
            return map_errno(e);
        }
        if (v->state == LS_FREE) {
            /* cancelled; a requester still in $ENQW frees it itself */
            int dofree = lk_unused(v);
            drop(v);
            pthread_mutex_unlock(&g_lm);
            if (dofree) vl_free(v);
            return SS$_NORMAL;
        }
    }
    if (valblk && v->gmode >= LCK$K_PWMODE) {
        vrt$$fill(v->lvb, 0, sizeof v->lvb);
        vrt$$move(v->lvb, valblk, LCK$K_VALBLKLEN);
        dflags |= DLM_LKF_VALBLK;
    }
    if ((flags & LCK$M_INVVALBLK) && v->gmode >= LCK$K_PWMODE) dflags |= DLM_LKF_IVVALBLK;
    v->state = LS_DEQ;
    pthread_mutex_unlock(&g_lm);
    rc = dlm_ls_unlock_wait(g_ls, lkid, dflags, &v->dl);
    e = errno;
    pthread_mutex_lock(&g_lm);
    if (rc != 0) {
        v->state = LS_GRANTED;
        pthread_mutex_unlock(&g_lm);
        return map_errno(e);
    }
    drop(v);
    v->state = LS_FREE;
    {
        /* a requester still in enq_req() (we were called from its
         * completion AST or another thread) frees it when it gets there */
        int dofree = lk_unused(v);
        pthread_cond_broadcast(&g_lc);
        pthread_mutex_unlock(&g_lm);
        if (dofree) vl_free(v);       /* cancels a still queued blocking AST */
    }
    return SS$_NORMAL;
}

/*
* Function: is_descendant
*
* Description: 1 if the lock v is a sub-lock of the lock root at any depth,
*              else 0. The depth limit of 64 only guards against a cycle in a
*              damaged table; real sub-lock trees are far shallower.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          vlock *   -               IN/OUT
*       root       uint32_t  -               IN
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
static int is_descendant(vlock *v, uint32_t root)
{
    int depth = 0;
    while (v && v->parid && depth++ < 64) {
        if (v->parid == root) return 1;
        v = tab_find(v->parid);
    }
    return 0;
}

/*
* Function: deq_all
*
* Description: Children before parents (a parent with sub-locks cannot be
*              dequeued): each round dequeues one lock without sub-locks, then
*              scans again because the table changed while g_lm was released.
*              Quadratic, but LCK$M_DEQALL is rare (image rundown). Only locks
*              of access mode `mode` or a less privileged one are dequeued, as
*              on OpenVMS; a parent whose remaining sub-locks belong to a more
*              privileged mode stays.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       root       uint32_t      -               IN
*       flags      unsigned int  -               IN
*       mode       unsigned int  -               IN
*
* Side effects: Through deq_one: changes g_astcnt, g_default_once and g_reg;
*               writes files, pipes or devices; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int deq_all(uint32_t root, unsigned int flags, unsigned int mode)
{
    for (;;) {
        uint32_t pick = 0;
        int i;
        vlock *r;
        pthread_mutex_lock(&g_lm);
        r = root ? tab_find(root) : NULL;
        if (root && (!r || r->lmode < mode)) {
            pthread_mutex_unlock(&g_lm);
            return SS$_IVLOCKID;
        }
        for (i = 0; i < HBUCKETS && !pick; i++) {
            vlock *v;
            for (v = g_tab[i]; v; v = v->hnext) {
                if (v->nsub > 0 || v->state == LS_DEQ || v->state == LS_FREE ||
                    v->lmode < mode) continue;
                if (root ? is_descendant(v, root) : 1) { pick = v->lkid; break; }
            }
        }
        pthread_mutex_unlock(&g_lm);
        if (!pick) return SS$_NORMAL;
        deq_one(pick, NULL, flags & LCK$M_INVVALBLK, mode);
    }
}

/*
* Function: deq_cancel
*
* Description: LCK$M_CANCEL removes only a pending request; a granted lock
*              stays and the caller gets SS$_CANCELGRANT, as on OpenVMS
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       lkid       uint32_t      -               IN
*       mode       unsigned int  -               IN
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
static unsigned int deq_cancel(uint32_t lkid, unsigned int mode)
{
    vlock *v;
    int rc;
    pthread_mutex_lock(&g_lm);
    v = tab_find(lkid);
    if (!v || v->lmode < mode) { pthread_mutex_unlock(&g_lm); return SS$_IVLOCKID; }
    if (v->state == LS_GRANTED) { pthread_mutex_unlock(&g_lm); return SS$_CANCELGRANT; }
    if (v->state != LS_WAIT && v->state != LS_CONVERT) {
        pthread_mutex_unlock(&g_lm);
        return SS$_IVLOCKID;
    }
    v->cancel_is_deq = 0;
    pthread_mutex_unlock(&g_lm);
    rc = dlm_ls_unlock(g_ls, lkid, DLM_LKF_CANCEL, &v->dl, v);
    if (rc != 0) return errno == EBUSY ? SS$_CANCELGRANT : map_errno(errno);
    return SS$_NORMAL;
}

/*
* Function: sys$deq
*
* Description: $DEQ: dequeues the lock lkid (deq_one), all locks of the access
*              mode acmode and below the parent lkid (LCK$M_DEQALL), or cancels
*              a pending request (LCK$M_CANCEL). acmode is maximized with the
*              caller's mode, so no caller reaches locks of a more privileged
*              mode.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       lkid       unsigned int  -               IN
*       valblk     void *        -               IN/OUT
*       acmode     unsigned int  -               IN
*       flags      unsigned int  -               IN
*
* Side effects: Through deq_all, deq_one: changes g_astcnt, g_default_once and
*               g_reg; writes files, pipes or devices; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sys$deq(unsigned int lkid, void *valblk, unsigned int acmode,
                     unsigned int flags)
{
    unsigned int cur = vrt$$cur_mode();
    pthread_once(&g_ls_once, ls_init);
    if (!VRT$OK(g_ls_status)) return g_ls_status;
    if (acmode > PSL$C_USER) acmode = PSL$C_USER;
    if (acmode < cur) acmode = cur;
    if (flags & LCK$M_DEQALL) return deq_all(lkid, flags, acmode);
    if (flags & LCK$M_CANCEL) return deq_cancel(lkid, cur);
    return deq_one(lkid, valblk, flags, cur);
}

VRT$UPPER(sys$enq,  SYS$ENQ);
VRT$UPPER(sys$enqw, SYS$ENQW);
VRT$UPPER(sys$deq,  SYS$DEQ);
VRT$UPPER(vrt$set_lockspace, VRT$SET_LOCKSPACE);
