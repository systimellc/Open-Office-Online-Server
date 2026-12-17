/*
 * Copyright (C) Bruli, 2026
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

/*
 * ntp.c - the NTP packet of one exchange (ntp.h). Byte 0: leap indicator (2
 * bits), version (3), mode (3); byte 1 the stratum; the four timestamps at
 * 16 (reference), 24 (originate), 32 (receive), 40 (transmit).
 */
#include "ntp.h"
#include "cr_int.h"

/*
* Function: get64
*
* Description: The big-endian 64-bit value at off of s.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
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
static uint64_t get64(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    uint64_t v = 0;
    unsigned int i;
    for (i = 0; i < 8; i++) v = (v << 8) | cr_db(s, off + i);
    return v;
}

/*
* Function: ntp_request
*
* Description: The request into out: leap indicator 0, version 4, mode 3
*              (client), every other field zero but the transmit timestamp t1.
*              An out of another length than 48 is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       t1         uint64_t            -               IN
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
void ntp_request(uint64_t t1, const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    unsigned int i;
    PROGRAM_ERROR_IF(cr_dspan(out, 0, 0) != NTP_LEN, "NTP request string not of 48 bytes");
    cr_dfill(out, 0);
    cr_dbs(out, 0, (4u << 3) | 3u);
    for (i = 0; i < 8; i++) cr_dbs(out, 40 + i, (unsigned int) ((t1 >> (56 - 8 * i)) & 0xFFu));
}

/*
* Function: ntp_check
*
* Description: The checks of ntp.h on the answer ans to the request with
*              transmit timestamp t1: SS$_NORMAL, or ENT$_BADNTP.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ans        dsc64$descriptor *  const           IN
*       t1         uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ans is not a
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
unsigned int ntp_check(const struct dsc64$descriptor *ans, uint64_t t1)
{
    DSC64_IN(ans);
    unsigned int st = ENT$_BADNTP, b0, vn;
    if (cr_dspan(ans, 0, 0) == NTP_LEN) {
        b0 = cr_db(ans, 0);
        vn = (b0 >> 3) & 7u;
        if ((b0 & 7u) == 4 && (vn == 3 || vn == 4) && (b0 >> 6) != 3 && cr_db(ans, 1) >= 1 && cr_db(ans, 1) <= 15 &&
            get64(ans, 24) == t1 && get64(ans, 32) != 0 && get64(ans, 40) != 0) {
            st = SS$_NORMAL;
        }
    }
    return st;
}

/*
* Function: ntp_stratum
*
* Description: The stratum of a checked answer: byte 1.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ans        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ans is not a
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
unsigned int ntp_stratum(const struct dsc64$descriptor *ans)
{
    DSC64_IN(ans);
    return cr_db(ans, 1);
}

/*
* Function: ntp_offset
*
* Description: ((T2 - T1) + (T3 - T4)) / 2 (RFC 5905, 8): each difference taken
*              modulo 2^64 and read as signed, so that the turn of an NTP era
*              (2036) does not matter; halved each before the sum, so that the
*              sum cannot overflow.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ans        dsc64$descriptor *  const           IN
*       t1         uint64_t            -               IN
*       t4         uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ans is not a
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
int64_t ntp_offset(const struct dsc64$descriptor *ans, uint64_t t1, uint64_t t4)
{
    DSC64_IN(ans);
    int64_t a = (int64_t) (get64(ans, 32) - t1), b = (int64_t) (get64(ans, 40) - t4);
    return a / 2 + b / 2;
}
