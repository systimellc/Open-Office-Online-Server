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
 * lckdef.h - lock manager modes and flags ($ENQ / $DEQ)
 */
#ifndef __LCKDEF_LOADED
#define __LCKDEF_LOADED 1

/* lock modes (identical to Linux DLM_LOCK_NL .. DLM_LOCK_EX) */
#define LCK$K_NLMODE   0
#define LCK$K_CRMODE   1
#define LCK$K_CWMODE   2
#define LCK$K_PRMODE   3
#define LCK$K_PWMODE   4
#define LCK$K_EXMODE   5

/* $ENQ flags */
#define LCK$M_VALBLK    0x00000001
#define LCK$M_CONVERT   0x00000002
#define LCK$M_NOQUEUE   0x00000004
#define LCK$M_SYNCSTS   0x00000008
#define LCK$M_SYSTEM    0x00000010
#define LCK$M_NOQUOTA   0x00000020
#define LCK$M_CVTSYS    0x00000040
#define LCK$M_RECOVER   0x00000080
#define LCK$M_PROTECT   0x00000100
#define LCK$M_NODLCKWT  0x00000200
#define LCK$M_NODLCKBLK 0x00000400
#define LCK$M_EXPEDITE  0x00000800
#define LCK$M_QUECVT    0x00001000
#define LCK$M_BYPASS    0x00002000
#define LCK$M_XVALBLK   0x00010000   /* 64-byte value block (VMS >= 8.2) */

/* $DEQ flags */
#define LCK$M_DEQALL    0x00000001
#define LCK$M_CANCEL    0x00000002
#define LCK$M_INVVALBLK 0x00000004

#define LCK$K_VALBLKLEN  16
#define LCK$K_XVALBLKLEN 64
#define LCK$K_RESNAMLEN  31

#endif
