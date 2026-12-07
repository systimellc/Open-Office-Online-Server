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
 * lib$routines.h - LIB$ virtual memory zone routines and LIB$MOVC3/5 (VMSRT)
 *
 * Zones are named mmap regions without execute permission (NX). Zone
 * identifiers are 32-bit handles as on OpenVMS; zone id 0 selects the
 * default zone. Sizes given in "pages" are 512-byte pagelets.
 */
#ifndef __LIB_ROUTINES_LOADED
#define __LIB_ROUTINES_LOADED 1

#include <stdint.h>
#include "descrip.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int (*lib$vm_page_rtn)(unsigned int *num_pagelets,
                                        void *base_address);
typedef unsigned int (*lib$vm_action_rtn)(struct dsc$descriptor *line,
                                          void *user_arg);

unsigned int lib$create_vm_zone(unsigned int *zone_id,
                                const int *algorithm,
                                const int *algorithm_argument,
                                const unsigned int *flags,
                                const unsigned int *extend_size,
                                const unsigned int *initial_size,
                                const unsigned int *block_size,
                                const unsigned int *alignment,
                                const unsigned int *page_limit,
                                const unsigned int *smallest_block_size,
                                const struct dsc$descriptor *zone_name,
                                lib$vm_page_rtn get_page,
                                lib$vm_page_rtn free_page);
unsigned int lib$delete_vm_zone(const unsigned int *zone_id);
unsigned int lib$reset_vm_zone(const unsigned int *zone_id);
unsigned int lib$verify_vm_zone(const unsigned int *zone_id);
unsigned int lib$find_vm_zone(unsigned int *context, unsigned int *zone_id);
unsigned int lib$show_vm_zone(const unsigned int *zone_id,
                              const int *detail_level,
                              lib$vm_action_rtn user_action_procedure,
                              void *user_arg);

/* base_address is the address of a pointer (as on OpenVMS) */
unsigned int lib$get_vm(const int *number_of_bytes, void *base_address,
                        const unsigned int *zone_id);
unsigned int lib$free_vm(const int *number_of_bytes, const void *base_address,
                         const unsigned int *zone_id);
unsigned int lib$get_vm_64(const uint64_t *number_of_bytes, void *base_address,
                           const unsigned int *zone_id);
unsigned int lib$free_vm_64(const uint64_t *number_of_bytes,
                            const void *base_address,
                            const unsigned int *zone_id);
unsigned int lib$get_vm_page(const unsigned int *number_of_pagelets,
                             void *base_address);
unsigned int lib$free_vm_page(const unsigned int *number_of_pagelets,
                              const void *base_address);

/* MOVC3/MOVC5 (byte copy and copy-with-fill). Lengths are unsigned words,
 * all arguments by reference; overlapping source and destination give the
 * result of reading the whole source first, as the VAX instructions do. */
unsigned int lib$movc3(const unsigned short *length, const void *source,
                       void *destination);
unsigned int lib$movc5(const unsigned short *source_length, const void *source,
                       const char *fill, const unsigned short *destination_length,
                       void *destination);
/* LIB$MOVC5 for data longer than a word can count (a VMSRT extension;
 * OpenVMS has no such routine): source and destination are 64-bit
 * descriptors of class S, Z or SD, so their lengths are quadwords and
 * travel with their addresses; the same overlap rule and the same fill, in
 * one call for every length. Returns LIB$_INVSTRDES for a descriptor
 * without the 64-bit marks or of another class, SS$_ACCVIO for a range
 * that runs past the end of the address space, LIB$_INVARG for a
 * destination longer than the address space (32-bit builds). */
unsigned int lib$movc5_64(const struct dsc64$descriptor *source, const char *fill,
                          const struct dsc64$descriptor *destination);

#ifdef __cplusplus
}
#endif

#ifndef VRT$BUILD
#define LIB$CREATE_VM_ZONE lib$create_vm_zone
#define LIB$DELETE_VM_ZONE lib$delete_vm_zone
#define LIB$RESET_VM_ZONE  lib$reset_vm_zone
#define LIB$VERIFY_VM_ZONE lib$verify_vm_zone
#define LIB$FIND_VM_ZONE   lib$find_vm_zone
#define LIB$SHOW_VM_ZONE   lib$show_vm_zone
#define LIB$GET_VM         lib$get_vm
#define LIB$FREE_VM        lib$free_vm
#define LIB$GET_VM_64      lib$get_vm_64
#define LIB$FREE_VM_64     lib$free_vm_64
#define LIB$GET_VM_PAGE    lib$get_vm_page
#define LIB$FREE_VM_PAGE   lib$free_vm_page
#define LIB$MOVC3          lib$movc3
#define LIB$MOVC5          lib$movc5
#define LIB$MOVC5_64       lib$movc5_64
#endif

#endif
