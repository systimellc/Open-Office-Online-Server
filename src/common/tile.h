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
 * tile.h - how the pictures of a document that is edited travel to its page
 *
 * The page of an editor shows the document as a mosaic of square pictures
 * ("tiles") that LibreOffice paints. Two things about them are decided
 * here, both because of what LibreOffice does when a document changes:
 * it says which areas changed, and for a text document every version this
 * was tried with (24.2) says "all of it" after every key. A page that
 * believed that would fetch every tile it shows for every letter typed -
 * a megabyte each, as LibreOffice paints them.
 *
 *   tile_bands  A tile is cut into bands of TILE_BAND_ROWS rows, and every
 *               band has a number made from its pixels (tile_hash). The
 *               page keeps the numbers and names them when it asks for
 *               the tile again; the answer has the pixels of the bands
 *               whose number is another now, and for the others the
 *               number alone. A typed letter then costs the band or two
 *               of the line it is in.
 *
 *   tile_pack   The pixels in fewer bytes. A page of text is paper, ink
 *               and the greys between the two where a letter has an edge:
 *               rows of white, short rows of greys. They are sent as
 *               "n white pixels", "these greys, a byte each", "this pixel
 *               n times", and whatever else as it is. A tile full of text
 *               is a twelfth of its size that way, a band of it 5 KB.
 *
 * The number is no checksum against tampering and need not be: the pixels
 * and the number are made by the same server for the same session, and
 * two different bands with the same number - one chance in 2^64 for each
 * pair - would leave one band of one page showing what it showed before.
 *
 * The answer for a tile (tile_bands):
 *
 *   u8  n                     the number of bands
 *   n times:
 *     8 bytes                 the band's number, the high byte first
 *     u8                      0: the pixels are the ones the page has
 *                             1: they follow:
 *       u32                   how many bytes, the high byte first
 *       bytes                 the pixels, packed
 *
 * The packed form (tile_pack), a row of pieces until the pixels of the
 * band are complete - c is the first byte of a piece:
 *
 *   0x00..0x3F, r g b a   this pixel, c + 1 times                 (1..64)
 *   0x40..0x7F            c - 0x3F white pixels (255 255 255 255) (1..64)
 *   0x80..0xBF, n * 4     c - 0x7F pixels as they are             (1..64)
 *   0xC0..0xFF, n * 1     c - 0xBF grey pixels, a byte for each:
 *                         red, green and blue are that byte, and
 *                         nothing shows through                   (1..64)
 *
 * It cannot grow the data by more than one byte for every 64 pixels (256
 * bytes) and one for the last piece: a piece of pixels as they are is the
 * only one that is longer than its pixels, by its first byte, and one
 * that ends before its 64th pixel is followed by a piece that is shorter
 * than its pixels by two bytes or more. The page unpacks it
 * (web/editor.js, unpack) and refuses what does not end exactly where the
 * band does.
 */
#ifndef WOPI_TILE_H
#define WOPI_TILE_H

#include <stddef.h>
#include <stdint.h>
#include "buf.h"
#include "dscacc.h"   /* the numbers of the bands: an array descriptor */

#define TILE_BAND_ROWS 32u   /* about two lines of text at 100 % */
#define TILE_BANDS_MAX 32u   /* a tile has at most 1024 rows (wframe.h) */
#define TILE_ROWS_MAX  (TILE_BAND_ROWS * TILE_BANDS_MAX)

/* Pixels are passed as a 64-bit descriptor (dsc.h): a tile of 256 by 256
 * is 262,144 bytes, four times what a 32-bit descriptor counts. */

/* the number of the pixels' bytes; never 0 */
uint64_t tile_hash(const struct dsc64$descriptor *pixels);

/* appends the packed form of the pixels (4 bytes each) to out; 0 if out
 * could not take it */
int tile_pack(buf *out, const struct dsc64$descriptor *pixels);

/* Appends the answer for a tile of cw by ch pixels to out. has: the
 * numbers the asker has for its bands, an array descriptor of uint64_t
 * (NULL: none) - a band whose number is still that is answered without
 * pixels. Returns how many bands have
 * their pixels in the answer - 0: the asker has all of the tile - or -1
 * if the tile is none (no pixel, more than TILE_ROWS_MAX rows, or fewer
 * bytes in pixels than cw by ch pixels take) or out could not take the
 * answer. */
int tile_bands(buf *out, const struct dsc64$descriptor *pixels, unsigned cw, unsigned ch,
               const struct dsc$descriptor_a *has);

#endif
