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
 * rnd.h - where the server's random bytes come from
 *
 * Session ids, the key of the lock ids, the names of the job directories,
 * the workers' SIDs, the ids of the requests to a host: every random byte
 * the server uses is asked for here, and nowhere else (check_projects.py
 * holds the sources to that).
 *
 * They come from the entropy daemon - entropyd, base/entropyd: the
 * processor's timing jitter, health-tested (NIST SP 800-90B), served by a
 * Hash_DRBG (SP 800-90A); the package installs it as a service beside the
 * server - whenever it gives any, and from the operating system's own
 * generator whenever it does not: the daemon is not running, does not
 * answer, serves nothing because its noise source failed a health test,
 * or is not the daemon (plat.h, plat_entropyd, says what the platform
 * accepts as one). The server works either way; which of the two it is
 * working with is in the log:
 *
 * - at the start, where the daemon is asked, and - with the first bytes,
 *   which rnd_start asks for - that the daemon gives them, or that it
 *   does not and why (a warning);
 * - a warning when the daemon stops giving them, with the reason the
 *   platform has for it;
 * - a line when it gives them again, with the number of requests the
 *   operating system's generator answered in between.
 *
 * A daemon that gave none is left alone for a while: a request for random
 * bytes is part of nearly every request to the server, and none of them
 * should wait for a daemon that is down. It is asked again after five
 * seconds - a daemon that was only being started again, or was not up yet
 * when the computer started, is back that soon -, and after each further
 * time it gives none twice as long is waited, up to a minute. So the
 * warning is written once for an outage, not once for a request.
 *
 * A platform without an entropy daemon (plat_entropyd_open 0: the test
 * platform, unless a test names one) is never asked and logs nothing.
 */
#ifndef WOPI_RND_H
#define WOPI_RND_H

#include "plat.h"

/* a daemon that gave no bytes is asked again after this long: the first
 * time, and at the most (the wait doubles in between) */
#define RND_RETRY_FIRST_MS 5000u
#define RND_RETRY_MS       60000u

/* Called once, by app_start, while the service is single-threaded: finds
 * the daemon (plat_entropyd_open), says in the log where it is asked, and
 * asks it for the first bytes, so that the log of every start says where
 * the random numbers come from. Before it, rnd_bytes gives the operating
 * system's. */
void rnd_start(void);

/* Called by app_stop, when no request is in progress any more. */
void rnd_stop(void);

/* Cryptographically secure random bytes: fills the block that out
 * describes (a view of the caller's memory), all of it. 0 if neither the
 * daemon nor the operating system supplies them - callers then refuse the
 * operation instead of using weaker ones. May be called on any thread. */
int rnd_bytes(struct dsc$descriptor *out);

#endif
