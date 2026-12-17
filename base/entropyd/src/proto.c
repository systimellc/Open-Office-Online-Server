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
 * proto.c - the request of the daemon's protocol (proto.h).
 */
#include "proto.h"
#include "cr_int.h"

/*
* Function: proto_request
*
* Description: The request for n bytes into out: 'E', 1, n big-endian. n
*              outside 1 .. 4096 and an out of another length than 4 are
*              program errors.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       n          uint32_t            -               IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
void proto_request(uint32_t n, const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    PROGRAM_ERROR_IF(n < 1 || n > ENT_MAXREQ, "entropy request for 0 or more than 4096 bytes");
    PROGRAM_ERROR_IF(cr_dspan(out, 0, 0) != PROTO_REQLEN, "entropy request string not of 4 bytes");
    cr_dbs(out, 0, 'E');
    cr_dbs(out, 1, 1);
    cr_dbs(out, 2, (n >> 8) & 0xFFu);
    cr_dbs(out, 3, n & 0xFFu);
}

/*
* Function: proto_parse
*
* Description: The bytes the request req asks for: 0 unless it has 4 bytes,
*              'E', the version 1, and a count of 1 to 4096.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       req        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if req is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
uint32_t proto_parse(const struct dsc64$descriptor *req)
{
    DSC64_IN(req);
    uint32_t n = 0;
    if (cr_dspan(req, 0, 0) == PROTO_REQLEN && cr_db(req, 0) == 'E' && cr_db(req, 1) == 1) {
        n = (cr_db(req, 2) << 8) | cr_db(req, 3);
        if (n > ENT_MAXREQ) n = 0;
    }
    return n;
}
