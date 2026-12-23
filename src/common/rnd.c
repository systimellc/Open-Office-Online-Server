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
 * rnd.c - where the server's random bytes come from (see rnd.h)
 *
 * The state is four numbers under one lock: who gave the last bytes, when
 * a daemon that gave none is asked again and how long it was left alone
 * the last time, and how many requests the operating system's generator
 * has answered since. The lock is held for
 * the numbers only, never while the daemon is asked: requests ask side by
 * side, and the platform's call can be made on several threads.
 *
 * A change of the source is decided under the lock - the thread that
 * makes the change is the one that logs it - so that a change is one line
 * in the log, however many requests saw it.
 */
#include "rnd.h"
#include "text.h"

/* the daemon's protocol: at most this many bytes a request (base/entropyd,
 * proto.h, ENT_MAXREQ) */
#define RND_CHUNK 4096u

enum { FROM_NOTHING, FROM_DAEMON, FROM_SYSTEM };

static plat_mutex g_rnd_mtx;
static int g_rnd_ready;          /* 1 from rnd_start to rnd_stop: the lock exists, and the platform has a daemon */
static int g_rnd_from;           /* who gave the last bytes (FROM_...) */
static uint64_t g_rnd_ask_at;    /* a daemon that gave none: when it is asked again (plat_mono_ms) */
static uint64_t g_rnd_wait;      /* ... and how long it is left alone this time (0 while it gives) */
static uint64_t g_rnd_stood_in;  /* requests the operating system's generator answered since it gave none */

/*
* Function: rnd_start
*
* Description: rnd_start() - rnd.h.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_ready,
*               g_rnd_stood_in and g_rnd_wait.
*               Through plat_log, rnd_bytes: changes g_evsrc, g_logdate and
*               g_logfile; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; writes
*               the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the server takes its random bytes from the entropy daemon)
*
* Copyright: (C) Bruli, 2026
*
*/
void rnd_start(void)
{
    static const $DESCRIPTOR(m_where, "random numbers: the entropy daemon (entropyd) is asked at ");
    unsigned char first[32];
    struct dsc$descriptor first_d;   /* the block above, as it is filled */
    $DESCRIPTOR_D(where);
    $DESCRIPTOR_D(line);
    if (!g_rnd_ready && plat_entropyd_open(&where)) {
        plat_mutex_init(&g_rnd_mtx);
        g_rnd_from = FROM_NOTHING;
        g_rnd_ask_at = 0;
        g_rnd_wait = 0;
        g_rnd_stood_in = 0;
        g_rnd_ready = 1;
        if ($VMS_STATUS_SUCCESS(str$concat(&line, &m_where, &where, DSC_END))) plat_log(LOG_INFO, &line);
        /* the first bytes: for the log line that says who gives them.
         * They are used for nothing, and wiped */
        mem_fill(first, 0, sizeof first);
        dsc_view(&first_d, first, sizeof first);
        (void) rnd_bytes(&first_d);
        mem_fill(first, 0, sizeof first);
    }
    str$free1_dx(&where);
    str$free1_dx(&line);
}

/*
* Function: rnd_stop
*
* Description: rnd_stop() - rnd.h.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_rnd_mtx and g_rnd_ready.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the server takes its random bytes from the entropy daemon)
*
* Copyright: (C) Bruli, 2026
*
*/
void rnd_stop(void)
{
    if (g_rnd_ready) {
        g_rnd_ready = 0;
        plat_mutex_free(&g_rnd_mtx);
        plat_entropyd_close();
    }
}

/*
* Function: rnd_bytes
*
* Description: rnd_bytes() - rnd.h. The daemon is asked - in parts of 4096
*              bytes, the most one request of its protocol gives - unless it
*              gave none a short while ago (rnd.h: five seconds, then twice as
*              long each time, a minute at the most); a daemon that is down is
*              asked by one request when that while is over, not by all of
*              them: the request that finds it over moves it on before it asks.
*              What the daemon does not give in full, the operating system's
*              generator gives in full: no block is ever part one and part the
*              other.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Changes g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait.
*               Through plat_entropyd, plat_log: changes g_evsrc, g_logdate and
*               g_logfile; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; writes
*               the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the server takes its random bytes from the entropy daemon)
*
* Copyright: (C) Bruli, 2026
*
*/
int rnd_bytes(struct dsc$descriptor *out)
{
    DSC_IN(out);
    static const $DESCRIPTOR(m_daemon, "random numbers come from the entropy daemon (entropyd); the operating "
                                       "system's generator stands in whenever the daemon gives none");
    static const $DESCRIPTOR(m_none, "the entropy daemon (entropyd) gives no random numbers - ");
    static const $DESCRIPTOR(m_stand, " - they come from the operating system's generator until it does; it is asked "
                                      "again in five seconds, then less and less often, at last every minute");
    static const $DESCRIPTOR(m_again, "the entropy daemon (entropyd) gives random numbers again: they come from it (the "
                                      "operating system's generator answered ");
    static const $DESCRIPTOR(m_meanwhile, " requests in between)");
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(line);
    struct dsc$descriptor part;
    size_t n = out->dsc$w_length, off;
    uint64_t now = plat_mono_ms(), stood = 0;
    int ask = 0, got = 0, was = FROM_NOTHING, ok;
    if (g_rnd_ready && n > 0) {
        plat_lock(&g_rnd_mtx);
        ask = now >= g_rnd_ask_at;
        if (ask && g_rnd_from == FROM_SYSTEM) g_rnd_ask_at = now + RND_RETRY_FIRST_MS;
        plat_unlock(&g_rnd_mtx);
    }
    if (ask) {
        got = 1;
        for (off = 0; got && off < n; off += RND_CHUNK) {
            dsc_part(&part, out, off, n - off < RND_CHUNK ? n - off : RND_CHUNK);
            got = plat_entropyd(&part, &why);
        }
        plat_lock(&g_rnd_mtx);
        was = g_rnd_from;
        stood = g_rnd_stood_in;
        g_rnd_from = got ? FROM_DAEMON : FROM_SYSTEM;
        if (got) g_rnd_stood_in = 0;
        /* asked again with the next request while it gives; left alone
         * twice as long as the last time when it does not */
        g_rnd_wait = got ? 0 : g_rnd_wait == 0 ? RND_RETRY_FIRST_MS
                           : 2 * g_rnd_wait < RND_RETRY_MS ? 2 * g_rnd_wait : RND_RETRY_MS;
        g_rnd_ask_at = got ? 0 : now + g_rnd_wait;
        plat_unlock(&g_rnd_mtx);
        if (got && was == FROM_NOTHING) {
            plat_log(LOG_INFO, &m_daemon);
        } else if (got && was == FROM_SYSTEM) {
            if ($VMS_STATUS_SUCCESS(str$copy_dx(&line, &m_again)) && $VMS_STATUS_SUCCESS(dsc_append_u64(&line, stood)) &&
                $VMS_STATUS_SUCCESS(str$append(&line, &m_meanwhile)))
                plat_log(LOG_INFO, &line);
        } else if (!got && was != FROM_SYSTEM) {
            if ($VMS_STATUS_SUCCESS(str$concat(&line, &m_none, &why, &m_stand, DSC_END))) plat_log(LOG_WARN, &line);
        }
    }
    ok = got || plat_random(out);
    if (!got && g_rnd_ready) {
        plat_lock(&g_rnd_mtx);
        g_rnd_stood_in++;
        plat_unlock(&g_rnd_mtx);
    }
    str$free1_dx(&why);
    str$free1_dx(&line);
    return ok;
}
