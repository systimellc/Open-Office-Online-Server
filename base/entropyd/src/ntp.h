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
 * ntp.h - one exchange with an NTP server (RFC 5905, in the simple client
 * mode of RFC 4330), for the difference between a stratum-1 clock and the
 * machine's own as additional input of the entropy pool.
 *
 * What it is worth: the difference moves with the network's delay, the
 * host's scheduling and the drift of the virtual machine's clock - things
 * an outsider does not see exactly. But anyone on the path sees the
 * server's timestamps in the clear, and can delay packets to steer the
 * difference; NTP without NTS is not authenticated. So it is never credited
 * with entropy: it goes into the additional input of the DRBG, where it can
 * only add (pool.h).
 *
 * The answer is checked as untrusted data: exactly 48 bytes, mode 4
 * (server), version 3 or 4, leap indicator not 3 (unsynchronised), stratum
 * 1 to 15 (0 is a kiss-of-death), its originate timestamp the transmit
 * timestamp we sent - whose low 32 bits are random, so that an off-path
 * attacker cannot forge an answer (RFC 4330, 5) - and nonzero receive and
 * transmit timestamps. Anything else is ENT$_BADNTP.
 *
 * Timestamps are NTP's 64-bit format: seconds since 1900 in the high 32
 * bits, the fraction in the low 32.
 */
#ifndef ENTD_NTP_H
#define ENTD_NTP_H

#include "entd.h"

#define NTP_LEN 48u

/* the request into the 48 bytes of out, t1 its transmit timestamp */
void ntp_request(uint64_t t1, const struct dsc64$descriptor *out);

/* the checks above on the 48-byte answer: SS$_NORMAL or ENT$_BADNTP */
unsigned int ntp_check(const struct dsc64$descriptor *ans, uint64_t t1);

/* the stratum of a checked answer */
unsigned int ntp_stratum(const struct dsc64$descriptor *ans);

/* the clock offset of a checked answer, t4 its arrival: ((T2 - T1) + (T3 -
 * T4)) / 2 in units of 2^-32 seconds, signed */
int64_t ntp_offset(const struct dsc64$descriptor *ans, uint64_t t1, uint64_t t4);

#endif
