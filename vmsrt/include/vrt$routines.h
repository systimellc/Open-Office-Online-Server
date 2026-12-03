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
 * vrt$routines.h - VMSRT extensions (facility VRT$)
 *
 * Routines that have no OpenVMS counterpart but are needed to work
 * consistently with descriptors on Linux: building, addressing, slicing
 * and copying contiguous (CLASS_A) and non-contiguous (CLASS_NCA) arrays,
 * allocating them in named zones, and inspecting the runtime state.
 */
#ifndef __VRT_ROUTINES_LOADED
#define __VRT_ROUTINES_LOADED 1

#include <stdint.h>
#include "vrtdef.h"
#include "descrip.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- array descriptors --------------------------------------------- */
typedef unsigned int (*vrt$array_cb)(char *element, const int *subscripts,
                                     void *user_arg);

/* Build an array descriptor (storage DSC$K_A_SIZE(dimct) bytes).
 * class_code DSC$K_CLASS_A (multipliers) or DSC$K_CLASS_NCA (strides);
 * column_major != 0 stores by columns (FORTRAN order).                */
unsigned int vrt$array_init(void *descriptor, unsigned int class_code,
                            unsigned int dtype, unsigned int element_length,
                            char *base, unsigned int dimct,
                            const int *lower_bounds, const int *upper_bounds,
                            int column_major);
unsigned int vrt$array_elem(const void *descriptor, const int *subscripts,
                            char **element_address);
unsigned int vrt$array_bounds(const void *descriptor, unsigned int dimension,
                              int *lower_bound, int *upper_bound);
unsigned int vrt$array_count(const void *descriptor, uint64_t *element_count);
unsigned int vrt$array_iterate(const void *descriptor, vrt$array_cb callback,
                               void *user_arg);
/* Strided view (lo..hi step) of an A or NCA array as NCA descriptor;
 * step may be negative (reversed).                                    */
unsigned int vrt$array_section(void *nca_descriptor, const void *source,
                               const int *lo, const int *hi, const int *step);
/* Element-wise copy in subscript order; counts and lengths must match */
unsigned int vrt$array_copy(void *destination, const void *source);
/* Allocate descriptor and data (contiguous, CLASS_A) in a zone        */
unsigned int vrt$array_alloc(const unsigned int *zone_id, unsigned int dtype,
                             unsigned int element_length, unsigned int dimct,
                             const int *lower_bounds, const int *upper_bounds,
                             int column_major,
                             struct dsc$descriptor_a **descriptor);
unsigned int vrt$array_free(const unsigned int *zone_id,
                            struct dsc$descriptor_a *descriptor);

/* ---- zones -------------------------------------------------------- */
/* Checks via /proc/self/maps that every area of the zone is mapped
 * without execute permission and carries the zone name.               */
unsigned int vrt$zone_check_nx(const unsigned int *zone_id);
/* Verify header and trailer of one allocated block (base_address is
 * the address of the pointer, as for LIB$FREE_VM). LIB$_BADTAGVAL if
 * the block or a neighbour is damaged.                                 */
unsigned int vrt$vm_check(const void *base_address, const unsigned int *zone_id);
/* Zone usage counters */
unsigned int vrt$zone_stats(const unsigned int *zone_id,
                            uint64_t *bytes_mapped, uint64_t *bytes_in_use,
                            uint64_t *blocks_in_use);

/* ---- access modes ------------------------------------------------- */
unsigned int vrt$get_mode(void);          /* PSL$C_KERNEL .. PSL$C_USER  */
unsigned int vrt$arg_count(void);         /* args of current $CMxxx call */
unsigned int vrt$last_fault(int *signal_number, void **fault_address);
/* which: 0 current, 1 authorised, 2 permanent privileges */
uint64_t     vrt$get_privs(int which);
/* AST limit of the process (the UAF quota ASTLM); 0 = no limit */
unsigned int vrt$set_astlm(unsigned int limit, unsigned int *previous);

/* ---- lock manager ------------------------------------------------- */
/* Lockspace name (default VMSRT or env VRT$LOCKSPACE); before 1st $ENQ */
unsigned int vrt$set_lockspace(const struct dsc$descriptor *name);

#ifdef __cplusplus
}
#endif

#ifndef VRT$BUILD
#define VRT$ARRAY_INIT     vrt$array_init
#define VRT$ARRAY_ELEM     vrt$array_elem
#define VRT$ARRAY_BOUNDS   vrt$array_bounds
#define VRT$ARRAY_COUNT    vrt$array_count
#define VRT$ARRAY_ITERATE  vrt$array_iterate
#define VRT$ARRAY_SECTION  vrt$array_section
#define VRT$ARRAY_COPY     vrt$array_copy
#define VRT$ARRAY_ALLOC    vrt$array_alloc
#define VRT$ARRAY_FREE     vrt$array_free
#define VRT$ZONE_CHECK_NX  vrt$zone_check_nx
#define VRT$ZONE_STATS     vrt$zone_stats
#define VRT$VM_CHECK       vrt$vm_check
#define VRT$GET_MODE       vrt$get_mode
#define VRT$ARG_COUNT      vrt$arg_count
#define VRT$LAST_FAULT     vrt$last_fault
#define VRT$GET_PRIVS      vrt$get_privs
#define VRT$SET_ASTLM      vrt$set_astlm
#define VRT$SET_LOCKSPACE  vrt$set_lockspace
#endif

#endif
