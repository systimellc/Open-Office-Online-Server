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
 * mockworker.c - a stand-in for lokworker's edit mode (test build only).
 *
 * It speaks the exact wframe protocol over stdin/stdout but without
 * LibreOffice, so the service's edit session, the worker pipe plumbing and
 * the browser path can be tested deterministically: tiles come back as a
 * flat colour - with one row of another for what was typed -, input is
 * acked and written down (WOPI_MOCK_INPUTLOG), the state of the view is
 * a fixed function of that input, and SAVE writes a fixed marker to the
 * given path so the end-to-end test can confirm that PutFile delivered
 * exactly those bytes to the host. Plain C with the C library - this is
 * not part of the product and not subject to the no-libc rule - except
 * for filling memory: that is VMSRT's vrt$$fill (movc.c, linked in), never
 * memset.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>

#include "vrt_int.h"      /* vrt$$fill: VMSRT's fill, not the C library's memset */

#define SAVED_MARKER "SAVED-BY-MOCKWORKER"

static int rd(void *p, size_t n)
{
    char *c = p;
    while (n) { ssize_t k = read(0, c, n); if (k <= 0) return 0; c += k; n -= (size_t) k; }
    return 1;
}
static int wr(const void *p, size_t n)
{
    const char *c = p;
    while (n) { ssize_t k = write(1, c, n); if (k <= 0) return 0; c += k; n -= (size_t) k; }
    return 1;
}
static uint32_t be32(const unsigned char *p) { return (uint32_t) p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void put32(unsigned char *p, uint32_t v) { p[0]=v>>24; p[1]=v>>16; p[2]=v>>8; p[3]=(unsigned char)v; }

/* one reply frame: u32 length (type + payload), type, payload */
static int frame(unsigned char type, const void *payload, size_t n)
{
    unsigned char len4[4];
    put32(len4, (uint32_t) (n + 1));
    return wr(len4, 4) && wr(&type, 1) && (n == 0 || wr(payload, n));
}

/* Failure modes for the crash-recovery tests, triggered by a key press whose
 * character is in Unicode's private use area (the service forwards any
 * character; no real text uses these, and the real worker would only type
 * an unprintable glyph):
 *   U+E001  crash: exit at once, without answering
 *   U+E002  hang: write the pid to $WOPI_MOCK_PIDFILE, then never answer
 *   U+E003  die later: answer this key and the poll after it, then exit
 *           (a crash while nobody is typing; noticed by /events)
 *   U+E004  link: the next save puts a symbolic link to $WOPI_MOCK_LINK
 *           where the saved document belongs, and reports success - a
 *           worker that has been taken over, trying to have the service
 *           upload a file only the service may read                    */
#define MOCK_CRASH     0xE001
#define MOCK_HANG      0xE002
#define MOCK_DIE_LATER 0xE003
#define MOCK_LINK      0xE004
#define MOCK_GROW      0xE005      /* the document becomes four times as long */
#define MOCK_REFUSE    0xE006      /* this key is answered with an error       */

/* The stand-in for what LibreOffice knows about a view (WF_SYNC): one
 * state for all views - the tests that look at it use one - made so that
 * a test can say what it must be. The cursor moves a fixed step with
 * every character typed; a key with Shift, or a move of the mouse with
 * the button down, selects a fixed rectangle, and anything else ends the
 * selection; commands set the states they are named after. */
#define DOC_W 12000u
static uint32_t m_doc_h = 15000;
static uint32_t m_seq = 1, m_typed, m_sel, m_bold, m_modified;
static char m_font[80] = "Mock Sans", m_size[16] = "11", m_style[104] = "Default Paragraph Style";
static char m_color[16] = "-1", m_back[16] = "-1";

static size_t put_state(unsigned char *p, unsigned idx, const char *value)
{
    size_t n = strlen(value);
    p[0] = (unsigned char) idx;
    put32(p + 1, (uint32_t) n);
    memcpy(p + 5, value, n);
    return 5 + n;
}

/* What the service passed on, in the order it arrived, for the tests of
 * the page's input: a line per event in $WOPI_MOCK_INPUTLOG -
 *   K <0 press|1 release> <character> <key code>
 *   M <type> <x> <y>
 *   U <command>                                                        */
static void input_log(const char *fmt, ...)
{
    const char *path = getenv("WOPI_MOCK_INPUTLOG");
    va_list ap;
    FILE *f;
    if (!path || !(f = fopen(path, "a"))) return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
}

static void mock_hang(void)
{
    const char *pf = getenv("WOPI_MOCK_PIDFILE");
    if (pf) {
        FILE *f = fopen(pf, "w");
        if (f) { fprintf(f, "%ld\n", (long) getpid()); fclose(f); }
    }
    for (;;) pause();          /* only SIGKILL from the service ends this */
}

int main(void)
{
    int dirty = 0;    /* an edit happened since the last poll */
    int die_after_poll = 0, link_next_save = 0;
    for (;;) {
        unsigned char len4[4], type, *pl = NULL;
        uint32_t len, paylen;
        if (!rd(len4, 4)) return 0;
        len = be32(len4);
        if (len < 1) return 0;
        if (!rd(&type, 1)) return 0;
        paylen = len - 1;
        if (paylen) { pl = malloc(paylen); if (!pl || !rd(pl, paylen)) return 0; }
        switch (type) {
        case 'L': {                                   /* load -> loaded w,h */
            unsigned char r[8];
            put32(r, DOC_W); put32(r + 4, m_doc_h);
            frame('l', r, 8);
            break;
        }
        case 'V': {                                   /* create view -> id  */
            static uint32_t nextview = 1;
            unsigned char r[4];
            put32(r, nextview++);
            frame('v', r, 4);
            break;
        }
        case 'C':                                     /* close view -> ack  */
            frame('a', NULL, 0);
            break;
        case 'T': {                                   /* tile -> flat RGBA  */
            /* payload: u32 view, u32 part, i32 x,y,w,h, u32 cw, u32 ch */
            uint32_t cw = paylen >= 32 ? be32(pl + 24) : 0, ch = paylen >= 32 ? be32(pl + 28) : 0;
            size_t px = (size_t) cw * ch * 4;
            unsigned char hdr[8], *buf;
            put32(hdr, cw); put32(hdr + 4, ch);
            buf = malloc(px ? px : 1);
            if (buf) vrt$$fill(buf, 0x80, px);
            /* What was typed shows: the row of pixels at the height of the
             * cursor, in the tile the cursor is in, has another value for
             * every character. A page that asks for its tiles again after a
             * key (they all "changed", as with LibreOffice) is then given
             * one band of one tile and "no change" for the rest - which is
             * what the tests of that look for. Nothing typed: flat. */
            if (buf && m_typed && paylen >= 32) {
                uint32_t x = be32(pl + 8), y = be32(pl + 12), tw = be32(pl + 16), th = be32(pl + 20);
                uint32_t xc = 1000 + 150 * (m_typed % 60), yc = 1000 + 400 * (m_typed / 60);
                if (tw && th && xc >= x && xc - x < tw && yc >= y && yc - y < th) {
                    uint32_t row = (uint32_t) ((uint64_t) (yc - y) * ch / th);
                    if (row < ch) vrt$$fill(buf + (size_t) row * cw * 4, 0x10 + (int) (m_typed & 0x3f), (size_t) cw * 4);
                }
            }
            { /* write header then pixels as one frame */
                unsigned char len4b[4], t = 't';
                put32(len4b, (uint32_t) (1 + 8 + px));
                wr(len4b, 4); wr(&t, 1); wr(hdr, 8); if (px) wr(buf, px);
            }
            free(buf);
            break;
        }
        case 'K':                                     /* key: maybe a trigger */
            /* payload: u32 view, u8 type, i32 char, i32 keycode */
            if (paylen >= 13 && type == 'K')
                input_log("K %u %u %u\n", (unsigned) pl[4], (unsigned) be32(pl + 5), (unsigned) be32(pl + 9));
            if (paylen >= 9 && type == 'K') {
                uint32_t cc = be32(pl + 5);
                if (cc == MOCK_CRASH) _exit(3);
                if (cc == MOCK_HANG) mock_hang();
                if (cc == MOCK_DIE_LATER) die_after_poll = 1;
                if (cc == MOCK_LINK) link_next_save = 1;
                if (cc == MOCK_GROW) { m_doc_h = 60000; dirty = 1; }
                /* a worker that refuses an event the service passed on -
                 * what a real one does for a view it no longer has */
                if (cc == MOCK_REFUSE) { frame('e', "refused", 7); break; }
            }
            if (paylen >= 13 && pl[4] == 0) {          /* pressed, not released */
                uint32_t cc = be32(pl + 5), kc = be32(pl + 9);
                if (cc && cc < 0xE000) m_typed++;
                m_sel = (kc & 0x1000u) != 0;
                m_modified = m_modified || cc != 0;
                m_seq++;
            }
            if (type == 'K' && dirty != 1) dirty = 2;  /* a key changes a small area */
            else dirty = 1;
            frame('a', NULL, 0);
            break;
        case 'M': case 'U':                           /* input -> ack: the whole page changed */
            if (type == 'M' && paylen >= 13)
            {
                /* the kind, the place - and the number of clicks and the
                 * modifier where they are not those of a plain click */
                char more[40] = "";
                if (paylen >= 25 && (be32(pl + 13) != 1 || be32(pl + 21) != 0))
                    snprintf(more, sizeof more, " x%u mod %u", (unsigned) be32(pl + 13), (unsigned) be32(pl + 21));
                input_log("M %u %u %u%s\n", (unsigned) pl[4], (unsigned) be32(pl + 5), (unsigned) be32(pl + 9), more);
            }
            if (type == 'M' && paylen >= 25) {
                /* a move with the button down selects; a click ends it */
                if (pl[4] == 2 && be32(pl + 17) == 1) m_sel = 1;
                else if (pl[4] == 0) m_sel = be32(pl + 21) == 0x1000u;
            }
            if (type == 'U' && paylen >= 8 && be32(pl + 4) <= paylen - 8) {
                input_log("U %.*s\n", (int) be32(pl + 4), (const char *) pl + 8);
                if (be32(pl + 4) == 9 && !memcmp(pl + 8, ".uno:Bold", 9)) m_bold = !m_bold;
                /* Strikeout is answered as a LibreOffice answers a command
                 * it did not carry out (wframe.h: WF_ACK, the byte 2 and its
                 * words) - what the Windows server's did with every command
                 * of the ribbon */
                if (be32(pl + 4) == 14 && !memcmp(pl + 8, ".uno:Strikeout", 14)) {
                    static const char said[] = "Failed to dispatch .uno:Strikeout";
                    unsigned char ack[1 + 4 + sizeof said - 1];
                    ack[0] = 2;
                    ack[1] = 0; ack[2] = 0; ack[3] = 0; ack[4] = (unsigned char) (sizeof said - 1);
                    memcpy(ack + 5, said, sizeof said - 1);
                    m_seq++;
                    dirty = 1;
                    frame('a', ack, sizeof ack);
                    break;
                }
                m_modified = 1;
            }
            m_seq++;
            dirty = 1;
            frame('a', NULL, 0);
            break;
        case 'A': {                                   /* a command with a value -> ack */
            /* payload: u32 view, u8 what, str value */
            if (paylen >= 9 && be32(pl + 5) <= paylen - 9) {
                uint32_t n = be32(pl + 5);
                char *into = pl[4] == 1 ? m_font : pl[4] == 2 ? m_size : pl[4] == 3 ? m_color :
                             pl[4] == 4 ? m_back : pl[4] == 5 ? m_style : NULL;
                size_t room = pl[4] == 1 ? sizeof m_font : pl[4] == 5 ? sizeof m_style : sizeof m_size;
                input_log("A %u %.*s\n", (unsigned) pl[4], (int) n, (const char *) pl + 9);
                if (into && n < room) { memcpy(into, pl + 9, n); into[n] = 0; }
            }
            m_modified = 1;
            m_seq++;
            dirty = 1;
            frame('a', NULL, 0);
            break;
        }
        case 'P':                                     /* paste -> ack */
            /* payload: u32 view, str text */
            if (paylen >= 8 && be32(pl + 4) <= paylen - 8)
                input_log("P %.*s\n", (int) be32(pl + 4), (const char *) pl + 8);
            m_typed += 3;
            m_modified = 1;
            m_seq++;
            dirty = 1;
            frame('a', NULL, 0);
            break;
        case 'X': {                                   /* the selected text */
            static const char text[] = "mock selection";
            unsigned char r[4 + sizeof text];
            uint32_t n = m_sel ? (uint32_t) (sizeof text - 1) : 0;
            put32(r, n);
            memcpy(r + 4, text, n);
            frame('x', r, 4 + n);
            break;
        }
        case 'N': {                                   /* fonts and styles */
            static const char fonts[] = "Mock Sans\nMock Serif\nMock \"Quoted\" <b>\n";
            static const char styles[] = "Default Paragraph Style\nHeading 1\nHeading 2\n";
            unsigned char r[8 + sizeof fonts + sizeof styles];
            put32(r, (uint32_t) (sizeof fonts - 1));
            memcpy(r + 4, fonts, sizeof fonts - 1);
            put32(r + 4 + sizeof fonts - 1, (uint32_t) (sizeof styles - 1));
            memcpy(r + 8 + sizeof fonts - 1, styles, sizeof styles - 1);
            frame('n', r, 8 + sizeof fonts - 1 + sizeof styles - 1);
            break;
        }
        case 'Y': {                                   /* sync: areas, size, the view's state */
            /* payload: u32 view, u32 wait, u32 seq the caller has */
            unsigned char r[1024];
            size_t o = 0;
            uint32_t have = paylen >= 12 ? be32(pl + 8) : 0;
            char page[40];
            if (dirty) {
                put32(r, 1);                           /* as for 'I': a line after keys only */
                put32(r + 4, 0); put32(r + 8, 0);
                put32(r + 12, dirty == 2 ? 3000 : DOC_W); put32(r + 16, dirty == 2 ? 600 : m_doc_h);
                o = 20;
                dirty = 0;
            } else {
                put32(r, 0);
                o = 4;
            }
            put32(r + o, DOC_W); put32(r + o + 4, m_doc_h); put32(r + o + 8, m_seq);
            o += 12;
            r[o++] = m_seq != have;
            if (m_seq != have) {
                r[o++] = 1;                            /* the cursor: shown, and where */
                put32(r + o, 1000 + 150 * (m_typed % 60)); put32(r + o + 4, 1000 + 400 * (m_typed / 60));
                put32(r + o + 8, 0); put32(r + o + 12, 300);
                o += 16;
                put32(r + o, m_sel ? 1 : 0);
                o += 4;
                if (m_sel) {
                    put32(r + o, 1000); put32(r + o + 4, 1000); put32(r + o + 8, 600); put32(r + o + 12, 300);
                    o += 16;
                }
                put32(r + o, 10);
                o += 4;
                snprintf(page, sizeof page, "Page 1 of %u", (unsigned) (m_doc_h / 15000));
                o += put_state(r + o, 0, m_bold ? "true" : "false");
                o += put_state(r + o, 6, m_font);
                o += put_state(r + o, 7, m_size);
                o += put_state(r + o, 8, m_color);
                o += put_state(r + o, 9, m_back);
                o += put_state(r + o, 16, m_style);
                o += put_state(r + o, 17, m_modified ? "enabled" : "disabled");
                o += put_state(r + o, 20, m_sel ? "enabled" : "disabled");
                o += put_state(r + o, 21, page);
                o += put_state(r + o, 23, m_modified ? "true" : "false");
            }
            frame('y', r, o);
            if (die_after_poll) _exit(0);
            break;
        }
        case 'S': {                                   /* save -> write marker */
            /* payload: u32 plen, path, u32 flen, fmt */
            int ok = 0;
            if (paylen >= 4) {
                uint32_t plen = be32(pl);
                if (4 + plen <= paylen) {
                    char *path = malloc(plen + 1);
                    if (path) {
                        memcpy(path, pl + 4, plen);
                        path[plen] = 0;
                        if (link_next_save && getenv("WOPI_MOCK_LINK")) {
                            link_next_save = 0;
                            unlink(path);
                            ok = symlink(getenv("WOPI_MOCK_LINK"), path) == 0;
                        } else {
                            FILE *f;
                            unlink(path);                  /* a link left by the mode above */
                            f = fopen(path, "wb");
                            if (f) { ok = fwrite(SAVED_MARKER, 1, strlen(SAVED_MARKER), f) == strlen(SAVED_MARKER); fclose(f); }
                        }
                        free(path);
                    }
                }
            }
            { unsigned char b = (unsigned char) (ok ? 1 : 0); frame('s', &b, 1); }
            break;
        }
        case 'G': {                                   /* a text's pages -> rectangles */
            /* A page every 15000 twips of the document, as the state
             * "Page 1 of n" above counts them; WOPI_MOCK_BADPAGES: a count
             * one larger than the rectangles that follow, a frame the
             * service must refuse. */
            uint32_t n = m_doc_h / 15000, i, say = n + (getenv("WOPI_MOCK_BADPAGES") ? 1u : 0u);
            unsigned char *r = malloc(4 + (size_t) n * 16);
            if (!r) return 1;
            put32(r, say);
            for (i = 0; i < n; i++) {
                put32(r + 4 + i * 16, 284);
                put32(r + 8 + i * 16, 284 + i * 15000);
                put32(r + 12 + i * 16, 12240);
                put32(r + 16 + i * 16, 14500);
            }
            frame('g', r, 4 + (size_t) n * 16);
            free(r);
            break;
        }
        case 'O':                                     /* a warm worker's document */
            /* The frame that names the document of a warm worker
             * (wframe.h, WF_OPEN), started as "warm -": no answer, as
             * lokworker gives none - the mock has no document to load, so
             * the path is not looked at; what lokworker checks in it,
             * e2e.py's warm_checks tests against lokworker itself. */
            break;
        case 'Q':
            free(pl);
            return 0;
        default:
            frame('e', "unknown", 7);
            break;
        }
        free(pl);
    }
}
