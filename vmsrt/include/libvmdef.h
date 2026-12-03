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
 * libvmdef.h - LIB$CREATE_VM_ZONE algorithms and flags
 */
#ifndef __LIBVMDEF_LOADED
#define __LIBVMDEF_LOADED 1

#define LIB$K_VM_FIRST_FIT   1
#define LIB$K_VM_QUICK_FIT   2
#define LIB$K_VM_FREQ_SIZES  3
#define LIB$K_VM_FIXED       4

#define LIB$M_VM_BOUNDARY_TAGS 0x01
#define LIB$M_VM_GET_FILL0     0x02
#define LIB$M_VM_GET_FILL1     0x04
#define LIB$M_VM_FREE_FILL0    0x08
#define LIB$M_VM_FREE_FILL1    0x10
#define LIB$M_VM_EXTEND_AREA   0x20
#define LIB$M_VM_NO_EXTEND     0x40
#define LIB$M_VM_TAIL_LARGE    0x80

#endif
