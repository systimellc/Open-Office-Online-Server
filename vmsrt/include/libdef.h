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
 * libdef.h - LIB$ condition values used by VMSRT (OpenVMS values)
 */
#ifndef __LIBDEF_LOADED
#define __LIBDEF_LOADED 1

#define LIB$_NORMAL      0x00158001
#define LIB$_STRTRU      0x00158011
#define LIB$_FATERRLIB   0x0015820C
#define LIB$_INSVIRMEM   0x00158214
#define LIB$_INVSTRDES   0x00158224
#define LIB$_INVARG      0x00158234
#define LIB$_BADBLOADR   0x00158264
#define LIB$_BADBLOSIZ   0x0015826C
#define LIB$_NOTFOU      0x00158274
#define LIB$_INVTYPE     0x0015828C
#define LIB$_INSEF       0x00158294
#define LIB$_WRONUMARG   0x0015835C
#define LIB$_BADTAGVAL   0x001583B4
#define LIB$_INVOPEZON   0x001583BC
#define LIB$_PAGLIMEXC   0x001583C4
#define LIB$_BADZONE     0x001583D4
#define LIB$_MEMALRFRE   0x00159038

#endif
