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

uint64_t tile_hash(const unsigned char *px, size_t n)
{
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

/* two pixels, equal in all four bytes */
static int same(const unsigned char *a, const unsigned char *b)
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

/* a grey that nothing shows through - white and black are two of them */
static int is_grey(const unsigned char *p)
{
    return p[3] == 255 && p[0] == p[1] && p[1] == p[2];
}

static int is_white(const unsigned char *p)
{
    return p[0] == 255 && p[1] == 255 && p[2] == 255 && p[3] == 255;
}

/* how many pixels from pixel i on are equal to it, counted up to cap */
static size_t run_at(const unsigned char *px, size_t npx, size_t i, size_t cap)
{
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

int tile_pack(buf *out, const unsigned char *px, size_t npx)
{
    size_t i = 0, r, k, need;
    unsigned char head[5], greys[64];
    while (i < npx && !out->failed) {
        const unsigned char *p = px + 4 * i;
        int grey = is_grey(p);
        r = run_at(px, npx, i, 64);
        if (r >= WHITE_RUN && is_white(p)) {
            head[0] = (unsigned char) (0x40 + (r - 1));
            buf_add(out, head, 1);
            i += r;
            continue;
        }
        if (r >= (grey ? GREY_RUN : 2u)) {
            head[0] = (unsigned char) (r - 1);
            head[1] = p[0];
            head[2] = p[1];
            head[3] = p[2];
            head[4] = p[3];
            buf_add(out, head, 5);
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
                if (run_at(px, npx, i + k, need) >= need) break;
            }
            if (grey) greys[k] = q[0];
        }
        head[0] = (unsigned char) ((grey ? 0xC0 : 0x80) + (k - 1));
        buf_add(out, head, 1);
        if (grey) buf_add(out, greys, k);
        else buf_add(out, p, 4 * k);
        i += k;
    }
    return !out->failed;
}

int tile_bands(buf *out, const unsigned char *px, unsigned cw, unsigned ch, const uint64_t *has, unsigned nhas)
{
    unsigned n, i, k, sent = 0;
    unsigned char b[9];
    /* asked before anything is computed from the height: the number of
     * bands is a byte of the answer, and a height near the largest number
     * would come out as a small one */
    if (cw == 0 || ch == 0 || ch > TILE_ROWS_MAX) return -1;
    n = (ch + TILE_BAND_ROWS - 1) / TILE_BAND_ROWS;
    b[0] = (unsigned char) n;
    buf_add(out, b, 1);
    for (i = 0; i < n; i++) {
        /* the last band is as high as what is left of the tile */
        unsigned rows = ch - i * TILE_BAND_ROWS < TILE_BAND_ROWS ? ch - i * TILE_BAND_ROWS : TILE_BAND_ROWS;
        const unsigned char *p = px + (size_t) i * TILE_BAND_ROWS * cw * 4;
        size_t npx = (size_t) rows * cw, at, len;
        uint64_t h = tile_hash(p, npx * 4);
        int known = has && i < nhas && has[i] == h;
        for (k = 0; k < 8; k++) b[k] = (unsigned char) (h >> (56 - 8 * k));
        b[8] = known ? 0 : 1;
        buf_add(out, b, 9);
        if (known) continue;
        sent++;
        /* the length goes in front of the pixels and is known after them */
        at = out->len;
        buf_add(out, b, 4);
        tile_pack(out, p, npx);
        if (out->failed) return -1;
        len = out->len - at - 4;
        out->p[at] = (unsigned char) (len >> 24);
        out->p[at + 1] = (unsigned char) (len >> 16);
        out->p[at + 2] = (unsigned char) (len >> 8);
        out->p[at + 3] = (unsigned char) len;
    }
    return out->failed ? -1 : (int) sent;
}
