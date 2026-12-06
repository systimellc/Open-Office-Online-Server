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
 * ots$routines.h - OTS$ general-purpose routines (VMSRT)
 *
 * OTS$MOVE3 and OTS$MOVE5 are the move routines DEC added with the Alpha
 * run-time library and carried on to Itanium and x86-64: they do what the
 * VAX MOVC3/MOVC5 instructions (and LIB$MOVC3/LIB$MOVC5) do, but their
 * lengths are LONGWORDS, not words, so a single call moves more than the
 * 65535 bytes a word length allows - up to 2,147,483,647 bytes. That is the
 * documented way to copy a region that a 32-bit descriptor's word length,
 * or a MOVC instruction, cannot describe in one go (an embedded picture, an
 * ink stream). The length is passed by value, unlike LIB$MOVC3/5 whose
 * word lengths are passed by reference.
 *
 * Why these live beside the word-length LIB$MOVC3/5 rather than replacing
 * them: LIB$MOVC3/5 are faithful to the VAX instructions (word lengths,
 * by reference) and callers that port VAX code expect exactly that; OTS$
 * is the facility DEC chose for the longword-length form. VMSRT keeps both,
 * named as DEC named them.
 */
#ifndef __OTS_ROUTINES_LOADED
#define __OTS_ROUTINES_LOADED 1

#ifdef __cplusplus
extern "C" {
#endif

/* OTS$MOVE3 length-value, source-array, destination-array
 * Move length-value bytes from source to destination. length-value is a
 * signed longword (0..2,147,483,647) passed by value. Overlapping source
 * and destination give the MOVC3 result (as if the whole source were read
 * first). */
unsigned int ots$move3(int length_value, const void *source_array,
                       void *destination_array);

/* OTS$MOVE5 source-length, source-array, fill-value, dest-length,
 *           destination-array
 * Copy min(source-length, dest-length) bytes, then fill the rest of the
 * destination with the byte at fill-value. Both lengths are signed
 * longwords (0..2,147,483,647) passed by value; fill-value is the address
 * of the pad byte. Overlap of source and destination does not affect the
 * result. */
unsigned int ots$move5(int source_length, const void *source_array,
                       const char *fill_value, int destination_length,
                       void *destination_array);

#ifdef __cplusplus
}
#endif

#ifndef VRT$BUILD
#define OTS$MOVE3 ots$move3
#define OTS$MOVE5 ots$move5
#endif

#endif
