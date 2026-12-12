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
 * tile.c - the number of a tile's pixels and their packed form (tile.h)
 */
#include "tile.h"

/*
* Function: tile_hash
*
* Description: A 64-bit hash of the pixels (read a byte at a time, the length
*              mixed in): the number of a band of a tile (tile_bands), by which
*              the page asks for only the bands that have changed. Never 0. Not
*              a security hash.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pixels     dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pixels is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t tile_hash(const struct dsc64$descriptor *pixels)
{
    DSC64_IN(pixels);
    /* the bytes of this one string, read in the loops below with every
     * index tested against its length */
    const unsigned char *px = (const unsigned char *) pixels->dsc64$pq_pointer;
    size_t n = px ? (size_t) pixels->dsc64$q_length : 0;
    /* FNV-1a over words of eight bytes instead of single bytes - a tile
     * is a megabyte and this runs for every tile that is asked for - with
     * the upper half folded back after each step, because a multiplication
     * carries differences upwards only, and the last step of MurmurHash3
     * at the end, so that every bit of the input reaches every bit of the
     * number. The words are put together from bytes: the same number on
     * every machine, and no read that needs an alignment. */
    uint64_t h = 0x9E3779B97F4A7C15ull ^ (uint64_t) n, w;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        w = (uint64_t) px[i] | (uint64_t) px[i + 1] << 8 | (uint64_t) px[i + 2] << 16 |
            (uint64_t) px[i + 3] << 24 | (uint64_t) px[i + 4] << 32 | (uint64_t) px[i + 5] << 40 |
            (uint64_t) px[i + 6] << 48 | (uint64_t) px[i + 7] << 56;
        h = (h ^ w) * 0x100000001B3ull;
        h ^= h >> 32;
    }
    for (; i < n; i++) h = (h ^ px[i]) * 0x100000001B3ull;
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;
    h *= 0xC4CEB9FE1A85EC53ull;
    h ^= h >> 33;
    return h ? h : 1;
}

/*
* Function: same
*
* Description: 1 if the two pixels at a and b are equal in all four bytes, else
*              0.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       a          unsigned char *  const           IN
*       b          unsigned char *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int same(const unsigned char *a, const unsigned char *b)
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

/*
* Function: is_grey
*
* Description: a grey that nothing shows through - white and black are two of
*              them
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          unsigned char *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_grey(const unsigned char *p)
{
    return p[3] == 255 && p[0] == p[1] && p[1] == p[2];
}

/*
* Function: is_white
*
* Description: 1 if the pixel at p (four bytes) is white with full opacity -
*              all four bytes 255; else 0.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          unsigned char *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_white(const unsigned char *p)
{
    return p[0] == 255 && p[1] == 255 && p[2] == 255 && p[3] == 255;
}

/*
* Function: run_at
*
* Description: how many pixels from pixel i on are equal to it, counted up to
*              cap
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pixels     dsc64$descriptor *  const           IN
*       i          size_t              -               IN
*       cap        size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pixels is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t run_at(const struct dsc64$descriptor *pixels, size_t i, size_t cap)
{
    DSC64_IN(pixels);
    const unsigned char *px = (const unsigned char *) pixels->dsc64$pq_pointer;
    size_t npx = (size_t) (pixels->dsc64$q_length / 4);
    size_t n = 1;
    while (n < cap && i + n < npx && same(px + 4 * i, px + 4 * (i + n))) n++;
    return n;
}

/* From how many equal pixels on a piece of its own pays, against leaving
 * them among the greys around them, where each is one byte. A piece of
 * white is one byte, and one more to take up the greys again: shorter
 * from three on. A piece of any other grey is five bytes and that one:
 * as long for six - and shorter if the greys end there, which is how
 * the stroke of a letter ends at the paper - and shorter from seven on.
 * (Pixels that are no greys are four bytes each as they are: two of them
 * equal are a piece.) */
#define WHITE_RUN 3u
#define GREY_RUN  6u

/*
* Function: tile_pack
*
* Description: appends the packed form of the pixels (4 bytes each) to out; 0
*              if out could not take it
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        buf *               -               IN/OUT
*       pixels     dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pixels is
*               not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int tile_pack(buf *out, const struct dsc64$descriptor *pixels)
{
    BLK_IN(out, buf);
    DSC64_IN(pixels);
    const unsigned char *px = (const unsigned char *) pixels->dsc64$pq_pointer;
    /* whole pixels only: a length that is no multiple of four has its last
     * bytes left out, never read past */
    size_t npx = px ? (size_t) (pixels->dsc64$q_length / 4) : 0;
    size_t i = 0, r, k, need;
    unsigned char head[5], greys[64];
    struct dsc$descriptor piece;       /* what goes into out, as a string */
    struct dsc64$descriptor raw;
    while (i < npx && !out->failed) {
        const unsigned char *p = px + 4 * i;
        int grey = is_grey(p);
        r = run_at(pixels, i, 64);
        if (r >= WHITE_RUN && is_white(p)) {
            head[0] = (unsigned char) (0x40 + (r - 1));
            dsc_view(&piece, head, 1);
            buf_append(out, &piece);
            i += r;
            continue;
        }
        if (r >= (grey ? GREY_RUN : 2u)) {
            head[0] = (unsigned char) (r - 1);
            head[1] = p[0];
            head[2] = p[1];
            head[3] = p[2];
            head[4] = p[3];
            dsc_view(&piece, head, 5);
            buf_append(out, &piece);
            i += r;
            continue;
        }
        /* pixels of one kind - greys, or not - as they are, up to where
         * the other kind begins or a piece of equal pixels is worth
         * beginning (above). The first pixel always goes in: it is
         * neither. */
        for (k = 0; k < 64 && i + k < npx; k++) {
            const unsigned char *q = px + 4 * (i + k);
            if (is_grey(q) != grey) break;
            if (k) {
                need = is_white(q) ? WHITE_RUN : grey ? GREY_RUN : 2u;
                if (run_at(pixels, i + k, need) >= need) break;
            }
            if (grey) greys[k] = q[0];
        }
        head[0] = (unsigned char) ((grey ? 0xC0 : 0x80) + (k - 1));
        dsc_view(&piece, head, 1);
        buf_append(out, &piece);
        if (grey) {
            dsc_view(&piece, greys, k);
            buf_append(out, &piece);
        } else {
            /* the pixels as they are: a part of the caller's string */
            dsc64_part(&raw, pixels, (uint64_t) 4 * i, (uint64_t) 4 * k);
            buf_append64(out, &raw);
        }
        i += k;
    }
    return !out->failed;
}

/*
* Function: tile_bands
*
* Description: Appends the answer for a tile of cw by ch pixels to out. has:
*              the numbers the asker has for its bands, nhas of them - a band
*              whose number is still that is answered without pixels. Returns
*              how many bands have their pixels in the answer - 0: the asker
*              has all of the tile - or -1 if the tile is none (no pixel, more
*              than TILE_ROWS_MAX rows, or fewer bytes in pixels than cw by ch
*              pixels take) or out could not take the answer.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        buf *               -               IN/OUT
*       pixels     dsc64$descriptor *  const           IN
*       cw         unsigned            -               IN
*       ch         unsigned            -               IN
*       has        uint64_t *          const           IN
*       nhas       unsigned            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pixels is
*               not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int tile_bands(buf *out, const struct dsc64$descriptor *pixels, unsigned cw, unsigned ch, const uint64_t *has,
               unsigned nhas)
{
    BLK_IN(out, buf);
    DSC64_IN(pixels);
    unsigned n, i, k, sent = 0;
    unsigned char b[9];
    struct dsc$descriptor piece;
    struct dsc64$descriptor band, len4;
    /* asked before anything is computed from the height: the number of
     * bands is a byte of the answer, and a height near the largest number
     * would come out as a small one */
    if (cw == 0 || ch == 0 || ch > TILE_ROWS_MAX) return -1;
    /* The pixels must be all there. The width and the height are numbers
     * the caller says; the descriptor says how much memory there is - and
     * a tile claimed larger than its memory is none, instead of the bands
     * being read from whatever lies behind it. (cw is 32 bits and ch at
     * most 1024: the product fits 64 bits.) */
    if ((uint64_t) cw * ch * 4 > pixels->dsc64$q_length || !pixels->dsc64$pq_pointer) return -1;
    n = (ch + TILE_BAND_ROWS - 1) / TILE_BAND_ROWS;
    b[0] = (unsigned char) n;
    dsc_view(&piece, b, 1);
    buf_append(out, &piece);
    for (i = 0; i < n; i++) {
        /* the last band is as high as what is left of the tile */
        unsigned rows = ch - i * TILE_BAND_ROWS < TILE_BAND_ROWS ? ch - i * TILE_BAND_ROWS : TILE_BAND_ROWS;
        uint64_t at, len, h;
        int known;
        /* the band as a part of the tile: clamped to it by dsc64_part */
        dsc64_part(&band, pixels, (uint64_t) i * TILE_BAND_ROWS * cw * 4, (uint64_t) rows * cw * 4);
        h = tile_hash(&band);
        known = has && i < nhas && has[i] == h;
        for (k = 0; k < 8; k++) b[k] = (unsigned char) (h >> (56 - 8 * k));
        b[8] = known ? 0 : 1;
        dsc_view(&piece, b, 9);
        buf_append(out, &piece);
        if (known) continue;
        sent++;
        /* the length goes in front of the pixels and is known after them:
         * four bytes are kept free for it now ... */
        at = out->d.dsc64$q_length;
        dsc_view(&piece, b, 4);
        buf_append(out, &piece);
        tile_pack(out, &band);
        if (out->failed) return -1;
        /* ... and filled in here, through dsc64_put, which checks that the
         * four bytes lie inside what the buffer holds */
        len = out->d.dsc64$q_length - at - 4;
        b[0] = (unsigned char) (len >> 24);
        b[1] = (unsigned char) (len >> 16);
        b[2] = (unsigned char) (len >> 8);
        b[3] = (unsigned char) len;
        dsc64_view(&len4, b, 4);
        if (!dsc64_put(&out->d, at, &len4)) return -1;
    }
    return out->failed ? -1 : (int) sent;
}
