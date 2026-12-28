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
 * entd.h - what the parts of the entropy daemon share: the ids of its
 * contexts, its condition values, its limits.
 *
 * The daemon keeps its state the way the base library's cryptography does
 * (src/crypto/cr.h): each part's state is a context - a set of arrays with
 * array descriptors in the crypto zone, reached only through the access
 * primitives of cr_int.h, which check every index. No structure, no
 * pointer between our functions: descriptors by reference, plain numbers by
 * value. The one place that hands addresses and the structures of the
 * operating system's interfaces around is the platform layer (plat_*.c),
 * at each call into the system.
 */
#ifndef ENTD_H
#define ENTD_H

#include "dsc.h"
#include "cr.h"

/* the block ids of the daemon's contexts, in the range of a program's own
 * (dsc.h) */
enum {
    BLK$K_ENT_POOL = BLK$K_PROGRAM,  /* the entropy pool       pool.c  */
    BLK$K_ENT_NTP,                   /* an NTP exchange        ntp.c   */
    BLK$K_ENT_PLAT,                  /* the platform's buffers plat_*.c */
    BLK$K_ENT_MAIN,                  /* the daemon's buffers   entropyd.c */
    BLK$K_ENT_CLIENT                 /* a client's buffers     entc.c  */
};

/* Condition values of the daemon's data errors: facility 0x802 (the
 * customer bit set, as CR$_ has 0x801), severity error. */
#define ENT$_FACILITY 0x802
#define ENT$_BADNTP   ((ENT$_FACILITY << STS$V_FAC_NO) | (1 << STS$V_MSG_NO) | STS$K_ERROR)  /* an NTP answer that fails its checks */
#define ENT$_TIMEOUT  ((ENT$_FACILITY << STS$V_FAC_NO) | (2 << STS$V_MSG_NO) | STS$K_ERROR)  /* no answer in time */
#define ENT$_NETERR   ((ENT$_FACILITY << STS$V_FAC_NO) | (3 << STS$V_MSG_NO) | STS$K_ERROR)  /* the network refused */
#define ENT$_BADREQ   ((ENT$_FACILITY << STS$V_FAC_NO) | (4 << STS$V_MSG_NO) | STS$K_ERROR)  /* a request not of the protocol */
#define ENT$_UNHEALTHY ((ENT$_FACILITY << STS$V_FAC_NO) | (5 << STS$V_MSG_NO) | STS$K_ERROR) /* the daemon serves nothing now */
#define ENT$_NOTSUP   ((ENT$_FACILITY << STS$V_FAC_NO) | (6 << STS$V_MSG_NO) | STS$K_ERROR)  /* not on this system */
#define ENT$_SYSERR   ((ENT$_FACILITY << STS$V_FAC_NO) | (7 << STS$V_MSG_NO) | STS$K_ERROR)  /* the system refused a call */
#define ENT$_LOWENT   ((ENT$_FACILITY << STS$V_FAC_NO) | (8 << STS$V_MSG_NO) | STS$K_ERROR)  /* less entropy measured than credited */
#define ENT$_BADCFG   ((ENT$_FACILITY << STS$V_FAC_NO) | (9 << STS$V_MSG_NO) | STS$K_ERROR)  /* a setting or an option that makes no sense */

/* the protocol (proto.c): at most this many bytes per request */
#define ENT_MAXREQ 4096u

#endif
