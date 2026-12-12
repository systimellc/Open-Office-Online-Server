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
 * fuzz_wframe.c - the readers of binary input: worker frames, the command
 * allowlist, the values of commands, pasted text, the pixels of a tile,
 * font headers and the alias list
 *
 * The service reads what the edit worker writes into its pipe, and the
 * worker is the process that has been through an untrusted document: its
 * frames are input like any other. The readers of wframe.h take a frame
 * apart; a length in the frame must never move the cursor past the end.
 *
 * The first byte of the input says how many reads follow, the bytes after
 * it which ones, the rest is the frame. The target keeps a cursor of its
 * own beside the reader's and states after every read what the reader has
 * to return - the bytes at the cursor, or nothing once any read has gone
 * past the end, and nothing ever after.
 */
#include "fuzz.h"
#include "wframe.h"

/* the next n bytes of a frame as a pointer (NULL if the frame is short);
 * the product takes them as a view (wf_get_bytes) */
static const unsigned char *twf_bytes(wfrd *r, size_t n)
{
    struct dsc64$descriptor v;
    return wf_get_bytes(r, n, &v) ? (const unsigned char *) v.dsc64$pq_pointer : NULL;
}
#include "tile.h"
#include "json.h"
#include "buf.h"
#include "font.h"
#include "app.h"

#define FZ_TILE_MAX 1024u       /* pixels of the largest tile made from an input */

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | p[3];
}

static void check_reader(const uint8_t *ops, size_t nops, const uint8_t *frame, size_t n)
{
    wfrd r;
    size_t used = 0, i;
    int ok = 1;                              /* no read has failed so far */
    wf_read_init(&r, T64(frame, n));
    for (i = 0; i < nops; i++) {
        size_t left = n - used;
        switch (ops[i] % 6) {
        case 0: {
            unsigned v = wf_get_u8(&r);
            if (ok && left >= 1) { FZ_REQUIRE(v == frame[used], "wf_get_u8 returns the byte at the cursor"); used += 1; }
            else { ok = 0; FZ_REQUIRE(v == 0, "a read past the end returns 0"); }
            break;
        }
        case 1: {
            uint32_t v = wf_get_u32(&r);
            if (ok && left >= 4) { FZ_REQUIRE(v == be32(frame + used), "wf_get_u32 is big-endian"); used += 4; }
            else { ok = 0; FZ_REQUIRE(v == 0, "a read past the end returns 0"); }
            break;
        }
        case 2: {
            int32_t v = wf_get_i32(&r);
            if (ok && left >= 4) { FZ_REQUIRE((uint32_t) v == be32(frame + used), "wf_get_i32 is big-endian"); used += 4; }
            else { ok = 0; FZ_REQUIRE(v == 0, "a read past the end returns 0"); }
            break;
        }
        case 3: {
            struct dsc$descriptor d;
            int got = wf_get_str(&r, &d);
            uint32_t len = ok && left >= 4 ? be32(frame + used) : 0;
            /* a string is its length and that many bytes, all inside the
             * frame - and no longer than a descriptor can say */
            if (ok && left >= 4 && len <= left - 4 && len <= DSC_MAX) {
                FZ_REQUIRE(got == 1 && d.dsc$w_length == len &&
                           (len == 0 || (const uint8_t *) d.dsc$a_pointer == frame + used + 4),
                           "wf_get_str returns a view of the string in the frame");
                used += 4 + len;
            } else {
                ok = 0;
                FZ_REQUIRE(got == 0 && d.dsc$w_length == 0, "a string that does not fit is refused, and empty");
            }
            break;
        }
        case 4: {
            size_t len = ops[i] / 6;         /* 0 .. 42 */
            struct dsc64$descriptor v;
            int got = wf_get_bytes(&r, len, &v);
            if (ok && len <= left) {
                /* a view of exactly len bytes at the cursor; one of no bytes
                 * has no address to compare */
                FZ_REQUIRE(got && v.dsc64$q_length == len &&
                           (len == 0 || (const unsigned char *) v.dsc64$pq_pointer == frame + used),
                           "wf_get_bytes returns the bytes at the cursor");
                used += len;
            } else {
                ok = 0;
                FZ_REQUIRE(!got && v.dsc64$q_length == 0, "bytes past the end are refused, and the view is empty");
            }
            break;
        }
        default: {
            /* a length that only fits if the addition wraps */
            const unsigned char *p = twf_bytes(&r, (size_t) -1 - (size_t) (ops[i] / 6));
            ok = 0;
            FZ_REQUIRE(p == NULL, "an absurd length is refused");
            break;
        }
        }
        FZ_REQUIRE(wf_ok(&r) == ok, "wf_ok is false from the first failed read on, and only then");
    }
    FZ_REQUIRE(wf_done(&r) == (ok && used == n), "wf_done: every read in range and the frame used up");
}

/* written and read back: the two halves of the codec agree */
static void check_writer(unsigned int zone, const uint8_t *data, size_t size)
{
    buf b;
    wfrd r;
    struct dsc$descriptor s = fz_view(data, size > 200 ? 200 : size), got;
    uint32_t word = size >= 4 ? be32(data) : 0x80000001u;
    const unsigned char *raw;
    buf_init(&b, zone, 1024);
    wf_u8(&b, (unsigned) (size & 255));
    wf_u32(&b, word);
    wf_i32(&b, (int32_t) ~word);
    wf_str(&b, &s);
    wf_bytes(&b, T64(data, size > 64 ? 64 : size));
    FZ_REQUIRE(!b.failed, "five small fields fit a buffer of 1024 bytes");
    wf_read_init(&r, &b.d);
    FZ_REQUIRE(wf_get_u8(&r) == (size & 255) && wf_get_u32(&r) == word && wf_get_i32(&r) == (int32_t) ~word,
               "numbers come back as written");
    FZ_REQUIRE(wf_get_str(&r, &got) && fz_same(&got, &s), "a string comes back as written");
    raw = twf_bytes(&r, size > 64 ? 64 : size);
    FZ_REQUIRE((size == 0 || raw != NULL) && (size == 0 || memcmp(raw, data, size > 64 ? 64 : size) == 0) && wf_done(&r),
               "bytes come back as written, and nothing is left over");
    buf_free(&b);
}

static void check_font(const uint8_t *data, size_t size)
{
    static const struct { const char *tag; int kind; } known[] = {
        { "\x00\x01\x00\x00", FONT_TTF }, { "OTTO", FONT_OTF }, { "ttcf", FONT_TTC },
        { "true", FONT_LEGACY }, { "typ1", FONT_LEGACY },
    };
    struct dsc$descriptor list = fz_view(data, size), from, to;
    int want = FONT_NONE, pos = 0, rounds = 0;
    unsigned i;
    for (i = 0; i < sizeof known / sizeof known[0]; i++)
        if (size >= 4 && memcmp(data, known[i].tag, 4) == 0) want = known[i].kind;
    FZ_REQUIRE(font_sfnt_kind(T32(data, size)) == want, "font_sfnt_kind goes by the first four bytes, and by nothing shorter");

    /* "name=substitute;name=substitute": every pair it reports lies in the
     * list, and the walk ends */
    while (font_alias_next(&list, &pos, &from, &to)) {
        const char *b = list.dsc$a_pointer, *e = b + list.dsc$w_length;
        FZ_REQUIRE(++rounds <= (int) list.dsc$w_length, "font_alias_next comes to an end");
        FZ_REQUIRE(pos > 0 && pos <= (int) list.dsc$w_length, "the position stays inside the list");
        FZ_REQUIRE(from.dsc$w_length > 0 && to.dsc$w_length > 0, "both sides of a pair are named");
        FZ_REQUIRE(from.dsc$a_pointer >= b && from.dsc$a_pointer + from.dsc$w_length <= e &&
                   to.dsc$a_pointer >= b && to.dsc$a_pointer + to.dsc$w_length <= e, "both are parts of the list");
        FZ_REQUIRE(!fz_has_byte(&from, ';', ';') && !fz_has_byte(&to, ';', ';') && !fz_has_byte(&from, '=', '='),
                   "a name ends at '=', a pair at ';'");
        FZ_REQUIRE(from.dsc$a_pointer[0] != ' ' && from.dsc$a_pointer[from.dsc$w_length - 1] != ' ' &&
                   to.dsc$a_pointer[0] != ' ' && to.dsc$a_pointer[to.dsc$w_length - 1] != ' ',
                   "blanks around a name are not part of it");
    }
}

static int any_member(void *ctx, const struct dsc$descriptor *key, const json_val *v)
{
    (void) ctx; (void) key; (void) v;
    return 1;
}

/* A command with a value (wframe.h): the first byte says which, the rest
 * is the value. What the worker would send to LibreOffice is built from
 * exactly the values that pass the check, and is then a command of the
 * product's own wording and arguments that are a JSON document, both
 * ending in the NUL LibreOffice reads up to - whatever the value was. */
static void check_value(const uint8_t *data, size_t size)
{
    static const char *const command[] = { NULL, ".uno:CharFontName", ".uno:FontHeight", ".uno:Color", ".uno:CharBackColor",
                                           ".uno:StyleApply", ".uno:BackgroundColor", ".uno:EnterString", ".uno:GoToCell",
                                           ".uno:JumpToTable", ".uno:Insert", ".uno:RenameTable", ".uno:Remove" };
    /* the high bit says which kind of document, the low four bits which value */
    unsigned what = size ? data[0] % 16 : 0, kind = size && (data[0] & 0x80) ? WF_KIND_SHEET : WF_KIND_TEXT;
    struct dsc$descriptor v = fz_view(size ? data + 1 : data, size ? size - 1 : 0);
    $DESCRIPTOR_D(cmd);
    $DESCRIPTOR_D(args);
    int ok = wf_arg_ok(kind, what, &v), built = wf_arg_command(kind, what, &v, &cmd, &args);
    size_t i;
    FZ_REQUIRE(ok == built, "a command is built for the values that pass the check, and for no other");
    if (!built) {
        FZ_REQUIRE(cmd.dsc$w_length == 0 && args.dsc$w_length == 0, "nothing is left of a command that was not built");
        return;
    }
    FZ_REQUIRE(what >= 1 && what <= 12 && v.dsc$w_length >= 1 &&
               v.dsc$w_length <= (what == WF_ARG_CELL ? WF_CELL_MAX : what == WF_ARG_SHEET || what == WF_ARG_SHEET_NEW ||
                                  what == WF_ARG_SHEET_DEL ? 4 + WF_SHEET_NAME_MAX : 124),
               "twelve things have a value, of 1 to 124 bytes - a cell's content up to 8 KB, a sheet with its place");
    FZ_REQUIRE(kind == WF_KIND_SHEET ? what != WF_ARG_HIGHLIGHT && what != WF_ARG_STYLE : what <= WF_ARG_STYLE,
               "a text takes a text's values, a spreadsheet a spreadsheet's");
    if (what == WF_ARG_SHEET_NAME)
        for (i = 0; i < v.dsc$w_length; i++)
            FZ_REQUIRE(!memchr("[]:*?/\\", v.dsc$a_pointer[i], 7), "a sheet's new name has none of the characters Excel refuses");
    if (what == WF_ARG_GOTO)
        for (i = 0; i < v.dsc$w_length; i++)
            FZ_REQUIRE((v.dsc$a_pointer[i] >= 'A' && v.dsc$a_pointer[i] <= 'Z') || (v.dsc$a_pointer[i] >= 'a' && v.dsc$a_pointer[i] <= 'z') ||
                       (v.dsc$a_pointer[i] >= '0' && v.dsc$a_pointer[i] <= '9') || v.dsc$a_pointer[i] == ':',
                       "where to go is letters, digits and a colon");
    for (i = 0; i < v.dsc$w_length; i++)
        FZ_REQUIRE((unsigned char) v.dsc$a_pointer[i] >= 0x20 && v.dsc$a_pointer[i] != 0x7F, "no control character in a value");
    FZ_REQUIRE(fz_utf8_ok((const unsigned char *) v.dsc$a_pointer, v.dsc$w_length), "a value is well-formed UTF-8");
    FZ_REQUIRE(cmd.dsc$w_length == strlen(command[what]) + 1 && memcmp(cmd.dsc$a_pointer, command[what], cmd.dsc$w_length) == 0,
               "the command is the one of the table, with its NUL");
    FZ_REQUIRE(args.dsc$w_length >= 2 && args.dsc$a_pointer[args.dsc$w_length - 1] == 0 &&
               memchr(args.dsc$a_pointer, 0, args.dsc$w_length) == args.dsc$a_pointer + args.dsc$w_length - 1,
               "the arguments end in a NUL and have no other");
    FZ_REQUIRE(json_members(T64((const unsigned char *) args.dsc$a_pointer, args.dsc$w_length - 1u), any_member, NULL),
               "the arguments are a JSON document");
    str$free1_dx(&cmd);
    str$free1_dx(&args);
}

/* the unpacking of tile.h, written a second time (as the page has it) */
static size_t unpack(const unsigned char *in, size_t n, unsigned char *out, size_t room)
{
    size_t at = 0, o = 0, k, i;
    while (at < n) {
        unsigned c = in[at++];
        if (c < 0x40) {
            k = c + 1;
            if (at + 4 > n || o + k > room) return (size_t) -1;
            for (i = 0; i < k; i++) memcpy(out + 4 * (o + i), in + at, 4);
            at += 4;
        } else if (c < 0x80) {
            k = c - 0x3F;
            if (o + k > room) return (size_t) -1;
            mem_fill(out + 4 * o, 0xFF, 4 * k);
        } else if (c < 0xC0) {
            k = c - 0x7F;
            if (at + 4 * k > n || o + k > room) return (size_t) -1;
            memcpy(out + 4 * o, in + at, 4 * k);
            at += 4 * k;
        } else {
            k = c - 0xBF;
            if (at + k > n || o + k > room) return (size_t) -1;
            for (i = 0; i < k; i++) {
                mem_fill(out + 4 * (o + i), in[at + i], 3);
                out[4 * (o + i) + 3] = 255;
            }
            at += k;
        }
        o += k;
    }
    return o;
}

/* The input as the pixels of a tile: packed and unpacked they are what
 * they were, in no more room than promised; and the answer for the tile
 * has every band once - with its pixels for an asker that has none, and
 * with none for one that has them all. */
static void check_tile(unsigned int zone, const uint8_t *data, size_t size)
{
    static unsigned char back[FZ_TILE_MAX * 4];
    size_t npx = size / 4 > FZ_TILE_MAX ? FZ_TILE_MAX : size / 4, at, got;
    unsigned cw = size ? 1 + data[0] % 13 : 1, ch = (unsigned) (npx / cw), n, i;
    uint64_t has[TILE_BANDS_MAX];
    buf b, again;
    buf_init(&b, zone, 0);
    FZ_REQUIRE(tile_pack(&b, T64(data, (size_t) (npx) * 4)) && D64N(b.d) <= npx * 4 + npx / 64 + 1, "packed pixels are at most a byte in 256 longer");
    got = unpack(D64P(b.d), D64N(b.d), back, npx);
    FZ_REQUIRE(got == npx && (npx == 0 || memcmp(back, data, npx * 4) == 0), "packed pixels unpack to what they were");
    buf_free(&b);
    if (ch == 0 || ch > 1024) return;
    buf_init(&b, zone, 0);
    n = (ch + TILE_BAND_ROWS - 1) / TILE_BAND_ROWS;
    FZ_REQUIRE(tile_bands(&b, T64(data, (size_t) (cw) * (ch) * 4), cw, ch, NULL, 0) == (int) n && D64N(b.d) >= 1 && D64P(b.d)[0] == n, "every band of a tile is answered");
    for (at = 1, i = 0; i < n; i++) {
        size_t rows = ch - i * TILE_BAND_ROWS < TILE_BAND_ROWS ? ch - i * TILE_BAND_ROWS : TILE_BAND_ROWS, len;
        unsigned k;
        FZ_REQUIRE(at + 13 <= D64N(b.d) && D64P(b.d)[at + 8] == 1, "a band the asker does not have comes with its pixels");
        for (has[i] = 0, k = 0; k < 8; k++) has[i] = has[i] << 8 | D64P(b.d)[at + k];
        FZ_REQUIRE(has[i] == tile_hash(T64(data + (size_t) i * TILE_BAND_ROWS * cw * 4, rows * cw * 4)) && has[i] != 0,
                   "a band's number is the number of its pixels");
        len = (size_t) be32(D64P(b.d) + at + 9);
        at += 13;
        FZ_REQUIRE(at + len <= D64N(b.d) && unpack(D64P(b.d) + at, len, back, rows * cw) == rows * cw &&
                   memcmp(back, data + (size_t) i * TILE_BAND_ROWS * cw * 4, rows * cw * 4) == 0,
                   "the pixels of a band are the tile's");
        at += len;
    }
    FZ_REQUIRE(at == D64N(b.d), "the answer ends with its last band");
    buf_init(&again, zone, 0);
    FZ_REQUIRE(tile_bands(&again, T64(data, (size_t) (cw) * (ch) * 4), cw, ch, has, n) == 0 && D64N(again.d) == 1 + 9u * n,
               "an asker that has every band is sent the numbers and no pixels");
    buf_free(&again);
    buf_free(&b);
}

/* keys and clicks: said a second time, in the words of wframe.h */
static void check_input(const uint8_t *data, size_t size)
{
    uint64_t v[6] = { 0, 0, 0, 0, 0, 0 }, key;
    size_t i;
    int key_ok, mouse_ok, fkey;
    unsigned kind = size && (data[size - 1] & 2) ? WF_KIND_SHEET : WF_KIND_TEXT;
    for (i = 0; i < size && i < 48; i++) v[i / 8] = v[i / 8] << 8 | data[i];
    /* small numbers are the interesting ones: half of the runs keep them small */
    if (size && (data[size - 1] & 1))
        for (i = 0; i < 6; i++) v[i] &= i == 2 ? 0x3FFFu : i == 1 ? 0x1FFFFFu : 0x7u;
    key = v[2] & 0xFFF;
    fkey = key >= 768 && key <= 793;
    key_ok = v[0] <= 1 && v[1] <= 0x10FFFF && !(v[1] >= 0xD800 && v[1] <= 0xDFFF) &&
             (!fkey || (kind == WF_KIND_SHEET && v[2] == WF_KEY_F2)) &&
             (v[2] <= 0xFFF ||
              ((v[2] & ~(uint64_t) 0x3FFF) == 0 && key >= 1024 && key <= 1031 && v[1] == 0) ||
              ((key == 1280 || key == 1282) && v[2] == (key | WF_KEY_SHIFT) && v[1] == 0));
    FZ_REQUIRE(wf_key_ok(kind, v[0], v[1], v[2]) == key_ok,
               "a key: a character or a key code; Shift and Ctrl only with the keys that move the cursor, Shift with Return "
               "and Tab; of the function keys F2 in a spreadsheet");
    mouse_ok = v[0] <= 2 && v[1] <= WF_COORD_MAX && v[2] <= WF_COORD_MAX && v[3] >= 1 && v[3] <= 3 &&
               (v[4] == 1 || (v[0] == 2 && v[4] == 0)) && (v[5] == 0 || v[5] == 0x1000);
    FZ_REQUIRE(wf_mouse_ok(v[0], v[1], v[2], v[3], v[4], v[5]) == mouse_ok, "a click: the left button, up to three times, with Shift or nothing");
    if (!wf_key_edits(kind, v[1], v[2]))
        FZ_REQUIRE(v[1] == 0 && ((key >= 1024 && key <= 1031) || key == 1281 ||
                                 (kind == WF_KIND_SHEET && (v[2] == WF_KEY_F2 || key == 1280 || key == 1282))),
                   "only a key without a character that moves the cursor, or Escape - in a spreadsheet also F2, Return and "
                   "Tab - is taken to change nothing");
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const char *const bothcmd[] = { ".uno:Bold", ".uno:Italic", ".uno:Underline", ".uno:Undo", ".uno:Redo",
        ".uno:Strikeout", ".uno:ResetAttributes", ".uno:SelectAll" };
    static const char *const textcmd[] = { ".uno:SuperScript", ".uno:SubScript", ".uno:LeftPara", ".uno:CenterPara",
        ".uno:RightPara", ".uno:JustifyPara", ".uno:DefaultBullet", ".uno:DefaultNumbering", ".uno:IncrementIndent",
        ".uno:DecrementIndent", ".uno:InsertPagebreak" };
    static const char *const sheetcmd[] = { ".uno:AlignLeft", ".uno:AlignHorizontalCenter", ".uno:AlignRight", ".uno:AlignTop",
        ".uno:AlignVCenter", ".uno:AlignBottom", ".uno:WrapText", ".uno:ToggleMergeCells", ".uno:NumberFormatStandard",
        ".uno:NumberFormatCurrency", ".uno:NumberFormatPercent", ".uno:NumberFormatDate", ".uno:NumberFormatIncDecimals",
        ".uno:NumberFormatDecDecimals", ".uno:InsertRowsBefore", ".uno:InsertColumnsBefore", ".uno:DeleteRows",
        ".uno:DeleteColumns", ".uno:AutoSum", ".uno:SortAscending", ".uno:SortDescending", ".uno:SelectColumn",
        ".uno:SelectRow" };
    /* from 0.53.0 presentations are edited (wframe.c, wf_uno_allowed): the
     * text's formatting where Impress has the same command, Impress's own
     * for clearing it and for a step larger or smaller, and new, copied
     * and deleted slides - twenty-one, written out here as a second list
     * (up to now this target held presentations to none, and failed on
     * the first of them the search found: .uno:Strikeout) */
    static const char *const slidecmd[] = { ".uno:Bold", ".uno:Italic", ".uno:Underline", ".uno:Undo", ".uno:Redo",
        ".uno:Strikeout", ".uno:SelectAll", ".uno:SuperScript", ".uno:SubScript", ".uno:LeftPara",
        ".uno:CenterPara", ".uno:RightPara", ".uno:JustifyPara", ".uno:DefaultBullet", ".uno:DefaultNumbering",
        ".uno:SetDefault", ".uno:Grow", ".uno:Shrink", ".uno:InsertPage", ".uno:DuplicatePage",
        ".uno:DeletePage" };
    static unsigned int zone;
    struct dsc$descriptor in = fz_view(data, size);
    unsigned i;
    int in_both = 0, in_text = 0, in_sheet = 0, in_slides = 0;
    fz_setup();
    if (!zone) {
        struct dsc$descriptor name = tv("FUZZ");
        zone = app_new_zone(&name);
    }
    {
        FZ_BEGIN();
        $DESCRIPTOR_D(text);
        if (size >= 1 && size >= 1 + (size_t) (data[0] & 31)) {
            size_t nops = data[0] & 31;
            check_reader(data + 1, nops, data + 1 + nops, size - 1 - nops);
        }
        check_writer(zone, data, size);
        check_font(data, size);
        check_value(data, size);
        check_tile(zone, data, size);
        check_input(data, size);
        /* the commands an editor may send: these, exactly - eight in both
         * kinds of document, eleven more in a text, twenty-three in a
         * spreadsheet */
        for (i = 0; i < sizeof bothcmd / sizeof bothcmd[0]; i++) in_both |= size == strlen(bothcmd[i]) && memcmp(data, bothcmd[i], size) == 0;
        for (i = 0; i < sizeof textcmd / sizeof textcmd[0]; i++) in_text |= size == strlen(textcmd[i]) && memcmp(data, textcmd[i], size) == 0;
        for (i = 0; i < sizeof sheetcmd / sizeof sheetcmd[0]; i++) in_sheet |= size == strlen(sheetcmd[i]) && memcmp(data, sheetcmd[i], size) == 0;
        for (i = 0; i < sizeof slidecmd / sizeof slidecmd[0]; i++) in_slides |= size == strlen(slidecmd[i]) && memcmp(data, slidecmd[i], size) == 0;
        FZ_REQUIRE(wf_uno_allowed(WF_KIND_TEXT, &in) == (in_both | in_text) && wf_uno_allowed(WF_KIND_SHEET, &in) == (in_both | in_sheet) &&
                   wf_uno_allowed(WF_KIND_SLIDES, &in) == in_slides && !wf_uno_allowed(WF_KIND_OTHER, &in),
                   "wf_uno_allowed allows a kind's listed commands and nothing else");
        FZ_REQUIRE(!(in_both | in_text | in_sheet) ||
                   wf_uno_edits(&in) == !((size == 14 && memcmp(data, ".uno:SelectAll", 14) == 0) ||
                                          (size == 17 && memcmp(data, ".uno:SelectColumn", 17) == 0) ||
                                          (size == 14 && memcmp(data, ".uno:SelectRow", 14) == 0)),
                   "every allowed command but selecting all, a column or a row can change a document");
        /* text pasted as cells: a table that begins and ends as one, of
         * which nothing came from the text but what is not markup */
        if (size <= WF_PASTE_MAX && wf_paste_is_table(&in)) {
            buf t;
            static const char head[] = "<html><head><meta http-equiv=\"content-type\" content=\"text/html; charset=utf-8\"></head>"
                                       "<body><table><tr><td>";
            static const char tail[] = "</td></tr></table></body></html>";
            size_t k;
            buf_init(&t, zone, 0);
            FZ_REQUIRE(wf_paste_table(&t, &in) && D64N(t.d) >= sizeof head - 1 + sizeof tail - 1 &&
                       memcmp(D64P(t.d), head, sizeof head - 1) == 0 && memcmp(D64P(t.d) + D64N(t.d) - (sizeof tail - 1), tail, sizeof tail - 1) == 0,
                       "a pasted table begins and ends as the worker's");
            for (k = sizeof head - 1; k + sizeof tail - 1 < D64N(t.d); k++)
                FZ_REQUIRE(D64P(t.d)[k] != '"', "no quotation mark of the text is left as one");
            buf_free(&t);
        }
        /* pasted text: lines and tabs of well-formed UTF-8, no more than fits */
        {
            int plain = size >= 1 && size <= WF_PASTE_MAX && fz_utf8_ok(data, size);
            size_t k;
            for (k = 0; plain && k < size; k++)
                if ((data[k] < 0x20 && data[k] != '\t' && data[k] != '\n') || data[k] == 0x7F) plain = 0;
            FZ_REQUIRE(size > DSC_MAX || wf_paste_ok(&in) == plain, "wf_paste_ok: text, with no control character but tab and line feed");
        }
        /* the page rectangles of a text (wf_page_next): every one that is
         * taken has width and height and stays within WF_COORD_MAX, the
         * cursor only moves on, and the list ends */
        {
            size_t at = 0, was, n = 0;
            uint32_t rc[4];
            for (;;) {
                was = at;
                if (!wf_page_next(T64((const char *) data, size), &at, rc)) break;
                FZ_REQUIRE(at > was && at <= size && rc[2] && rc[3] && rc[0] <= WF_COORD_MAX && rc[1] <= WF_COORD_MAX &&
                           rc[2] <= WF_COORD_MAX && rc[3] <= WF_COORD_MAX,
                           "a page rectangle is one, within bounds, and the cursor moves on");
                FZ_REQUIRE(++n <= size / 8u + 1u, "no more rectangles than the text has room for");
            }
            FZ_REQUIRE(at == size, "the list of pages ends at the end of the text");
        }
        /* what a worker's end is called in a log line */
        wx_text(&text, size >= 4 ? be32(data) : (unsigned long) size, size >= 5 ? data[4] & 63 : 0);
        FZ_REQUIRE(text.dsc$w_length > 0, "wx_text has words for every exit code and signal");
        str$free1_dx(&text);
        FZ_END();
    }
    return 0;
}
