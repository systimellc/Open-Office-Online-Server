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
 * stsdef.h - condition value fields
 */
#ifndef __STSDEF_LOADED
#define __STSDEF_LOADED 1

#define STS$M_SEVERITY    0x00000007
#define STS$M_SUCCESS     0x00000001
#define STS$M_MSG_NO      0x0000FFF8
#define STS$M_FAC_NO      0x0FFF0000
#define STS$M_INHIB_MSG   0x10000000
#define STS$V_MSG_NO      3
#define STS$V_FAC_NO      16

#define STS$K_WARNING     0
#define STS$K_SUCCESS     1
#define STS$K_ERROR       2
#define STS$K_INFO        3
#define STS$K_SEVERE      4

#define $VMS_STATUS_SUCCESS(s)   (((s) & STS$M_SUCCESS) != 0)
#define $VMS_STATUS_SEVERITY(s)  ((s) & STS$M_SEVERITY)
#define $VMS_STATUS_FAC_NO(s)    (((s) & STS$M_FAC_NO) >> STS$V_FAC_NO)
#define $VMS_STATUS_MSG_NO(s)    (((s) & STS$M_MSG_NO) >> STS$V_MSG_NO)

#endif
