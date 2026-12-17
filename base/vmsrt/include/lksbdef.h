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
 * lksbdef.h - lock status block
 */
#ifndef __LKSBDEF_LOADED
#define __LKSBDEF_LOADED 1

struct _lksb {
    unsigned short lksb$w_status;     /* final condition value          */
    unsigned short lksb$w_reserved;
    unsigned int   lksb$l_lkid;       /* lock identification            */
    unsigned char  lksb$b_valblk[16]; /* lock value block               */
};
typedef struct _lksb LKSB;

#endif
