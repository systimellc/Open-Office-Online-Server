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
 * dlm_mock.c - in-process lock manager with Linux DLM semantics
 * (TEST ONLY). Grant/convert/wait queues, compatibility matrix, FIFO
 * grant order, conversions first, NOQUEUE (-EAGAIN), CANCEL (-ECANCEL),
 * value blocks incl. invalidation, blocking ASTs; callbacks delivered
 * by one dispatch thread like libdlm with dlm_ls_pthread_init().
 */
#define _GNU_SOURCE
#include "libdlm.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>

/* test hook: a new lock request returns this much later, after the DLM
 * has queued (and possibly granted) it, so that the completion arrives
 * before dlm_ls_lock() returns - the race the real libdlm can produce */
volatile int dlm_mock_lock_delay_ms;

/* test hooks: the name of the resource of the last new lock request, byte
 * for byte as the lock manager was handed it; and the name of the lock
 * space that was asked for last, with the number of times one was */
char dlm_mock_last_name[DLM_RESNAME_MAXLEN];
unsigned int dlm_mock_last_namelen;
char dlm_mock_lockspace[256];
int dlm_mock_lockspace_asked;

static void lockspace_seen(const char *name)
{
    size_t n = strlen(name);
    if (n >= sizeof dlm_mock_lockspace) n = sizeof dlm_mock_lockspace - 1;
    memcpy(dlm_mock_lockspace, name, n);
    dlm_mock_lockspace[n] = 0;
    dlm_mock_lockspace_asked++;
}

enum { Q_GRANT, Q_CONVERT, Q_WAIT };

typedef struct mres {
    struct mres *next;
    char         name[DLM_RESNAME_MAXLEN];
    unsigned int nlen;
    char         lvb[DLM_USER_LVB_LEN];
    int          lvb_invalid;
} mres;

typedef struct mlk {
    struct mlk *next;
    uint32_t    lkid;
    mres       *res;
    int         gr, rq, q;
    uint64_t    seq;
    struct dlm_lksb *lksb;
    void      (*ast)(void *);
    void      (*bast)(void *);
    void       *arg;
    int         valblk;
    int         bast_sent;
} mlk;

typedef struct ev {
    struct ev *next;
    void     (*fn)(void *);
    void      *arg;
    struct dlm_lksb *lksb;
    int        status, sbflags;
    uint32_t   lkid;
} ev;

static pthread_mutex_t mm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  mc = PTHREAD_COND_INITIALIZER;
static mres *g_res;
static mlk  *g_locks;
static ev   *g_evh, *g_evt;
static uint32_t g_lkid = 100;
static uint64_t g_seq;
static int g_thread_started;

static const int COMPAT[6][6] = {
    /*        NL CR CW PR PW EX */
    /* NL */ { 1, 1, 1, 1, 1, 1 },
    /* CR */ { 1, 1, 1, 1, 1, 0 },
    /* CW */ { 1, 1, 1, 0, 0, 0 },
    /* PR */ { 1, 1, 0, 1, 0, 0 },
    /* PW */ { 1, 1, 0, 0, 0, 0 },
    /* EX */ { 1, 0, 0, 0, 0, 0 },
};

static void *dispatch(void *a)
{
    (void) a;
    pthread_mutex_lock(&mm);
    for (;;) {
        ev *e;
        while (!g_evh) pthread_cond_wait(&mc, &mm);
        e = g_evh;
        g_evh = e->next;
        if (!g_evh) g_evt = NULL;
        if (e->lksb) {
            e->lksb->sb_status = e->status;
            e->lksb->sb_flags = (char) e->sbflags;
            e->lksb->sb_lkid = e->lkid;
        }
        pthread_mutex_unlock(&mm);
        e->fn(e->arg);
        free(e);
        pthread_mutex_lock(&mm);
    }
    return NULL;
}

static void post(void (*fn)(void *), void *arg, struct dlm_lksb *lksb,
                 int status, int sbflags, uint32_t lkid)
{
    ev *e = calloc(1, sizeof *e);
    e->fn = fn;
    e->arg = arg;
    e->lksb = lksb;
    e->status = status;
    e->sbflags = sbflags;
    e->lkid = lkid;
    if (g_evt) g_evt->next = e;
    else g_evh = e;
    g_evt = e;
    pthread_cond_signal(&mc);
}

static mres *res_get(const void *name, unsigned int n, int create)
{
    mres *r;
    for (r = g_res; r; r = r->next)
        if (r->nlen == n && memcmp(r->name, name, n) == 0) return r;
    if (!create) return NULL;
    r = calloc(1, sizeof *r);
    memcpy(r->name, name, n);
    r->nlen = n;
    r->next = g_res;
    g_res = r;
    return r;
}

static void res_gc(mres *r)
{
    mlk *l;
    mres **pp;
    for (l = g_locks; l; l = l->next)
        if (l->res == r) return;
    for (pp = &g_res; *pp; pp = &(*pp)->next)
        if (*pp == r) { *pp = r->next; free(r); return; }
}

static mlk *lk_find(uint32_t id)
{
    mlk *l;
    for (l = g_locks; l; l = l->next)
        if (l->lkid == id) return l;
    return NULL;
}

static void lk_remove(mlk *l)
{
    mlk **pp;
    for (pp = &g_locks; *pp; pp = &(*pp)->next)
        if (*pp == l) { *pp = l->next; return; }
}

static int compatible(mres *r, mlk *self, int mode)
{
    mlk *l;
    for (l = g_locks; l; l = l->next)
        if (l->res == r && l != self && l->gr >= 0 && !COMPAT[l->gr][mode])
            return 0;
    return 1;
}

static int queue_busy(mres *r, mlk *self, int including_wait)
{
    mlk *l;
    for (l = g_locks; l; l = l->next)
        if (l->res == r && l != self &&
            (l->q == Q_CONVERT || (including_wait && l->q == Q_WAIT)))
            return 1;
    return 0;
}

static void grant(mlk *l)
{
    int sbf = 0;
    if (l->valblk && l->lksb && l->lksb->sb_lvbptr) {
        memcpy(l->lksb->sb_lvbptr, l->res->lvb, DLM_USER_LVB_LEN);
        if (l->res->lvb_invalid) sbf |= DLM_SBF_VALNOTVALID;
    }
    l->gr = l->rq;
    l->rq = -1;
    l->q = Q_GRANT;
    l->bast_sent = 0;
    post(l->ast, l->arg, l->lksb, 0, sbf, l->lkid);
}

static mlk *oldest(mres *r, int q)
{
    mlk *l, *best = NULL;
    for (l = g_locks; l; l = l->next)
        if (l->res == r && l->q == q && (!best || l->seq < best->seq)) best = l;
    return best;
}

static void process(mres *r)
{
    int changed = 1;
    mlk *l, *g;
    while (changed) {
        changed = 0;
        for (;;) {
            l = oldest(r, Q_CONVERT);
            if (!l || !compatible(r, l, l->rq)) break;
            grant(l);
            changed = 1;
        }
        if (oldest(r, Q_CONVERT)) break;
        for (;;) {
            l = oldest(r, Q_WAIT);
            if (!l || !compatible(r, l, l->rq)) break;
            grant(l);
            changed = 1;
        }
    }
    /* blocking ASTs to holders that block a pending request */
    for (l = g_locks; l; l = l->next) {
        if (l->res != r || l->q == Q_GRANT) continue;
        for (g = g_locks; g; g = g->next)
            if (g->res == r && g != l && g->gr >= 0 && !COMPAT[g->gr][l->rq] &&
                g->bast && !g->bast_sent) {
                g->bast_sent = 1;
                post(g->bast, g->arg, NULL, 0, 0, g->lkid);
            }
    }
}

dlm_lshandle_t dlm_create_lockspace(const char *name, mode_t mode)
{
    (void) mode;
    lockspace_seen(name);
    return (dlm_lshandle_t) name;
}

dlm_lshandle_t dlm_open_lockspace(const char *name)
{
    lockspace_seen(name);
    return (dlm_lshandle_t) name;
}

int dlm_close_lockspace(dlm_lshandle_t ls)
{
    (void) ls;
    return 0;
}

int dlm_ls_pthread_init(dlm_lshandle_t ls)
{
    pthread_t t;
    (void) ls;
    pthread_mutex_lock(&mm);
    if (!g_thread_started) {
        g_thread_started = 1;
        pthread_create(&t, NULL, dispatch, NULL);
        pthread_detach(t);
    }
    pthread_mutex_unlock(&mm);
    return 0;
}

int dlm_ls_lock(dlm_lshandle_t ls, uint32_t mode, struct dlm_lksb *lksb,
                uint32_t flags, const void *name, unsigned int namelen,
                uint32_t parent, void (*ast)(void *), void *arg,
                void (*bast)(void *), void *range)
{
    mlk *l;
    (void) ls; (void) parent; (void) range;
    if (mode > 5 || !lksb || !ast) { errno = EINVAL; return -1; }
    pthread_mutex_lock(&mm);
    if (flags & DLM_LKF_CONVERT) {
        l = lk_find(lksb->sb_lkid);
        if (!l) { pthread_mutex_unlock(&mm); errno = EINVAL; return -1; }
        if (l->q != Q_GRANT) { pthread_mutex_unlock(&mm); errno = EBUSY; return -1; }
        l->ast = ast;
        l->bast = bast;
        l->arg = arg;
        l->lksb = lksb;
        l->valblk = (flags & DLM_LKF_VALBLK) != 0;
        if (l->valblk && l->gr >= 4 && lksb->sb_lvbptr) {
            memcpy(l->res->lvb, lksb->sb_lvbptr, DLM_USER_LVB_LEN);
            l->res->lvb_invalid = 0;
        }
        if ((flags & DLM_LKF_NOQUEUE) &&
            (!compatible(l->res, l, (int) mode) || queue_busy(l->res, l, 0))) {
            post(ast, arg, lksb, -EAGAIN, 0, l->lkid);
            pthread_mutex_unlock(&mm);
            return 0;
        }
        l->rq = (int) mode;
        l->q = Q_CONVERT;
        l->seq = ++g_seq;
        process(l->res);
        pthread_mutex_unlock(&mm);
        return 0;
    }
    if (!name || namelen == 0 || namelen > DLM_RESNAME_MAXLEN) {
        pthread_mutex_unlock(&mm);
        errno = EINVAL;
        return -1;
    }
    memcpy(dlm_mock_last_name, name, namelen);
    dlm_mock_last_namelen = namelen;
    l = calloc(1, sizeof *l);
    l->res = res_get(name, namelen, 1);
    l->lkid = ++g_lkid;
    l->gr = -1;
    l->rq = (int) mode;
    l->q = Q_WAIT;
    l->seq = ++g_seq;
    l->lksb = lksb;
    l->ast = ast;
    l->bast = bast;
    l->arg = arg;
    l->valblk = (flags & DLM_LKF_VALBLK) != 0;
    lksb->sb_lkid = l->lkid;                 /* known at return, as libdlm */
    if ((flags & DLM_LKF_NOQUEUE) &&
        (!compatible(l->res, l, (int) mode) || queue_busy(l->res, l, 1))) {
        mres *r = l->res;
        post(ast, arg, lksb, -EAGAIN, 0, l->lkid);
        free(l);
        res_gc(r);
        pthread_mutex_unlock(&mm);
        return 0;
    }
    l->next = g_locks;
    g_locks = l;
    process(l->res);
    pthread_mutex_unlock(&mm);
    if (dlm_mock_lock_delay_ms > 0) {
        struct timespec ts = { 0, dlm_mock_lock_delay_ms * 1000000L };
        nanosleep(&ts, NULL);
    }
    return 0;
}

static int do_unlock(uint32_t lkid, uint32_t flags, struct dlm_lksb *lksb,
                     void *arg, int async)
{
    mlk *l;
    mres *r;
    pthread_mutex_lock(&mm);
    l = lk_find(lkid);
    if (!l) { pthread_mutex_unlock(&mm); errno = EINVAL; return -1; }
    r = l->res;
    if (flags & DLM_LKF_CANCEL) {
        if (l->q == Q_GRANT) { pthread_mutex_unlock(&mm); errno = EBUSY; return -1; }
        if (l->q == Q_WAIT) {
            lk_remove(l);
            post(l->ast, arg ? arg : l->arg, l->lksb, -DLM_ECANCEL, 0, l->lkid);
            free(l);
        } else {
            l->q = Q_GRANT;
            l->rq = -1;
            post(l->ast, arg ? arg : l->arg, l->lksb, -DLM_ECANCEL, 0, l->lkid);
        }
        process(r);
        res_gc(r);
        pthread_mutex_unlock(&mm);
        return 0;
    }
    if (l->q != Q_GRANT) { pthread_mutex_unlock(&mm); errno = EBUSY; return -1; }
    if ((flags & DLM_LKF_VALBLK) && l->gr >= 4 && lksb && lksb->sb_lvbptr) {
        memcpy(r->lvb, lksb->sb_lvbptr, DLM_USER_LVB_LEN);
        r->lvb_invalid = 0;
    }
    if (flags & DLM_LKF_IVVALBLK) r->lvb_invalid = 1;
    lk_remove(l);
    if (async) post(l->ast, arg ? arg : l->arg, lksb, -DLM_EUNLOCK, 0, lkid);
    free(l);
    process(r);
    res_gc(r);
    pthread_mutex_unlock(&mm);
    return 0;
}

int dlm_ls_unlock(dlm_lshandle_t ls, uint32_t lkid, uint32_t flags,
                  struct dlm_lksb *lksb, void *arg)
{
    (void) ls;
    return do_unlock(lkid, flags, lksb, arg, 1);
}

int dlm_ls_unlock_wait(dlm_lshandle_t ls, uint32_t lkid, uint32_t flags,
                       struct dlm_lksb *lksb)
{
    (void) ls;
    return do_unlock(lkid, flags, lksb, NULL, 0);
}

int dlm_mock_resource_count(void)
{
    int n = 0;
    mres *r;
    pthread_mutex_lock(&mm);
    for (r = g_res; r; r = r->next) n++;
    pthread_mutex_unlock(&mm);
    return n;
}
