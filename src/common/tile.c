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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t tile_hash(const struct dsc64$descriptor *pixels)
{
    DSC64_IN(pixels);
    /* the bytes of this one string, read through its descriptor, every
     * offset tested against its length */
    size_t n = pixels->dsc64$pq_pointer ? (size_t) pixels->dsc64$q_length : 0;
    /* FNV-1a over words of eight bytes instead of single bytes - a tile
     * is a megabyte and this runs for every tile that is asked for - with
     * the upper half folded back after each step, because a multiplication
     * carries differences upwards only, and the last step of MurmurHash3
     * at the end, so that every bit of the input reaches every bit of the
     * number. The words are put together from bytes (rd_le64): the same
     * number on every machine, and no read that needs an alignment. */
    uint64_t h = 0x9E3779B97F4A7C15ull ^ (uint64_t) n, w;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        w = rd_le64(pixels, i);
        h = (h ^ w) * 0x100000001B3ull;
        h ^= h >> 32;
    }
    for (; i < n; i++) h = (h ^ rd_u8(pixels, i)) * 0x100000001B3ull;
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
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          uint32_t  -               IN
*       b          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int same(uint32_t a, uint32_t b)
{
    return a == b;
}

/*
* Function: is_grey
*
* Description: a grey that nothing shows through - white and black are two of
*              them
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_grey(uint32_t p)
{
    /* B, G, R, A: the bytes from the lowest on */
    unsigned b = p & 0xFFu, g = (p >> 8) & 0xFFu, r = (p >> 16) & 0xFFu, a = p >> 24;
    return a == 255 && b == g && g == r;
}

/*
* Function: is_white
*
* Description: 1 if the pixel at p (four bytes) is white with full opacity -
*              all four bytes 255; else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_white(uint32_t p)
{
    return p == 0xFFFFFFFFu;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t run_at(const struct dsc64$descriptor *pixels, size_t i, size_t cap)
{
    DSC64_IN(pixels);
    size_t npx = (size_t) (pixels->dsc64$q_length / 4);
    size_t n = 1;
    /* each pixel read through the descriptor as the number of its bytes */
    while (n < cap && i + n < npx && same(rd_le32(pixels, 4u * i), rd_le32(pixels, 4u * (i + n)))) n++;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int tile_pack(buf *out, const struct dsc64$descriptor *pixels)
{
    BLK_IN(out, buf);
    DSC64_IN(pixels);
    /* whole pixels only: a length that is no multiple of four has its last
     * bytes left out, never read past */
    size_t npx = pixels->dsc64$pq_pointer ? (size_t) (pixels->dsc64$q_length / 4) : 0;
    size_t i = 0, r, k, need;
    unsigned char head_[5], greys_[64];
    struct dsc64$descriptor head, greys, raw;   /* every byte through them */
    uint32_t p, q;
    int grey, kind;
    dsc64_view(&head, head_, sizeof head_);
    dsc64_view(&greys, greys_, sizeof greys_);
    while (i < npx && !out->failed) {
        p = rd_le32(pixels, 4u * i);
        grey = is_grey(p);
        r = run_at(pixels, i, 64);
        if (r >= WHITE_RUN && is_white(p)) {
            wr_u8(&head, 0, (unsigned) (0x40 + (r - 1)));
            dsc64_part(&raw, &head, 0, 1);
            buf_append64(out, &raw);
            i += r;
        } else if (r >= (grey ? GREY_RUN : 2u)) {
            /* the count, then the pixel's four bytes as they are */
            wr_u8(&head, 0, (unsigned) (r - 1));
            wr_le32(&head, 1, p);
            buf_append64(out, &head);
            i += r;
        } else {
            /* pixels of one kind - greys, or not - as they are, up to
             * where the other kind begins or a piece of equal pixels is
             * worth beginning (above). The first pixel always goes in: it
             * is neither. */
            kind = 1;
            for (k = 0; kind && k < 64 && i + k < npx; k++) {
                q = rd_le32(pixels, 4u * (i + k));
                kind = is_grey(q) == grey;
                if (kind && k) {
                    need = is_white(q) ? WHITE_RUN : grey ? GREY_RUN : 2u;
                    kind = run_at(pixels, i + k, need) < need;
                }
                if (kind && grey) wr_u8(&greys, k, q & 0xFFu);
            }
            /* the loop counted one past the pixel that ended it */
            if (!kind) k--;
            wr_u8(&head, 0, (unsigned) ((grey ? 0xC0 : 0x80) + (k - 1)));
            dsc64_part(&raw, &head, 0, 1);
            buf_append64(out, &raw);
            if (grey) {
                dsc64_part(&raw, &greys, 0, k);
                buf_append64(out, &raw);
            } else {
                /* the pixels as they are: a part of the caller's string */
                dsc64_part(&raw, pixels, (uint64_t) 4 * i, (uint64_t) 4 * k);
                buf_append64(out, &raw);
            }
            i += k;
        }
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
*       has        dsc$descriptor_a *  const           IN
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int tile_bands(buf *out, const struct dsc64$descriptor *pixels, unsigned cw, unsigned ch,
               const struct dsc$descriptor_a *has)
{
    BLK_IN(out, buf);
    DSC64_IN(pixels);
    unsigned n, i, sent = 0;
    unsigned nhas = has ? (unsigned) arr_count(has) : 0u;
    unsigned char b_[9];
    struct dsc64$descriptor b, piece, band;     /* the answer's bytes through b */
    uint64_t at, len, h;
    int known;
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
    dsc64_view(&b, b_, sizeof b_);
    n = (ch + TILE_BAND_ROWS - 1) / TILE_BAND_ROWS;
    wr_u8(&b, 0, n);
    dsc64_part(&piece, &b, 0, 1);
    buf_append64(out, &piece);
    for (i = 0; i < n; i++) {
        /* the last band is as high as what is left of the tile */
        unsigned rows = ch - i * TILE_BAND_ROWS < TILE_BAND_ROWS ? ch - i * TILE_BAND_ROWS : TILE_BAND_ROWS;
        /* the band as a part of the tile: clamped to it by dsc64_part */
        dsc64_part(&band, pixels, (uint64_t) i * TILE_BAND_ROWS * cw * 4, (uint64_t) rows * cw * 4);
        h = tile_hash(&band);
        known = i < nhas && arr_u64(has, i) == h;
        /* its number, big-endian, and whether its pixels follow */
        wr_be64(&b, 0, h);
        wr_u8(&b, 8, known ? 0u : 1u);
        buf_append64(out, &b);
        if (!known) {
            sent++;
            /* the length goes in front of the pixels and is known after
             * them: four bytes are kept free for it now ... */
            at = out->d.dsc64$q_length;
            dsc64_part(&piece, &b, 0, 4);
            buf_append64(out, &piece);
            tile_pack(out, &band);
            if (out->failed) return -1;
            /* ... and filled in here, through the buffer's descriptor,
             * which the four bytes lie in (wr_be32 checks it) */
            len = out->d.dsc64$q_length - at - 4;
            wr_be32(&out->d, at, (uint32_t) len);
        }
    }
    return out->failed ? -1 : (int) sent;
}
