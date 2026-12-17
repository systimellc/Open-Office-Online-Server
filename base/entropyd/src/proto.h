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
 * proto.h - the protocol between the entropy daemon and the programs that
 * ask it for random bytes, over a local endpoint (a Unix domain socket, a
 * named pipe on Windows): one request, one answer, then the connection
 * closes.
 *
 *   request  4 bytes: 'E', the version 1, the number of bytes wanted
 *            (1 .. 4096) as two bytes big-endian
 *   answer   1 byte of status - 0 the bytes follow, 1 the daemon serves
 *            nothing now (its noise sources failed their health tests:
 *            fail closed), 2 the request was not of the protocol - and with
 *            status 0 the bytes
 *
 * Small on purpose: nothing to negotiate, nothing to parse that could be
 * long. A program that needs more than 4096 bytes asks again, or - better -
 * seeds its own Hash_DRBG (drbg.h) with 64 of them.
 */
#ifndef ENTD_PROTO_H
#define ENTD_PROTO_H

#include "entd.h"

#define PROTO_REQLEN 4u
#define PROTO_OK        0u
#define PROTO_UNHEALTHY 1u
#define PROTO_BADREQ    2u

/* the request for n bytes (1 .. 4096) into the 4 bytes of out */
void proto_request(uint32_t n, const struct dsc64$descriptor *out);

/* the number of bytes a request asks for, 0 if it is not of the protocol
 * (a data error the daemon answers with PROTO_BADREQ) */
uint32_t proto_parse(const struct dsc64$descriptor *req);

#endif
