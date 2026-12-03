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
 * wframe.c - the editing RPC payload codec (see wframe.h)
 *
 * Integers are big-endian so a dump reads left to right and the format
 * does not depend on the machine. The writer appends into a buf (which is
 * sticky: once one append fails they all do, so only the final buf->failed
 * need be checked). The reader never trusts a length: wf_get_bytes and
 * wf_get_str check the remaining count and set bad on a short read, after
 * which every further read returns zero - a corrupt frame yields an empty
 * result, not an out-of-range access.
 */
#include "wframe.h"
#include "text.h"

void wx_text(struct dsc$descriptor *out, unsigned long code, int sig)
{
    static const $DESCRIPTOR(k_head, "worker exit code ");
    static const $DESCRIPTOR(k_sig, "worker ended by signal ");
    static const $DESCRIPTOR(k_hex, "0x");
    static const $DESCRIPTOR(k_sep, ": ");
    static const $DESCRIPTOR(m_args, "it could not use its arguments");
    static const $DESCRIPTOR(m_load, "LibreOffice could not be loaded from LibreOfficeProgramDir");
    static const $DESCRIPTOR(m_hook, "the library found there has no LibreOfficeKit entry point "
                                     "(libreofficekit_hook_2)");
    static const $DESCRIPTOR(m_init, "LibreOffice did not start (LibreOfficeKit initialisation failed)");
    static const $DESCRIPTOR(m_doc, "LibreOffice could not load the document");
    static const $DESCRIPTOR(m_export, "LibreOffice could not write the result");
    static const $DESCRIPTOR(m_old, "this LibreOffice is too old - LibreOfficeKit lacks a function the worker uses");
    static const $DESCRIPTOR(m_exec, "the worker program could not be started");
    static const $DESCRIPTOR(m_one, "ended without a reason of its own (stopped by the service, or by "
                                    "LibreOffice calling exit)");
    static const $DESCRIPTOR(m_abort, "LibreOffice gave up (abort), often for lack of memory");
    static const $DESCRIPTOR(m_quota, "a limit of its job object was reached, usually CPU time "
                                      "(ConversionTimeoutSec)");
    static const $DESCRIPTOR(m_av, "it crashed (access violation)");
    static const $DESCRIPTOR(m_stack, "it crashed (stack overflow)");
    static const $DESCRIPTOR(m_heap, "it crashed (heap corruption detected)");
    static const $DESCRIPTOR(m_failfast, "it crashed (stack buffer overrun or fail-fast)");
    static const $DESCRIPTOR(m_cxx, "LibreOffice ended with an unhandled C++ exception");
    static const $DESCRIPTOR(m_dll, "a DLL it needs was not found");
    static const $DESCRIPTOR(m_entry, "a DLL lacks a function it needs (versions that do not belong together?)");
    static const $DESCRIPTOR(m_dllinit, "a DLL failed to initialise - often the process may not use the "
                                        "window station or desktop");
    static const $DESCRIPTOR(m_image, "a DLL or the program is not a 64-bit image");
    static const $DESCRIPTOR(m_denied, "access was denied while it started");
    static const $DESCRIPTOR(m_nomem, "out of memory (WorkerMemoryMB?)");
    static const struct { unsigned long code; const struct dsc$descriptor *text; } known[] = {
        { WX_ARGS, &m_args }, { WX_LOAD_LO, &m_load }, { WX_NO_HOOK, &m_hook }, { WX_INIT, &m_init },
        { WX_LOAD_DOC, &m_doc }, { WX_EXPORT, &m_export }, { WX_OLD_LO, &m_old },
        { 127, &m_exec },               /* test platform: exec failed      */
        { 1, &m_one }, { 3, &m_abort },
        { 1816, &m_quota },             /* ERROR_NOT_ENOUGH_QUOTA          */
        { 0xC0000005ul, &m_av }, { 0xC00000FDul, &m_stack }, { 0xC0000374ul, &m_heap },
        { 0xC0000409ul, &m_failfast }, { 0xE06D7363ul, &m_cxx },
        { 0xC0000135ul, &m_dll }, { 0xC0000139ul, &m_entry }, { 0xC0000142ul, &m_dllinit },
        { 0xC000007Bul, &m_image }, { 0xC0000022ul, &m_denied },
        { 0xC0000017ul, &m_nomem }, { 0xC000012Dul, &m_nomem }
    };
    unsigned i;
    /* text for a log line: STR$ statuses are not checked (see dsc.h) */
    if (sig) {
        str$copy_dx(out, &k_sig);
        dsc_append_u64(out, (uint64_t) sig);
        return;
    }
    str$copy_dx(out, &k_head);
    if (code >= 0x80000000ul) {
        unsigned char b[4];
        b[0] = (unsigned char) (code >> 24);
        b[1] = (unsigned char) (code >> 16);
        b[2] = (unsigned char) (code >> 8);
        b[3] = (unsigned char) code;
        str$append(out, &k_hex);
        dsc_append_hex(out, b, 4);
    } else {
        dsc_append_u64(out, code);
    }
    for (i = 0; i < sizeof known / sizeof known[0]; i++) {
        if (known[i].code == code) {
            str$concat(out, out, &k_sep, known[i].text, DSC_END);
            break;
        }
    }
}

int wf_u8(buf *b, unsigned v)
{
    unsigned char t = (unsigned char) v;
    return buf_add(b, &t, 1);
}

int wf_u32(buf *b, uint32_t v)
{
    unsigned char t[4];
    t[0] = (unsigned char) (v >> 24);
    t[1] = (unsigned char) (v >> 16);
    t[2] = (unsigned char) (v >> 8);
    t[3] = (unsigned char) v;
    return buf_add(b, t, 4);
}

int wf_i32(buf *b, int32_t v)
{
    /* two's complement on the wire, read back by the reader the same way */
    return wf_u32(b, (uint32_t) v);
}

int wf_bytes(buf *b, const void *p, size_t n)
{
    return buf_add(b, p, n);
}

int wf_str(buf *b, const struct dsc$descriptor *s)
{
    return wf_u32(b, (uint32_t) s->dsc$w_length) && buf_add(b, s->dsc$a_pointer, s->dsc$w_length);
}

void wf_read_init(wfrd *r, const void *payload, size_t n)
{
    r->p = (const unsigned char *) payload;
    r->n = n;
    r->pos = 0;
    r->bad = 0;
}

/* every getter funnels through this range check, so bad is set once and
 * stays set, and a spent cursor keeps returning zero */
static const unsigned char *take(wfrd *r, size_t len)
{
    const unsigned char *at;
    if (r->bad || len > r->n - r->pos) {
        r->bad = 1;
        return NULL;
    }
    at = r->p + r->pos;
    r->pos += len;
    return at;
}

unsigned wf_get_u8(wfrd *r)
{
    const unsigned char *p = take(r, 1);
    return p ? p[0] : 0;
}

uint32_t wf_get_u32(wfrd *r)
{
    const unsigned char *p = take(r, 4);
    if (!p) return 0;
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | (uint32_t) p[3];
}

int32_t wf_get_i32(wfrd *r)
{
    return (int32_t) wf_get_u32(r);
}

const unsigned char *wf_get_bytes(wfrd *r, size_t len)
{
    return take(r, len);
}

int wf_get_str(wfrd *r, struct dsc$descriptor *d)
{
    uint32_t len = wf_get_u32(r);
    const unsigned char *p = take(r, len);
    /* A string that is all there, but longer than a descriptor can say
     * (65,535 bytes), is a failed read like one that runs past the end:
     * dsc_view() would refuse it and leave d empty, and returning 1 with
     * an empty string where the frame held a long one is the kind of
     * answer a caller believes. */
    if (!p || !$VMS_STATUS_SUCCESS(dsc_view(d, p, len))) {
        r->bad = 1;
        dsc_view(d, NULL, 0);
        return 0;
    }
    return 1;
}

int wf_ok(const wfrd *r)
{
    return !r->bad;
}

int wf_done(const wfrd *r)
{
    return !r->bad && r->pos == r->n;
}

/* the formats of editing (wframe.h); filter names as LibreOffice's filter
 * configuration has them - .uno:SaveAs takes the name, not the extension.
 * kind: what LibreOffice has to find in a file of the format for it to be
 * edited (WF_KIND_*) */
#define FMT(ext, filter, kind, offered) \
    { { sizeof(ext) - 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (ext) }, \
      { sizeof(filter) - 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (filter) }, (kind), (offered) }
static const struct {
    struct dsc$descriptor ext, filter;
    int kind, offered;
} edit_formats[] = {
    FMT("docx", "MS Word 2007 XML", WF_KIND_TEXT, 1),
    FMT("docm", "MS Word 2007 XML VBA", WF_KIND_TEXT, 1),       /* the macros kept, unsigned (wframe.h) */
    FMT("odt", "writer8", WF_KIND_TEXT, 1),
    /* one sheet only (wframe.h, WF_LOADED); saved by the filters the
     * round trip of e2e.py goes through with LibreOffice 24.2 */
    FMT("xlsx", "Calc MS Excel 2007 XML", WF_KIND_SHEET, 1),
    FMT("ods", "calc8", WF_KIND_SHEET, 1),
    FMT("pptx", "Impress MS PowerPoint 2007 XML", WF_KIND_SLIDES, 0),
    FMT("odp", "impress8", WF_KIND_SLIDES, 0),
};

static int edit_format(const struct dsc$descriptor *ext)
{
    unsigned i;
    for (i = 0; i < sizeof edit_formats / sizeof edit_formats[0]; i++) {
        const struct dsc$descriptor *k = &edit_formats[i].ext;
        /* ASCII constants: the case-blind comparison is exact once the
         * lengths match (it would pad a shorter string) */
        if (ext->dsc$w_length == k->dsc$w_length && str$case_blind_compare(ext, k) == 0) return (int) i;
    }
    return -1;
}

const struct dsc$descriptor *wf_save_filter(const struct dsc$descriptor *ext)
{
    int i = edit_format(ext);
    return i < 0 ? NULL : &edit_formats[i].filter;
}

int wf_editable(const struct dsc$descriptor *ext)
{
    int i = edit_format(ext);
    return i >= 0 && edit_formats[i].offered;
}

int wf_ext_kind(const struct dsc$descriptor *ext)
{
    int i = edit_format(ext);
    return i >= 0 && edit_formats[i].offered ? edit_formats[i].kind : -1;
}

int wf_tile_ok(uint64_t x, uint64_t y, uint64_t tw, uint64_t th, uint64_t cw, uint64_t ch)
{
    if (cw == 0 || ch == 0 || cw > WF_TILE_MAX_PX || ch > WF_TILE_MAX_PX) return 0;
    if (x > WF_COORD_MAX || y > WF_COORD_MAX) return 0;
    /* Twips per pixel between 15/8 (800 %) and 1500 (1 %). The upper
     * bound comes first: the pixel sizes are at most 1024, so past it the
     * twips are below two million, no product leaves 32 bits, and the
     * area is small against WF_COORD_MAX. */
    if (tw > cw * 1500u || th > ch * 1500u) return 0;
    if (tw * 8u < cw * 15u || th * 8u < ch * 15u) return 0;
    return 1;
}

int wf_key_ok(unsigned kind, uint64_t type, uint64_t ch, uint64_t code)
{
    uint64_t key = code & 0x0FFFu;
    if (type > 1) return 0;
    if (ch > 0x10FFFFu || (ch >= 0xD800u && ch <= 0xDFFFu)) return 0;
    /* the function keys, F1 (768) to F26 (793): F2 in a spreadsheet only */
    if (key >= 768u && key <= 793u && !(kind == WF_KIND_SHEET && code == WF_KEY_F2)) return 0;
    if (code <= 0x0FFFu) return 1;
    /* with a modifier: the eight keys that move the cursor
     * (com.sun.star.awt.Key: DOWN 1024, UP, LEFT, RIGHT, HOME, END,
     * PAGEUP, PAGEDOWN 1031), with Shift and Ctrl and no other; Return
     * (1280) and Tab (1282) with Shift alone */
    if (code & ~(uint64_t) (0x0FFFu | WF_KEY_SHIFT | WF_KEY_CTRL)) return 0;
    if (ch != 0) return 0;
    if (key == 1280u || key == 1282u) return code == (key | WF_KEY_SHIFT);
    return key >= 1024u && key <= 1031u;
}

int wf_client_ok(uint64_t tpx, uint64_t ttw, uint64_t x, uint64_t y, uint64_t w, uint64_t h)
{
    /* the zoom of a tile of tpx pixels a side (wf_tile_ok), and an area
     * that begins and ends within the coordinates a document can have -
     * x + w is computed after both are known to be below 2^30 */
    if (!wf_tile_ok(0, 0, ttw, ttw, tpx, tpx)) return 0;
    if (x > WF_COORD_MAX || y > WF_COORD_MAX || w > WF_COORD_MAX || h > WF_COORD_MAX) return 0;
    /* a window of no width has no columns, and Page Down would not move */
    if (w == 0 || h == 0) return 0;
    return x + w <= WF_COORD_MAX && y + h <= WF_COORD_MAX;
}

int wf_mouse_ok(uint64_t type, uint64_t x, uint64_t y, uint64_t count, uint64_t buttons, uint64_t mod)
{
    if (type > 2 || (mod != 0 && mod != WF_KEY_SHIFT)) return 0;
    if (x > WF_COORD_MAX || y > WF_COORD_MAX) return 0;
    if (count < 1 || count > 3) return 0;
    /* 1 is the left button (com.sun.star.awt.MouseButton) */
    return buttons == 1 || (type == 2 && buttons == 0);
}

int wf_uno_allowed(unsigned kind, const struct dsc$descriptor *cmd)
{
    /* both kinds' */
    static const $DESCRIPTOR(u_bold, ".uno:Bold");
    static const $DESCRIPTOR(u_italic, ".uno:Italic");
    static const $DESCRIPTOR(u_underline, ".uno:Underline");
    static const $DESCRIPTOR(u_undo, ".uno:Undo");
    static const $DESCRIPTOR(u_redo, ".uno:Redo");
    static const $DESCRIPTOR(u_strike, ".uno:Strikeout");
    static const $DESCRIPTOR(u_reset, ".uno:ResetAttributes");
    static const $DESCRIPTOR(u_all, ".uno:SelectAll");
    static const struct dsc$descriptor *const both[] = { &u_bold, &u_italic, &u_underline, &u_undo, &u_redo,
        &u_strike, &u_reset, &u_all };
    /* a text's - the ribbon of 0.30: each was sent to LibreOffice 24.2 by
     * hand and watched - it changes the text or the selection and opens
     * no dialog, which nobody could answer in a worker */
    static const $DESCRIPTOR(u_super, ".uno:SuperScript");
    static const $DESCRIPTOR(u_sub, ".uno:SubScript");
    static const $DESCRIPTOR(u_left, ".uno:LeftPara");
    static const $DESCRIPTOR(u_center, ".uno:CenterPara");
    static const $DESCRIPTOR(u_right, ".uno:RightPara");
    static const $DESCRIPTOR(u_justify, ".uno:JustifyPara");
    static const $DESCRIPTOR(u_bullet, ".uno:DefaultBullet");
    static const $DESCRIPTOR(u_number, ".uno:DefaultNumbering");
    static const $DESCRIPTOR(u_indent, ".uno:IncrementIndent");
    static const $DESCRIPTOR(u_outdent, ".uno:DecrementIndent");
    static const $DESCRIPTOR(u_break, ".uno:InsertPagebreak");
    /* the two of the reading view that select (wf_read_uno_allowed): a
     * reading view's document is a text, and the worker checks its
     * commands against the text's list */
    static const $DESCRIPTOR(u_word, ".uno:SelectWord");
    static const $DESCRIPTOR(u_sentence, ".uno:SelectSentence");
    static const struct dsc$descriptor *const text[] = { &u_super, &u_sub, &u_left, &u_center, &u_right,
        &u_justify, &u_bullet, &u_number, &u_indent, &u_outdent, &u_break, &u_word, &u_sentence };
    /* A spreadsheet's, for the ribbon of 0.30.580 - each sent to
     * LibreOffice 24.2 by hand and watched as those above. Left out after
     * that: inserting and deleting cells (".uno:InsertCell",
     * ".uno:DeleteCell") and Backspace's "delete contents" (".uno:Delete")
     * open a dialog that asks what to do; ".uno:NumberFormatThousands"
     * did nothing. ".uno:ToggleMergeCells" opens one when a cell but the
     * first has content - LibreOffice closes it unanswered, and the
     * cells are not merged (the page says so). The others change the
     * cells, or what is selected, and ask nothing; a sort takes the
     * block of data around the cursor, as Excel does, with its first row
     * as headers where it looks like one. */
    static const $DESCRIPTOR(s_left, ".uno:AlignLeft");
    static const $DESCRIPTOR(s_center, ".uno:AlignHorizontalCenter");
    static const $DESCRIPTOR(s_right, ".uno:AlignRight");
    static const $DESCRIPTOR(s_top, ".uno:AlignTop");
    static const $DESCRIPTOR(s_middle, ".uno:AlignVCenter");
    static const $DESCRIPTOR(s_bottom, ".uno:AlignBottom");
    static const $DESCRIPTOR(s_wrap, ".uno:WrapText");
    static const $DESCRIPTOR(s_merge, ".uno:ToggleMergeCells");
    static const $DESCRIPTOR(s_general, ".uno:NumberFormatStandard");
    static const $DESCRIPTOR(s_currency, ".uno:NumberFormatCurrency");
    static const $DESCRIPTOR(s_percent, ".uno:NumberFormatPercent");
    static const $DESCRIPTOR(s_date, ".uno:NumberFormatDate");
    static const $DESCRIPTOR(s_more, ".uno:NumberFormatIncDecimals");
    static const $DESCRIPTOR(s_less, ".uno:NumberFormatDecDecimals");
    static const $DESCRIPTOR(s_rowsup, ".uno:InsertRowsBefore");
    static const $DESCRIPTOR(s_colsleft, ".uno:InsertColumnsBefore");
    static const $DESCRIPTOR(s_rowsdel, ".uno:DeleteRows");
    static const $DESCRIPTOR(s_colsdel, ".uno:DeleteColumns");
    static const $DESCRIPTOR(s_sum, ".uno:AutoSum");
    static const $DESCRIPTOR(s_asc, ".uno:SortAscending");
    static const $DESCRIPTOR(s_desc, ".uno:SortDescending");
    static const $DESCRIPTOR(s_col, ".uno:SelectColumn");
    static const $DESCRIPTOR(s_row, ".uno:SelectRow");
    static const struct dsc$descriptor *const sheet[] = { &s_left, &s_center, &s_right, &s_top, &s_middle,
        &s_bottom, &s_wrap, &s_merge, &s_general, &s_currency, &s_percent, &s_date, &s_more, &s_less, &s_rowsup,
        &s_colsleft, &s_rowsdel, &s_colsdel, &s_sum, &s_asc, &s_desc, &s_col, &s_row };
    size_t i;
    /* case-sensitive on purpose: dispatch URLs are, and an exact match
     * leaves no room for a "?arguments" suffix or another scheme */
    for (i = 0; i < sizeof both / sizeof both[0]; i++)
        if (str$compare_eql(cmd, both[i]) == 0) return kind == WF_KIND_TEXT || kind == WF_KIND_SHEET;
    if (kind == WF_KIND_TEXT)
        for (i = 0; i < sizeof text / sizeof text[0]; i++)
            if (str$compare_eql(cmd, text[i]) == 0) return 1;
    if (kind == WF_KIND_SHEET)
        for (i = 0; i < sizeof sheet / sizeof sheet[0]; i++)
            if (str$compare_eql(cmd, sheet[i]) == 0) return 1;
    return 0;
}

int wf_textsel_ok(uint64_t what, uint64_t x, uint64_t y)
{
    return what <= 2 && x <= WF_COORD_MAX && y <= WF_COORD_MAX;
}

int wf_read_key_ok(unsigned kind, uint64_t type, uint64_t ch, uint64_t code)
{
    uint64_t key = code & 0x0FFFu, mods = code & ~(uint64_t) 0x0FFFu;
    /* pressed or released, and no character */
    if (type > 1 || ch != 0) return 0;
    if (kind == WF_KIND_SHEET) {
        /* A workbook's (0.30.650): the cell cursor goes where the keys of
         * the cursor take it - alone, with Shift (selecting), with Ctrl
         * (to the end of the data; Ctrl+Page Up and Down: the sheet before
         * and after), with both - and Return and Tab move it on, alone or
         * with Shift, as they do where no cell is edited. None of them
         * begins the editing of a cell: F2, a character, Backspace and
         * Delete are not among them, and no click reaches LibreOffice. */
        if (key >= 1024u && key <= 1031u)
            return mods == 0 || mods == WF_KEY_SHIFT || mods == WF_KEY_CTRL || mods == (WF_KEY_SHIFT | WF_KEY_CTRL);
        return (key == 1280u || key == 1282u) && (mods == 0 || mods == WF_KEY_SHIFT);
    }
    /* a text's: one of DOWN 1024 .. PAGEDOWN 1031, and Shift - with or
     * without Ctrl, by words and to the ends */
    return key >= 1024u && key <= 1031u && (mods == WF_KEY_SHIFT || mods == (WF_KEY_SHIFT | WF_KEY_CTRL));
}

/* the commands that select and do nothing else: all, the word or the
 * sentence at the cursor (a text), the column or the row of the cell
 * cursor (a spreadsheet) */
static int selects(const struct dsc$descriptor *cmd, unsigned kind, int any)
{
    static const $DESCRIPTOR(u_all, ".uno:SelectAll");
    static const $DESCRIPTOR(u_word, ".uno:SelectWord");
    static const $DESCRIPTOR(u_sentence, ".uno:SelectSentence");
    static const $DESCRIPTOR(u_col, ".uno:SelectColumn");
    static const $DESCRIPTOR(u_row, ".uno:SelectRow");
    if (str$compare_eql(cmd, &u_all) == 0) return 1;
    if ((any || kind == WF_KIND_SHEET) && (str$compare_eql(cmd, &u_col) == 0 || str$compare_eql(cmd, &u_row) == 0))
        return 1;
    return (any || kind != WF_KIND_SHEET) &&
           (str$compare_eql(cmd, &u_word) == 0 || str$compare_eql(cmd, &u_sentence) == 0);
}

int wf_read_uno_allowed(unsigned kind, const struct dsc$descriptor *cmd)
{
    return selects(cmd, kind, 0);
}

int wf_read_arg_ok(unsigned kind, uint64_t what)
{
    /* a workbook's reader goes to a cell or a range (the name box, a
     * click: .uno:GoToCell) and to a sheet (its tab: .uno:JumpToTable);
     * every other value changes the document */
    return kind == WF_KIND_SHEET && (what == WF_ARG_GOTO || what == WF_ARG_SHEET);
}

int wf_key_edits(unsigned kind, uint64_t ch, uint64_t code)
{
    uint64_t key = code & 0x0FFFu;
    if (ch) return 1;                          /* a character is typed */
    /* DOWN .. PAGEDOWN move the cursor, with Shift they select; 1281 is
     * Escape. Every other key without a character - Return, Backspace,
     * Delete, Tab - changes the text; in a spreadsheet F2 and, with or
     * without Shift, Return and Tab only move or start and end the
     * editing of a cell (wframe.h). */
    if ((key >= 1024u && key <= 1031u) || key == 1281u) return 0;
    if (kind == WF_KIND_SHEET && (code == WF_KEY_F2 || key == 1280u || key == 1282u)) return 0;
    return 1;
}

int wf_uno_edits(const struct dsc$descriptor *cmd)
{
    /* what selects - all, a word, a sentence, a column, a row - changes
     * nothing; every other command does */
    return !selects(cmd, 0, 1);
}


/* ---- the command states that travel to the page (wframe.h) -------------- */
static const $DESCRIPTOR(st_bold, "Bold");
static const $DESCRIPTOR(st_italic, "Italic");
static const $DESCRIPTOR(st_underline, "Underline");
static const $DESCRIPTOR(st_strike, "Strikeout");
static const $DESCRIPTOR(st_super, "SuperScript");
static const $DESCRIPTOR(st_sub, "SubScript");
static const $DESCRIPTOR(st_font, "CharFontName");
static const $DESCRIPTOR(st_size, "FontHeight");
static const $DESCRIPTOR(st_color, "Color");
static const $DESCRIPTOR(st_back, "CharBackColor");
static const $DESCRIPTOR(st_left, "LeftPara");
static const $DESCRIPTOR(st_center, "CenterPara");
static const $DESCRIPTOR(st_right, "RightPara");
static const $DESCRIPTOR(st_justify, "JustifyPara");
static const $DESCRIPTOR(st_bullet, "DefaultBullet");
static const $DESCRIPTOR(st_number, "DefaultNumbering");
static const $DESCRIPTOR(st_style, "StyleApply");
static const $DESCRIPTOR(st_undo, "Undo");
static const $DESCRIPTOR(st_redo, "Redo");
static const $DESCRIPTOR(st_cut, "Cut");
static const $DESCRIPTOR(st_copy, "Copy");
static const $DESCRIPTOR(st_page, "StatePageNumber");
static const $DESCRIPTOR(st_words, "StateWordCount");
static const $DESCRIPTOR(st_modified, "ModifiedStatus");
/* a spreadsheet's (LibreOffice 24.2): where the cells' content stands,
 * whether it wraps, whether they are merged ("disabled" for one cell),
 * their number format, their background, and the status bar's
 * "Average: 21; Sum: 42" and "Selected: 4 rows, 2 columns". The vertical
 * alignment is set by .uno:AlignTop and its two siblings and reported by
 * none of them - its buttons show no state. */
static const $DESCRIPTOR(st_aleft, "AlignLeft");
static const $DESCRIPTOR(st_acenter, "AlignHorizontalCenter");
static const $DESCRIPTOR(st_aright, "AlignRight");
static const $DESCRIPTOR(st_wrap, "WrapText");
static const $DESCRIPTOR(st_merge, "ToggleMergeCells");
static const $DESCRIPTOR(st_currency, "NumberFormatCurrency");
static const $DESCRIPTOR(st_percent, "NumberFormatPercent");
static const $DESCRIPTOR(st_date, "NumberFormatDate");
static const $DESCRIPTOR(st_fill, "BackgroundColor");
static const $DESCRIPTOR(st_sum, "StateTableCell");
static const $DESCRIPTOR(st_count, "RowColSelCount");
static const struct dsc$descriptor *const wf_states[WF_STATES] = {
    &st_bold, &st_italic, &st_underline, &st_strike, &st_super, &st_sub, &st_font, &st_size, &st_color, &st_back,
    &st_left, &st_center, &st_right, &st_justify, &st_bullet, &st_number, &st_style, &st_undo, &st_redo, &st_cut,
    &st_copy, &st_page, &st_words, &st_modified,
    &st_aleft, &st_acenter, &st_aright, &st_wrap, &st_merge, &st_currency, &st_percent, &st_date, &st_fill, &st_sum,
    &st_count
};

int wf_state_index(const struct dsc$descriptor *name)
{
    int i;
    for (i = 0; i < WF_STATES; i++)
        if (str$compare_eql(name, wf_states[i]) == 0) return i;
    return -1;
}

const struct dsc$descriptor *wf_state_name(unsigned i)
{
    return i < WF_STATES ? wf_states[i] : NULL;
}

/* ---- commands with a value (wframe.h) ------------------------------------ */

/* text that can be a name: well-formed UTF-8 without a control character,
 * 1 to max bytes */
static int name_ok(const struct dsc$descriptor *v, size_t max)
{
    const unsigned char *p = (const unsigned char *) v->dsc$a_pointer;
    size_t n = v->dsc$w_length, i;
    if (n == 0 || n > max || !utf8_valid(p, n)) return 0;
    for (i = 0; i < n; i++)
        if (p[i] < 0x20 || p[i] == 0x7F) return 0;
    return 1;
}

int wf_paste_ok(const struct dsc$descriptor *text)
{
    const unsigned char *p = (const unsigned char *) text->dsc$a_pointer;
    size_t n = text->dsc$w_length, i;
    if (n == 0 || n > WF_PASTE_MAX || !utf8_valid(p, n)) return 0;
    for (i = 0; i < n; i++)
        if ((p[i] < 0x20 && p[i] != '\t' && p[i] != '\n') || p[i] == 0x7F) return 0;
    return 1;
}

int wf_paste_is_table(const struct dsc$descriptor *text)
{
    size_t i;
    for (i = 0; i < text->dsc$w_length; i++)
        if (text->dsc$a_pointer[i] == '\t' || text->dsc$a_pointer[i] == '\n') return 1;
    return 0;
}

int wf_paste_table(buf *out, const struct dsc$descriptor *text)
{
    /* the character set in the document itself: LibreOffice's import of
     * HTML takes the bytes as Latin-1 otherwise */
    static const $DESCRIPTOR(h_head, "<html><head><meta http-equiv=\"content-type\" content=\"text/html; charset=utf-8\">"
                                     "</head><body><table><tr><td>");
    static const $DESCRIPTOR(h_cell, "</td><td>");
    static const $DESCRIPTOR(h_row, "</td></tr><tr><td>");
    static const $DESCRIPTOR(h_end, "</td></tr></table></body></html>");
    static const $DESCRIPTOR(e_amp, "&amp;");
    static const $DESCRIPTOR(e_lt, "&lt;");
    static const $DESCRIPTOR(e_gt, "&gt;");
    static const $DESCRIPTOR(e_quot, "&quot;");
    const char *p = text->dsc$a_pointer;
    size_t n = text->dsc$w_length, i, from = 0;
    /* the line feed that ends the last line begins no row */
    if (n && p[n - 1] == '\n') n--;
    buf_append(out, &h_head);
    for (i = 0; i <= n; i++) {
        const struct dsc$descriptor *put = NULL;
        if (i < n) {
            switch (p[i]) {
            case '\t': put = &h_cell; break;
            case '\n': put = &h_row; break;
            case '&':  put = &e_amp; break;
            case '<':  put = &e_lt; break;
            case '>':  put = &e_gt; break;
            case '"':  put = &e_quot; break;
            default:   continue;
            }
        }
        /* what came before as it is, then the markup or the entity */
        if (i > from) buf_add(out, p + from, i - from);
        if (put) buf_append(out, put);
        from = i + 1;
    }
    buf_append(out, &h_end);
    return !out->failed;
}

int wf_page_next(const char *s, size_t n, size_t *at, uint32_t r[4])
{
    size_t i = *at;
    for (;;) {
        unsigned k = 0;
        /* four numbers, between which there may be blanks and commas; a
         * semicolon ends a rectangle */
        while (k < 4) {
            uint64_t v = 0;
            unsigned digits = 0;
            int neg = 0;
            while (i < n && (s[i] == ' ' || s[i] == ',')) i++;
            if (i < n && s[i] == '-') { neg = 1; i++; }
            while (i < n && s[i] >= '0' && s[i] <= '9') {
                /* ten digits are below 2^34: no overflow, and more than
                 * WF_COORD_MAX already */
                if (digits < 10) v = v * 10u + (uint64_t) (s[i] - '0');
                digits++;
                i++;
            }
            if (!digits) break;
            r[k++] = neg ? 0u : v > WF_COORD_MAX || digits > 10 ? WF_COORD_MAX : (uint32_t) v;
        }
        while (i < n && s[i] == ' ') i++;
        if (k < 4 || (i < n && s[i] != ';')) {
            /* not four numbers, or something after them that is no
             * semicolon: the list ends here - also for the next call */
            *at = n;
            return 0;
        }
        if (i < n) i++;                    /* the semicolon */
        *at = i;
        if (r[2] && r[3]) return 1;
        /* an empty rectangle is none; the next one is looked at */
    }
}

/* a font size: one to three digits, and at most one more behind a point */
static int size_ok(const struct dsc$descriptor *v)
{
    const char *p = v->dsc$a_pointer;
    size_t n = v->dsc$w_length, i = 0;
    while (i < n && p[i] >= '0' && p[i] <= '9') i++;
    if (i == 0 || i > 3 || p[0] == '0') return 0;
    if (i == n) return 1;
    return p[i] == '.' && i + 2 == n && p[i + 1] >= '0' && p[i + 1] <= '9';
}

/* a colour: 0 to 16777215 without leading zeros, or -1 */
static int color_ok(const struct dsc$descriptor *v)
{
    static const $DESCRIPTOR(k_auto, "-1");
    uint64_t c = 0;
    if (str$compare_eql(v, &k_auto) == 0) return 1;
    if (v->dsc$w_length == 0 || v->dsc$w_length > 8) return 0;
    if (v->dsc$w_length > 1 && v->dsc$a_pointer[0] == '0') return 0;
    return dsc_to_u64(v, &c) && c <= 0xFFFFFFu;
}

/* A cell or a range to go to, as the name box takes it: one to three
 * letters, a row number of one to seven digits that does not begin with
 * 0, and optionally a colon and a second such. Nothing else - a sheet's
 * name, a named range, "$" - so that what reaches .uno:GoToCell is an
 * address and nothing LibreOffice would look up elsewhere. */
static int cell_ref(const char *p, size_t n, size_t *used)
{
    size_t i = 0, d;
    while (i < n && i < 3 && ((p[i] >= 'A' && p[i] <= 'Z') || (p[i] >= 'a' && p[i] <= 'z'))) i++;
    if (i == 0 || i >= n || p[i] < '1' || p[i] > '9') return 0;
    for (d = i; d < n && d - i < 7 && p[d] >= '0' && p[d] <= '9'; d++) {}
    *used = d;
    return 1;
}

static int goto_ok(const struct dsc$descriptor *v)
{
    const char *p = v->dsc$a_pointer;
    size_t n = v->dsc$w_length, a, b;
    if (!cell_ref(p, n, &a)) return 0;
    if (a == n) return 1;
    return p[a] == ':' && cell_ref(p + a + 1, n - a - 1, &b) && a + 1 + b == n;
}

int wf_sheet_ref(const struct dsc$descriptor *value, unsigned *place, struct dsc$descriptor *name)
{
    const char *p = value->dsc$a_pointer;
    size_t n = value->dsc$w_length, i = 0;
    unsigned v = 0;
    while (i < n && i < 4 && p[i] >= '0' && p[i] <= '9') v = v * 10u + (unsigned) (p[i++] - '0');
    if (i == 0 || i >= n || p[i] != ':' || (i > 1 && p[0] == '0') || v >= WF_PARTS_MAX) return 0;
    dsc_part(name, value, i + 1, n - i - 1);
    if (!name_ok(name, WF_SHEET_NAME_MAX)) return 0;
    *place = v;
    return 1;
}

int wf_sheet_name_ok(const struct dsc$descriptor *name)
{
    const unsigned char *p = (const unsigned char *) name->dsc$a_pointer;
    size_t n = name->dsc$w_length, i, chars = 0;
    if (!name_ok(name, 31u * 4u) || p[0] == '\'' || p[n - 1] == '\'') return 0;
    for (i = 0; i < n; i++) {
        if (p[i] == '[' || p[i] == ']' || p[i] == ':' || p[i] == '*' || p[i] == '?' || p[i] == '/' || p[i] == '\\')
            return 0;
        /* a character is a byte that does not continue one (10xxxxxx) */
        chars += (p[i] & 0xC0) != 0x80;
    }
    return chars <= 31;
}

/* which values a document of a kind takes: a text its paragraph styles
 * and the colour behind its letters, a spreadsheet the colour of its
 * cells, the content of one, where to go and its sheets */
static int arg_kind_ok(unsigned kind, uint64_t what)
{
    switch (what) {
    case WF_ARG_FONT: case WF_ARG_SIZE: case WF_ARG_COLOR:
        return kind == WF_KIND_TEXT || kind == WF_KIND_SHEET;
    case WF_ARG_HIGHLIGHT: case WF_ARG_STYLE:
        return kind == WF_KIND_TEXT;
    case WF_ARG_FILL: case WF_ARG_CELL: case WF_ARG_GOTO:
    case WF_ARG_SHEET: case WF_ARG_SHEET_NEW: case WF_ARG_SHEET_NAME: case WF_ARG_SHEET_DEL:
        return kind == WF_KIND_SHEET;
    default:
        return 0;
    }
}

int wf_arg_ok(unsigned kind, uint64_t what, const struct dsc$descriptor *value)
{
    if (!arg_kind_ok(kind, what)) return 0;
    switch (what) {
    case WF_ARG_FONT:      return name_ok(value, 100);
    case WF_ARG_SIZE:      return size_ok(value);
    case WF_ARG_COLOR:
    case WF_ARG_HIGHLIGHT:
    case WF_ARG_FILL:      return color_ok(value);
    case WF_ARG_STYLE:     return name_ok(value, 100);
    /* the content of a cell is text as a name is - no line breaks: the
     * formula bar of the page has one line - only longer */
    case WF_ARG_CELL:      return name_ok(value, WF_CELL_MAX);
    case WF_ARG_GOTO:      return goto_ok(value);
    case WF_ARG_SHEET:
    case WF_ARG_SHEET_NEW:
    case WF_ARG_SHEET_DEL: {
        unsigned place;
        struct dsc$descriptor name;
        return wf_sheet_ref(value, &place, &name);
    }
    case WF_ARG_SHEET_NAME: return wf_sheet_name_ok(value);
    default:               return 0;
    }
}

int wf_arg_command(unsigned kind, unsigned what, const struct dsc$descriptor *value, struct dsc$descriptor *cmd,
                   struct dsc$descriptor *args)
{
    /* The arguments as LibreOffice's dispatcher takes them from
     * LibreOfficeKit: {"<name>": {"type": "<type>", "value": <value>}}.
     * Each of these was sent to LibreOffice 24.2 and answered with the
     * state it sets - .uno:Color with an argument of another name opened
     * the colour picker instead, a window in a process that has nobody
     * to close it. */
    static const $DESCRIPTOR(c_font, ".uno:CharFontName");
    static const $DESCRIPTOR(a_font, "{\"CharFontName.FamilyName\":{\"type\":\"string\",\"value\":\"");
    static const $DESCRIPTOR(c_size, ".uno:FontHeight");
    static const $DESCRIPTOR(a_size, "{\"FontHeight.Height\":{\"type\":\"float\",\"value\":\"");
    static const $DESCRIPTOR(c_color, ".uno:Color");
    static const $DESCRIPTOR(a_color, "{\"Color.Color\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_back, ".uno:CharBackColor");
    static const $DESCRIPTOR(a_back, "{\"CharBackColor.Color\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_style, ".uno:StyleApply");
    static const $DESCRIPTOR(a_style, "{\"Style\":{\"type\":\"string\",\"value\":\"");
    static const $DESCRIPTOR(a_style_end, "\"},\"FamilyName\":{\"type\":\"string\",\"value\":\"ParagraphStyles\"}}");
    /* a spreadsheet's (LibreOffice 24.2, watched as the others): the
     * cells' background; what the cell at the cursor holds, set as if it
     * had been typed into it and confirmed (the cursor stays); the cell or
     * the range that becomes the selection */
    static const $DESCRIPTOR(c_fill, ".uno:BackgroundColor");
    static const $DESCRIPTOR(a_fill, "{\"BackgroundColor.Color\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_cell, ".uno:EnterString");
    static const $DESCRIPTOR(a_cell, "{\"StringName\":{\"type\":\"string\",\"value\":\"");
    static const $DESCRIPTOR(c_goto, ".uno:GoToCell");
    static const $DESCRIPTOR(a_goto, "{\"ToPoint\":{\"type\":\"string\",\"value\":\"");
    /* a workbook's sheets (LibreOffice 24.2): to a sheet by its number,
     * which counts from 1; a new one at a number, with the name
     * LibreOffice gives a new sheet ("Sheet4") where the name is empty; a
     * sheet deleted by its number - without the number LibreOffice asks
     * "are you sure?"; the view's sheet renamed. None asks anything with
     * its argument. The place in the value counts from 0. */
    static const $DESCRIPTOR(c_sheet, ".uno:JumpToTable");
    static const $DESCRIPTOR(a_sheet, "{\"Nr\":{\"type\":\"unsigned short\",\"value\":");
    static const $DESCRIPTOR(c_new, ".uno:Insert");
    static const $DESCRIPTOR(a_new, "{\"Name\":{\"type\":\"string\",\"value\":\"\"},\"Index\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_del, ".uno:Remove");
    static const $DESCRIPTOR(a_del, "{\"Index\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_name, ".uno:RenameTable");
    static const $DESCRIPTOR(a_name, "{\"Name\":{\"type\":\"string\",\"value\":\"");
    static const $DESCRIPTOR(a_str_end, "\"}}");
    static const $DESCRIPTOR(a_num_end, "}}");
    const struct dsc$descriptor *c, *head, *tail;
    int text;
    str$free1_dx(cmd);
    str$free1_dx(args);
    if (!wf_arg_ok(kind, what, value)) return 0;
    if (what == WF_ARG_SHEET || what == WF_ARG_SHEET_NEW || what == WF_ARG_SHEET_DEL) {
        /* a number of LibreOffice's: the place from 1, and a new sheet
         * after the one named, at the place after it */
        unsigned place = 0;
        struct dsc$descriptor name;
        (void) wf_sheet_ref(value, &place, &name);
        c = what == WF_ARG_SHEET ? &c_sheet : what == WF_ARG_SHEET_NEW ? &c_new : &c_del;
        head = what == WF_ARG_SHEET ? &a_sheet : what == WF_ARG_SHEET_NEW ? &a_new : &a_del;
        if (!$VMS_STATUS_SUCCESS(str$concat(cmd, c, &dsc_nul, DSC_END)) || !$VMS_STATUS_SUCCESS(str$copy_dx(args, head)) ||
            !$VMS_STATUS_SUCCESS(dsc_append_u64(args, (uint64_t) place + (what == WF_ARG_SHEET_NEW ? 2u : 1u))) ||
            !$VMS_STATUS_SUCCESS(str$concat(args, args, &a_num_end, &dsc_nul, DSC_END))) {
            str$free1_dx(cmd);
            str$free1_dx(args);
            return 0;
        }
        return 1;
    }
    switch (what) {
    case WF_ARG_FONT:      c = &c_font;  head = &a_font;  tail = &a_str_end;   text = 1; break;
    case WF_ARG_SIZE:      c = &c_size;  head = &a_size;  tail = &a_str_end;   text = 0; break;
    case WF_ARG_COLOR:     c = &c_color; head = &a_color; tail = &a_num_end;   text = 0; break;
    case WF_ARG_HIGHLIGHT: c = &c_back;  head = &a_back;  tail = &a_num_end;   text = 0; break;
    case WF_ARG_FILL:      c = &c_fill;  head = &a_fill;  tail = &a_num_end;   text = 0; break;
    case WF_ARG_CELL:      c = &c_cell;  head = &a_cell;  tail = &a_str_end;   text = 1; break;
    case WF_ARG_GOTO:      c = &c_goto;  head = &a_goto;  tail = &a_str_end;   text = 1; break;
    case WF_ARG_SHEET_NAME: c = &c_name; head = &a_name;  tail = &a_str_end;   text = 1; break;
    default:               c = &c_style; head = &a_style; tail = &a_style_end; text = 1; break;
    }
    /* a name goes in as the inside of a JSON string; a number that has
     * passed wf_arg_ok is digits, a point or "-1". The bound given to
     * json_text_append is the longest a value can be: it has been
     * checked, and nothing of it is cut. */
    if (!$VMS_STATUS_SUCCESS(str$concat(cmd, c, &dsc_nul, DSC_END)) || !$VMS_STATUS_SUCCESS(str$copy_dx(args, head)) ||
        !$VMS_STATUS_SUCCESS(text ? json_text_append(args, value, WF_CELL_MAX) : str$append(args, value)) ||
        !$VMS_STATUS_SUCCESS(str$concat(args, args, tail, &dsc_nul, DSC_END))) {
        str$free1_dx(cmd);
        str$free1_dx(args);
        return 0;
    }
    return 1;
}
