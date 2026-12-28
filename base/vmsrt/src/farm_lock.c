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
 * farm_lock.c - the distributed lock manager of the farm (vrt_farm.h has
 * the OpenVMS definitions it follows), and the libdlm interface $ENQ
 * (enq.c) uses on it (vrt_dlm.h).
 *
 * Three roles on every node:
 *   - owner: the locks of this node's process (farm_olk); every request
 *     goes to the resource's master, which this node learns from the
 *     resource's directory node the first time;
 *   - directory node: for the resources whose name hashes to it, which
 *     node masters them (farm_dir). The first node that asks becomes the
 *     master - the node that takes a resource's first lock masters it, as
 *     on VMS;
 *   - master: the resources it masters (farm_res) with their value block
 *     and the queues of all locks on them (farm_mlk): granted, converting,
 *     waiting. The rules of the queues are those of $ENQ: conversions
 *     before new requests, both in order of arrival, a request granted
 *     when it is compatible with every granted lock and none before it
 *     waits; LCK$M_NOQUEUE refused when it cannot be granted at once;
 *     blocking ASTs to the holders that stand in the way.
 *
 * The rebuild after every state transition (vrt$$lock_commit):
 *   A  every master drops the locks of its resources - first noting, per
 *      resource, whether a departed node held one in PW or EX: then its
 *      value block is no longer valid - and keeps the resources and their
 *      value blocks; the directory is emptied everywhere (the members, and
 *      so the directory nodes, changed); every master registers its
 *      resources with their directory nodes anew (M_DIRREG), then tells
 *      every member it is done (M_DIRDONE);
 *   B  once a node has every member's M_DIRDONE, it sends each of its
 *      locks to its master (M_REBUILD), always asking the directory first:
 *      a master that stayed has registered there, for a resource whose
 *      master left the first node to ask becomes the new master; then
 *      M_REBUILT to every member. Two nodes may both register one resource
 *      after a remastering a transition cut short (below): the directory
 *      takes the one with the newer value block, the other gets no locks
 *      and lets the resource go;
 *   C  once a node has every member's M_REBUILT (and the hold of a
 *      departed node is over, vrt_farm.h), each of its resources gets its
 *      value block - the master's own, or the highest of its holders in
 *      PR, PW or EX, or none and SS$_VALNOTVALID - and its queues are
 *      worked; the node runs again (F_RUNNING).
 * Every lock message carries the transition it was sent in; one from an
 * earlier transition is dropped - the rebuild has replaced what it said.
 * Messages that may change the lock database wait (farm_defer) while the
 * node rebuilds or has no quorum.
 *
 * Remastering (VMS's lock remastering): every FARM_BALANCE_MS a master
 * looks at the requests each node made on each of its resources; a
 * resource that another node used at least FARM_REMASTER_MIN times and
 * more than twice as often as the master itself, and on which nothing
 * waits, moves there:
 *   1  the master sends the resource - value block, all locks - to the
 *      node (M_RMASTER) and holds every request for it that arrives;
 *   2  the node takes it, tells the directory (M_DIRMOVE) and every node
 *      with a lock on it (M_NEWMASTER), and the old master (M_RMASTERED);
 *   3  the old master answers what it held: a request with M_NOTMASTER
 *      and the new master's id, a release by passing it on (M_FWD); the
 *      resource stays as a tombstone, for messages still on the way,
 *      until the next transition or FARM_TOMB_MS.
 * A transition in the middle loses nothing: every message carries its
 * transition, the rebuild sends every lock anew through the directory.
 *
 * A release that writes the value block (or marks it not valid) stays
 * with its owner (O_RELEASED) until the master confirms it (M_RELEASED);
 * a transition before that sends it with the rebuild, and the master
 * takes its value block if it is newer than its own - a value written
 * just before a transition is not lost.
 *
 * Messages to this node itself go through a queue of their own (self_*),
 * worked when the routine that sent them is done: no handler ever runs
 * inside another.
 */
#include "vrt_farm.h"

static const int COMPAT[6][6] = {
    /*        NL CR CW PR PW EX */
    /* NL */ { 1, 1, 1, 1, 1, 1 },
    /* CR */ { 1, 1, 1, 1, 1, 0 },
    /* CW */ { 1, 1, 1, 0, 0, 0 },
    /* PR */ { 1, 1, 0, 1, 0, 0 },
    /* PW */ { 1, 1, 0, 0, 0, 0 },
    /* EX */ { 1, 0, 0, 0, 0, 0 },
};

/* a lockspace: its name qualifies every resource name in it */
typedef struct {
    vrt$$farm   *f;
    unsigned int nlen;
    char         name[DLM_LOCKSPACE_LEN + 1];
} farm_ls;

static void self_drain(vrt$$farm *f);
static void owner_go(vrt$$farm *f, farm_olk *o);
static void rebuild_send(vrt$$farm *f, farm_olk *o);

/*
* Function: hix
*
* Description: The hash bucket of a resource name (FNV-1a).
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       name       unsigned char *  const           IN
*       n          unsigned int     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int hix(const unsigned char *name, unsigned int n)
{
    uint64_t h = 1469598103934665603ULL;
    unsigned int i;
    for (i = 0; i < n; i++) {
        h ^= name[i];
        h *= 1099511628211ULL;
    }
    return (unsigned int) (h % FARM_HASH);
}

/*
* Function: same_name
*
* Description: Whether the names a (an bytes) and b (bn bytes) are the same.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       a          unsigned char *  const           IN
*       an         unsigned int     -               IN
*       b          unsigned char *  const           IN
*       bn         unsigned int     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static int same_name(const unsigned char *a, unsigned int an, const unsigned char *b, unsigned int bn)
{
    return an == bn && vrt$$bcmp(a, b, an) == 0;
}

/* ---- the dispatch thread --------------------------------------------------- */

/*
* Function: ev_new
*
* Description: An event for the dispatch thread, appended to f's queue (f->m
*              held); NULL without memory - an event that cannot be made is
*              lost, as the request that waits for it would wait for ever, so
*              the queue's memory comes from the farm's zone, which grows.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       kind       int          -               IN
*
* Side effects: Through vrt$$cond_signal, vrt$$zalloc: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; signals
*               events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_ev *ev_new(vrt$$farm *f, int kind)
{
    farm_ev *e = (farm_ev *) vrt$$zalloc(f->zone, sizeof *e);
    if (!e) return NULL;
    e->kind = kind;
    if (f->ev_t) f->ev_t->next = e;
    else f->ev_h = e;
    f->ev_t = e;
    vrt$$cond_signal(&f->ev_cv);
    return e;
}

/*
* Function: ev_ast
*
* Description: A completion AST (lksb given: status, flags, lock id, and the
*              value block val if lvb) or a blocking AST (lksb NULL) for the
*              dispatch thread (f->m held). libdlm fills the lock status block
*              in its own thread just before it calls the routine; so does
*              this.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       f          vrt$$farm *       -               IN/OUT
*       fn         void (*)(void *)  -               IN
*       arg        void *            -               IN/OUT
*       lksb       dlm_lksb *        -               IN/OUT
*       status     int               -               IN
*       sbflags    int               -               IN
*       lkid       uint32_t          -               IN
*       val        unsigned char *   const           IN
*
* Side effects: Through ev_new: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ev_ast(vrt$$farm *f, void (*fn)(void *), void *arg, struct dlm_lksb *lksb, int status, int sbflags,
                   uint32_t lkid, const unsigned char *val)
{
    farm_ev *e;
    if (!fn) return;
    e = ev_new(f, EV_AST);
    if (!e) return;
    e->fn = fn;
    e->arg = arg;
    e->lksb = lksb;
    e->status = status;
    e->sbflags = sbflags;
    e->lkid = lkid;
    if (val) {
        e->lvb = 1;
        vrt$$move(e->val, val, FARM_LVBLEN);
    }
}

/*
* Function: vrt$$lock_post_text
*
* Description: A configuration to keep (EV_SAVE) or a console message (EV_MSG)
*              for the dispatch thread (f->m held), with a copy of the text.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       kind       int          -               IN
*       text       char *       const           IN
*       len        size_t       -               IN
*
* Side effects: Through ev_new, vrt$$zalloc, vrt$$zfree: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$lock_post_text(vrt$$farm *f, int kind, const char *text, size_t len)
{
    farm_ev *e;
    char *t = (char *) vrt$$zalloc(f->zone, len + 1);
    if (!t) return;
    e = ev_new(f, kind);
    if (!e) {
        vrt$$zfree(f->zone, t, len + 1);
        return;
    }
    vrt$$move(t, text, len);
    e->text = t;
    e->tlen = len;
}

/*
* Function: vrt$$lock_post_watch
*
* Description: The AST of VRT$FARM_WATCH, if one is asked for, for the dispatch
*              thread (f->m held).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Through ev_new: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$lock_post_watch(vrt$$farm *f)
{
    if (f->watch) (void) ev_new(f, EV_WATCH);
}

/*
* Function: VRT$THREAD_RTN
*
* Description: The dispatch thread of node f: takes its events in order and,
*              without the node's lock, fills a lock status block and calls a
*              completion or blocking AST routine, hands a configuration to the
*              save routine and a console message to the message routine
*              (without one: the standard error stream), or queues the AST of
*              VRT$FARM_WATCH. Ends when the node stops and the queue is empty.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       dispatch             -               IN
*       arg                  -               IN
*
* Side effects: Through vrt$$ast_queue, vrt$$cond_broadcast, vrt$$line_write,
*               vrt$$zfree: changes g_astcnt, g_default_once, g_reg, g_tail and
*               t_zstatus; writes files, pipes or devices; signals events or
*               other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*   2026-12-28  Bruli       Claude       A message nobody takes: by vrt$$line_write, not by fprintf
*
* Copyright: (C) Bruli, 2026
*
*/
static VRT$THREAD_RTN(dispatch, arg)
{
    vrt$$farm *f = (vrt$$farm *) arg;
    vrt$$mutex_lock(&f->m);
    for (;;) {
        farm_ev *e;
        while (!f->ev_h && !f->ev_stop) vrt$$cond_wait(&f->ev_cv, &f->m);
        if (!f->ev_h) break;
        e = f->ev_h;
        f->ev_h = e->next;
        if (!f->ev_h) f->ev_t = NULL;
        f->ev_running = 1;
        vrt$$mutex_unlock(&f->m);
        if (e->kind == EV_AST) {
            if (e->lksb) {
                e->lksb->sb_status = e->status;
                e->lksb->sb_flags = (char) e->sbflags;
                e->lksb->sb_lkid = e->lkid;
                if (e->lvb && e->lksb->sb_lvbptr) vrt$$move(e->lksb->sb_lvbptr, e->val, FARM_LVBLEN);
            }
            e->fn(e->arg);
        } else if (e->kind == EV_SAVE || e->kind == EV_MSG) {
            vrt$farm_rtn r = e->kind == EV_SAVE ? f->save : f->msg;
            struct dsc$descriptor d;
            d.dsc$w_length = (unsigned short) (e->tlen > 0xFFFFu ? 0xFFFFu : e->tlen);
            d.dsc$b_dtype = DSC$K_DTYPE_T;
            d.dsc$b_class = DSC$K_CLASS_S;
            d.dsc$a_pointer = e->text;
            if (r) {
                r(&d, f->prm);
            } else if (e->kind == EV_MSG) {
                /* a program without a message routine: the message to the
                 * standard error stream, by the system's write */
                vrt$$line l;
                l.n = 0;
                vrt$$line_bytes(&l, e->text, d.dsc$w_length);
                vrt$$line_write(&l, 2);
            }
        } else if (e->kind == EV_WATCH) {
            vrt$ast_rtn w;
            vms_arg_t p;
            vrt$$mutex_lock(&f->m);
            w = f->watch;
            p = f->watch_prm;
            vrt$$mutex_unlock(&f->m);
#ifdef _WIN32
            /* the AST machinery (ast.c) is not part of the Windows build
             * yet: the routine is called here, on the dispatch thread, as
             * a completion AST would be called for $ENQ */
            if (w) w(p);
#else
            if (w) (void) vrt$$ast_queue(w, p, PSL$C_USER);
#endif
        }
        vrt$$mutex_lock(&f->m);
        if (e->text) vrt$$zfree(f->zone, e->text, e->tlen + 1);
        vrt$$zfree(f->zone, e, sizeof *e);
        f->ev_running = 0;
        vrt$$cond_broadcast(&f->cv);
    }
    f->ev_started = 0;
    vrt$$cond_broadcast(&f->cv);
    vrt$$mutex_unlock(&f->m);
    VRT$THREAD_END;
}

/*
* Function: vrt$$lock_start_dispatch
*
* Description: Starts node f's dispatch thread. SS$_INSFMEM if it cannot be
*              started.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Through vrt$$thread_start: starts threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$lock_start_dispatch(vrt$$farm *f)
{
    vrt$$mutex_lock(&f->m);
    f->ev_stop = 0;
    f->ev_started = 1;
    vrt$$mutex_unlock(&f->m);
    if (!vrt$$thread_start(dispatch, f)) {
        vrt$$mutex_lock(&f->m);
        f->ev_started = 0;
        vrt$$mutex_unlock(&f->m);
        return SS$_INSFMEM;
    }
    return SS$_NORMAL;
}

/*
* Function: vrt$$lock_stop_dispatch
*
* Description: Ends node f's dispatch thread once its queue is empty, and waits
*              for it.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Through vrt$$cond_broadcast: signals events or other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$lock_stop_dispatch(vrt$$farm *f)
{
    vrt$$mutex_lock(&f->m);
    f->ev_stop = 1;
    vrt$$cond_broadcast(&f->ev_cv);
    while (f->ev_started) vrt$$cond_wait(&f->cv, &f->m);
    vrt$$mutex_unlock(&f->m);
}

/* ---- the tables ------------------------------------------------------------ */

/*
* Function: olk_find
*
* Description: This node's lock with the id lkid, or NULL (f->m held).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*       lkid       uint32_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_olk *olk_find(const vrt$$farm *f, uint32_t lkid)
{
    farm_olk *o;
    for (o = f->olk[lkid % FARM_HASH]; o; o = o->hnext)
        if (o->lkid == lkid) return o;
    return NULL;
}

/*
* Function: olk_del
*
* Description: Takes this node's lock o out of its table and gives its memory
*              back (f->m held).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       o          farm_olk *   -               IN/OUT
*
* Side effects: Through vrt$$zfree: changes g_default_once and g_reg; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void olk_del(vrt$$farm *f, farm_olk *o)
{
    farm_olk **pp = &f->olk[o->lkid % FARM_HASH];
    while (*pp && *pp != o) pp = &(*pp)->hnext;
    if (*pp) *pp = o->hnext;
    vrt$$zfree(f->zone, o, sizeof *o);
}

/*
* Function: res_find
*
* Description: The resource name (nlen bytes) this node masters, or NULL (f->m
*              held).
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      const           IN
*       name       unsigned char *  const           IN
*       nlen       unsigned int     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_res *res_find(const vrt$$farm *f, const unsigned char *name, unsigned int nlen)
{
    farm_res *r;
    for (r = f->res[hix(name, nlen)]; r; r = r->hnext)
        if (same_name(r->name, r->nlen, name, nlen)) return r;
    return NULL;
}

/*
* Function: res_get
*
* Description: The resource name (nlen bytes) this node masters, made if it is
*              not there yet - with no locks and a value block of zeros (f->m
*              held). NULL without memory.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       name       unsigned char *  const           IN
*       nlen       unsigned int     -               IN
*
* Side effects: Through vrt$$zalloc: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_res *res_get(vrt$$farm *f, const unsigned char *name, unsigned int nlen)
{
    farm_res *r = res_find(f, name, nlen);
    unsigned int h;
    if (r && r->moved_to) {
        /* the tombstone of a resource that moved away: it is mastered here
         * again, a resource like a new one */
        r->moved_to = 0;
        r->moved_at = 0;
        vrt$$fill(r->lvb, 0, FARM_LVBLEN);
        r->lvbseq = 0;
        r->lvb_invalid = 0;
        vrt$$fill(r->act, 0, sizeof r->act);
    }
    if (r || nlen > FARM_RESLEN) return r;
    r = (farm_res *) vrt$$zalloc(f->zone, sizeof *r);
    if (!r) return NULL;
    vrt$$move(r->name, name, nlen);
    r->nlen = nlen;
    h = hix(name, nlen);
    r->hnext = f->res[h];
    f->res[h] = r;
    return r;
}

/*
* Function: res_del
*
* Description: This node no longer masters resource r (f->m held): its locks,
*              the requests it held for it and its memory go.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       r          farm_res *   -               IN/OUT
*
* Side effects: Through vrt$$zfree: changes g_default_once and g_reg; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void res_del(vrt$$farm *f, farm_res *r)
{
    farm_res **pp = &f->res[hix(r->name, r->nlen)];
    while (r->locks) {
        farm_mlk *m = r->locks;
        r->locks = m->next;
        vrt$$zfree(f->zone, m, sizeof *m);
    }
    while (r->held_h) {
        farm_defer *d = r->held_h;
        r->held_h = d->next;
        vrt$$zfree(f->zone, d, sizeof *d + d->len);
    }
    while (*pp && *pp != r) pp = &(*pp)->hnext;
    if (*pp) *pp = r->hnext;
    vrt$$zfree(f->zone, r, sizeof *r);
}

/*
* Function: dir_find
*
* Description: This node's directory entry of the resource name (nlen bytes),
*              or NULL (f->m held).
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      const           IN
*       name       unsigned char *  const           IN
*       nlen       unsigned int     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_dir *dir_find(const vrt$$farm *f, const unsigned char *name, unsigned int nlen)
{
    farm_dir *d;
    for (d = f->dir[hix(name, nlen)]; d; d = d->hnext)
        if (same_name(d->name, d->nlen, name, nlen)) return d;
    return NULL;
}

/*
* Function: dir_add
*
* Description: A directory entry: the resource name (nlen bytes) is mastered on
*              node master (f->m held). NULL without memory.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       name       unsigned char *  const           IN
*       nlen       unsigned int     -               IN
*       master     unsigned int     -               IN
*
* Side effects: Through vrt$$zalloc, vrt$$zfree: changes g_default_once, g_reg
*               and t_zstatus; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_dir *dir_add(vrt$$farm *f, const unsigned char *name, unsigned int nlen, unsigned int master)
{
    farm_dir *d = (farm_dir *) vrt$$zalloc(f->zone, sizeof *d);
    unsigned int h;
    if (!d || nlen > FARM_RESLEN) {
        if (d) vrt$$zfree(f->zone, d, sizeof *d);
        return NULL;
    }
    vrt$$move(d->name, name, nlen);
    d->nlen = nlen;
    d->master = master;
    h = hix(name, nlen);
    d->hnext = f->dir[h];
    f->dir[h] = d;
    return d;
}

/*
* Function: dir_del
*
* Description: Removes the directory entry d (f->m held).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       d          farm_dir *   -               IN/OUT
*
* Side effects: Through vrt$$zfree: changes g_default_once and g_reg; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void dir_del(vrt$$farm *f, farm_dir *d)
{
    farm_dir **pp = &f->dir[hix(d->name, d->nlen)];
    while (*pp && *pp != d) pp = &(*pp)->hnext;
    if (*pp) *pp = d->hnext;
    vrt$$zfree(f->zone, d, sizeof *d);
}

/* ---- messages --------------------------------------------------------------- */

/*
* Function: lsend
*
* Description: A lock message to node to (f->m held): over its circuit, or - to
*              this node itself - into the self queue, worked by self_drain
*              when the sender is done.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       to         unsigned int     -               IN
*       m          unsigned char *  const           IN
*       n          size_t           -               IN
*
* Side effects: Through vrt$$net_send, vrt$$zalloc: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; sends on
*               the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void lsend(vrt$$farm *f, unsigned int to, const unsigned char *m, size_t n)
{
    farm_defer *d;
    if (!to) return;
    if (to != f->self) {
        vrt$$net_send(f, to, m, n);
        return;
    }
    d = (farm_defer *) vrt$$zalloc(f->zone, sizeof *d + n);
    if (!d) return;
    d->from = f->self;
    d->len = n;
    vrt$$move(d->msg, m, n);
    if (f->self_t) f->self_t->next = d;
    else f->self_h = d;
    f->self_t = d;
}

/*
* Function: self_drain
*
* Description: Works this node's messages to itself (f->m held), unless that is
*              being done further up the stack already.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Through vrt$$lock_recv, vrt$$zfree: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; sends on
*               the network; signals events or other threads; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void self_drain(vrt$$farm *f)
{
    if (f->self_busy) return;
    f->self_busy = 1;
    while (f->self_h) {
        farm_defer *d = f->self_h;
        f->self_h = d->next;
        if (!f->self_h) f->self_t = NULL;
        vrt$$lock_recv(f, d->from, d->msg, d->len);
        vrt$$zfree(f->zone, d, sizeof *d + d->len);
    }
    f->self_busy = 0;
}

/*
* Function: defer
*
* Description: Keeps a message from node from that cannot be acted on yet (f->m
*              held): it is worked again when the node runs (replay).
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       from       unsigned int     -               IN
*       msg        unsigned char *  const           IN
*       len        size_t           -               IN
*
* Side effects: Through vrt$$zalloc: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void defer(vrt$$farm *f, unsigned int from, const unsigned char *msg, size_t len)
{
    farm_defer *d = (farm_defer *) vrt$$zalloc(f->zone, sizeof *d + len);
    if (!d) return;
    d->from = from;
    d->len = len;
    vrt$$move(d->msg, msg, len);
    if (f->defer_t) f->defer_t->next = d;
    else f->defer_h = d;
    f->defer_t = d;
}

/*
* Function: replay
*
* Description: Works the kept messages again, in the order they came (f->m
*              held); one that still cannot be acted on is kept again.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Through vrt$$lock_recv, vrt$$zfree: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; sends on
*               the network; signals events or other threads; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void replay(vrt$$farm *f)
{
    farm_defer *d = f->defer_h;
    f->defer_h = f->defer_t = NULL;
    while (d) {
        farm_defer *next = d->next;
        vrt$$lock_recv(f, d->from, d->msg, d->len);
        vrt$$zfree(f->zone, d, sizeof *d + d->len);
        d = next;
    }
}

/*
* Function: msg_start
*
* Description: Starts a lock message in b: its type and the transition.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      const           IN
*       b          farm_buf *       -               OUT
*       m          unsigned char *  -               IN/OUT
*       cap        size_t           -               IN
*       type       unsigned int     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void msg_start(const vrt$$farm *f, farm_buf *b, unsigned char *m, size_t cap, unsigned int type)
{
    b->p = m;
    b->n = 0;
    b->cap = cap;
    b->bad = 0;
    vrt$$fb_u8(b, type);
    vrt$$fb_u64(b, f->tn);
}

/*
* Function: send_name
*
* Description: A message of type that carries only a resource name (and the
*              rebuild flag for M_DIRLOOKUP) to node to (f->m held).
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       to         unsigned int     -               IN
*       type       unsigned int     -               IN
*       name       unsigned char *  const           IN
*       nlen       unsigned int     -               IN
*       flag       unsigned int     -               IN
*
* Side effects: Through lsend: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; sends on the network; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void send_name(vrt$$farm *f, unsigned int to, unsigned int type, const unsigned char *name,
                      unsigned int nlen, unsigned int flag)
{
    unsigned char m[32 + FARM_RESLEN];
    farm_buf b;
    msg_start(f, &b, m, sizeof m, type);
    vrt$$fb_str(&b, name, nlen);
    vrt$$fb_u8(&b, flag);
    if (!b.bad) lsend(f, to, m, b.n);
}

/* ---- the master ----------------------------------------------------------- */

/*
* Function: send_grant
*
* Description: Tells the owner of lock m at the master of r how its request
*              ended (f->m held): status 0 granted in mode, -EAGAIN refused
*              (LCK$M_NOQUEUE), -DLM_ECANCEL cancelled; with the resource's
*              value block where the request asked for it, and whether it is
*              valid.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       r          farm_res *   const           IN
*       m          farm_mlk *   const           IN
*       status     int          -               IN
*       mode       int          -               IN
*
* Side effects: Through lsend: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; sends on the network; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void send_grant(vrt$$farm *f, const farm_res *r, const farm_mlk *m, int status, int mode)
{
    unsigned char b0[64 + FARM_LVBLEN];
    farm_buf b;
    msg_start(f, &b, b0, sizeof b0, M_GRANT);
    vrt$$fb_u32(&b, m->lkid);
    vrt$$fb_u32(&b, (uint32_t) status);
    vrt$$fb_u8(&b, (unsigned int) (mode + 1));
    vrt$$fb_u8(&b, r->lvb_invalid ? DLM_SBF_VALNOTVALID : 0);
    vrt$$fb_u8(&b, (unsigned int) (status == 0 && m->valblk));
    vrt$$fb_bytes(&b, r->lvb, FARM_LVBLEN);
    vrt$$fb_u64(&b, r->lvbseq);
    if (!b.bad) lsend(f, m->node, b0, b.n);
}

/*
* Function: compatible
*
* Description: Whether mode is compatible with every lock granted on r but
*              self.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       r          farm_res *  const           IN
*       self       farm_mlk *  const           IN
*       mode       int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static int compatible(const farm_res *r, const farm_mlk *self, int mode)
{
    const farm_mlk *l;
    for (l = r->locks; l; l = l->next)
        if (l != self && l->gr >= 0 && !COMPAT[l->gr][mode]) return 0;
    return 1;
}

/*
* Function: queue_busy
*
* Description: Whether a lock on r other than self waits for a conversion (or,
*              with waits, for a grant): a request behind them must not jump
*              the queue.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       r          farm_res *  const           IN
*       self       farm_mlk *  const           IN
*       waits      int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static int queue_busy(const farm_res *r, const farm_mlk *self, int waits)
{
    const farm_mlk *l;
    for (l = r->locks; l; l = l->next)
        if (l != self && (l->q == Q_CONVERT || (waits && l->q == Q_WAIT))) return 1;
    return 0;
}

/*
* Function: oldest
*
* Description: The lock that has waited longest in queue q of r, or NULL.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       r          farm_res *  const           IN
*       q          int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_mlk *oldest(const farm_res *r, int q)
{
    farm_mlk *l, *best = NULL;
    for (l = r->locks; l; l = l->next)
        if (l->q == q && (!best || l->seq < best->seq)) best = l;
    return best;
}

/*
* Function: mlk_remove
*
* Description: Takes lock m off resource r and gives its memory back.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       r          farm_res *   -               IN/OUT
*       m          farm_mlk *   -               IN/OUT
*
* Side effects: Through vrt$$zfree: changes g_default_once and g_reg; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void mlk_remove(vrt$$farm *f, farm_res *r, farm_mlk *m)
{
    farm_mlk **pp = &r->locks;
    while (*pp && *pp != m) pp = &(*pp)->next;
    if (*pp) *pp = m->next;
    vrt$$zfree(f->zone, m, sizeof *m);
}

/*
* Function: grant
*
* Description: Grants the request of lock m on r (f->m held).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       r          farm_res *   const           IN
*       m          farm_mlk *   -               OUT
*
* Side effects: Through send_grant: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void grant(vrt$$farm *f, const farm_res *r, farm_mlk *m)
{
    m->gr = m->rq;
    m->rq = -1;
    m->q = Q_GRANT;
    m->bast_sent = 0;
    m->noqueue = 0;
    send_grant(f, r, m, 0, m->gr);
}

/*
* Function: res_gc
*
* Description: A resource without locks is no longer mastered here (f->m held):
*              it goes, and its directory node is told (M_DIRREMOVE).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       r          farm_res *   -               IN/OUT
*
* Side effects: Through res_del, send_name: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void res_gc(vrt$$farm *f, farm_res *r)
{
    if (r->locks) return;
    send_name(f, vrt$$farm_dirnode(f, r->name, r->nlen), M_DIRREMOVE, r->name, r->nlen, 0);
    res_del(f, r);
}

/*
* Function: process
*
* Description: Works the queues of resource r (f->m held): conversions in the
*              order they came while each is compatible, then - only when no
*              conversion waits - new requests the same way; a request with
*              LCK$M_NOQUEUE that is still not grantable is refused (it arrived
*              in a rebuild); blocking ASTs to every holder that stands in the
*              way of a request, once per grant.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       r          farm_res *   -               IN/OUT
*
* Side effects: Through grant, lsend, mlk_remove, send_grant: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; sends on the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void process(vrt$$farm *f, farm_res *r)
{
    int changed = 1;
    farm_mlk *l, *g;
    while (changed) {
        changed = 0;
        for (;;) {
            l = oldest(r, Q_CONVERT);
            if (!l || !compatible(r, l, l->rq)) break;
            grant(f, r, l);
            changed = 1;
        }
        if (oldest(r, Q_CONVERT)) break;
        for (;;) {
            l = oldest(r, Q_WAIT);
            if (!l || !compatible(r, l, l->rq)) break;
            grant(f, r, l);
            changed = 1;
        }
    }
    /* LCK$M_NOQUEUE from a rebuild: it cannot wait */
    for (l = r->locks; l;) {
        farm_mlk *next = l->next;
        if (l->noqueue && l->q != Q_GRANT) {
            send_grant(f, r, l, -EAGAIN, l->gr);
            if (l->q == Q_WAIT) mlk_remove(f, r, l);
            else {
                l->q = Q_GRANT;
                l->rq = -1;
                l->noqueue = 0;
            }
        }
        l = next;
    }
    for (l = r->locks; l; l = l->next) {
        if (l->q == Q_GRANT) continue;
        for (g = r->locks; g; g = g->next)
            if (g != l && g->gr >= 0 && !COMPAT[g->gr][l->rq] && !g->bast_sent) {
                unsigned char m[32];
                farm_buf b;
                g->bast_sent = 1;
                msg_start(f, &b, m, sizeof m, M_BAST);
                vrt$$fb_u32(&b, g->lkid);
                vrt$$fb_u8(&b, (unsigned int) l->rq);
                if (!b.bad) lsend(f, g->node, m, b.n);
            }
    }
}

/*
* Function: mlk_find
*
* Description: The lock of node node with the id lkid on r, or NULL.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       r          farm_res *    const           IN
*       node       unsigned int  -               IN
*       lkid       uint32_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_mlk *mlk_find(const farm_res *r, unsigned int node, uint32_t lkid)
{
    farm_mlk *m;
    for (m = r->locks; m; m = m->next)
        if (m->node == node && m->lkid == lkid) return m;
    return NULL;
}

/*
* Function: count
*
* Description: One more request of node from on resource r, for remastering
*              (saturating).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       r          farm_res *    -               IN/OUT
*       from       unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void count(farm_res *r, unsigned int from)
{
    if (from <= FARM_MAXNODE && r->act[from] < 0xFFFFu) r->act[from]++;
}

/*
* Function: notmaster_send
*
* Description: Tells node to that this node does not master the resource of its
*              lock lkid (M_NOTMASTER, f->m held); hint: the node that does, if
*              this one knows it (a remastering), else 0 - ask the directory.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       to         unsigned int  -               IN
*       lkid       uint32_t      -               IN
*       hint       unsigned int  -               IN
*
* Side effects: Through lsend: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; sends on the network; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void notmaster_send(vrt$$farm *f, unsigned int to, uint32_t lkid, unsigned int hint)
{
    unsigned char m[32];
    farm_buf o;
    msg_start(f, &o, m, sizeof m, M_NOTMASTER);
    vrt$$fb_u32(&o, lkid);
    vrt$$fb_u8(&o, hint);
    if (!o.bad) lsend(f, to, m, o.n);
}

/*
* Function: hold
*
* Description: Keeps the request msg (len bytes) of node from for resource r,
*              which is on its way to another master (f->m held); the answer of
*              the new master decides what becomes of it (on_rmastered).
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       r          farm_res *       -               IN/OUT
*       from       unsigned int     -               IN
*       msg        unsigned char *  const           IN
*       len        size_t           -               IN
*
* Side effects: Through vrt$$zalloc: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void hold(vrt$$farm *f, farm_res *r, unsigned int from, const unsigned char *msg, size_t len)
{
    farm_defer *d = (farm_defer *) vrt$$zalloc(f->zone, sizeof *d + len);
    if (!d) return;
    d->from = from;
    d->len = len;
    vrt$$move(d->msg, msg, len);
    if (r->held_t) r->held_t->next = d;
    else r->held_h = d;
    r->held_t = d;
}

/*
* Function: forward
*
* Description: Passes the release msg (len bytes) of node orig on to node to,
*              the resource's new master (M_FWD, f->m held).
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       to         unsigned int     -               IN
*       orig       unsigned int     -               IN
*       msg        unsigned char *  const           IN
*       len        size_t           -               IN
*
* Side effects: Through lsend, vrt$$zalloc, vrt$$zfree: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; sends on
*               the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void forward(vrt$$farm *f, unsigned int to, unsigned int orig, const unsigned char *msg, size_t len)
{
    size_t cap = len + 32;
    unsigned char *m = (unsigned char *) vrt$$zalloc(f->zone, cap);
    farm_buf b;
    if (!m) return;
    msg_start(f, &b, m, cap, M_FWD);
    vrt$$fb_u8(&b, orig);
    vrt$$fb_str(&b, msg, len);
    if (!b.bad) lsend(f, to, m, b.n);
    vrt$$zfree(f->zone, m, cap);
}

/*
* Function: released_send
*
* Description: Confirms to node to that the release of its lock lkid, which
*              wrote the value block or marked it not valid, arrived
*              (M_RELEASED, f->m held): the owner forgets it.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       to         unsigned int  -               IN
*       lkid       uint32_t      -               IN
*
* Side effects: Through lsend: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; sends on the network; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void released_send(vrt$$farm *f, unsigned int to, uint32_t lkid)
{
    unsigned char m[32];
    farm_buf o;
    msg_start(f, &o, m, sizeof m, M_RELEASED);
    vrt$$fb_u32(&o, lkid);
    if (!o.bad) lsend(f, to, m, o.n);
}

/*
* Function: on_req
*
* Description: M_REQ at the master (f->m held): a new lock or a conversion of
*              node from. A conversion from PW or EX that carries the value
*              block writes it first (version + 1). LCK$M_NOQUEUE that cannot
*              be granted at once: -EAGAIN. A resource this node does not
*              master (any longer): M_NOTMASTER - with the new master's id if
*              it moved away (remastering) -, the owner asks again; one on its
*              way to a new master: the request is held.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       from       unsigned int     -               IN
*       b          farm_buf *       -               IN/OUT
*       msg        unsigned char *  const           IN
*       len        size_t           -               IN
*
* Side effects: Through hold, notmaster_send, process, res_gc, send_grant,
*               vrt$$zalloc and 1 more: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_req(vrt$$farm *f, unsigned int from, farm_buf *b, const unsigned char *msg, size_t len)
{
    unsigned char name[FARM_RESLEN], lvb[FARM_LVBLEN];
    uint32_t lkid = vrt$$fg_u32(b), flags;
    unsigned int nlen = (unsigned int) vrt$$fg_str(b, name, sizeof name), mode, convert, wlvb;
    farm_res *r;
    farm_mlk *m;
    mode = vrt$$fg_u8(b);
    flags = vrt$$fg_u32(b);
    convert = vrt$$fg_u8(b);
    wlvb = vrt$$fg_u8(b);
    vrt$$fg_bytes(b, lvb, sizeof lvb);
    if (b->bad || mode > 5) return;
    r = res_find(f, name, nlen);
    if (r && r->moving) {
        hold(f, r, from, msg, len);
        return;
    }
    if (!r || r->moved_to) {
        notmaster_send(f, from, lkid, r ? r->moved_to : 0);
        return;
    }
    count(r, from);
    m = mlk_find(r, from, lkid);
    if (convert) {
        if (!m || m->q != Q_GRANT) return;
        if (wlvb && m->gr >= 4) {
            vrt$$move(r->lvb, lvb, FARM_LVBLEN);
            r->lvbseq++;
            r->lvb_invalid = 0;
        }
        m->valblk = (flags & DLM_LKF_VALBLK) != 0;
        if ((flags & DLM_LKF_NOQUEUE) && (!compatible(r, m, (int) mode) || queue_busy(r, m, 0))) {
            send_grant(f, r, m, -EAGAIN, m->gr);
            return;
        }
        m->rq = (int) mode;
        m->q = Q_CONVERT;
        m->seq = ++f->seq;
        m->bast_sent = 0;
        process(f, r);
        return;
    }
    if (m) return;                             /* the same request twice */
    m = (farm_mlk *) vrt$$zalloc(f->zone, sizeof *m);
    if (!m) return;
    m->node = from;
    m->lkid = lkid;
    m->gr = -1;
    m->rq = (int) mode;
    m->q = Q_WAIT;
    m->seq = ++f->seq;
    m->valblk = (flags & DLM_LKF_VALBLK) != 0;
    if ((flags & DLM_LKF_NOQUEUE) && (!compatible(r, m, (int) mode) || queue_busy(r, m, 1))) {
        send_grant(f, r, m, -EAGAIN, -1);
        vrt$$zfree(f->zone, m, sizeof *m);
        res_gc(f, r);
        return;
    }
    m->next = r->locks;
    r->locks = m;
    process(f, r);
}

/*
* Function: on_unlock
*
* Description: M_UNLOCK at the master (f->m held). With LCK$M_CANCEL (flag
*              DLM_LKF_CANCEL): a waiting request goes, a conversion is undone,
*              both answered with -DLM_ECANCEL; a lock granted meanwhile is
*              left alone - its grant is on the way. Otherwise the lock goes:
*              from PW or EX with the value block, it is written;
*              DLM_LKF_IVVALBLK marks it not valid - both one version on, and
*              confirmed to the owner (M_RELEASED). Then the queues move. A
*              resource on its way to a new master: held; one that moved: the
*              release is passed on (M_FWD).
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       from       unsigned int     -               IN
*       b          farm_buf *       -               IN/OUT
*       msg        unsigned char *  const           IN
*       len        size_t           -               IN
*
* Side effects: Through forward, hold, mlk_remove, process, released_send,
*               res_gc and 1 more: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; sends on the network; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_unlock(vrt$$farm *f, unsigned int from, farm_buf *b, const unsigned char *msg, size_t len)
{
    unsigned char name[FARM_RESLEN], lvb[FARM_LVBLEN];
    uint32_t lkid = vrt$$fg_u32(b), flags;
    unsigned int nlen = (unsigned int) vrt$$fg_str(b, name, sizeof name), wlvb;
    farm_res *r;
    farm_mlk *m;
    flags = vrt$$fg_u32(b);
    wlvb = vrt$$fg_u8(b);
    vrt$$fg_bytes(b, lvb, sizeof lvb);
    if (b->bad) return;
    r = res_find(f, name, nlen);
    if (r && r->moving) {
        hold(f, r, from, msg, len);
        return;
    }
    if (r && r->moved_to) {
        forward(f, r->moved_to, from, msg, len);
        return;
    }
    if (r) count(r, from);
    m = r ? mlk_find(r, from, lkid) : NULL;
    /* the owner keeps a release that changes the value block until it
     * hears that it arrived */
    if (!(flags & DLM_LKF_CANCEL) && (wlvb || (flags & DLM_LKF_IVVALBLK))) released_send(f, from, lkid);
    if (!m) return;
    if (flags & DLM_LKF_CANCEL) {
        if (m->q == Q_GRANT) return;
        if (m->q == Q_WAIT) {
            send_grant(f, r, m, -DLM_ECANCEL, -1);
            mlk_remove(f, r, m);
        } else {
            m->q = Q_GRANT;
            m->rq = -1;
            send_grant(f, r, m, -DLM_ECANCEL, m->gr);
        }
        process(f, r);
        res_gc(f, r);
        return;
    }
    if (m->q != Q_GRANT) return;
    if (wlvb && m->gr >= 4) {
        vrt$$move(r->lvb, lvb, FARM_LVBLEN);
        r->lvbseq++;
        r->lvb_invalid = 0;
    }
    if (flags & DLM_LKF_IVVALBLK) {
        if (!(wlvb && m->gr >= 4)) r->lvbseq++;
        r->lvb_invalid = 1;
    }
    mlk_remove(f, r, m);
    process(f, r);
    res_gc(f, r);
}

/* ---- the directory ------------------------------------------------------- */

/*
* Function: on_dirlookup
*
* Description: M_DIRLOOKUP at the directory node (f->m held): which node
*              masters the resource; the first to ask becomes its master. The
*              answer (M_DIRANSWER) carries the name and the rebuild flag of
*              the question.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       from       unsigned int  -               IN
*       b          farm_buf *    -               IN/OUT
*
* Side effects: Through dir_add, lsend: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_dirlookup(vrt$$farm *f, unsigned int from, farm_buf *b)
{
    unsigned char name[FARM_RESLEN], m[48 + FARM_RESLEN];
    unsigned int nlen = (unsigned int) vrt$$fg_str(b, name, sizeof name), rebuild = vrt$$fg_u8(b);
    farm_dir *d;
    farm_buf o;
    if (b->bad || !nlen) return;
    d = dir_find(f, name, nlen);
    if (!d) d = dir_add(f, name, nlen, from);
    if (!d) return;
    msg_start(f, &o, m, sizeof m, M_DIRANSWER);
    vrt$$fb_str(&o, name, nlen);
    vrt$$fb_u8(&o, rebuild);
    vrt$$fb_u8(&o, d->master);
    if (!o.bad) lsend(f, from, m, o.n);
}

/* ---- the owner ----------------------------------------------------------- */

/*
* Function: owner_go
*
* Description: Sends the pending request of this node's lock o on its way (f->m
*              held): to the directory first while its master is not known,
*              then to the master (M_REQ, a conversion from PW or EX with the
*              value block to write). Nothing while the node is not running or
*              has no quorum: then the rebuild or the replay sends it.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       o          farm_olk *   -               IN/OUT
*
* Side effects: Through lsend, send_name: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void owner_go(vrt$$farm *f, farm_olk *o)
{
    unsigned char m[64 + FARM_RESLEN + FARM_LVBLEN];
    farm_buf b;
    int convert = o->state == O_CONVERT;
    if (o->sent || o->state == O_GRANTED || o->state == O_RELEASED) return;
    if (f->state != F_RUNNING && f->state != F_HUNG) return;
    if (o->master && !(f->members & FARM_BIT(o->master))) o->master = 0;
    if (!o->master) {
        o->state = convert ? O_CONVERT : O_LOOKUP;
        o->sent = 2;                           /* asking the directory      */
        send_name(f, vrt$$farm_dirnode(f, o->name, o->nlen), M_DIRLOOKUP, o->name, o->nlen, 0);
        return;
    }
    if (!convert) o->state = O_WAIT;
    msg_start(f, &b, m, sizeof m, M_REQ);
    vrt$$fb_u32(&b, o->lkid);
    vrt$$fb_str(&b, o->name, o->nlen);
    vrt$$fb_u8(&b, (unsigned int) o->rq);
    vrt$$fb_u32(&b, o->flags);
    vrt$$fb_u8(&b, (unsigned int) convert);
    vrt$$fb_u8(&b, (unsigned int) (convert && (o->flags & DLM_LKF_VALBLK) && o->gr >= 4));
    vrt$$fb_bytes(&b, o->lvb, FARM_LVBLEN);
    if (b.bad) return;
    o->sent = 1;
    lsend(f, o->master, m, b.n);
}

/*
* Function: on_diranswer
*
* Description: M_DIRANSWER at the owner (f->m held): the resource's master.
*              This node itself: the resource is made here. Every lock of this
*              node that waited for the answer goes on - its request to the
*              master, or, in a rebuild, the lock itself (M_REBUILD); the last
*              answer of a rebuild ends this node's part B (M_REBUILT).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       b          farm_buf *   -               IN/OUT
*
* Side effects: Through lsend, owner_go, rebuild_send, res_get: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; sends on the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_diranswer(vrt$$farm *f, farm_buf *b)
{
    unsigned char name[FARM_RESLEN];
    unsigned int nlen = (unsigned int) vrt$$fg_str(b, name, sizeof name), rebuild = vrt$$fg_u8(b);
    unsigned int master = vrt$$fg_u8(b), k;
    if (b->bad || !master || !(f->members & FARM_BIT(master))) return;
    if (master == f->self && !res_get(f, name, nlen)) return;
    for (k = 0; k < FARM_HASH; k++) {
        farm_olk *o;
        for (o = f->olk[k]; o; o = o->hnext) {
            if (!same_name(o->name, o->nlen, name, nlen)) continue;
            if (rebuild && o->rb_wait) {
                o->rb_wait = 0;
                o->master = master;
                rebuild_send(f, o);
            } else if (!rebuild && o->sent == 2) {
                o->master = master;
                o->sent = 0;
                owner_go(f, o);
            }
        }
    }
    if (rebuild && f->rb_pending) {
        f->rb_pending--;
        if (f->rb_pending == 0 && f->state == F_REBUILD) {
            unsigned char m[16];
            farm_buf o;
            msg_start(f, &o, m, sizeof m, M_REBUILT);
            for (k = 1; k <= FARM_MAXNODE; k++)
                if (f->members & FARM_BIT(k)) lsend(f, k, m, o.n);
            f->locks_sent = 1;
        }
    }
}

/*
* Function: on_grant
*
* Description: M_GRANT at the owner (f->m held): its request granted - the lock
*              takes the mode and, if it asked for it, the value block, which
*              it keeps as its copy for a rebuild -, refused (-EAGAIN) or
*              cancelled (-DLM_ECANCEL): a new lock goes, a conversion stays
*              granted in its mode. The completion AST goes to the dispatch
*              thread.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       b          farm_buf *   -               IN/OUT
*
* Side effects: Through ev_ast, olk_del: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; signals events or
*               other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_grant(vrt$$farm *f, farm_buf *b)
{
    uint32_t lkid = vrt$$fg_u32(b);
    int status = (int) vrt$$fg_u32(b), mode = (int) vrt$$fg_u8(b) - 1, sbf = (int) vrt$$fg_u8(b);
    unsigned int haslvb = vrt$$fg_u8(b);
    unsigned char lvb[FARM_LVBLEN];
    uint64_t seq;
    farm_olk *o;
    vrt$$fg_bytes(b, lvb, sizeof lvb);
    seq = vrt$$fg_u64(b);
    o = b->bad ? NULL : olk_find(f, lkid);
    if (!o || o->state == O_GRANTED || o->state == O_RELEASED) return;
    if (status == 0) {
        o->gr = mode;
        o->rq = -1;
        o->state = O_GRANTED;
        o->sent = 0;
        o->cancel = 0;
        /* the version even without the value block: a release with
         * LCK$M_VALBLK from PW or EX writes the next one */
        o->lvbseq = seq;
        if (haslvb) {
            vrt$$move(o->lvb, lvb, FARM_LVBLEN);
            o->have_lvb = 1;
        }
        ev_ast(f, o->ast, o->arg, o->lksb, 0, haslvb ? sbf : 0, lkid, haslvb ? lvb : NULL);
        return;
    }
    {
        void *arg = (status == -DLM_ECANCEL && o->cancel && o->cancel_arg) ? o->cancel_arg : o->arg;
        ev_ast(f, o->ast, arg, o->lksb, status, 0, lkid, NULL);
    }
    if (o->state == O_CONVERT) {
        o->state = O_GRANTED;
        o->rq = -1;
        o->sent = 0;
        o->cancel = 0;
    } else {
        olk_del(f, o);
    }
}

/*
* Function: on_bast
*
* Description: M_BAST at the owner (f->m held): its lock blocks a request; the
*              blocking AST, if it has one, goes to the dispatch thread.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       b          farm_buf *   -               IN/OUT
*
* Side effects: Through ev_ast: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_bast(vrt$$farm *f, farm_buf *b)
{
    uint32_t lkid = vrt$$fg_u32(b);
    farm_olk *o;
    (void) vrt$$fg_u8(b);
    o = b->bad ? NULL : olk_find(f, lkid);
    if (o && o->bast && o->gr >= 0) ev_ast(f, o->bast, o->arg, NULL, 0, 0, lkid, NULL);
}

/*
* Function: on_notmaster
*
* Description: M_NOTMASTER at the owner (f->m held): the node it sent the
*              request to no longer masters the resource - it was released
*              meanwhile, or it moved to the node the message names; the
*              request goes there, or asks the directory again.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       b          farm_buf *   -               IN/OUT
*
* Side effects: Through owner_go: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; sends on the network; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_notmaster(vrt$$farm *f, farm_buf *b)
{
    uint32_t lkid = vrt$$fg_u32(b);
    unsigned int hint = vrt$$fg_u8(b);
    farm_olk *o = b->bad ? NULL : olk_find(f, lkid);
    if (!o || o->state == O_GRANTED || o->state == O_RELEASED || o->sent != 1) return;
    o->master = hint <= FARM_MAXNODE && (f->members & FARM_BIT(hint)) ? hint : 0;
    o->sent = 0;
    owner_go(f, o);
}

/* ---- the rebuild -------------------------------------------------------------- */

/*
* Function: rebuild_send
*
* Description: Sends this node's lock o to its master as it stands (M_REBUILD,
*              f->m held): granted, converting or waiting, the modes, the
*              request's flags and the lock's copy of the value block. A
*              pending request is at the master from then on. A release not yet
*              confirmed (O_RELEASED, queue 0): the value block it wrote, or
*              its mark of not valid; the master confirms it (M_RELEASED).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       o          farm_olk *   -               IN/OUT
*
* Side effects: Through lsend: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; sends on the network; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void rebuild_send(vrt$$farm *f, farm_olk *o)
{
    unsigned char m[80 + FARM_RESLEN + FARM_LVBLEN];
    farm_buf b;
    int q = o->state == O_RELEASED ? 0 : o->state == O_GRANTED ? Q_GRANT : o->state == O_CONVERT ? Q_CONVERT : Q_WAIT;
    msg_start(f, &b, m, sizeof m, M_REBUILD);
    vrt$$fb_u32(&b, o->lkid);
    vrt$$fb_str(&b, o->name, o->nlen);
    vrt$$fb_u8(&b, (unsigned int) q);
    vrt$$fb_u8(&b, (unsigned int) (o->gr + 1));
    vrt$$fb_u8(&b, (unsigned int) (o->rq + 1));
    vrt$$fb_u32(&b, o->flags);
    vrt$$fb_u8(&b, (unsigned int) o->have_lvb);
    vrt$$fb_bytes(&b, o->lvb, FARM_LVBLEN);
    vrt$$fb_u64(&b, o->lvbseq);
    if (b.bad) return;
    if (q != 0 && q != Q_GRANT) {
        o->sent = 1;
        if (q == Q_WAIT) o->state = O_WAIT;
    }
    lsend(f, o->master, m, b.n);
}

/*
* Function: on_rebuild
*
* Description: M_REBUILD at the master (f->m held): a lock of node from comes
*              back into the queue it was in, in the order the locks come; its
*              copy of the value block stays with it until part C. A release
*              (queue 0) brings the value block it wrote, or its mark of not
*              valid: taken if it is newer than what the master has, and
*              confirmed to the owner either way.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       from       unsigned int  -               IN
*       b          farm_buf *    -               IN/OUT
*
* Side effects: Through released_send, res_get, vrt$$zalloc: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; sends on the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_rebuild(vrt$$farm *f, unsigned int from, farm_buf *b)
{
    unsigned char name[FARM_RESLEN];
    uint32_t lkid = vrt$$fg_u32(b), flags;
    unsigned int nlen = (unsigned int) vrt$$fg_str(b, name, sizeof name);
    int q = (int) vrt$$fg_u8(b), gr = (int) vrt$$fg_u8(b) - 1, rq = (int) vrt$$fg_u8(b) - 1;
    farm_res *r;
    farm_mlk *m;
    flags = vrt$$fg_u32(b);
    if (b->bad || q < 0 || q > Q_WAIT || gr > 5 || rq > 5) return;
    r = res_get(f, name, nlen);
    if (!r) return;
    if (q == 0) {
        unsigned char lvb[FARM_LVBLEN];
        int have = (int) vrt$$fg_u8(b);
        uint64_t seq;
        vrt$$fg_bytes(b, lvb, FARM_LVBLEN);
        seq = vrt$$fg_u64(b);
        if (b->bad) return;
        released_send(f, from, lkid);
        if (seq <= r->lvbseq && (r->kept || r->lvb_known)) return;
        if (have) {
            vrt$$move(r->lvb, lvb, FARM_LVBLEN);
            r->lvb_invalid = 0;
        }
        if (flags & DLM_LKF_IVVALBLK) r->lvb_invalid = 1;
        r->lvbseq = seq;
        r->lvb_known = 1;
        return;
    }
    if (mlk_find(r, from, lkid)) return;
    m = (farm_mlk *) vrt$$zalloc(f->zone, sizeof *m);
    if (!m) return;
    m->node = from;
    m->lkid = lkid;
    m->q = q;
    m->gr = gr;
    m->rq = rq;
    m->seq = ++f->seq;
    m->valblk = (flags & DLM_LKF_VALBLK) != 0;
    m->noqueue = q != Q_GRANT && (flags & DLM_LKF_NOQUEUE) != 0;
    m->have_lvb = (int) vrt$$fg_u8(b);
    vrt$$fg_bytes(b, m->lvb, FARM_LVBLEN);
    m->lvbseq = vrt$$fg_u64(b);
    m->bast_sent = 0;
    m->next = r->locks;
    r->locks = m;
}

/*
* Function: part_b
*
* Description: Part B of the rebuild on this node (f->m held), once every
*              member has registered its resources: each lock - and each
*              release not yet confirmed - to its master, which the directory
*              names (rebuild flag): the master that registered, or the first
*              node to ask. Never straight to the master the lock knew: after a
*              remastering cut short by the transition, that may be the node
*              that lost the resource. Without any lock, M_REBUILT at once.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               OUT
*
* Side effects: Through lsend, send_name: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void part_b(vrt$$farm *f)
{
    unsigned int k;
    f->rb_pending = 0;
    for (k = 0; k < FARM_HASH; k++) {
        farm_olk *o;
        for (o = f->olk[k]; o; o = o->hnext) {
            o->rebuilt_tn = f->tn;
            o->master = 0;
            o->rb_wait = 1;
            f->rb_pending++;
            send_name(f, vrt$$farm_dirnode(f, o->name, o->nlen), M_DIRLOOKUP, o->name, o->nlen, 1);
        }
    }
    if (f->rb_pending == 0) {
        unsigned char m[16];
        farm_buf b;
        msg_start(f, &b, m, sizeof m, M_REBUILT);
        for (k = 1; k <= FARM_MAXNODE; k++)
            if (f->members & FARM_BIT(k)) lsend(f, k, m, b.n);
        f->locks_sent = 1;
    }
}

/*
* Function: vrt$$lock_commit
*
* Description: Part A of the rebuild after the transition just committed (f->m
*              held; old_members: the members before it). This node's own
*              locks: a cancel that waited is done here (its request is not
*              rebuilt), a lookup that was out is asked again in part B, a lock
*              whose master departed gets a new one there, a release not yet
*              confirmed is sent again. As master: a departed node's lock in PW
*              or EX makes the value block not valid; every lock goes (they
*              come back in part B), the resource and its value block stay and
*              are registered with their directory node, with the value block's
*              version; a remastering under way is ended - the requests held
*              for it come back with the rebuild -, a tombstone goes. The
*              directory is emptied. Then M_DIRDONE to every member.
*
* Parameters:
*
*       Parameter    Datatype     const/volatile  Input/Output/Both
*       f            vrt$$farm *  -               IN/OUT
*       old_members  farm_set     -               IN
*
* Side effects: Through dir_del, ev_ast, lsend, olk_del, res_del, self_drain
*               and 1 more: changes g_default_once, g_reg and t_zstatus; writes
*               files, pipes or devices; sends on the network; signals events
*               or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$lock_commit(vrt$$farm *f, farm_set old_members)
{
    unsigned int k;
    unsigned char m[16];
    farm_buf b;
    (void) old_members;
    /* the messages kept for later were of the last transition */
    while (f->defer_h) {
        farm_defer *d = f->defer_h;
        f->defer_h = d->next;
        vrt$$zfree(f->zone, d, sizeof *d + d->len);
    }
    f->defer_t = NULL;
    f->dirdone = 0;
    f->rebuilt = 0;
    f->locks_sent = 0;
    f->rb_pending = 0;
    for (k = 0; k < FARM_HASH; k++) {
        farm_olk *o = f->olk[k];
        while (o) {
            farm_olk *next = o->hnext;
            o->rb_wait = 0;
            if (o->cancel && o->state != O_GRANTED) {
                ev_ast(f, o->ast, o->cancel_arg ? o->cancel_arg : o->arg, o->lksb, -DLM_ECANCEL, 0, o->lkid, NULL);
                if (o->state == O_CONVERT) {
                    o->state = O_GRANTED;
                    o->rq = -1;
                    o->cancel = 0;
                    o->sent = 0;
                } else {
                    olk_del(f, o);
                    o = next;
                    continue;
                }
            }
            if (o->sent == 2 || o->state == O_LOOKUP) {
                o->state = O_WAIT;
                o->master = 0;
            }
            o->sent = 0;
            o = next;
        }
    }
    for (k = 0; k < FARM_HASH; k++) {
        farm_res *r = f->res[k];
        while (r) {
            farm_res *next = r->hnext;
            if (r->moved_to) {
                res_del(f, r);
            } else if (r->moving) {
                r->moving = 0;
                while (r->held_h) {
                    farm_defer *d = r->held_h;
                    r->held_h = d->next;
                    vrt$$zfree(f->zone, d, sizeof *d + d->len);
                }
                r->held_t = NULL;
            }
            r = next;
        }
    }
    for (k = 0; k < FARM_HASH; k++) {
        farm_res *r;
        while (f->dir[k]) dir_del(f, f->dir[k]);
        for (r = f->res[k]; r; r = r->hnext) {
            farm_mlk *l;
            vrt$$fill(r->act, 0, sizeof r->act);
            r->lvb_known = 0;
            for (l = r->locks; l; l = l->next)
                if (((f->departed & FARM_BIT(l->node)) || !(f->members & FARM_BIT(l->node))) && l->gr >= 4)
                    r->lvb_invalid = 1;
            while (r->locks) {
                l = r->locks;
                r->locks = l->next;
                vrt$$zfree(f->zone, l, sizeof *l);
            }
            r->kept = 1;
        }
    }
    for (k = 0; k < FARM_HASH; k++) {
        farm_res *r;
        for (r = f->res[k]; r; r = r->hnext) {
            unsigned char dm[40 + FARM_RESLEN];
            farm_buf db;
            msg_start(f, &db, dm, sizeof dm, M_DIRREG);
            vrt$$fb_str(&db, r->name, r->nlen);
            vrt$$fb_u64(&db, r->lvbseq);
            if (!db.bad) lsend(f, vrt$$farm_dirnode(f, r->name, r->nlen), dm, db.n);
        }
    }
    msg_start(f, &b, m, sizeof m, M_DIRDONE);
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (f->members & FARM_BIT(k)) lsend(f, k, m, b.n);
    self_drain(f);
}

/*
* Function: finalize
*
* Description: Part C of the rebuild (f->m held): every resource mastered here
*              gets its value block - the highest version among the master's
*              own (if it kept the resource) and its holders' copies in PR, PW
*              or EX; not valid if a departed writer held it, or if nobody
*              could say -, a resource without locks goes, the queues are
*              worked. The node runs; the requests made during the rebuild go
*              out, the messages kept are worked.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Through owner_go, process, replay, res_gc, vrt$$farm_set_state:
*               changes g_default_once, g_reg and t_zstatus; writes files,
*               pipes or devices; sends on the network; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void finalize(vrt$$farm *f)
{
    unsigned int k;
    for (k = 0; k < FARM_HASH; k++) {
        farm_res *r = f->res[k];
        while (r) {
            farm_res *next = r->hnext;
            farm_mlk *l, *best = NULL;
            int known = r->kept || r->lvb_known;
            for (l = r->locks; l; l = l->next)
                if (l->have_lvb && l->gr >= 3 && (!best || l->lvbseq > best->lvbseq)) best = l;
            if (best && (!known || best->lvbseq > r->lvbseq)) {
                vrt$$move(r->lvb, best->lvb, FARM_LVBLEN);
                r->lvbseq = best->lvbseq;
                if (!known) r->lvb_invalid = 0;
            } else if (!known && !best) {
                vrt$$fill(r->lvb, 0, FARM_LVBLEN);
                r->lvb_invalid = 1;
            }
            r->kept = 0;
            r->lvb_known = 0;
            if (!r->locks) res_gc(f, r);
            else process(f, r);
            r = next;
        }
    }
    vrt$$farm_set_state(f, F_RUNNING);
    for (k = 0; k < FARM_HASH; k++) {
        farm_olk *o = f->olk[k];
        while (o) {
            farm_olk *next = o->hnext;
            if (!o->sent && o->state != O_GRANTED) owner_go(f, o);
            o = next;
        }
    }
    replay(f);
}

/*
* Function: vrt$$lock_tick
*
* Description: The rebuild's progress (f->m held, the node has quorum): part C
*              once every member is done with part B and the hold for a
*              departed node is over.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       now        uint64_t     -               IN
*
* Side effects: Through finalize, self_drain: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$lock_tick(vrt$$farm *f, uint64_t now)
{
    if (f->state != F_REBUILD || f->dirdone != f->members || !f->locks_sent || f->rebuilt != f->members ||
        now < f->hold_until)
        return;
    finalize(f);
    self_drain(f);
}

/*
* Function: vrt$$lock_resume
*
* Description: Quorum is back (f->m held): the requests held meanwhile go out,
*              the messages kept are worked.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Through owner_go, replay, self_drain: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; sends on
*               the network; signals events or other threads; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$lock_resume(vrt$$farm *f)
{
    unsigned int k;
    for (k = 0; k < FARM_HASH; k++) {
        farm_olk *o;
        for (o = f->olk[k]; o; o = o->hnext)
            if (!o->sent && o->state != O_GRANTED) owner_go(f, o);
    }
    replay(f);
    self_drain(f);
}

/* ---- remastering ----------------------------------------------------------- */

/*
* Function: start_move
*
* Description: Step 1 of a remastering (f->m held): resource r, mastered here,
*              goes to node to - its value block and all its locks, all granted
*              (M_RMASTER). Requests for it are held from now on. A resource
*              with more locks than one message carries stays.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       r          farm_res *    -               IN/OUT
*       to         unsigned int  -               IN
*
* Side effects: Through lsend, vrt$$zalloc, vrt$$zfree: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; sends on
*               the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void start_move(vrt$$farm *f, farm_res *r, unsigned int to)
{
    size_t n = 0, cap;
    unsigned char *m;
    farm_mlk *l;
    farm_buf b;
    for (l = r->locks; l; l = l->next) n++;
    cap = 64 + FARM_RESLEN + FARM_LVBLEN + n * 8;
    if (cap > FARM_FRAMEMAX) return;
    m = (unsigned char *) vrt$$zalloc(f->zone, cap);
    if (!m) return;
    msg_start(f, &b, m, cap, M_RMASTER);
    vrt$$fb_str(&b, r->name, r->nlen);
    vrt$$fb_bytes(&b, r->lvb, FARM_LVBLEN);
    vrt$$fb_u64(&b, r->lvbseq);
    vrt$$fb_u8(&b, (unsigned int) r->lvb_invalid);
    vrt$$fb_u32(&b, (uint32_t) n);
    for (l = r->locks; l; l = l->next) {
        vrt$$fb_u8(&b, l->node);
        vrt$$fb_u32(&b, l->lkid);
        vrt$$fb_u8(&b, (unsigned int) l->gr);
        vrt$$fb_u8(&b, (unsigned int) l->valblk);
    }
    if (!b.bad) {
        r->moving = to;
        lsend(f, to, m, b.n);
    }
    vrt$$zfree(f->zone, m, cap);
}

/*
* Function: vrt$$lock_balance
*
* Description: Remastering, every FARM_BALANCE_MS on a running node of a farm
*              (f->m held): each resource mastered here that another member
*              used at least FARM_REMASTER_MIN times since the last look, more
*              than twice as often as this node, and on which nothing waits,
*              moves to that member (start_move). The counts are halved at
*              every look, so the past weighs less and less. Tombstones older
*              than FARM_TOMB_MS go.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       now        uint64_t     -               IN
*
* Side effects: Through res_del, start_move: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$lock_balance(vrt$$farm *f, uint64_t now)
{
    unsigned int k, j;
    if (!f->networked || f->state != F_RUNNING || now < f->next_balance) return;
    f->next_balance = now + FARM_BALANCE_MS;
    for (k = 0; k < FARM_HASH; k++) {
        farm_res *r = f->res[k];
        while (r) {
            farm_res *next = r->hnext;
            unsigned int best = 0;
            int quiet = 1;
            farm_mlk *l;
            if (r->moved_to) {
                if (now - r->moved_at > FARM_TOMB_MS) res_del(f, r);
                r = next;
                continue;
            }
            for (l = r->locks; l; l = l->next)
                if (l->q != Q_GRANT) quiet = 0;
            for (j = 1; j <= FARM_MAXNODE; j++)
                if (j != f->self && (f->members & FARM_BIT(j)) && r->act[j] > (best ? r->act[best] : 0)) best = j;
            if (!r->moving && quiet && best && r->act[best] >= FARM_REMASTER_MIN &&
                r->act[best] > 2u * r->act[f->self])
                start_move(f, r, best);
            for (j = 0; j <= FARM_MAXNODE; j++) r->act[j] = (uint16_t) (r->act[j] / 2);
            r = next;
        }
    }
}

/*
* Function: on_rmaster
*
* Description: Step 2 of a remastering, at the new master (f->m held): resource
*              and locks from the old master from. Taken - the directory
*              (M_DIRMOVE) and every node with a lock on it (M_NEWMASTER) are
*              told - unless this node masters the resource itself, which
*              cannot be; the answer to the old master either way
*              (M_RMASTERED).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       from       unsigned int  -               IN
*       b          farm_buf *    -               IN/OUT
*
* Side effects: Through lsend, res_del, res_get, send_name, vrt$$zalloc:
*               changes g_default_once, g_reg and t_zstatus; writes files,
*               pipes or devices; sends on the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_rmaster(vrt$$farm *f, unsigned int from, farm_buf *b)
{
    unsigned char name[FARM_RESLEN], lvb[FARM_LVBLEN], m[48 + FARM_RESLEN];
    unsigned int nlen = (unsigned int) vrt$$fg_str(b, name, sizeof name), inv, k;
    uint64_t seq;
    uint32_t n, i;
    farm_res *r;
    farm_set owners = 0;
    farm_buf o;
    int ok;
    vrt$$fg_bytes(b, lvb, FARM_LVBLEN);
    seq = vrt$$fg_u64(b);
    inv = vrt$$fg_u8(b);
    n = vrt$$fg_u32(b);
    r = res_find(f, name, nlen);
    ok = !b->bad && nlen && (!r || r->moved_to || (!r->locks && !r->moving));
    if (ok) {
        r = res_get(f, name, nlen);
        ok = r != NULL;
    }
    if (ok) {
        vrt$$move(r->lvb, lvb, FARM_LVBLEN);
        r->lvbseq = seq;
        r->lvb_invalid = (int) inv;
        vrt$$fill(r->act, 0, sizeof r->act);
        for (i = 0; i < n && ok; i++) {
            unsigned int node = vrt$$fg_u8(b);
            uint32_t lkid = vrt$$fg_u32(b);
            unsigned int gr = vrt$$fg_u8(b), vb = vrt$$fg_u8(b);
            farm_mlk *l;
            if (b->bad || node == 0 || node > FARM_MAXNODE || gr > 5) {
                ok = 0;
                break;
            }
            l = (farm_mlk *) vrt$$zalloc(f->zone, sizeof *l);
            if (!l) {
                ok = 0;
                break;
            }
            l->node = node;
            l->lkid = lkid;
            l->gr = (int) gr;
            l->rq = -1;
            l->q = Q_GRANT;
            l->seq = ++f->seq;
            l->valblk = (int) vb;
            l->next = r->locks;
            r->locks = l;
            owners |= FARM_BIT(node);
        }
        if (!ok) res_del(f, r);
    }
    msg_start(f, &o, m, sizeof m, M_RMASTERED);
    vrt$$fb_str(&o, name, nlen);
    vrt$$fb_u8(&o, (unsigned int) ok);
    if (!o.bad) lsend(f, from, m, o.n);
    if (!ok) return;
    msg_start(f, &o, m, sizeof m, M_DIRMOVE);
    vrt$$fb_str(&o, name, nlen);
    vrt$$fb_u8(&o, from);
    if (!o.bad) lsend(f, vrt$$farm_dirnode(f, name, nlen), m, o.n);
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (owners & FARM_BIT(k)) send_name(f, k, M_NEWMASTER, name, nlen, 0);
}

/*
* Function: on_rmastered
*
* Description: Step 3 of a remastering, at the old master (f->m held): the new
*              master from took the resource - the requests held for it go on:
*              M_NOTMASTER with its id for a request, M_FWD for a release -,
*              and the resource stays as a tombstone; or it did not - the
*              resource stays here and the held requests are worked.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       from       unsigned int  -               IN
*       b          farm_buf *    -               IN/OUT
*
* Side effects: Through forward, notmaster_send, vrt$$zfree: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; sends on the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_rmastered(vrt$$farm *f, unsigned int from, farm_buf *b)
{
    unsigned char name[FARM_RESLEN];
    unsigned int nlen = (unsigned int) vrt$$fg_str(b, name, sizeof name), ok = vrt$$fg_u8(b);
    farm_res *r = b->bad ? NULL : res_find(f, name, nlen);
    farm_defer *d;
    if (!r || r->moving != from) return;
    d = r->held_h;
    r->held_h = r->held_t = NULL;
    r->moving = 0;
    if (ok) {
        while (r->locks) {
            farm_mlk *l = r->locks;
            r->locks = l->next;
            vrt$$zfree(f->zone, l, sizeof *l);
        }
        r->moved_to = from;
        r->moved_at = vrt$$mono_ms();
    }
    while (d) {
        farm_defer *next = d->next;
        if (!ok) {
            /* worked here after all: through this node's own queue, as
             * if they had just come */
            d->next = NULL;
            if (f->self_t) f->self_t->next = d;
            else f->self_h = d;
            f->self_t = d;
        } else {
            farm_buf h = { d->msg, 0, d->len, 0 };
            unsigned int type = vrt$$fg_u8(&h);
            uint32_t lkid;
            (void) vrt$$fg_u64(&h);
            lkid = vrt$$fg_u32(&h);
            if (type == M_REQ && !h.bad) notmaster_send(f, d->from, lkid, from);
            else if (type == M_UNLOCK) forward(f, from, d->from, d->msg, d->len);
            vrt$$zfree(f->zone, d, sizeof *d + d->len);
        }
        d = next;
    }
}

/*
* Function: on_newmaster
*
* Description: M_NEWMASTER at an owner (f->m held): from masters the resource
*              now; every lock of this node on it sends its requests there.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       from       unsigned int  -               IN
*       b          farm_buf *    -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_newmaster(vrt$$farm *f, unsigned int from, farm_buf *b)
{
    unsigned char name[FARM_RESLEN];
    unsigned int nlen = (unsigned int) vrt$$fg_str(b, name, sizeof name), k;
    if (b->bad) return;
    for (k = 0; k < FARM_HASH; k++) {
        farm_olk *o;
        for (o = f->olk[k]; o; o = o->hnext)
            if (o->master && same_name(o->name, o->nlen, name, nlen)) o->master = from;
    }
}

/*
* Function: on_fwd
*
* Description: M_FWD at the new master (f->m held): a release that reached the
*              old master after the resource had left it, from the owner it
*              names - worked as if it had come straight from there.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       b          farm_buf *   -               IN/OUT
*
* Side effects: Through on_unlock: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; sends on the network; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_fwd(vrt$$farm *f, farm_buf *b)
{
    unsigned char in[96 + FARM_RESLEN + FARM_LVBLEN];
    unsigned int orig = vrt$$fg_u8(b);
    size_t n = vrt$$fg_str(b, in, sizeof in);
    farm_buf ib = { in, 0, n, 0 };
    unsigned int type;
    uint64_t tn;
    if (b->bad || orig == 0 || orig > FARM_MAXNODE || !(f->members & FARM_BIT(orig))) return;
    type = vrt$$fg_u8(&ib);
    tn = vrt$$fg_u64(&ib);
    if (ib.bad || type != M_UNLOCK || tn != f->tn) return;
    on_unlock(f, orig, &ib, in, n);
}

/* ---- what arrives ------------------------------------------------------------ */

/*
* Function: vrt$$lock_recv
*
* Description: A lock message from node from (f->m held). One of an earlier
*              transition is dropped; one of the transition this node has
*              accepted but not yet seen committed commits it (its coordinator
*              committed: the sender would not have it otherwise). What changes
*              the lock database waits while the node is not running: the
*              directory's and the masters' work (M_DIRLOOKUP, M_REQ, M_UNLOCK,
*              M_DIRREMOVE, M_DIRMOVE, M_RMASTER, M_FWD) until it runs, a
*              rebuild's lookup until this node's part A is complete. The
*              owner's messages are worked at once.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       from       unsigned int     -               IN
*       msg        unsigned char *  const           IN
*       len        size_t           -               IN
*
* Side effects: Through defer, dir_add, dir_del, olk_del, on_bast, on_diranswer
*               and 13 more: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; sends on the network; signals
*               events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$lock_recv(vrt$$farm *f, unsigned int from, const unsigned char *msg, size_t len)
{
    farm_buf b = { (unsigned char *) msg, 0, len, 0 };
    unsigned int type = vrt$$fg_u8(&b);
    uint64_t tn = vrt$$fg_u64(&b);
    int running = f->state == F_RUNNING;
    if (b.bad || f->state == F_STOPPED) return;
    if (tn > f->tn && tn == f->accepted && f->state == F_TRANSITION && (f->acc_members & FARM_BIT(from)))
        vrt$$farm_commit_local(f);
    if (tn != f->tn || !(f->members & FARM_BIT(from))) return;
    switch (type) {
    case M_DIRLOOKUP: {
        farm_buf p = b;
        unsigned char name[FARM_RESLEN];
        unsigned int rebuild;
        (void) vrt$$fg_str(&p, name, sizeof name);
        rebuild = vrt$$fg_u8(&p);
        if (rebuild ? (f->dirdone != f->members) : !running) defer(f, from, msg, len);
        else on_dirlookup(f, from, &b);
        break;
    }
    case M_DIRREMOVE:
        if (!running) defer(f, from, msg, len);
        else {
            unsigned char name[FARM_RESLEN];
            unsigned int nlen = (unsigned int) vrt$$fg_str(&b, name, sizeof name);
            farm_dir *d = b.bad ? NULL : dir_find(f, name, nlen);
            if (d && d->master == from) dir_del(f, d);
        }
        break;
    case M_DIRREG: {
        /* two masters for one resource (a remastering cut short): the one
         * with the newer value block, the lower id if both are the same -
         * the same answer whatever order the registrations come in */
        unsigned char name[FARM_RESLEN];
        unsigned int nlen = (unsigned int) vrt$$fg_str(&b, name, sizeof name);
        uint64_t seq = vrt$$fg_u64(&b);
        farm_dir *d;
        if (b.bad || !nlen) break;
        d = dir_find(f, name, nlen);
        if (!d) d = dir_add(f, name, nlen, from);
        else if (seq > d->seq || (seq == d->seq && from < d->master)) d->master = from;
        if (d && d->master == from) d->seq = seq;
        break;
    }
    case M_DIRDONE:
        f->dirdone |= FARM_BIT(from);
        if (f->state == F_REBUILD && f->dirdone == f->members) {
            part_b(f);
            replay(f);
        }
        break;
    case M_DIRANSWER:
        on_diranswer(f, &b);
        break;
    case M_REQ:
        if (!running) defer(f, from, msg, len);
        else on_req(f, from, &b, msg, len);
        break;
    case M_UNLOCK:
        if (!running) defer(f, from, msg, len);
        else on_unlock(f, from, &b, msg, len);
        break;
    case M_RELEASED: {
        uint32_t lkid = vrt$$fg_u32(&b);
        farm_olk *o = b.bad ? NULL : olk_find(f, lkid);
        if (o && o->state == O_RELEASED) olk_del(f, o);
        break;
    }
    case M_RMASTER:
        if (!running) defer(f, from, msg, len);
        else on_rmaster(f, from, &b);
        break;
    case M_RMASTERED:
        on_rmastered(f, from, &b);
        break;
    case M_NEWMASTER:
        on_newmaster(f, from, &b);
        break;
    case M_DIRMOVE:
        if (!running) defer(f, from, msg, len);
        else {
            unsigned char name[FARM_RESLEN];
            unsigned int nlen = (unsigned int) vrt$$fg_str(&b, name, sizeof name), old = vrt$$fg_u8(&b);
            farm_dir *d = b.bad || !nlen ? NULL : dir_find(f, name, nlen);
            if (b.bad || !nlen) break;
            if (!d) (void) dir_add(f, name, nlen, from);
            else if (d->master == old) d->master = from;
        }
        break;
    case M_FWD:
        if (!running) defer(f, from, msg, len);
        else on_fwd(f, &b);
        break;
    case M_GRANT:
        on_grant(f, &b);
        break;
    case M_BAST:
        on_bast(f, &b);
        break;
    case M_NOTMASTER:
        on_notmaster(f, &b);
        break;
    case M_REBUILD:
        on_rebuild(f, from, &b);
        break;
    case M_REBUILT:
        f->rebuilt |= FARM_BIT(from);
        break;
    default:
        break;
    }
    self_drain(f);
}

/* ---- the requests of the program ------------------------------------------- */

/*
* Function: vrt$$farm_lock
*
* Description: A new lock or a conversion on node f, as dlm_ls_lock: mode, the
*              lock status block, DLM_LKF_* flags, the resource name (with its
*              lockspace) for a new lock, the completion AST routine and its
*              argument, the blocking AST routine. 0, or -1 and errno: EINVAL
*              for a wrong argument or an unknown lock, EBUSY for a conversion
*              of a lock that is not granted, ENOMEM, ENOTCONN on a node that
*              stopped. The lock id is in the lock status block when the call
*              returns; the completion comes through the dispatch thread.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       f          vrt$$farm *       -               IN/OUT
*       mode       uint32_t          -               IN
*       lksb       dlm_lksb *        -               IN/OUT
*       flags      uint32_t          -               IN
*       name       void *            const           IN
*       namelen    unsigned int      -               IN
*       ast        void (*)(void *)  -               IN
*       arg        void *            -               IN/OUT
*       bast       void (*)(void *)  -               IN
*
* Side effects: Through owner_go, self_drain, vrt$$zalloc: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; sends on the network; signals events or other threads;
*               may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$farm_lock(vrt$$farm *f, uint32_t mode, struct dlm_lksb *lksb, uint32_t flags, const void *name,
                   unsigned int namelen, void (*ast)(void *), void *arg, void (*bast)(void *))
{
    farm_olk *o;
    if (mode > 5 || !lksb || !ast) {
        errno = EINVAL;
        return -1;
    }
    vrt$$mutex_lock(&f->m);
    if (f->state == F_STOPPED) {
        vrt$$mutex_unlock(&f->m);
        errno = ENOTCONN;
        return -1;
    }
    if (flags & DLM_LKF_CONVERT) {
        o = olk_find(f, lksb->sb_lkid);
        if (!o || o->state == O_RELEASED) {
            vrt$$mutex_unlock(&f->m);
            errno = EINVAL;
            return -1;
        }
        if (o->state != O_GRANTED) {
            vrt$$mutex_unlock(&f->m);
            errno = EBUSY;
            return -1;
        }
        o->ast = ast;
        o->bast = bast;
        o->arg = arg;
        o->lksb = lksb;
        o->flags = flags;
        if ((flags & DLM_LKF_VALBLK) && o->gr >= 4 && lksb->sb_lvbptr) {
            /* written at the master with the conversion: the lock's copy is
             * the newest value, one version on */
            vrt$$move(o->lvb, lksb->sb_lvbptr, FARM_LVBLEN);
            o->lvbseq++;
            o->have_lvb = 1;
        }
        o->rq = (int) mode;
        o->state = O_CONVERT;
        o->sent = 0;
        o->cancel = 0;
        owner_go(f, o);
        self_drain(f);
        vrt$$mutex_unlock(&f->m);
        return 0;
    }
    if (!name || namelen == 0 || namelen > FARM_RESLEN) {
        vrt$$mutex_unlock(&f->m);
        errno = EINVAL;
        return -1;
    }
    o = (farm_olk *) vrt$$zalloc(f->zone, sizeof *o);
    if (!o) {
        vrt$$mutex_unlock(&f->m);
        errno = ENOMEM;
        return -1;
    }
    do {
        o->lkid = f->next_lkid++;
        if (f->next_lkid == 0) f->next_lkid = 1;
    } while (o->lkid == 0 || olk_find(f, o->lkid));
    vrt$$move(o->name, name, namelen);
    o->nlen = namelen;
    o->gr = -1;
    o->rq = (int) mode;
    o->flags = flags;
    o->state = O_LOOKUP;
    o->lksb = lksb;
    o->ast = ast;
    o->bast = bast;
    o->arg = arg;
    o->hnext = f->olk[o->lkid % FARM_HASH];
    f->olk[o->lkid % FARM_HASH] = o;
    lksb->sb_lkid = o->lkid;                  /* known at return, as libdlm */
    /* another lock of this node on the resource knows its master */
    {
        unsigned int k;
        for (k = 0; k < FARM_HASH && !o->master; k++) {
            farm_olk *p;
            for (p = f->olk[k]; p; p = p->hnext)
                if (p != o && p->master && p->sent != 2 && same_name(p->name, p->nlen, o->name, o->nlen)) {
                    o->master = p->master;
                    break;
                }
        }
    }
    owner_go(f, o);
    self_drain(f);
    vrt$$mutex_unlock(&f->m);
    return 0;
}

/*
* Function: vrt$$farm_unlock
*
* Description: Releases or cancels a lock on node f, as dlm_ls_unlock (async:
*              the completion -DLM_EUNLOCK through the dispatch thread) and
*              dlm_ls_unlock_wait. DLM_LKF_CANCEL: a request that has not
*              reached its master is cancelled here, one that has is cancelled
*              there; a granted lock: EBUSY. A release: the lock must be
*              granted (EBUSY), its value block is written from PW or EX with
*              DLM_LKF_VALBLK; it goes at once, its master is told. 0, or
*              -1 and errno.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       lkid       uint32_t     -               IN
*       flags      uint32_t     -               IN
*       lksb       dlm_lksb *   -               IN/OUT
*       arg        void *       -               IN/OUT
*       async      int          -               IN
*
* Side effects: Through ev_ast, lsend, olk_del, self_drain: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; sends on the network; signals events or other threads;
*               may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$farm_unlock(vrt$$farm *f, uint32_t lkid, uint32_t flags, struct dlm_lksb *lksb, void *arg, int async)
{
    farm_olk *o;
    unsigned char m[64 + FARM_RESLEN + FARM_LVBLEN];
    farm_buf b;
    int wlvb, at_master;
    vrt$$mutex_lock(&f->m);
    o = olk_find(f, lkid);
    if (o && o->state == O_RELEASED) o = NULL;      /* released already */
    if (!o || f->state == F_STOPPED) {
        vrt$$mutex_unlock(&f->m);
        errno = o ? ENOTCONN : EINVAL;
        return -1;
    }
    /* the master has the lock, or will have it, and must hear of this:
     * running, or rebuilding with the lock rebuilt already */
    at_master = o->master &&
                ((f->state == F_RUNNING || f->state == F_HUNG) ||
                 (f->state == F_REBUILD && o->rebuilt_tn == f->tn && !o->rb_wait));
    if (flags & DLM_LKF_CANCEL) {
        if (o->state == O_GRANTED) {
            vrt$$mutex_unlock(&f->m);
            errno = EBUSY;
            return -1;
        }
        if (o->sent == 1 && at_master) {
            o->cancel = 1;
            o->cancel_arg = arg;
            msg_start(f, &b, m, sizeof m, M_UNLOCK);
            vrt$$fb_u32(&b, o->lkid);
            vrt$$fb_str(&b, o->name, o->nlen);
            vrt$$fb_u32(&b, DLM_LKF_CANCEL);
            vrt$$fb_u8(&b, 0);
            vrt$$fb_bytes(&b, o->lvb, FARM_LVBLEN);
            if (!b.bad) lsend(f, o->master, m, b.n);
        } else {
            ev_ast(f, o->ast, arg ? arg : o->arg, o->lksb, -DLM_ECANCEL, 0, o->lkid, NULL);
            if (o->state == O_CONVERT) {
                o->state = O_GRANTED;
                o->rq = -1;
                o->sent = 0;
            } else {
                olk_del(f, o);
            }
        }
        self_drain(f);
        vrt$$mutex_unlock(&f->m);
        return 0;
    }
    if (o->state != O_GRANTED) {
        vrt$$mutex_unlock(&f->m);
        errno = EBUSY;
        return -1;
    }
    wlvb = (flags & DLM_LKF_VALBLK) && o->gr >= 4 && lksb && lksb->sb_lvbptr;
    if (at_master) {
        msg_start(f, &b, m, sizeof m, M_UNLOCK);
        vrt$$fb_u32(&b, o->lkid);
        vrt$$fb_str(&b, o->name, o->nlen);
        vrt$$fb_u32(&b, flags & (DLM_LKF_IVVALBLK | DLM_LKF_VALBLK));
        vrt$$fb_u8(&b, (unsigned int) wlvb);
        if (wlvb) vrt$$fb_bytes(&b, lksb->sb_lvbptr, FARM_LVBLEN);
        else vrt$$fb_bytes(&b, o->lvb, FARM_LVBLEN);
        if (!b.bad) lsend(f, o->master, m, b.n);
    }
    if (async) ev_ast(f, o->ast, arg ? arg : o->arg, lksb, -DLM_EUNLOCK, 0, lkid, NULL);
    if (wlvb || (flags & DLM_LKF_IVVALBLK)) {
        /* it changes the value block: kept, as the master will have it,
         * until the master confirms it - a transition before that delivers
         * it with the rebuild */
        if (wlvb) {
            vrt$$move(o->lvb, lksb->sb_lvbptr, FARM_LVBLEN);
            o->have_lvb = 1;
        } else {
            o->have_lvb = 0;
        }
        o->lvbseq++;
        o->state = O_RELEASED;
        o->gr = o->rq = -1;
        o->flags = flags & (DLM_LKF_IVVALBLK | DLM_LKF_VALBLK);
        o->sent = 0;
        o->lksb = NULL;
        o->ast = o->bast = NULL;
    } else {
        olk_del(f, o);
    }
    self_drain(f);
    vrt$$mutex_unlock(&f->m);
    return 0;
}

/*
* Function: vrt$$lock_drop_all
*
* Description: Node f stops (f->m held): every request still waiting ends with
*              -ENOTCONN ($ENQ: SS$_NOSUCHDEV), every lock, resource, directory
*              entry and kept message goes.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Through dir_del, ev_ast, olk_del, res_del, vrt$$zfree: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$lock_drop_all(vrt$$farm *f)
{
    unsigned int k;
    for (k = 0; k < FARM_HASH; k++) {
        while (f->olk[k]) {
            farm_olk *o = f->olk[k];
            if (o->state != O_GRANTED && o->state != O_RELEASED)
                ev_ast(f, o->ast, o->arg, o->lksb, -ENOTCONN, 0, o->lkid, NULL);
            olk_del(f, o);
        }
        while (f->res[k]) res_del(f, f->res[k]);
        while (f->dir[k]) dir_del(f, f->dir[k]);
    }
    while (f->defer_h) {
        farm_defer *d = f->defer_h;
        f->defer_h = d->next;
        vrt$$zfree(f->zone, d, sizeof *d + d->len);
    }
    f->defer_t = NULL;
    while (f->self_h) {
        farm_defer *d = f->self_h;
        f->self_h = d->next;
        vrt$$zfree(f->zone, d, sizeof *d + d->len);
    }
    f->self_t = NULL;
}

/*
* Function: vrt$$farm_resource_count
*
* Description: How many resources node f masters (tests: a released resource
*              must not stay behind).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$farm_resource_count(vrt$$farm *f)
{
    int n = 0;
    unsigned int k;
    vrt$$mutex_lock(&f->m);
    for (k = 0; k < FARM_HASH; k++) {
        farm_res *r;
        for (r = f->res[k]; r; r = r->hnext)
            if (!r->moved_to) n++;
    }
    vrt$$mutex_unlock(&f->m);
    return n;
}

/* ---- the libdlm interface (vrt_dlm.h) --------------------------------------- */

/*
* Function: vrt$$farm_create_lockspace
*
* Description: The lockspace name on the process's node (dlm_create_lockspace):
*              its name qualifies every resource name in it. NULL and errno
*              EINVAL or ENOMEM.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       name       char *        const           IN
*       mode       unsigned int  -               IN
*
* Side effects: Through vrt$$farm_default, vrt$$zalloc: changes g_default_once,
*               g_dm, g_fatal_entered, g_named, g_reg, g_strzone_once, g_zones
*               and t_zstatus; writes files, pipes or devices; starts threads;
*               signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
dlm_lshandle_t vrt$$farm_create_lockspace(const char *name, unsigned int mode)
{
    vrt$$farm *f = vrt$$farm_default();
    size_t n = name ? vrt$$strlen(name) : 0;
    farm_ls *ls;
    (void) mode;
    if (!f) {
        errno = ENOMEM;
        return NULL;
    }
    if (n == 0 || n > DLM_LOCKSPACE_LEN) {
        errno = EINVAL;
        return NULL;
    }
    ls = (farm_ls *) vrt$$zalloc(f->zone, sizeof *ls);
    if (!ls) {
        errno = ENOMEM;
        return NULL;
    }
    ls->f = f;
    ls->nlen = (unsigned int) n;
    vrt$$move(ls->name, name, n);
    return ls;
}

/*
* Function: vrt$$farm_open_lockspace
*
* Description: As vrt$$farm_create_lockspace (dlm_open_lockspace): on the farm
*              a lockspace is only a name.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       name       char *    const           IN
*
* Side effects: Through vrt$$farm_create_lockspace: changes g_default_once,
*               g_dm, g_fatal_entered, g_named, g_reg, g_strzone_once, g_zones
*               and t_zstatus; writes files, pipes or devices; starts threads;
*               signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
dlm_lshandle_t vrt$$farm_open_lockspace(const char *name)
{
    return vrt$$farm_create_lockspace(name, 0);
}

/*
* Function: vrt$$farm_ls_pthread_init
*
* Description: dlm_ls_pthread_init: the node's dispatch thread runs already.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       ls         dlm_lshandle_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$farm_ls_pthread_init(dlm_lshandle_t ls)
{
    return ls ? 0 : -1;
}

/*
* Function: vrt$$farm_ls_lock
*
* Description: dlm_ls_lock on the farm: the resource name qualified by the
*              lockspace's ("<lockspace>:<name>"), then vrt$$farm_lock. parent
*              and range are not used (enq.c qualifies sub-locks itself).
*
* Parameters:
*
*       Parameter  Datatype                const/volatile  Input/Output/Both
*       ls         dlm_lshandle_t          -               IN
*       mode       uint32_t                -               IN
*       lksb       dlm_lksb *              -               IN/OUT
*       flags      uint32_t                -               IN
*       name       void *                  const           IN
*       namelen    unsigned int            -               IN
*       parent     uint32_t                -               IN
*       astaddr    void (*)(void *astarg)  -               IN
*       astarg     void *                  -               IN/OUT
*       bastaddr   void (*)(void *astarg)  -               IN
*       range      void *                  -               IN/OUT
*
* Side effects: Through vrt$$farm_lock: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$farm_ls_lock(dlm_lshandle_t ls, uint32_t mode, struct dlm_lksb *lksb, uint32_t flags, const void *name,
                      unsigned int namelen, uint32_t parent, void (*astaddr)(void *astarg), void *astarg,
                      void (*bastaddr)(void *astarg), void *range)
{
    farm_ls *l = (farm_ls *) ls;
    unsigned char full[FARM_RESLEN];
    (void) parent;
    (void) range;
    if (!l) {
        errno = EINVAL;
        return -1;
    }
    if (flags & DLM_LKF_CONVERT)
        return vrt$$farm_lock(l->f, mode, lksb, flags, NULL, 0, astaddr, astarg, bastaddr);
    if (!name || namelen == 0 || namelen > DLM_RESNAME_MAXLEN) {
        errno = EINVAL;
        return -1;
    }
    vrt$$move(full, l->name, l->nlen);
    full[l->nlen] = ':';
    vrt$$move(full + l->nlen + 1, name, namelen);
    return vrt$$farm_lock(l->f, mode, lksb, flags, full, l->nlen + 1 + namelen, astaddr, astarg, bastaddr);
}

/*
* Function: vrt$$farm_ls_unlock
*
* Description: dlm_ls_unlock on the farm: the completion comes as an AST.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       ls         dlm_lshandle_t  -               IN
*       lkid       uint32_t        -               IN
*       flags      uint32_t        -               IN
*       lksb       dlm_lksb *      -               IN/OUT
*       astarg     void *          -               IN/OUT
*
* Side effects: Through vrt$$farm_unlock: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$farm_ls_unlock(dlm_lshandle_t ls, uint32_t lkid, uint32_t flags, struct dlm_lksb *lksb, void *astarg)
{
    farm_ls *l = (farm_ls *) ls;
    if (!l) {
        errno = EINVAL;
        return -1;
    }
    return vrt$$farm_unlock(l->f, lkid, flags, lksb, astarg, 1);
}

/*
* Function: vrt$$farm_ls_unlock_wait
*
* Description: dlm_ls_unlock_wait on the farm: no AST; done when it returns.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       ls         dlm_lshandle_t  -               IN
*       lkid       uint32_t        -               IN
*       flags      uint32_t        -               IN
*       lksb       dlm_lksb *      -               IN/OUT
*
* Side effects: Through vrt$$farm_unlock: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's lock manager)
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$farm_ls_unlock_wait(dlm_lshandle_t ls, uint32_t lkid, uint32_t flags, struct dlm_lksb *lksb)
{
    farm_ls *l = (farm_ls *) ls;
    if (!l) {
        errno = EINVAL;
        return -1;
    }
    return vrt$$farm_unlock(l->f, lkid, flags, lksb, NULL, 0);
}
