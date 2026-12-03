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
 * vrtdef.h - basic types of the VMSRT runtime
 */
#ifndef __VRTDEF_LOADED
#define __VRTDEF_LOADED 1

#include <stdint.h>

/* argument list element: 64-bit like the I64/x86 OpenVMS argument lists */
typedef uint64_t vms_arg_t;

/* AST routine: called with the AST parameter by value */
typedef void (*vrt$ast_rtn)(vms_arg_t astprm);

/* routine called through $CMKRNL / $CMEXEC */
typedef int (*vrt$cm_rtn)();

#define VRT$K_MAX_ARGS 32       /* arguments per $CMKRNL/$CMEXEC call */

#endif
