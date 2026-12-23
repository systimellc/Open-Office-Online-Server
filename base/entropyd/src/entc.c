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
 * entc.c - the client of the entropy daemon (entc.h).
 *
 * The context (entd.h): CF_REQ the request, CF_ST the answer's status
 * byte.
 */
#include "entc.h"
#include "proto.h"
#include "plat.h"
#include "cr_int.h"

#define CF_REQ 1
#define CF_ST  2

#define TIMEOUT 5000u          /* milliseconds for the answer */

static const unsigned int k_layout[] = {
    DSC$K_DTYPE_BU, PROTO_REQLEN, 0,   /* CF_REQ */
    DSC$K_DTYPE_BU, 1, 0               /* CF_ST  */
};
CR$TABLE(k_layout_d, DSC$K_DTYPE_LU, 4, k_layout);

/*
* Function: entc_get
*
* Description: Random bytes from the daemon at path (entc.h): connect, the
*              request, the status byte, then - with status 0 - out's length of
*              bytes. out of 0 or more than 4096 bytes is a program error.
*              SS$_NORMAL, ENT$_SYSERR, ENT$_TIMEOUT, ENT$_UNHEALTHY,
*              ENT$_BADREQ, or the zone's failure; out zeroed on any failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       path       dsc$descriptor *    const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or out
*               are not a valid descriptor.
*               Through plat_conn_close, plat_conn_read, plat_conn_write,
*               plat_connect: changes g_answered, g_client, g_conn, g_err_call,
*               g_err_no, g_event and g_server; writes files, pipes or devices;
*               opens or creates files; sends on the network; signals events or
*               other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int entc_get(const struct dsc$descriptor *path, const struct dsc64$descriptor *out)
{
    DSC_IN(path);
    DSC64_IN(out);
    CR$CONTEXT(c);
    struct dsc64$descriptor req, stb;
    uint64_t n = cr_dspan(out, 0, 0);
    unsigned int st;
    PROGRAM_ERROR_IF(n < 1 || n > ENT_MAXREQ, "entropy request for 0 or more than 4096 bytes");
    st = cr_ctx_new(&c, BLK$K_ENT_CLIENT, &k_layout_d);
    if (st == SS$_NORMAL) {
        cr_view64(&req, cr_fld(&c, BLK$K_ENT_CLIENT, CF_REQ), 0, PROTO_REQLEN);
        cr_view64(&stb, cr_fld(&c, BLK$K_ENT_CLIENT, CF_ST), 0, 1);
        proto_request((uint32_t) n, &req);
        st = plat_connect(path);
        if (st == SS$_NORMAL) st = plat_conn_write(&req);
        if (st == SS$_NORMAL) st = plat_conn_read(&stb, TIMEOUT);
        if (st == SS$_NORMAL) {
            st = cr_db(&stb, 0) == PROTO_OK ? SS$_NORMAL : cr_db(&stb, 0) == PROTO_UNHEALTHY ? ENT$_UNHEALTHY : ENT$_BADREQ;
        }
        if (st == SS$_NORMAL) st = plat_conn_read(out, TIMEOUT);
        plat_conn_close();
        cr_ctx_free(&c, BLK$K_ENT_CLIENT);
    }
    if (st != SS$_NORMAL) cr_dfill(out, 0);
    return st;
}
