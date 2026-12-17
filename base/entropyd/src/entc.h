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
 * entc.h - the client of the entropy daemon: random bytes for a program -
 * the mail client, the WOPI server - from the daemon over its local
 * endpoint (proto.h).
 *
 * The program calls plat_init once (plat.h), then entc_get as often as it
 * wants. Best use: 64 bytes to seed a Hash_DRBG of its own (drbg.h) - with
 * its own operating system's generator mixed into the additional input -
 * and a reseed from the daemon now and then; the daemon serves anyone on
 * the machine, so a program that asks it for every byte depends on it for
 * every byte.
 *
 * Errors, all data errors of the environment: ENT$_SYSERR (no daemon at
 * that endpoint), ENT$_TIMEOUT, ENT$_UNHEALTHY (the daemon's noise failed
 * its health tests and it serves nothing - the program must not go on as if
 * it had random bytes), ENT$_BADREQ (an answer not of the protocol). out is
 * zeroed on every failure. Program errors: out of 0 or more than 4096 bytes.
 */
#ifndef ENTD_ENTC_H
#define ENTD_ENTC_H

#include "entd.h"

/* out's length of random bytes from the daemon at path */
unsigned int entc_get(const struct dsc$descriptor *path, const struct dsc64$descriptor *out);

#endif
