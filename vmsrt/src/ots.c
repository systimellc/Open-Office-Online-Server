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
 * ots.c - OTS$MOVE3 and OTS$MOVE5, the longword-length move routines.
 *
 * OTS$MOVE3 length-value, source-array, destination-array
 * OTS$MOVE5 source-length, source-array, fill-value, dest-length,
 *           destination-array
 *
 * These are DEC's Alpha-and-later general-purpose moves. They do what the
 * VAX MOVC3/MOVC5 instructions do, with one difference that is the whole
 * reason they exist: the lengths are LONGWORDS (0..2,147,483,647), not the
 * words (0..65535) of MOVC3/MOVC5 and LIB$MOVC3/LIB$MOVC5. So one call can
 * move a region larger than 64 KB - which is exactly what a 64-bit (DSC64$)
 * descriptor describes and a word length cannot.
 *
 * Why they are thin wrappers over vrt$$move / vrt$$fill: those helpers
 * already carry a size_t length and already split the work into word-sized
 * LIB$MOVC5 calls, with the MOVC overlap rule preserved (the source is
 * effectively read before the destination is written). So the longword
 * length of OTS$MOVE flows straight into the same machinery the rest of
 * VMSRT copies through; nothing new touches memory, and the no-libc rule
 * (every copy goes through LIB$MOVC5) still holds. The arguments are passed
 * by value for the lengths and by reference for the arrays, as the OpenVMS
 * RTL General Purpose (OTS$) manual specifies; this differs from
 * LIB$MOVC3/5, whose word lengths are passed by reference.
 *
 * Return value: OpenVMS OTS$MOVE3/MOVE5, called as routines, leave the
 * register state of the MOVC instruction they mirror and report no
 * condition value. VMSRT returns a condition value instead - SS$_NORMAL on
 * success, an error otherwise - as it already does for LIB$MOVC3/LIB$MOVC5
 * (movc.c), so a caller can check the result the same way everywhere.
 */
#include "vrt_int.h"

/*
* Function: ots$move3
*
* Description: A longword length is signed and documented as 0..2,147,483,647;
*              a negative value is outside that range and is rejected rather
*              than being turned into a huge unsigned count. A zero length is a
*              no-op, as in the MOVC3 instruction.
*
* Parameters:
*
*       Parameter          Datatype  const/volatile  Input/Output/Both
*       length_value       int       -               IN
*       source_array       void *    const           IN
*       destination_array  void *    -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Nothing to move is a branch, not an early return
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int ots$move3(int length_value, const void *source_array,
                       void *destination_array)
{
    if (length_value < 0) return LIB$_INVARG;
    /* nothing to move: the addresses are not looked at */
    if (length_value > 0) {
        /* OpenVMS would take an access violation on a bad address; returning
         * the status it signals keeps the caller in control, as LIB$MOVC3
         * does */
        if (!source_array || !destination_array) return SS$_ACCVIO;
        vrt$$move(destination_array, source_array, (size_t) length_value);
    }
    return SS$_NORMAL;
}

/*
* Function: ots$move5
*
* Description: OTS$MOVE5 source-length, source-array, fill-value, dest-length,
*                        destination-array
*              Copy min(source-length, dest-length) bytes, then fill the rest
*              of the destination with the byte at fill-value. Both lengths are
*              signed longwords (0..2,147,483,647) passed by value; fill-value
*              is the address of the pad byte. Overlap of source and
*              destination does not affect the result.
*
* Parameters:
*
*       Parameter           Datatype  const/volatile  Input/Output/Both
*       source_length       int       -               IN
*       source_array        void *    const           IN
*       fill_value          char *    const           IN
*       destination_length  int       -               IN
*       destination_array   void *    -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A destination of no bytes is a branch, not an early return
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int ots$move5(int source_length, const void *source_array,
                       const char *fill_value, int destination_length,
                       void *destination_array)
{
    size_t sl, dl, n;
    if (source_length < 0 || destination_length < 0) return LIB$_INVARG;
    if (!fill_value) return LIB$_WRONUMARG;
    dl = (size_t) destination_length;
    /* a destination of no bytes: nothing is moved or filled, and the
     * addresses are not looked at */
    if (dl != 0) {
        if (!destination_array || (source_length && !source_array)) return SS$_ACCVIO;
        sl = (size_t) source_length;
        n = sl < dl ? sl : dl;
        /* copy first, then fill the tail: when source and destination
         * overlap, the fill region lies behind the copied part, so every
         * source byte is read (by vrt$$move) before it can be overwritten -
         * the MOVC5 overlap rule. Only n source bytes are needed, so bytes
         * the fill later writes into [n, dl) were never going to be read. */
        vrt$$move(destination_array, source_array, n);
        if (dl > n)
            vrt$$fill((char *) destination_array + n, (unsigned char) *fill_value, dl - n);
    }
    return SS$_NORMAL;
}

VRT$UPPER(ots$move3, OTS$MOVE3);
VRT$UPPER(ots$move5, OTS$MOVE5);
