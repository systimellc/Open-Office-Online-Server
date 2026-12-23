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
 * session.c - view sessions (see session.h)
 */
#include "session.h"
#include "rnd.h"
#include "text.h"
#include "dscacc.h"   /* the table of sessions: an array descriptor (rule 21) */

static plat_mutex     g_mtx;
/* the sessions by slot, g_max of them (NULL: a free slot), reached only
 * through arr_ptr/arr_set_ptr, which test the slot against the table */
static struct dsc$descriptor_a g_slots;
static unsigned       g_max;
static unsigned       g_anon_max;   /* slots Online Viewer sessions may hold */
static unsigned       g_evicted;    /* since the last sess_take_evicted()  */
static unsigned int   g_zone;
static uint64_t       g_idle_ms;
static int            g_started;
static sess_free_fn   g_free_hook;

/*
* Function: sess_set_free_hook
*
* Description: Sets the function free_session calls for every session it frees,
*              before anything else (app.c: release the host lock, stop the
*              worker, leave the show).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       fn         sess_free_fn  -               IN
*
* Side effects: Changes g_free_hook.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void sess_set_free_hook(sess_free_fn fn)
{
    g_free_hook = fn;
}

/*
* Function: free_session
*
* Description: Ends the session s: the hook first (an edit session releases its
*              host lock and stops its worker, a reading view its view), then
*              the access token is overwritten, the job directory removed,
*              every string, the locks and the record itself given back, and
*              the id cleared.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Can give the memory of s back (it is empty then).
*               Through plat_remove_tree: changes w_nul; creates, moves or
*               deletes files and directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       A OneNote view's notebook goes through the hook
*   2026-12-12  Bruli       Claude       Its control block head zeroed before the memory goes back
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*   2026-12-20  Bruli       Claude       The user's name and id (who is editing) are given back
*
* Copyright: (C) Bruli, 2026
*
*/
static void free_session(session *s)
{
    BLK_IN(s, session);
    /* an edit session first releases its host lock and stops its worker
     * (the hook) - a reading view its view, and the worker when it was the
     * last reader, a OneNote view its notebook; then the ordinary teardown
     * frees memory */
    if ((s->editing || s->reading || s->broadcast || s->notebook) && g_free_hook) g_free_hook(s);
    /* the token is a bearer credential for the user's document: it is
     * overwritten before STR$FREE1_DX hands the memory back */
    dsc_wipe(&s->token);
    if (s->jobdir.dsc$w_length) plat_remove_tree(&s->jobdir);
    str$free1_dx(&s->src);
    str$free1_dx(&s->token);
    str$free1_dx(&s->filename);
    str$free1_dx(&s->ext);
    str$free1_dx(&s->version);
    str$free1_dx(&s->brand);
    str$free1_dx(&s->close_url);
    str$free1_dx(&s->edit_url);
    str$free1_dx(&s->note);
    str$free1_dx(&s->jobdir);
    str$free1_dx(&s->pdf);
    str$free1_dx(&s->error);
    str$free1_dx(&s->edit_error);
    str$free1_dx(&s->ref);
    str$free1_dx(&s->user_name);
    str$free1_dx(&s->user_id);
    plat_mutex_free(&s->work);
    plat_mutex_free(&s->line);
    plat_mutex_free(&s->load);
    mem_fill(s->id, 0, SID_LEN);
    /* no block any more: a pointer to it that somebody kept finds a head
     * of zeros at the next check, whatever the zone does with the memory */
    mem_fill(&s->blk, 0, sizeof s->blk);
    zfree(g_zone, s);
}

/*
* Function: sess_start
*
* Description: The table is one block for the life of the service, sized by
*              MaxSessions: a session is looked up by scanning it, which at a
*              few hundred slots is cheaper than any index and has no state to
*              corrupt. Anonymous (Online Viewer) sessions get a share of it,
*              at least one.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       c          config *      const           IN
*       zone       unsigned int  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Changes g_anon_max, g_evicted, g_idle_ms, g_max, g_slots,
*               g_started and g_zone.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int sess_start(const config *c, unsigned int zone)
{
    BLK_IN(c, config);
    g_zone = zone;
    g_max = c->max_sessions;
    g_anon_max = g_max / ANON_SHARE ? g_max / ANON_SHARE : 1;
    g_evicted = 0;
    g_idle_ms = (uint64_t) c->session_idle_min * 60u * 1000u;
    /* a valid, empty array first: arr_get1 takes no zeroed descriptor -
     * and gives the slots zeroed, every one free */
    arr_view(&g_slots, (void *) 0, sizeof(session *), 0);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&g_slots, sizeof(session *), g_max, zone)) || arr_count(&g_slots) != g_max)
        return 0;
    plat_mutex_init(&g_mtx);
    g_started = 1;
    return 1;
}

/*
* Function: sess_stop
*
* Description: at shutdown: every session is freed through free_session, so
*              host locks are released and job directories removed, not just
*              memory returned
*
* Parameters:
*
*       None
*
* Side effects: Changes g_slots and g_started.
*               Through free_session: changes w_nul; creates, moves or deletes
*               files and directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
void sess_stop(void)
{
    unsigned i;
    if (!g_started) return;
    plat_lock(&g_mtx);
    for (i = 0; i < g_max; i++) {
        session *s = (session *) arr_ptr(&g_slots, i);
        if (s) {
            free_session(s);
            arr_set_ptr(&g_slots, i, NULL);
        }
    }
    plat_unlock(&g_mtx);
    arr_free1(&g_slots, g_zone);
    g_started = 0;
}

/*
* Function: expired
*
* Description: 1 if the session s has expired: the host's expiry of the access
*              token has passed (wall, the system time), or it has been idle
*              for longer than the idle limit, or it is anonymous and was not
*              used within ANON_FIRST_USE_MS of its creation (mono, a monotonic
*              clock); else 0. A reading of the clock that is older than the
*              session's last use is no idle time.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  const           IN
*       wall       uint64_t   -               IN
*       mono       uint64_t   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-23  Bruli       Claude       A clock reading older than the last use is no idle time (requests together)
*
* Copyright: (C) Bruli, 2026
*
*/
static int expired(const session *s, uint64_t wall, uint64_t mono)
{
    BLK_IN(s, session);
    /* A caller reads the clock before it has the table for itself, so mono
     * can be a moment EARLIER than the time another thread has just
     * written into the session: that is no idle time at all, and must not
     * be subtracted - the difference of two unsigned numbers would be an
     * enormous one, and the session "expired" for this one request (until
     * 1.0.1780 it was: of requests that came together, one in a hundred
     * was answered "not found"). */
    uint64_t idle = mono > s->last ? mono - s->last : 0u;
    uint64_t age = mono > s->created ? mono - s->created : 0u;
    if (wall >= s->expires_ms || idle >= g_idle_ms) return 1;
    return s->anon && !s->used && age >= ANON_FIRST_USE_MS;
}

/*
* Function: sess_sweep
*
* Description: Expired sessions leave the table at once; one still in use by a
*              request is freed by the sess_put() of that request.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_slots.
*               Through free_session: changes w_nul; creates, moves or deletes
*               files and directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
void sess_sweep(void)
{
    session *gone_[64];
    struct dsc$descriptor_a gone;      /* the sessions to free, by number */
    size_t ngone = 0, i;
    unsigned k;
    uint64_t wall = plat_now_ms(), mono = plat_mono_ms();
    ARR_OF(gone, gone_);
    plat_lock(&g_mtx);
    for (k = 0; k < g_max && ngone < arr_count(&gone); k++) {
        session *s = (session *) arr_ptr(&g_slots, k);
        if (s && expired(s, wall, mono)) {
            arr_set_ptr(&g_slots, k, NULL);
            s->dead = 1;
            if (s->refs == 0) arr_set_ptr(&gone, ngone++, s);
        }
    }
    plat_unlock(&g_mtx);
    /* outside the lock: removing a job directory can take a while */
    for (i = 0; i < ngone; i++) free_session((session *) arr_ptr(&gone, i));
}

/*
* Function: anon_victim
*
* Description: The Online Viewer session to replace, or NULL: one that no
*              request is using, and of those first the oldest whose document
*              was never asked for (what a flood leaves behind), else the one
*              unused for longest. Called with g_mtx held; *slot receives its
*              index.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       slot       unsigned *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static session *anon_victim(unsigned *slot)
{
    session *never = NULL, *lru = NULL;
    unsigned k, kn = 0, kl = 0;
    for (k = 0; k < g_max; k++) {
        session *s = (session *) arr_ptr(&g_slots, k);
        if (!s || !s->anon || s->refs) continue;
        if (!s->used && (!never || s->created < never->created)) { never = s; kn = k; }
        if (!lru || s->last < lru->last) { lru = s; kl = k; }
    }
    *slot = never ? kn : kl;
    return never ? never : lru;
}

/*
* Function: sess_new
*
* Description: a new session with one reference; anon: an Online Viewer session
*              (see above). NULL when the table is full and nothing may be
*              replaced, or without randomness.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       anon       int       -               IN
*
* Side effects: Changes g_evicted and g_slots.
*               Through free_session, rnd_bytes, sess_sweep: changes g_evsrc,
*               g_logdate, g_logfile, g_rnd_ask_at, g_rnd_from, g_rnd_mtx,
*               g_rnd_stood_in, g_rnd_wait and 1 more; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       A session is a control block (dsc.h): its head made with it
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       The user's name and id (who is editing) start empty
*
* Copyright: (C) Bruli, 2026
*
*/
session *sess_new(int anon)
{
    unsigned char rnd[32];
    struct dsc$descriptor rnd_d;     /* the block above, as it is passed on */
    session *s, *gone = NULL;
    $DESCRIPTOR_D(id);
    unsigned k, free_slot, nanon = 0;
    uint64_t now = plat_now_ms(), mono = plat_mono_ms();

    sess_sweep();
    mem_fill(rnd, 0, sizeof rnd);   /* (as in wopi_corr_new) */
    dsc_view(&rnd_d, rnd, sizeof rnd);
    if (!rnd_bytes(&rnd_d)) return NULL;
    if (!$VMS_STATUS_SUCCESS(b64_append(&id, &rnd_d, 1)) || id.dsc$w_length != SID_LEN) {
        str$free1_dx(&id);
        return NULL;
    }
    mem_fill(rnd, 0, sizeof rnd);
    s = (session *) zalloc(g_zone, sizeof *s);
    if (!s) { str$free1_dx(&id); return NULL; }
    mem_fill(s, 0, sizeof *s);
    blk_init(&s->blk, session_BID, sizeof *s);
    /* the id is SID_LEN characters - checked above - and the slot keeps it
     * as a fixed field, compared in sess_get without an allocation */
    dsc_copy_out(s->id, SID_LEN, &id);
    str$free1_dx(&id);
    s->refs = 1;
    s->created = s->last = mono;
    s->expires_ms = now + 12u * 3600u * 1000u;  /* until the host's TTL is set */
    s->anon = anon;
    s->state = S_NEW;
    s->kind = SK_WOPI;
    dsc_init(&s->src); dsc_init(&s->token); dsc_init(&s->filename); dsc_init(&s->ext);
    dsc_init(&s->version); dsc_init(&s->brand); dsc_init(&s->close_url); dsc_init(&s->edit_url);
    dsc_init(&s->note);
    dsc_init(&s->jobdir); dsc_init(&s->pdf); dsc_init(&s->error); dsc_init(&s->ref);
    dsc_init(&s->edit_error);
    dsc_init(&s->user_name); dsc_init(&s->user_id);
    plat_mutex_init(&s->work);
    plat_mutex_init(&s->line);
    plat_mutex_init(&s->load);

    plat_lock(&g_mtx);
    free_slot = g_max;
    for (k = 0; k < g_max; k++) {
        session *o = (session *) arr_ptr(&g_slots, k);
        if (!o) { if (free_slot == g_max) free_slot = k; }
        else if (o->anon) nanon++;
    }
    /* An Online Viewer session beyond its share, or any session that finds
     * the table full, takes the place of an Online Viewer session nobody
     * is using. A host's session is never the one to go. */
    if ((anon && nanon >= g_anon_max) || free_slot == g_max) {
        unsigned v = 0;
        gone = anon_victim(&v);
        if (gone) {
            gone->dead = 1;
            arr_set_ptr(&g_slots, v, NULL);
            g_evicted++;
            free_slot = v;
        } else {
            /* nothing to replace: the table is full of sessions of hosts,
             * or every viewer session is being served right now */
            free_slot = g_max;
        }
    }
    if (free_slot == g_max) {
        plat_unlock(&g_mtx);
        free_session(s);
        return NULL;
    }
    arr_set_ptr(&g_slots, free_slot, s);
    plat_unlock(&g_mtx);
    /* outside the lock: removing a job directory can take a while */
    if (gone) free_session(gone);
    return s;
}

/*
* Function: sid_chars
*
* Description: An id is SID_LEN characters of the URL-safe base64 alphabet and
*              nothing else. Checked before the table is locked and compared:
*              what is not an id by its form costs no lock, and a path segment
*              with other bytes never reaches the comparison or a log line.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       id         dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if id is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sid_chars(const struct dsc$descriptor *id)
{
    DSC_IN(id);
    size_t i;
    if (id->dsc$w_length != SID_LEN) return 0;
    for (i = 0; i < SID_LEN; i++) {
        unsigned c = ch_at(id, i);
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_'))
            return 0;
    }
    return 1;
}

/*
* Function: sess_get
*
* Description: the session for an id, with a reference added; NULL if
*              unknown/expired
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       id         dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if id is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-23  Bruli       Claude       The last use never goes back; one request in a hundred was 'not found'
*
* Copyright: (C) Bruli, 2026
*
*/
session *sess_get(const struct dsc$descriptor *id)
{
    DSC_IN(id);
    session *hit = NULL;
    unsigned k;
    uint64_t wall = plat_now_ms(), mono = plat_mono_ms();
    if (!sid_chars(id)) return NULL;
    plat_lock(&g_mtx);
    /* every slot is compared in full, in constant time per slot, so the
     * time taken tells nothing about how close a guess came */
    for (k = 0; k < g_max; k++) {
        session *s = (session *) arr_ptr(&g_slots, k);
        struct dsc$descriptor have;
        if (!s) continue;
        dsc_view(&have, s->id, SID_LEN);
        if (dsc_eq_ct(&have, id) && !hit) hit = s;
    }
    if (hit && expired(hit, wall, mono)) hit = NULL;
    if (hit) {
        hit->refs++;
        /* never back: the thread that read the clock first is not always
         * the first here (see expired()) */
        if (mono > hit->last) hit->last = mono;
        /* the first request that names the session is the one for its
         * document: it is in use from now on (see expired()) */
        hit->used = 1;
    }
    plat_unlock(&g_mtx);
    return hit;
}

/*
* Function: sess_put
*
* Description: Gives back the reference sess_get took. A session that was ended
*              while a request still used it (dead) is freed by the last
*              request to let go - outside the lock, because freeing releases a
*              host lock and stops a worker, which must not hold up every other
*              request.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through free_session: changes w_nul; creates, moves or deletes
*               files and directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
void sess_put(session *s)
{
    BLK_IN_OPT(s, session);
    int last;
    if (!s) return;
    plat_lock(&g_mtx);
    s->refs--;
    last = s->dead && s->refs == 0;
    plat_unlock(&g_mtx);
    if (last) free_session(s);
}

/*
* Function: sess_work
*
* Description: Takes the work of the session s - one fetch, conversion or
*              section read at a time (s->work) - through the line: first the
*              line, then the work, and the line given back once the work is
*              had. Whoever waits for the work so holds the line, and a thread
*              that gave the work back and wants it again stands behind that
*              one: it cannot take the work past a request that waits, as the
*              platform's mutex alone would let it (it keeps no order).
*              sess_work_done gives the work back.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: the work taken in line, so that reading ahead lets others in
*
* Copyright: (C) Bruli, 2026
*
*/
void sess_work(session *s)
{
    BLK_IN(s, session);
    plat_lock(&s->line);
    plat_lock(&s->work);
    plat_unlock(&s->line);
}

/*
* Function: sess_work_done
*
* Description: Gives back the work of the session s that sess_work took.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: the work taken in line, so that reading ahead lets others in
*
* Copyright: (C) Bruli, 2026
*
*/
void sess_work_done(session *s)
{
    BLK_IN(s, session);
    plat_unlock(&s->work);
}

/*
* Function: sess_take_evicted
*
* Description: how many sessions had to make room since the last call, read and
*              reset in one step so no eviction is counted twice or lost
*              (app_tick logs it)
*
* Parameters:
*
*       None
*
* Side effects: Changes g_evicted.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned sess_take_evicted(void)
{
    unsigned n;
    plat_lock(&g_mtx);
    n = g_evicted;
    g_evicted = 0;
    plat_unlock(&g_mtx);
    return n;
}

/*
* Function: sess_count
*
* Description: counted under the lock, for the tests - not for decisions: the
*              number is out of date as soon as the lock is released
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int sess_count(void)
{
    unsigned k;
    int n = 0;
    plat_lock(&g_mtx);
    for (k = 0; k < g_max; k++)
        if (arr_ptr(&g_slots, k)) n++;
    plat_unlock(&g_mtx);
    return n;
}
