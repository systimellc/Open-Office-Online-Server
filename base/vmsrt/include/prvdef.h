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
 * prvdef.h - process privilege bits (quadword mask)
 */
#ifndef __PRVDEF_LOADED
#define __PRVDEF_LOADED 1

#define PRV$V_CMKRNL      0
#define PRV$V_CMEXEC      1
#define PRV$V_SYSNAM      2
#define PRV$V_GRPNAM      3
#define PRV$V_ALLSPOOL    4
#define PRV$V_IMPERSONATE 5
#define PRV$V_DIAGNOSE    6
#define PRV$V_LOG_IO      7
#define PRV$V_GROUP       8
#define PRV$V_NOACNT      9
#define PRV$V_PRMCEB     10
#define PRV$V_PRMMBX     11
#define PRV$V_PSWAPM     12
#define PRV$V_ALTPRI     13
#define PRV$V_SETPRV     14
#define PRV$V_TMPMBX     15
#define PRV$V_WORLD      16
#define PRV$V_MOUNT      17
#define PRV$V_OPER       18
#define PRV$V_EXQUOTA    19
#define PRV$V_NETMBX     20
#define PRV$V_VOLPRO     21
#define PRV$V_PHY_IO     22
#define PRV$V_BUGCHK     23
#define PRV$V_PRMGBL     24
#define PRV$V_SYSGBL     25
#define PRV$V_PFNMAP     26
#define PRV$V_SHMEM      27
#define PRV$V_SYSPRV     28
#define PRV$V_BYPASS     29
#define PRV$V_SYSLCK     30
#define PRV$V_SHARE      31

#define PRV$M_CMKRNL     (1ULL << PRV$V_CMKRNL)
#define PRV$M_CMEXEC     (1ULL << PRV$V_CMEXEC)
#define PRV$M_SYSNAM     (1ULL << PRV$V_SYSNAM)
#define PRV$M_GRPNAM     (1ULL << PRV$V_GRPNAM)
#define PRV$M_SETPRV     (1ULL << PRV$V_SETPRV)
#define PRV$M_WORLD      (1ULL << PRV$V_WORLD)
#define PRV$M_SYSPRV     (1ULL << PRV$V_SYSPRV)
#define PRV$M_BYPASS     (1ULL << PRV$V_BYPASS)
#define PRV$M_SYSLCK     (1ULL << PRV$V_SYSLCK)
#define PRV$M_SHARE      (1ULL << PRV$V_SHARE)

#endif
