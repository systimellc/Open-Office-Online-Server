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
 * strdef.h - STR$ condition values (OpenVMS values)
 */
#ifndef __STRDEF_LOADED
#define __STRDEF_LOADED 1

#define STR$_FACILITY   36
/* facility 36 (STR), message 0 with the facility bit, severity success -
 * as LIB$_NORMAL is 0x00158001 for facility 21. (It read 1, which is the
 * value of SS$_NORMAL, the system's own.) A success is tested by its low
 * bit, not by its value: $VMS_STATUS_SUCCESS(s), (s & 1). */
#define STR$_NORMAL     0x00248001
#define STR$_FATINTERR  0x00248044
#define STR$_DIVBY_ZER  0x0024804C
#define STR$_ILLSTRCLA  0x00248054
#define STR$_STRIS_INT  0x0024805C
#define STR$_WRONUMARG  0x00248064
#define STR$_INSVIRMEM  0x0024806C
#define STR$_STRTOOLON  0x00248074
#define STR$_ERRFREDYN  0x0024807C
#define STR$_TRU        0x00248200
#define STR$_NOMATCH    0x00248208
#define STR$_INVDELIM   0x00248210
#define STR$_NOELEM     0x00248218
#define STR$_NEGSTRLEN  0x00248401
#define STR$_ILLSTRPOS  0x00248409
#define STR$_ILLSTRSPE  0x00248411
#define STR$_MATCH      0x00248419

#endif
