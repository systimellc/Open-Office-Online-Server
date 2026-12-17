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
 * str$routines.h - STR$ string routines on descriptors (VMSRT)
 *
 * Supported string classes: S, Z (fixed), D (dynamic, allocated in the
 * named zone STR$STRING_ZONE), VS (varying), SD, and arrays (class A, one
 * dimension, elements of one byte) as read-only sources; the data type is
 * text (DSC$K_DTYPE_T, for a varying string also DSC$K_DTYPE_VT).
 * Positions are 1-based.
 *
 * What the routines do follows the OpenVMS RTL String Manipulation (STR$)
 * Manual. A descriptor that is no string these routines read or write, and
 * a required argument that is missing, are errors of the PROGRAM: every
 * routine ends the process with a report for them (vrt$routines.h,
 * "program errors") - OpenVMS signals them, and with no handler the image
 * ends. What a routine returns is about the data: SS$_NORMAL, the
 * alternate successes and warnings of the manual (STR$_TRU,
 * STR$_ILLSTRPOS, STR$_NOELEM ...), and the errors OpenVMS signals that are
 * no program error - no memory (STR$_INSVIRMEM), a string that is too long
 * (STR$_STRTOOLON): VMSRT has no condition handling yet, and returns them.
 * Test a status by its low bit ($VMS_STATUS_SUCCESS), not by its value.
 * The README has the list of differences ("STR$").
 *
 * Descriptor width: every routine here takes 32-bit descriptors. The
 * 64-bit (DSC64$) form is read by STR$ANALYZE_SDESC_64 alone, whose
 * parameter is typed as a 64-bit descriptor. Unlike on OpenVMS the form is
 * not read out of the descriptor: on this port a 32-bit descriptor has
 * compiler padding at offset 4, where the OpenVMS test looks (see
 * $IS_DESC64 in descrip.h and src_of in str.c).
 */
#ifndef __STR_ROUTINES_LOADED
#define __STR_ROUTINES_LOADED 1

#include "descrip.h"

#ifdef __cplusplus
extern "C" {
#endif

unsigned int str$analyze_sdesc(const struct dsc$descriptor *input,
                               unsigned short *word_integer_length,
                               char **data_address);
/* 64-bit analysis: the input is a 64-bit descriptor (class S, Z or SD; its
 * MBO and MBMO marks are verified). The length is a quadword and the address
 * is native (64-bit). descriptor_type is optional (NULL allowed) and
 * receives 1. */
unsigned int str$analyze_sdesc_64(const struct dsc64$descriptor *input,
                                  uint64_t *quadword_integer_length,
                                  void **data_address,
                                  unsigned short *descriptor_type);
unsigned int str$get1_dx(const unsigned short *word_integer_length,
                         struct dsc$descriptor *character_string);
unsigned int str$free1_dx(struct dsc$descriptor *string_descriptor);
unsigned int str$copy_dx(struct dsc$descriptor *destination,
                         const struct dsc$descriptor *source);
unsigned int str$copy_r(struct dsc$descriptor *destination,
                        const unsigned short *word_integer_source_length,
                        const void *source_string_address);
unsigned int str$append(struct dsc$descriptor *destination,
                        const struct dsc$descriptor *source);
unsigned int str$prefix(struct dsc$descriptor *destination,
                        const struct dsc$descriptor *source);
/* source list terminated by a NULL pointer (C has no argument count) */
unsigned int str$concat(struct dsc$descriptor *destination,
                        const struct dsc$descriptor *source, ...);
unsigned int str$left(struct dsc$descriptor *destination,
                      const struct dsc$descriptor *source,
                      const int *end_position);
unsigned int str$right(struct dsc$descriptor *destination,
                       const struct dsc$descriptor *source,
                       const int *start_position);
unsigned int str$pos_extr(struct dsc$descriptor *destination,
                          const struct dsc$descriptor *source,
                          const int *start_position, const int *end_position);
unsigned int str$len_extr(struct dsc$descriptor *destination,
                          const struct dsc$descriptor *source,
                          const int *start_position, const int *longword_length);
/* The six routines declared int return a value, not a condition value -
 * which is why no error could be returned by them at all. */
int          str$position(const struct dsc$descriptor *source,
                          const struct dsc$descriptor *substring,
                          const int *start_position);
int          str$find_first_in_set(const struct dsc$descriptor *source,
                                   const struct dsc$descriptor *set);
int          str$find_first_not_in_set(const struct dsc$descriptor *source,
                                       const struct dsc$descriptor *set);
unsigned int str$upcase(struct dsc$descriptor *destination,
                        const struct dsc$descriptor *source);
unsigned int str$trim(struct dsc$descriptor *destination,
                      const struct dsc$descriptor *source,
                      unsigned short *resultant_length);
int          str$compare(const struct dsc$descriptor *string1,
                         const struct dsc$descriptor *string2);
int          str$compare_eql(const struct dsc$descriptor *string1,
                             const struct dsc$descriptor *string2);
int          str$case_blind_compare(const struct dsc$descriptor *string1,
                                    const struct dsc$descriptor *string2);
unsigned int str$dupl_char(struct dsc$descriptor *destination,
                           const int *repetition_count, const char *ascii_character);
unsigned int str$replace(struct dsc$descriptor *destination,
                         const struct dsc$descriptor *source,
                         const int *start_position, const int *end_position,
                         const struct dsc$descriptor *replacement);
unsigned int str$element(struct dsc$descriptor *destination,
                         const int *element_number,
                         const struct dsc$descriptor *delimiter,
                         const struct dsc$descriptor *source);
unsigned int str$translate(struct dsc$descriptor *destination,
                           const struct dsc$descriptor *source,
                           const struct dsc$descriptor *translation,
                           const struct dsc$descriptor *match);
unsigned int str$match_wild(const struct dsc$descriptor *candidate,
                            const struct dsc$descriptor *pattern);

#ifdef __cplusplus
}
#endif

#ifndef VRT$BUILD
#define STR$ANALYZE_SDESC         str$analyze_sdesc
#define STR$ANALYZE_SDESC_64      str$analyze_sdesc_64
#define STR$GET1_DX               str$get1_dx
#define STR$FREE1_DX              str$free1_dx
#define STR$COPY_DX               str$copy_dx
#define STR$COPY_R                str$copy_r
#define STR$APPEND                str$append
#define STR$PREFIX                str$prefix
#define STR$CONCAT                str$concat
#define STR$LEFT                  str$left
#define STR$RIGHT                 str$right
#define STR$POS_EXTR              str$pos_extr
#define STR$LEN_EXTR              str$len_extr
#define STR$POSITION              str$position
#define STR$FIND_FIRST_IN_SET     str$find_first_in_set
#define STR$FIND_FIRST_NOT_IN_SET str$find_first_not_in_set
#define STR$UPCASE                str$upcase
#define STR$TRIM                  str$trim
#define STR$COMPARE               str$compare
#define STR$COMPARE_EQL           str$compare_eql
#define STR$CASE_BLIND_COMPARE    str$case_blind_compare
#define STR$DUPL_CHAR             str$dupl_char
#define STR$REPLACE               str$replace
#define STR$ELEMENT               str$element
#define STR$TRANSLATE             str$translate
#define STR$MATCH_WILD            str$match_wild
#endif

#endif
