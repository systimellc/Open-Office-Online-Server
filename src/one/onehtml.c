/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onehtml.c - a OneNote section as HTML (onehtml.h says what and why)
 *
 * Every piece of markup here is a constant of this file; what comes from the
 * section - text, the section's name, pictures - goes through
 * buf_append_esc or base64 and can therefore never be markup itself.
 */
#include "onehtml.h"
#include "oneauthor.h"
#include "onefont.h"    /* how a page names a font to the browser */

/* [MS-ONE] gives offsets and sizes in half-inch increments; a CSS pixel is
 * a 96th of an inch */
#define HALF_INCH_PX 48.0f
/* ink is in HIMETRIC (onemodel.h, one_stroke): 2540 to the inch */
#define HIMETRIC_PX  (2540.0 / 96.0)
#define HALF_INCH_HM 1270.0     /* a half-inch in HIMETRIC                    */
#define INK_ROP_MASK 9u         /* one_stroke.rop: MaskPen, a highlighter     */
/* A table's cell as OneNote for Windows draws it. TableColumnWidths is the
 * width of what a cell holds, not of the column: around it are the cell's
 * own margins and a grid line. Measured in the app at 100 %, on a table of
 * five columns of 1.0308 half-inches (49.5 px) with one line of Calibri 11
 * pt in a row: 56.0 px from grid line to grid line, 24.4 px from row to
 * row, the text 5 px after the line at its left and 7 px below the one
 * above it. So a column takes its width and CELL_FRAME_PX more: the grid
 * line (1), the margin at the left (4) and at the right (1.5). The page's
 * stylesheet gives a cell exactly that (app.c, ".el table.tb td"), and the
 * editing page takes it off again when it says how wide a column is shown
 * (web/onenote.js, TABLE_CELL_FRAME). Until 1.0.1760 the width was taken
 * for the whole column, and a table was an eighth too narrow. */
#define CELL_FRAME_PX 6.5f
/* where the title block begins on a page that does not say
 * (PageMarginOriginX/Y), in half-inches: what every page of the real files
 * carries, those made in OneNote and the one made in a browser alike */
#define MARGIN_X     1.0f
#define MARGIN_Y     0.4f
/* an offset or a size past this is a damaged file, not a page: no page is
 * five metres wide, and the number goes into a style attribute */
#define PX_MAX       20000u
/* the text of a run goes to the escaping in pieces: a piece is a 32-bit
 * string (buf_append_esc), and its escaped form - "&quot;" is six bytes for
 * one - must fit one as well: 8192 * 6 < 65535 */
#define PIECE        8192u
/* nesting deeper than this is not drawn: the tree comes from a file, and
 * each level is a frame of the stack here */
#define DEPTH_MAX    64
/* the marks of a section's fonts for the server (fonts_note), together:
 * room for sixty-four of the longest names. A section with more fonts
 * than that has no mark for the rest, and such a font is then found by
 * its family's name or by the server's stylesheet, or not (onefont.h). */
#define FONTS_BYTES  2560u
_Static_assert(ONE_FMT_FONT_MAX <= ONE_FONT_MARK_NAME, "a font's name must fit its mark for the server (onefont.h)");
/* a paragraph a level deeper is indented by this many pixels: 0.75 of a
 * half-inch, the step of RgOutlineIndentDistance in OneNote's outlines */
#define LEVEL_PX     36u
/* objects an outline holds besides its elements and texts that the
 * editing page can rebuild (outline_simple): a text's style or format
 * ([MS-ONE] 2.2.43, 2.2.44: the same JCID), an element's list item, the
 * author an element names (onepkg.c, "Who wrote a paragraph": the writer
 * keeps it or names the user), a note tag's definition (below the first text
 * that has the tag; the page sends each tag back: tag_attr) */
#define JCID_STYLE      0x0012004Du
#define JCID_LIST_ITEM  0x00060012u
#define JCID_AUTHOR     0x00120001u
#define JCID_TAG_DEF    0x00120043u

static const $DESCRIPTOR(k_br, "<br>");
/* A page's place in the view: "{{@}}-<n>", n from 1 in the section's
 * order. {{@}} stands for the section, which the worker does not know (it
 * has only the file); the service puts "s<i>" in its place before it fills
 * in the texts (app.c, one_place). Text from the section cannot hold
 * the marker - esc_braces writes a brace of it as &#123; - so every one is
 * this file's. */
static const $DESCRIPTOR(k_page_id, "{{@}}-");

/*
* Function: px_of
*
* Description: A length in half-inches as whole CSS pixels, 0 for anything not
*              a positive number (a NaN compares false) and at most PX_MAX.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       half       float     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-06  Bruli       Claude       Half-inches, as [MS-ONE] gives them (was cm)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t px_of(float half)
{
    float px;
    if (!(half > 0.0f)) return 0;
    px = half * HALF_INCH_PX + 0.5f;
    if (!(px < (float) PX_MAX)) return PX_MAX;
    return (uint64_t) px;
}

/*
* Function: px_round
*
* Description: A length in CSS pixels as a whole number, 0 for anything not
*              above 0 (a NaN compares false) and at most PX_MAX.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       px         double    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t px_round(double px)
{
    if (!(px > 0.0)) return 0;
    if (!(px < (double) PX_MAX)) return PX_MAX;
    return (uint64_t) (px + 0.5);
}

/*
* Function: shown_len
*
* Description: The length of the run t as a reader sees it: up to its first NUL
*              (OneNote stores the string with a terminating NUL unit, and some
*              runs are a lone NUL), without the blanks and line ends at its
*              end.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       t          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-18  Bruli       Claude       Bytes read through the descriptor (dsc64_get, rule 13)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t shown_len(const struct dsc64$descriptor *t)
{
    DSC64_IN(t);
    uint8_t c[1];
    uint64_t n = t->dsc64$pq_pointer ? t->dsc64$q_length : 0, k = 0;
    int more = 1;
    /* up to the first null - each byte read through the descriptor, not a
     * pointer into it (README, coding standard 13) */
    while (more && k < n) {
        more = dsc64_get(c, 1, t, k) && c[0] != 0;
        if (more) k++;
    }
    /* then without the white space at its end */
    more = 1;
    while (more && k > 0) {
        more = dsc64_get(c, 1, t, k - 1u) &&
               (c[0] == ' ' || c[0] == '\t' || c[0] == '\r' || c[0] == '\n' || c[0] == 0x0B);
        if (more) k--;
    }
    return k;
}

/*
* Function: esc_braces
*
* Description: Appends s escaped for HTML (buf_append_esc), with every { as
*              &#123; besides: the notes this file writes are {{key}} of the
*              catalog that the service fills in in the language of the page
*              (app.c, ui_expand), and text of the section must never be taken
*              for one. 1, or 0 if out has failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        buf *             -               IN/OUT
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int esc_braces(buf *out, const struct dsc$descriptor *s)
{
    BLK_IN(out, buf);
    DSC_IN(s);
    static const $DESCRIPTOR(k_brace, "&#123;");
    struct dsc$descriptor part;
    unsigned short i, from = 0;
    int ok = 1;
    /* each brace through the text's descriptor (ch_at); the text before it
     * escaped as it is, the brace as its entity */
    for (i = 0; ok && i < s->dsc$w_length; i++) {
        if (ch_at(s, i) == '{') {
            dsc_part(&part, s, from, i - from);
            ok = buf_append_esc(out, &part) && buf_append(out, &k_brace);
            from = (unsigned short) (i + 1);
        }
    }
    if (ok) {
        dsc_part(&part, s, from, s->dsc$w_length - from);
        ok = buf_append_esc(out, &part);
    }
    return ok;
}

/*
* Function: esc_part
*
* Description: Appends the bytes off..off+len of t escaped, in pieces that each
*              fit a 32-bit string. A piece ends on a character boundary -
*              never before a UTF-8 continuation byte - so that no character is
*              cut in two (the escaping would replace each half).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        buf *               -               IN/OUT
*       t          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       len        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Bytes read through the descriptor (rule 13); one course (rule 17)
*
* Copyright: (C) Bruli, 2026
*
*/
static int esc_part(buf *out, const struct dsc64$descriptor *t, uint64_t off, uint64_t len)
{
    BLK_IN(out, buf);
    DSC64_IN(t);
    uint8_t c[1];
    struct dsc$descriptor piece;
    int ok = 1;
    while (ok && len > 0) {
        uint64_t k = len > PIECE ? PIECE : len;
        /* back to the start of a character, but never to an empty piece:
         * a run of continuation bytes longer than a character is damage,
         * and it is cut where it is (the bytes read through the descriptor,
         * README, coding standard 13) */
        if (k < len) {
            uint64_t b = k;
            while (b > k - 3 && dsc64_get(c, 1, t, off + b) && (c[0] & 0xC0) == 0x80) b--;
            if (dsc64_get(c, 1, t, off + b) && (c[0] & 0xC0) != 0x80) k = b;
        }
        ok = $VMS_STATUS_SUCCESS(dsc64_text(&piece, t, off, k)) && esc_braces(out, &piece);
        off += k;
        len -= k;
    }
    return ok;
}

/*
* Function: text_part
*
* Description: Appends the bytes from..to of the run t, escaped; a vertical tab
*              (a line break within a paragraph, [MS-ONE] 2.2.23) as <br>.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        buf *               -               IN/OUT
*       t          dsc64$descriptor *  const           IN
*       from       uint64_t            -               IN
*       to         uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view), as text_append
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Any part of a run (the runs of a formatted paragraph)
*   2026-12-18  Bruli       Claude       Bounded by the run's own length too; one course (rule 17)
*   2026-12-18  Bruli       Claude       Bytes read through the descriptor (dsc64_get, rule 13)
*
* Copyright: (C) Bruli, 2026
*
*/
static int text_part(buf *out, const struct dsc64$descriptor *t, uint64_t from, uint64_t to)
{
    BLK_IN(out, buf);
    DSC64_IN(t);
    uint8_t c[1];
    uint64_t i, n = t->dsc64$pq_pointer ? t->dsc64$q_length : 0;
    int ok = 1;
    /* a byte loop over this one run, bounded by its own length as well as
     * by to, each byte read through the descriptor (README, coding standard
     * 13): each vertical tab ends a piece, and the end of the part ends the
     * last one */
    for (i = from; ok && i <= to && i <= n; i++) {
        int vt = i < to && i < n && dsc64_get(c, 1, t, i) && c[0] == 0x0B;
        if (i == to || i == n || vt) {
            ok = (i == from || esc_part(out, t, from, i - from)) && (i == to || i == n || buf_append(out, &k_br));
            from = i + 1;
        }
    }
    return ok;
}

/*
* Function: text_append
*
* Description: Appends the first n bytes of the run t, escaped; a vertical tab
*              as <br> (text_part).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        buf *               -               IN/OUT
*       t          dsc64$descriptor *  const           IN
*       n          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Through text_part
*
* Copyright: (C) Bruli, 2026
*
*/
static int text_append(buf *out, const struct dsc64$descriptor *t, uint64_t n)
{
    BLK_IN(out, buf);
    DSC64_IN(t);
    return text_part(out, t, 0, n);
}

/*
* Function: key_text
*
* Description: Appends the identity x as the view writes one: the 32 hex digits
*              of its GUID, a full stop, its number.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       out        buf *        -               IN/OUT
*       x          one_xguid *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New: out of id_attr (note tags name their definitions)
*
* Copyright: (C) Bruli, 2026
*
*/
static int key_text(buf *out, const one_xguid *x)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_dot, ".");
    static const $DESCRIPTOR(k_hexd, "0123456789abcdef");
    char hex_[32];
    struct dsc$descriptor hex;
    struct dsc64$descriptor guid;
    unsigned i, b;
    /* each byte of the GUID two hex digits, read and written through the
     * two descriptors */
    dsc_view(&hex, hex_, sizeof hex_);
    dsc64_view(&guid, x->guid, sizeof x->guid);
    for (i = 0; i < 16u; i++) {
        b = rd_u8(&guid, i);
        ch_put(&hex, 2u * i, ch_at(&k_hexd, b >> 4));
        ch_put(&hex, 2u * i + 1u, ch_at(&k_hexd, b & 0xFu));
    }
    return buf_append(out, &hex) && buf_append(out, &k_dot) && buf_append_u64(out, (uint64_t) x->n);
}

/*
* Function: id_attr
*
* Description: Appends the attribute name="<GUID>.<n>" with the object identity
*              of n - its GUID's 16 bytes as 32 lower-case hex digits, in the
*              order they are stored, and its number. name is a constant of
*              this file, with its leading space and its "=\"". 1, or 0 if out
*              has failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        buf *             -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       n          one_node *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits), as key_attr
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Any attribute name (an outline's, a picture's identity)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       The identity's text through key_text
*   2026-12-22  Bruli       Claude       No attribute for a node without an identity (a version's page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int id_attr(buf *out, const struct dsc$descriptor *name, const one_node *n)
{
    BLK_IN(out, buf);
    DSC_IN(name);
    static const $DESCRIPTOR(k_q, "\"");
    static const uint8_t k_none[16];    /* all zero: no identity */
    one_xguid x;
    /* a node without an identity - of a version of a page (onemodel.h,
     * one_doc_open_version) - has no such attribute: nothing the editing
     * page sends could name it */
    int has = n->oid_n != 0 || !mem_eq(n->oid_guid, k_none, sizeof k_none);
    mem_move(x.guid, n->oid_guid, sizeof x.guid);
    x.n = n->oid_n;
    return !has || (buf_append(out, name) && key_text(out, &x) && buf_append(out, &k_q));
}

/*
* Function: key_attr
*
* Description: Appends the attribute that marks a run whose text can be edited
*              (one_node_editable): data-k, the run's object identity
*              (id_attr). An editing page (web/onenote.js) sends the identity
*              back with a change, and the worker finds the run by it in a
*              freshly fetched copy of the section (lokworker.c, run_onesave):
*              by identity, not by place, so that a run is still found where
*              the section changed around it. Nothing for a run that cannot be
*              edited - a page without script ignores the attribute, a page
*              with it offers no edit that a save could not carry. 1, or 0 if
*              out has failed.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       n          one_node *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Through id_attr
*   2026-12-18  Bruli       Claude       One course: no early return (rule 17)
*
* Copyright: (C) Bruli, 2026
*
*/
static int key_attr(buf *out, const one_node *n)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_attr, " data-k=\"");
    int ok = 1;
    if (one_node_editable(n)) ok = id_attr(out, &k_attr, n);
    return ok;
}

/*
* Function: rgb_hex
*
* Description: The colour c, a COLORREF (0x00BBGGRR: red the low byte), as six
*              hex digits RRGGBB into v from at on - each digit written through
*              v's descriptor (ch_put; a place outside v is a program error).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  const           IN
*       at         size_t            -               IN
*       c          uint32_t          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void rgb_hex(const struct dsc$descriptor *v, size_t at, uint32_t c)
{
    DSC_IN(v);
    static const $DESCRIPTOR(k_hexd, "0123456789abcdef");
    unsigned i, byte;
    for (i = 0; i < 3u; i++) {
        byte = (unsigned) (c >> (8u * i)) & 0xFFu;           /* red, green, blue */
        ch_put(v, at + 2u * i, ch_at(&k_hexd, byte >> 4));
        ch_put(v, at + 2u * i + 1u, ch_at(&k_hexd, byte & 0xFu));
    }
}

/*
* Function: css_colour
*
* Description: Appends the COLORREF c (0x00BBGGRR) as a CSS colour, #rrggbb.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       out        buf *     -               IN/OUT
*       c          uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (the formatting of paragraphs shown)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int css_colour(buf *out, uint32_t c)
{
    BLK_IN(out, buf);
    char v_[7];
    struct dsc$descriptor v;
    dsc_view(&v, v_, sizeof v_);
    ch_put(&v, 0, '#');
    rgb_hex(&v, 1, c);
    return buf_append(out, &v);
}

/*
* Function: tag_attr
*
* Description: The note tags of the text, picture or table n as the attribute
*              data-tg, appended to out; nothing where it has none. Each tag
*              its definition's identity, its shape, whether it is done, when
*              it was put there and when it was done (Time32) with a space
*              between, the tags with a semicolon between: what the editing
*              page sends back with the paragraph (web/onenote.js, tagsOf). 1,
*              or 0 if out has failed.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       n          one_node *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (note tags)
*
* Copyright: (C) Bruli, 2026
*
*/
static int tag_attr(buf *out, const one_node *n)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_tags, " data-tg=\"");
    static const $DESCRIPTOR(k_next, ";");
    static const $DESCRIPTOR(k_blank, " ");
    static const $DESCRIPTOR(k_q, "\"");
    one_tag g;
    uint32_t i;
    int ok = !n->ntags || buf_append(out, &k_tags);
    for (i = 0; ok && i < n->ntags; i++) {
        arr_get(&g, sizeof g, &n->tags, i);
        ok = (i == 0 || buf_append(out, &k_next)) && key_text(out, &g.def) && buf_append(out, &k_blank) &&
             buf_append_u64(out, g.shape) && buf_append(out, &k_blank) && buf_append_u64(out, g.done) &&
             buf_append(out, &k_blank) && buf_append_u64(out, g.created) && buf_append(out, &k_blank) &&
             buf_append_u64(out, g.completed);
    }
    return ok && (!n->ntags || buf_append(out, &k_q));
}

/*
* Function: tag_css
*
* Description: How the tags of n look, as declarations of its style attribute
*              appended to out; nothing where it has none: how many drawings
*              stand before it (--tn: a tag of shape 0 has none), the drawings
*              as its background - each a variable of the sheet
*              web/onetags.css, which has the drawing of every shape and, for a
*              check box, a ticked one (--t3d), so that a done tag of another
*              shape falls back to its one drawing, and an unknown shape to
*              --tx - and the colour the first tag that has one marks the
*              paragraph with. The editing page draws the same (web/onenote.js,
*              tagsDraw). 1, or 0 if out has failed.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       n          one_node *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (note tags)
*
* Copyright: (C) Bruli, 2026
*
*/
static int tag_css(buf *out, const one_node *n)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_count, "--tn:");
    static const $DESCRIPTOR(k_image, ";background-image:");
    static const $DESCRIPTOR(k_comma, ",");
    static const $DESCRIPTOR(k_var, "var(--t");
    static const $DESCRIPTOR(k_done, "d,var(--t");
    static const $DESCRIPTOR(k_else, ",var(--tx))");
    static const $DESCRIPTOR(k_end, ")");
    static const $DESCRIPTOR(k_colour, "background-color:");
    static const $DESCRIPTOR(k_semi, ";");
    one_tag g;
    uint32_t i, drawn = 0, colour = ONE_FMT_COLOUR_NONE;
    int ok = 1;
    for (i = 0; i < n->ntags; i++) {
        arr_get(&g, sizeof g, &n->tags, i);
        if (g.shape) drawn++;
        if (colour == ONE_FMT_COLOUR_NONE) colour = g.highlight;
    }
    if (n->ntags) ok = buf_append(out, &k_count) && buf_append_u64(out, drawn);
    drawn = 0;
    for (i = 0; ok && i < n->ntags; i++) {
        arr_get(&g, sizeof g, &n->tags, i);
        if (g.shape) {
            ok = buf_append(out, drawn ? &k_comma : &k_image) && buf_append(out, &k_var) &&
                 buf_append_u64(out, g.shape) &&
                 (!g.done || (buf_append(out, &k_done) && buf_append_u64(out, g.shape))) && buf_append(out, &k_else) &&
                 (!g.done || buf_append(out, &k_end));
            drawn++;
        }
    }
    ok = ok && (!n->ntags || buf_append(out, &k_semi));
    if (ok && colour != ONE_FMT_COLOUR_NONE)
        ok = buf_append(out, &k_colour) && css_colour(out, colour) && buf_append(out, &k_semi);
    return ok;
}

/*
* Function: tag_defs
*
* Description: The definitions of note tags of the page (those of its object
*              space) for the editing page, which offers them beside OneNote's
*              own and names one of them where a paragraph gets a tag the page
*              has already (web/onenote.js, tagDefs): an element each that
*              shows nothing, its identity, shape, number, colour and label in
*              its attributes. The label comes from the file and is escaped
*              (esc_part). 1, or 0 if out has failed.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       doc        one_doc *   const           IN
*       page       one_node *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (note tags)
*
* Copyright: (C) Bruli, 2026
*
*/
static int tag_defs(buf *out, const one_doc *doc, const one_node *page)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_def, "<i class=\"td\" hidden data-d=\"");
    static const $DESCRIPTOR(k_shape, "\" data-sh=\"");
    static const $DESCRIPTOR(k_type, "\" data-ty=\"");
    static const $DESCRIPTOR(k_colour, "\" data-hl=\"");
    static const $DESCRIPTOR(k_label, "\" data-lb=\"");
    static const $DESCRIPTOR(k_end, "\"></i>\n");
    one_note_tag d;
    char rgb_[6];
    struct dsc$descriptor rgb;
    size_t i;
    int ok = 1;
    dsc_view(&rgb, rgb_, sizeof rgb_);
    for (i = 0; ok && one_doc_tag(doc, i, &d); i++) {
        if (d.space == page->src_space) {
            ok = buf_append(out, &k_def) && key_text(out, &d.key) && buf_append(out, &k_shape) &&
                 buf_append_u64(out, d.shape) && buf_append(out, &k_type) && buf_append_u64(out, d.type) &&
                 buf_append(out, &k_colour);
            if (ok && d.highlight != ONE_FMT_COLOUR_NONE) {
                rgb_hex(&rgb, 0, d.highlight);
                ok = buf_append(out, &rgb);
            }
            ok = ok && buf_append(out, &k_label) && esc_part(out, &d.label, 0, d.label.dsc64$q_length) &&
                 buf_append(out, &k_end);
        }
    }
    return ok;
}

/*
* Function: fmt_font
*
* Description: The font's name of the format f, as a view of its field in name:
*              the bytes up to the first zero, where there are any and each is
*              a letter, a digit, a space, a hyphen or an underscore. Only such
*              a name is ever written into a page - into a style attribute
*              (css_fmt), which anything else could end, and into a mark for
*              the server (fonts_note). 1; 0 for a format that names no font or
*              one with another character in its name, and name is then not to
*              be used.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       f          one_fmt *         const           IN
*       name       dsc$descriptor *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New, out of css_fmt: the marks of a section's fonts ask the same
*
* Copyright: (C) Bruli, 2026
*
*/
static int fmt_font(const one_fmt *f, struct dsc$descriptor *name)
{
    struct dsc64$descriptor font;
    size_t n = 0;
    unsigned int c;
    int fits = 1;
    /* the name up to its first zero, each byte through the field's
     * descriptor */
    dsc64_view(&font, f->font, sizeof f->font);
    while (n < sizeof f->font && rd_u8(&font, n) != 0u) {
        c = rd_u8(&font, n);
        fits = fits && ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' ||
                        c == '-' || c == '_');
        n++;
    }
    return n && fits && $VMS_STATUS_SUCCESS(dsc_view(name, f->font, n));
}

/*
* Function: font_kin
*
* Description: Appends to out, each as one more name of a font-family list
*              (",'name'"), the families the font name begins with: name
*              without its last word, without its last two, ... down to its
*              first word - words being what blanks and hyphens keep apart.
*              "Linotype Univers 320 CnLight" has 'Linotype Univers 320',
*              'Linotype Univers' and 'Linotype'; a name of one word has none.
*              These are the last names of the list. Where the font is not on
*              the reader's machine, by none of its names, and the server has
*              no copy, a browser then draws with a font of the family the font
*              belongs to, if the machine has one - as OneNote for Windows
*              does, which shows such a text in a sister font and not in its
*              default. The browsers on Windows file a font under the family
*              without its words of weight and width, so the family of a font
*              that is installed is among these names too (onefont.h). A family
*              that is not there is passed over; the longer name comes first.
*              name is one fmt_font let through. 1, or 0 if out has failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        buf *             -               IN/OUT
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (a font that is not installed: a font of its family, as OneNote shows)
*
* Copyright: (C) Bruli, 2026
*
*/
static int font_kin(buf *out, const struct dsc$descriptor *name)
{
    BLK_IN(out, buf);
    DSC_IN(name);
    static const $DESCRIPTOR(k_next, ",'");
    static const $DESCRIPTOR(k_quote, "'");
    struct dsc$descriptor part;
    size_t i = name->dsc$w_length;
    unsigned int c, before;
    int ok = 1;
    /* from the end: a word begins after a blank or a hyphen, and what is
     * before the blanks and hyphens in front of it is a family's name */
    while (ok && i > 1u) {
        i--;
        c = ch_at(name, i);
        before = ch_at(name, i - 1u);
        if ((c == ' ' || c == '-') && before != ' ' && before != '-') {
            dsc_part(&part, name, 0, i);
            ok = buf_append(out, &k_next) && buf_append(out, &part) && buf_append(out, &k_quote);
        }
    }
    return ok;
}

/*
* Function: css_fmt
*
* Description: Appends the CSS declarations of what the format f sets - bold,
*              italic, underline and strike, super- and subscript, the size (a
*              half-point is half a CSS point), the font, the colour and the
*              highlight -, each ending in ";". A font's name goes in only of
*              letters, digits, spaces, hyphens and underscores (fmt_font): any
*              other name is left out (the style's font shows instead). The
*              font is a list of names, and a browser takes the first it has:
*              the family, which is the font of the reader's machine where the
*              browser knows it by that name; the family as a rule declares it
*              - the same font by its other names, or the server's copy
*              (onefont.h); and the families the name begins with (font_kin),
*              for a reader who has neither.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       out        buf *      -               IN/OUT
*       f          one_fmt *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (the formatting of paragraphs shown)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-23  Bruli       Claude       A font is named with the server's copy of it after it (onefont.h)
*   2026-12-23  Bruli       Claude       The second name: the family as a rule declares it (@face); fmt_font
*   2026-12-23  Bruli       Claude       After the two names, the families the name begins with (font_kin)
*
* Copyright: (C) Bruli, 2026
*
*/
static int css_fmt(buf *out, const one_fmt *f)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_bold, "font-weight:bold;");
    static const $DESCRIPTOR(k_italic, "font-style:italic;");
    static const $DESCRIPTOR(k_deco, "text-decoration:");
    static const $DESCRIPTOR(k_under, " underline");
    static const $DESCRIPTOR(k_strike, " line-through");
    static const $DESCRIPTOR(k_semi, ";");
    static const $DESCRIPTOR(k_super, "vertical-align:super;font-size:smaller;");
    static const $DESCRIPTOR(k_sub, "vertical-align:sub;font-size:smaller;");
    static const $DESCRIPTOR(k_size, "font-size:");
    static const $DESCRIPTOR(k_half, ".5");
    static const $DESCRIPTOR(k_pt, "pt;");
    static const $DESCRIPTOR(k_font, "font-family:'");
    static const $DESCRIPTOR(k_font_copy, "','");
    static const $DESCRIPTOR(k_font_face, ONE_FONT_FACE "'");
    static const $DESCRIPTOR(k_colour, "color:");
    static const $DESCRIPTOR(k_back, "background-color:");
    struct dsc$descriptor name;
    int ok = 1;
    if (f->flags & ONE_FMT_BOLD) ok = buf_append(out, &k_bold);
    if (ok && (f->flags & ONE_FMT_ITALIC)) ok = buf_append(out, &k_italic);
    if (ok && (f->flags & (ONE_FMT_UNDERLINE | ONE_FMT_STRIKE))) {
        ok = buf_append(out, &k_deco) && (!(f->flags & ONE_FMT_UNDERLINE) || buf_append(out, &k_under)) &&
             (!(f->flags & ONE_FMT_STRIKE) || buf_append(out, &k_strike)) && buf_append(out, &k_semi);
    }
    if (ok && (f->flags & ONE_FMT_SUPER)) ok = buf_append(out, &k_super);
    else if (ok && (f->flags & ONE_FMT_SUB)) ok = buf_append(out, &k_sub);
    if (ok && f->size2 >= 2u && f->size2 <= 800u)
        ok = buf_append(out, &k_size) && buf_append_u64(out, (uint64_t) (f->size2 / 2u)) &&
             (!(f->size2 & 1u) || buf_append(out, &k_half)) && buf_append(out, &k_pt);
    /* the font: the family, which the browser draws with the font of the
     * reader's machine where it knows the font by that name; after it the
     * family as a rule declares it - the stylesheet of the server's
     * fonts, or the guess the page carries for a font the server does not
     * know (onefont.h; fonts_note marks the font for that); and last the
     * families the name begins with (font_kin) */
    if (ok && fmt_font(f, &name)) {
        ok = buf_append(out, &k_font) && buf_append(out, &name) && buf_append(out, &k_font_copy) &&
             buf_append(out, &name) && buf_append(out, &k_font_face) && font_kin(out, &name) &&
             buf_append(out, &k_semi);
    }
    if (ok && f->colour != ONE_FMT_COLOUR_NONE)
        ok = buf_append(out, &k_colour) && css_colour(out, f->colour) && buf_append(out, &k_semi);
    if (ok && f->highlight != ONE_FMT_COLOUR_NONE)
        ok = buf_append(out, &k_back) && css_colour(out, f->highlight) && buf_append(out, &k_semi);
    return ok;
}

/*
* Function: fmt_any
*
* Description: 1 if the format f sets anything css_fmt writes.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       f          one_fmt *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (the formatting of paragraphs shown)
*   2026-12-21  Bruli       Claude       Hidden and link are no look of css_fmt's
*   2026-12-21  Bruli       Claude       An address typed as text is no look of its own
*
* Copyright: (C) Bruli, 2026
*
*/
static int fmt_any(const one_fmt *f)
{
    /* hidden and link are no look of css_fmt's: runs_append hides the one
     * and makes a link of the other */
    return (f->flags & ~(ONE_FMT_HIDDEN | ONE_FMT_LINK | ONE_FMT_ADDRESS)) != 0 || f->size2 != 0 || f->font[0] != 0 ||
           f->colour != ONE_FMT_COLOUR_NONE || f->highlight != ONE_FMT_COLOUR_NONE;
}

/*
* Function: unit_offset
*
* Description: The byte offset in the UTF-8 run t at which the UTF-16 code unit
*              u begins (a character beyond the Basic Multilingual Plane, four
*              bytes, counts two), at most n - the run's shown length.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       t          dsc64$descriptor *  const           IN
*       u          uint64_t            -               IN
*       n          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (the formatting of paragraphs shown)
*   2026-12-18  Bruli       Claude       Bytes read through the descriptor (dsc64_get, rule 13)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t unit_offset(const struct dsc64$descriptor *t, uint64_t u, uint64_t n)
{
    DSC64_IN(t);
    uint8_t c[1];
    uint64_t i = 0, units = 0;
    int ok = 1, more;
    /* each byte read through the descriptor (README, coding standard 13):
     * a read past t ends the walk where it stands */
    while (ok && i < n && units < u) {
        ok = dsc64_get(c, 1, t, i);
        if (ok) {
            /* a lead byte: one code unit, two for a character of four */
            units += c[0] >= 0xF0u ? 2u : 1u;
            i++;
            /* its continuation bytes */
            more = 1;
            while (more && i < n) {
                more = dsc64_get(c, 1, t, i) && (c[0] & 0xC0u) == 0x80u;
                if (more) i++;
            }
        }
    }
    return i;
}

/*
* Function: bytes_are
*
* Description: 1 if the bytes at of the text t are those of lit - all of them
*              there, compared without regard to the case of ASCII letters
*              where fold is set -, else 0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       t          dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*       lit        dsc$descriptor *    const           IN
*       fold       int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t or lit are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (hyperlinks)
*
* Copyright: (C) Bruli, 2026
*
*/
static int bytes_are(const struct dsc64$descriptor *t, uint64_t at, const struct dsc$descriptor *lit, int fold)
{
    DSC64_IN(t);
    DSC_IN(lit);
    uint8_t c[1];
    unsigned i, a, b;
    uint64_t n = t->dsc64$pq_pointer ? t->dsc64$q_length : 0;
    int ok = at <= n && lit->dsc$w_length <= n - at;
    for (i = 0; ok && i < lit->dsc$w_length; i++) {
        ok = dsc64_get(c, 1, t, at + i);
        a = c[0];
        b = ch_at(lit, i);
        if (fold && a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (fold && b >= 'A' && b <= 'Z') b += 'a' - 'A';
        ok = ok && a == b;
    }
    return ok;
}

/*
* Function: link_field
*
* Description: 1 if the bytes from..to of the UTF-8 text t are a hyperlink's
*              field code as OneNote writes one (onepkg.h, ONE_FMT_LINK):
*              U+FDDF and HYPERLINK, then a space - with *at and *len the field
*              code after U+FDDF, which the view keeps for the editing page
*              (data-f), and *url and *ulen the address between the first two
*              quotes of it (*ulen 0 where it has none) -, else 0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       t          dsc64$descriptor *  const           IN
*       from       uint64_t            -               IN
*       to         uint64_t            -               IN
*       at         uint64_t *          -               OUT
*       len        uint64_t *          -               OUT
*       url        uint64_t *          -               OUT
*       ulen       uint64_t *          -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (hyperlinks)
*
* Copyright: (C) Bruli, 2026
*
*/
static int link_field(const struct dsc64$descriptor *t, uint64_t from, uint64_t to, uint64_t *at, uint64_t *len,
                      uint64_t *url, uint64_t *ulen)
{
    DSC64_IN(t);
    /* U+FDDF in UTF-8, and the field's name with the space after it */
    static const $DESCRIPTOR(k_mark, "\xEF\xB7\x9F" "HYPERLINK ");
    uint8_t c[1];
    uint64_t i, q1 = 0, q2 = 0;
    int ok = to > from && bytes_are(t, from, &k_mark, 0) && to - from >= k_mark.dsc$w_length;
    *at = from + 3u;
    *len = ok ? to - from - 3u : 0;
    /* the address: from after the first quote to the second */
    for (i = from + k_mark.dsc$w_length; ok && i < to && !q2; i++) {
        if (dsc64_get(c, 1, t, i) && c[0] == '"') {
            if (!q1) q1 = i + 1u;
            else q2 = i;
        }
    }
    *url = q1;
    *ulen = ok && q1 && q2 ? q2 - q1 : 0;
    return ok;
}

/*
* Function: link_open
*
* Description: Appends the start of a link (<a>) for the address url..url+ulen
*              of the text t: with the field code at..at+len (link_field) as it
*              is in data-f, which the editing page writes back when the
*              paragraph changes (web/onenote.js, runsOf), and the address as
*              its tooltip; or, where len is 0, for an address typed as text
*              (onepkg.h, ONE_FMT_ADDRESS), marked data-u. Its target is only
*              an address of a kind a browser may open from the page - http,
*              https, mailto, ftp, and www. typed without its http:// -, in a
*              page of its own (target _blank), which learns neither where it
*              was opened from nor the view's address (noopener, noreferrer:
*              the view's address names its session). An address of any other
*              kind - javascript:, data:, file:, a share's name, a link into a
*              notebook (onenote:) - is shown and kept, never opened. 1, or 0
*              if out has failed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        buf *               -               IN/OUT
*       t          dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*       len        uint64_t            -               IN
*       url        uint64_t            -               IN
*       ulen       uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (hyperlinks)
*   2026-12-21  Bruli       Claude       An address typed as text (data-u)
*
* Copyright: (C) Bruli, 2026
*
*/
static int link_open(buf *out, const struct dsc64$descriptor *t, uint64_t at, uint64_t len, uint64_t url,
                     uint64_t ulen)
{
    BLK_IN(out, buf);
    DSC64_IN(t);
    static const $DESCRIPTOR(k_a, "<a data-f=\"");
    static const $DESCRIPTOR(k_u, "<a data-u=\"1");
    static const $DESCRIPTOR(k_title, "\" title=\"");
    static const $DESCRIPTOR(k_href, "\" href=\"");
    static const $DESCRIPTOR(k_href_www, "\" href=\"http://");
    static const $DESCRIPTOR(k_www, "www.");
    static const $DESCRIPTOR(k_target, "\" target=\"_blank\" rel=\"noopener noreferrer");
    static const $DESCRIPTOR(k_end, "\">");
    static const $DESCRIPTOR(k_http, "http://");
    static const $DESCRIPTOR(k_https, "https://");
    static const $DESCRIPTOR(k_mailto, "mailto:");
    static const $DESCRIPTOR(k_ftp, "ftp://");
    int opens = ulen > 0 && (bytes_are(t, url, &k_http, 1) || bytes_are(t, url, &k_https, 1) ||
                             bytes_are(t, url, &k_mailto, 1) || bytes_are(t, url, &k_ftp, 1));
    int www = !len && !opens && ulen > 0 && bytes_are(t, url, &k_www, 1);
    int ok = len ? buf_append(out, &k_a) && esc_part(out, t, at, len) : buf_append(out, &k_u);
    ok = ok && (!len || !ulen || (buf_append(out, &k_title) && esc_part(out, t, url, ulen)));
    if (ok && (opens || www))
        ok = buf_append(out, www ? &k_href_www : &k_href) && esc_part(out, t, url, ulen) && buf_append(out, &k_target);
    return ok && buf_append(out, &k_end);
}

/*
* Function: gap_px
*
* Description: One of the three lengths around a paragraph's lines in whole CSS
*              pixels: bits are the 32 bits of the float the file has
*              (half-inches), given says whether the file has it at all. 0
*              where it does not, or has something that is no length (onepkg.h,
*              ONE_SPACE_MAX_BITS).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       given      uint32_t  -               IN
*       bits       uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (the room around a paragraph's lines)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t gap_px(uint32_t given, uint32_t bits)
{
    float f = 0.0f;
    int length = given && bits <= ONE_SPACE_MAX_BITS;
    if (length) mem_move(&f, &bits, sizeof f);
    return length ? px_of(f) : 0;
}

/*
* Function: run_html
*
* Description: Appends the bytes from..to of the text t as a run of the format
*              f shows them: in a <span> with that look as its style (css_fmt)
*              where it has one of its own (fmt_any), else as they are - in a
*              <span> without a style where the paragraph gives its lines a
*              height (spanned; runs_append says why). 1, or 0 if out has
*              failed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        buf *               -               IN/OUT
*       t          dsc64$descriptor *  const           IN
*       f          one_fmt *           const           IN
*       from       uint64_t            -               IN
*       to         uint64_t            -               IN
*       spanned    int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New: out of runs_append (hyperlinks)
*   2026-12-22  Bruli       Claude       A run in a span where the paragraph gives its lines a height
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_html(buf *out, const struct dsc64$descriptor *t, const one_fmt *f, uint64_t from, uint64_t to,
                    int spanned)
{
    BLK_IN(out, buf);
    DSC64_IN(t);
    static const $DESCRIPTOR(k_span, "<span style=\"");
    static const $DESCRIPTOR(k_gt, "\">");
    static const $DESCRIPTOR(k_plain, "<span>");
    static const $DESCRIPTOR(k_span_end, "</span>");
    int ok;
    if (fmt_any(f)) {
        ok = buf_append(out, &k_span) && css_fmt(out, f) && buf_append(out, &k_gt) && text_part(out, t, from, to) &&
             buf_append(out, &k_span_end);
    } else if (spanned) {
        ok = buf_append(out, &k_plain) && text_part(out, t, from, to) && buf_append(out, &k_span_end);
    } else {
        ok = text_part(out, t, from, to);
    }
    return ok;
}

/*
* Function: address_end
*
* Description: Where the address typed as text (onepkg.h, ONE_FMT_ADDRESS) that
*              run k of the text of t belongs to ends: at the end of the last
*              of the runs from k on that are parts of one - an address may
*              have several, each with a look of its own -, as a byte of the
*              UTF-8 text, at most n.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       t          one_node *  const           IN
*       k          uint32_t    -               IN
*       n          uint64_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (addresses typed as text)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t address_end(const one_node *t, uint32_t k, uint64_t n)
{
    uint64_t end = 0;
    uint32_t i;
    int more = 1;
    one_run r;
    one_fmt f;
    for (i = k; more && i < t->nruns; i++) {
        arr_get(&r, sizeof r, &t->runs, i);
        arr_get(&f, sizeof f, &t->run_fmts, r.fmt);
        more = (f.flags & ONE_FMT_ADDRESS) != 0;
        if (more) end = i + 1u == t->nruns ? n : unit_offset(&t->text, r.end, n);
    }
    return end;
}

/*
* Function: runs_append
*
* Description: Appends the first n bytes of the text of the run node t as its
*              runs show it: each run as run_html writes it; a hyperlink as
*              OneNote shows one (onepkg.h, ONE_FMT_LINK) - its field code, a
*              run of hidden text, not shown, and the runs of link text after
*              it in one link (link_open); an address typed as text, however
*              many runs it has, one link too (address_end) -, any other hidden
*              text not shown either (text_simple keeps an outline with such
*              text from the editor); where t has no runs, its text as it is
*              (text_append). A run's place is given in UTF-16 code units
*              (onemodel.h) and found in the UTF-8 text by unit_offset.
*
*              Where the paragraph gives its lines a height
*              (ParagraphLineSpacingExact; gap_css), every run stands in a
*              <span>, one without a look of its own too: that height is the
*              least a line has - OneNote for Windows calls it "Line spacing at
*              least" - and a style sheet can say so only of text in an element
*              (app.c: the paragraph's line-height is the least, a span in it
*              takes what its letters need). Text beside a span would get the
*              height exactly, and larger letters would run into the line
*              above.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       t          one_node *  const           IN
*       n          uint64_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (the formatting of paragraphs shown)
*   2026-12-18  Bruli       Claude       One course: no early return, no continue (rule 17)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-21  Bruli       Claude       Hyperlinks: the field code hidden, the link text a link
*   2026-12-21  Bruli       Claude       An address typed as text a link
*   2026-12-22  Bruli       Claude       Each run in a span where the paragraph gives its lines a height
*
* Copyright: (C) Bruli, 2026
*
*/
static int runs_append(buf *out, const one_node *t, uint64_t n)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_a_end, "</a>");
    static const $DESCRIPTOR(k_plain, "<span>");
    static const $DESCRIPTOR(k_plain_end, "</span>");
    uint64_t from = 0, to, at = 0, len = 0, url = 0, ulen = 0;
    uint32_t k;
    one_run r;
    one_fmt f;
    /* field: a field code read, for the link text after it; open: a link
     * written and not closed yet - 1 one with a field code, 2 an address
     * typed as text */
    int ok = 1, field = 0, open = 0;
    /* the paragraph gives its lines a height: each run in a span */
    int spanned = gap_px(t->para_space_has & (1u << ONE_SPACE_LINE), t->para_space_line) > 0;
    if (!t->nruns) {
        ok = (!spanned || buf_append(out, &k_plain)) && text_append(out, &t->text, n) &&
             (!spanned || buf_append(out, &k_plain_end));
    } else {
        /* each run from where the one before ended; a run that ends where
         * it begins (past the shown text, which leaves out blanks at the
         * end) has nothing to show. The run and its format copied out of
         * the node's tables by index */
        for (k = 0; ok && k < t->nruns && from < n; k++) {
            arr_get(&r, sizeof r, &t->runs, k);
            arr_get(&f, sizeof f, &t->run_fmts, r.fmt);
            to = k + 1u == t->nruns ? n : unit_offset(&t->text, r.end, n);
            if (to > from && (f.flags & ONE_FMT_HIDDEN)) {
                /* hidden: a link before it ends; a field code begins the
                 * next */
                ok = !open || buf_append(out, &k_a_end);
                open = 0;
                field = link_field(&t->text, from, to, &at, &len, &url, &ulen);
            } else if (to > from && (f.flags & ONE_FMT_ADDRESS)) {
                /* a link with a field code before it ends; the address's
                 * further runs belong to the link its first one opened */
                field = 0;
                if (open != 2) {
                    ok = !open || buf_append(out, &k_a_end);
                    ok = ok && link_open(out, &t->text, from, 0, from, address_end(t, k, n) - from);
                    open = 2;
                }
                ok = ok && run_html(out, &t->text, &f, from, to, spanned);
            } else if (to > from && (f.flags & ONE_FMT_LINK) && field) {
                ok = open || link_open(out, &t->text, at, len, url, ulen);
                open = 1;
                ok = ok && run_html(out, &t->text, &f, from, to, spanned);
            } else if (to > from) {
                /* text of no link: one before it ends, and so does the
                 * field code before it */
                ok = !open || buf_append(out, &k_a_end);
                open = 0;
                field = 0;
                ok = ok && run_html(out, &t->text, &f, from, to, spanned);
            }
            if (to > from) from = to;
        }
        ok = ok && (!open || buf_append(out, &k_a_end));
    }
    return ok;
}

/*
* Function: text_simple
*
* Description: 1 if the hidden text and the links of the run node t are what
*              the editing page writes back (web/onenote.js, runsOf): every run
*              of hidden text a hyperlink's field code (link_field), and every
*              run of link text after one or an address typed as text - so that
*              a paragraph the page changes keeps its links and loses no hidden
*              text it did not show -, else 0.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       t          one_node *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (hyperlinks)
*   2026-12-21  Bruli       Claude       An address typed as text is what the page writes back
*
* Copyright: (C) Bruli, 2026
*
*/
static int text_simple(const one_node *t)
{
    uint64_t from = 0, to, n = t->text.dsc64$pq_pointer ? t->text.dsc64$q_length : 0, at, len, url, ulen;
    uint32_t k;
    one_run r;
    one_fmt f;
    int ok = 1, field = 0;
    for (k = 0; ok && k < t->nruns; k++) {
        arr_get(&r, sizeof r, &t->runs, k);
        arr_get(&f, sizeof f, &t->run_fmts, r.fmt);
        to = k + 1u == t->nruns ? n : unit_offset(&t->text, r.end, n);
        if (f.flags & ONE_FMT_HIDDEN) {
            field = link_field(&t->text, from, to, &at, &len, &url, &ulen);
            ok = field;
        } else if (f.flags & ONE_FMT_ADDRESS) {
            field = 0;
        } else if (f.flags & ONE_FMT_LINK) {
            ok = field;
        } else {
            field = 0;
        }
        from = to;
    }
    return ok;
}

static int holds_table(const one_node *n, int depth);
static int table_simple(const one_node *t, int depth);

/*
* Function: outline_simple
*
* Description: 1 if the outline n holds nothing but what the editing page can
*              rebuild (web/onenote.js; lokworker.c, run_onechange): elements,
*              their texts and pictures, their list items, the texts' styles
*              and formats and links (text_simple), the paragraphs' authors and
*              note tags (not one with more to it than the model reads:
*              tags_odd) - so that its paragraphs can be written anew
*              (onepkg.h, one_pkg_put_outline) without losing a table, a file,
*              ink or anything else this reader does not know. Its identity is
*              offered to the page only then (data-o). The authors are what
*              every paragraph OneNote writes references (AuthorOriginal,
*              AuthorMostRecent): before 1.0.1430 they made an outline of
*              OneNote's one the page could not change, as the writer did not
*              carry them over; it does now.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*       depth      int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (outlines rewritten through cobalt)
*   2026-12-18  Bruli       Claude       One course: the search ends by its condition (rule 17)
*   2026-12-20  Bruli       Claude       Paragraphs' authors do not keep an outline from the editor
*   2026-12-21  Bruli       Claude       An outline with tables the page can rebuild (table_simple)
*   2026-12-21  Bruli       Claude       A text's hidden runs and links must be what the page writes back
*   2026-12-22  Bruli       Claude       Note tags do not keep an outline from the editor
*
* Copyright: (C) Bruli, 2026
*
*/
static int outline_simple(const one_node *n, int depth)
{
    const one_node *c;
    /* deeper than the view draws: not one the page can rebuild either */
    int ok = depth <= DEPTH_MAX;
    for (c = n->first_child; ok && c; c = c->next) {
        if (c->kind == ONE_OUTLINE_ELEMENT) ok = outline_simple(c, depth + 1);
        else if (c->kind == ONE_RICH_TEXT)
            ok = n->kind == ONE_OUTLINE_ELEMENT && !c->tags_odd && outline_simple(c, depth + 1) && text_simple(c);
        else if (c->kind == ONE_IMAGE) ok = n->kind == ONE_OUTLINE_ELEMENT;
        else if (c->kind == ONE_TABLE) ok = n->kind == ONE_OUTLINE_ELEMENT && table_simple(c, depth + 1);
        else ok = c->kind == ONE_UNKNOWN && (c->jcid == JCID_STYLE || c->jcid == JCID_LIST_ITEM ||
                                              (c->jcid == JCID_AUTHOR && n->kind == ONE_OUTLINE_ELEMENT) ||
                                              (c->jcid == JCID_TAG_DEF && n->kind == ONE_RICH_TEXT)) &&
                  !c->first_child;
    }
    return ok;
}

/*
* Function: table_simple
*
* Description: 1 if the table t is one the editing page can rebuild: rows of as
*              many cells each, every cell holding elements the editing page
*              can rebuild (outline_simple) and no table among them - OneNote's
*              tables do not nest in what this rewrites -, else 0.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       t          one_node *  const           IN
*       depth      int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (tables)
*   2026-12-22  Bruli       Claude       A table with note tags
*
* Copyright: (C) Bruli, 2026
*
*/
static int table_simple(const one_node *t, int depth)
{
    const one_node *r, *c, *e;
    size_t cols = 0, n;
    int ok = depth + 3 <= DEPTH_MAX && t->first_child != (const one_node *) 0 && !t->tags_odd;
    for (r = t->first_child; ok && r; r = r->next) {
        n = 0;
        for (c = r->first_child; ok && c; c = c->next) {
            ok = c->kind == ONE_TABLE_CELL && c->first_child != (const one_node *) 0;
            for (e = c->first_child; ok && e; e = e->next)
                ok = e->kind == ONE_OUTLINE_ELEMENT && outline_simple(e, depth + 3) && !holds_table(e, depth + 3);
            n++;
        }
        /* a row like the ones before it - or the definition of a tag of
         * the table's own, which is no row */
        if (r->kind == ONE_TABLE_ROW) {
            ok = ok && n > 0 && (cols == 0 || n == cols);
            cols = n;
        } else {
            ok = ok && r->kind == ONE_UNKNOWN && r->jcid == JCID_TAG_DEF && n == 0;
        }
    }
    return ok && cols > 0;
}

/*
* Function: holds_table
*
* Description: 1 if a table is under n (n itself included), else 0 - at most
*              DEPTH_MAX deep, as the view draws.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*       depth      int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (tables)
*
* Copyright: (C) Bruli, 2026
*
*/
static int holds_table(const one_node *n, int depth)
{
    const one_node *c;
    int found = n->kind == ONE_TABLE || depth > DEPTH_MAX;
    for (c = n->first_child; !found && c; c = c->next) found = holds_table(c, depth + 1);
    return found;
}

/*
* Function: levels_fit
*
* Description: 1 if no paragraph under n - an outline, or an element, table,
*              row or cell of one - stands deeper than a change can say
*              (ONE_LEVEL_MAX), else 0: an outline with a deeper one is not
*              rewritten by the editing page, which would bring it up. level is
*              n's own (0 for an outline); a cell's paragraphs count from the
*              cell. At most DEPTH_MAX deep, as the view draws.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*       level      uint32_t    -               IN
*       depth      int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (paragraphs several levels below their parent)
*
* Copyright: (C) Bruli, 2026
*
*/
static int levels_fit(const one_node *n, uint32_t level, int depth)
{
    const one_node *c;
    int ok = level <= ONE_LEVEL_MAX && depth <= DEPTH_MAX;
    for (c = n->first_child; ok && c; c = c->next)
        ok = levels_fit(c, c->kind == ONE_TABLE_CELL ? 0u : c->kind == ONE_OUTLINE_ELEMENT ? level + c->step : level,
                        depth + 1);
    return ok;
}

/*
* Function: author_attrs
*
* Description: The attributes of who changed the paragraph of the element el
*              last (para_open says which and why), appended to out; *au, the
*              element of the outline's paragraph marked before (NULL: none),
*              decides whether a group begins here, and becomes el. 1, or 0 if
*              out has failed.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       out        buf *        -               IN/OUT
*       el         one_node *   const           IN
*       au         one_node **  const           IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*
* Copyright: (C) Bruli, 2026
*
*/
static int author_attrs(buf *out, const one_node *el, const one_node **au)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_colour, " data-ac=\"");
    static const $DESCRIPTOR(k_nobody, "u");
    static const $DESCRIPTOR(k_name, "\" data-an=\"");
    static const $DESCRIPTOR(k_initials, "\" data-ai=\"");
    static const $DESCRIPTOR(k_group, "\" data-au=\"");
    static const $DESCRIPTOR(k_at, "\" data-at=\"");
    static const $DESCRIPTOR(k_unknown, "{{one.unknown}}");
    static const $DESCRIPTOR(k_q, "\"");
    /* seconds from 1970-01-01 to 1980-01-01, where Time32 begins */
    const uint64_t epoch_1980 = 315532800u;
    const one_node *prev = *au;
    const struct dsc64$descriptor *name = &el->author;
    uint8_t ini_[ONE_INITIALS_MAX], prev_ini_[ONE_INITIALS_MAX];
    struct dsc64$descriptor ini, prev_ini;
    size_t n = 0, prev_n = 0;
    int known, ok, start;
    dsc64_view(&ini, ini_, sizeof ini_);
    dsc64_view(&prev_ini, prev_ini_, sizeof prev_ini_);
    if (name->dsc64$q_length > 0) n = one_author_initials(name, &ini);
    if (prev && prev->author.dsc64$q_length > 0) prev_n = one_author_initials(&prev->author, &prev_ini);
    /* a name without a word has no initials: it is shown as nobody's -
     * for the paragraph before too, so that both are judged alike */
    known = n > 0;
    /* a group begins with the first marked paragraph of the outline, and
     * where the author is another than the one before - nobody being one
     * author, as OneNote's "Unknown" bar runs on over such paragraphs */
    start = !prev || (prev_n > 0) != known || (known && !dsc64_eq(&prev->author, name));
    *au = el;
    ok = buf_append(out, &k_colour) &&
         (known ? buf_append_u64(out, one_author_colour(name)) : buf_append(out, &k_nobody)) &&
         buf_append(out, &k_name) && (known ? esc_part(out, name, 0, name->dsc64$q_length) : buf_append(out, &k_unknown)) &&
         buf_append(out, &k_initials) && (known ? esc_part(out, &ini, 0, n) : buf_append(out, &k_unknown));
    if (ok && start)
        ok = buf_append(out, &k_group) && (known ? esc_part(out, &ini, 0, n) : buf_append(out, &k_unknown));
    if (ok && el->has_modified)
        ok = buf_append(out, &k_at) && buf_append_u64(out, (uint64_t) el->modified + epoch_1980);
    return ok && buf_append(out, &k_q);
}

/*
* Function: gap_word
*
* Description: Appends one of the three lengths around a paragraph's lines as
*              the attribute data-sp says it (gap_attr): the 32 bits of its
*              float as a decimal number, or "-" where the file does not give
*              it (given 0) or gives something that is no length (onepkg.h,
*              ONE_SPACE_MAX_BITS). 1, or 0 if out has failed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       out        buf *     -               IN/OUT
*       given      uint32_t  -               IN
*       bits       uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (the room around a paragraph's lines)
*
* Copyright: (C) Bruli, 2026
*
*/
static int gap_word(buf *out, uint32_t given, uint32_t bits)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_none, "-");
    return given && bits <= ONE_SPACE_MAX_BITS ? buf_append_u64(out, bits) : buf_append(out, &k_none);
}

/*
* Function: gap_attr
*
* Description: Appends, where the file gives the paragraph t any of the three
*              lengths around its lines, the attribute they go back to the
*              server in when the editing page rewrites the paragraph (data-sp;
*              web/onenote.js, describePara): before, after and the line's
*              height, each the 32 bits of its float as a decimal number - so
*              that the section gets back the very value it had, which a number
*              of pixels would not give - or "-" for one the file does not
*              give, or gives as something that is no length. The attribute
*              before it is still open and is closed here; this one stays open
*              for what follows, as the others of para_open do.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       t          one_node *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (the room around a paragraph's lines)
*
* Copyright: (C) Bruli, 2026
*
*/
static int gap_attr(buf *out, const one_node *t)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_space, "\" data-sp=\"");
    static const $DESCRIPTOR(k_blank, " ");
    return !t->para_space_has ||
           (buf_append(out, &k_space) && gap_word(out, t->para_space_has & (1u << ONE_SPACE_BEFORE), t->para_space_before) &&
            buf_append(out, &k_blank) && gap_word(out, t->para_space_has & (1u << ONE_SPACE_AFTER), t->para_space_after) &&
            buf_append(out, &k_blank) && gap_word(out, t->para_space_has & (1u << ONE_SPACE_LINE), t->para_space_line));
}

/*
* Function: gap_css
*
* Description: Appends the room around the lines of the paragraph t to its
*              style attribute, which is open: the space before it and after it
*              as its margins - of two paragraphs that follow each other the
*              browser shows the larger of the two between them, which is how
*              Microsoft's Office Online Server shows such a page - and the
*              height of a line, which is the least a line of the paragraph
*              has: the style sheet lets a run that needs more take more
*              (app.c, "p[data-sp] span"), as the length's name in OneNote for
*              Windows says, "Line spacing at least". Nothing for a length of
*              0.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       t          one_node *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (the room around a paragraph's lines)
*   2026-12-22  Bruli       Claude       Says where the larger of two lengths was seen: Office Online Server
*
* Copyright: (C) Bruli, 2026
*
*/
static int gap_css(buf *out, const one_node *t)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_before, "margin-top:");
    static const $DESCRIPTOR(k_after, "margin-bottom:");
    static const $DESCRIPTOR(k_line, "line-height:");
    static const $DESCRIPTOR(k_px, "px;");
    uint64_t before = gap_px(t->para_space_has & (1u << ONE_SPACE_BEFORE), t->para_space_before);
    uint64_t after = gap_px(t->para_space_has & (1u << ONE_SPACE_AFTER), t->para_space_after);
    uint64_t line = gap_px(t->para_space_has & (1u << ONE_SPACE_LINE), t->para_space_line);
    return (!before || (buf_append(out, &k_before) && buf_append_u64(out, before) && buf_append(out, &k_px))) &&
           (!after || (buf_append(out, &k_after) && buf_append_u64(out, after) && buf_append(out, &k_px))) &&
           (!line || (buf_append(out, &k_line) && buf_append_u64(out, line) && buf_append(out, &k_px)));
}

/*
* Function: para_open
*
* Description: Appends the opening tag of the paragraph of the run node t: <p>
*              with the run's identity where it can be edited (key_attr), its
*              note tags (tag_attr, tag_css) and, in an outline (level from 1
*              on): its level (data-l), its style (data-s, ONE_STYLE_*), its
*              alignment where it is not left (data-al, ONE_ALIGN_*; drawn by
*              the style sheet), the room around its lines where the file gives
*              any (data-sp, gap_attr; drawn by the style attribute, gap_css),
*              its list (data-li "b" or "n") with the marker the view draws in
*              front of it (data-n: the bullet, or the number and a full stop;
*              the view's style sheet puts it there, app.c) and a style
*              attribute - indented a step a level, and the look its paragraph
*              style sets (css_fmt). The editing page reads level, style,
*              alignment, room and list back from these (web/onenote.js). A
*              bullet of a symbol font (a code unit from 0x80 to 0xFF:
*              Wingdings and the like draw something else there) is shown as
*              "•", and so is one that is no printable character, half of a
*              surrogate pair, or a character HTML gives a meaning in an
*              attribute (the quotation marks, the ampersand, the angle
*              brackets) - the marker goes into the attribute as it is,
*              unescaped.
*
*              Who changed it last, as OneNote shows it beside the paragraph
*              (onepkg.c, "Who wrote a paragraph"; oneauthor.h): the colour of
*              the bar (data-ac, 0 to ONE_AUTHOR_COLOURS - 1, "u" for nobody),
*              the name (data-an) and the initials (data-ai) - "Unknown" in the
*              page's language ({{one.unknown}}) for a paragraph whose element
*              names nobody -, and the initials once more (data-au) where a
*              group begins: OneNote draws one bar beside consecutive
*              paragraphs of one person, the initials at its top. *au is the
*              element of the last paragraph of the outline that was marked
*              (NULL before the first), and becomes el's. When it was changed
*              (data-at, seconds since 1970-01-01 UTC), where the element says,
*              for the editing page to show in the person's time (web/
*              onenote.js). The style sheet draws it all after the paragraph,
*              outside its text (app.c): nothing of it is text of the page, and
*              the editing page reads the paragraph's text as before. The name
*              comes from the file and is escaped (esc_part).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       out        buf *        -               IN/OUT
*       t          one_node *   const           IN
*       el         one_node *   const           IN
*       level      unsigned     -               IN
*       num        uint32_t     -               IN
*       au         one_node **  const           IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (paragraphs shown with their style, list and level)
*   2026-12-18  Bruli       Claude       One course: no early return (rule 17); the comment names all it replaces
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       Marks who changed the paragraph last, as OneNote shows it
*   2026-12-22  Bruli       Claude       A paragraph's alignment (data-al)
*   2026-12-22  Bruli       Claude       Its note tags (tag_attr, tag_css)
*   2026-12-22  Bruli       Claude       The room around its lines (data-sp and the style: gap_attr, gap_css)
*
* Copyright: (C) Bruli, 2026
*
*/
static int para_open(buf *out, const one_node *t, const one_node *el, unsigned level, uint32_t num,
                     const one_node **au)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_p, "<p");
    static const $DESCRIPTOR(k_level, " data-l=\"");
    static const $DESCRIPTOR(k_style, "\" data-s=\"");
    static const $DESCRIPTOR(k_align, "\" data-al=\"");
    static const $DESCRIPTOR(k_bullet, "\" data-li=\"b\" data-n=\"");
    static const $DESCRIPTOR(k_number, "\" data-li=\"n\" data-n=\"");
    static const $DESCRIPTOR(k_dot, ".");
    static const $DESCRIPTOR(k_css, "\" style=\"");
    static const $DESCRIPTOR(k_margin, "margin-left:");
    static const $DESCRIPTOR(k_px, "px;");
    static const $DESCRIPTOR(k_q, "\"");
    static const $DESCRIPTOR(k_gt, ">");
    uint32_t list = el ? el->list : ONE_LIST_NONE;
    int ok = buf_append(out, &k_p) && key_attr(out, t) && (!level || tag_attr(out, t));
    /* in an outline: the level, the style, the list's marker, the indent
     * and the style's look; outside one (a title's runs) the tag alone */
    if (ok && level) {
        ok = buf_append(out, &k_level) && buf_append_u64(out, level) && buf_append(out, &k_style) &&
             buf_append_u64(out, t->style < ONE_STYLE_COUNT ? t->style : ONE_STYLE_P) &&
             (t->align == ONE_ALIGN_LEFT || (buf_append(out, &k_align) && buf_append_u64(out, t->align))) &&
             gap_attr(out, t);
        if (ok && list == ONE_LIST_BULLET) {
            /* the bullet in UTF-8 (a code unit of the BMP: one to three
             * bytes, written through the field's descriptor by wr_utf8) */
            uint32_t c = el->list_char;
            uint8_t u_[4];
            struct dsc64$descriptor u;
            struct dsc$descriptor d;
            unsigned int n;
            if (c < 0x21u || c == 0x22u || c == 0x26u || c == 0x3Cu || c == 0x3Eu || c == 0x27u || c == 0x7Fu ||
                (c >= 0x80u && c <= 0xFFu) || (c >= 0xD800u && c <= 0xDFFFu))
                c = 0x2022u;
            dsc64_view(&u, u_, sizeof u_);
            n = wr_utf8(&u, 0, c);
            ok = $VMS_STATUS_SUCCESS(dsc64_text(&d, &u, 0, n)) && buf_append(out, &k_bullet) && buf_append(out, &d);
        } else if (ok && list == ONE_LIST_NUMBER) {
            ok = buf_append(out, &k_number) && buf_append_u64(out, num) && buf_append(out, &k_dot);
        }
        ok = ok && buf_append(out, &k_css) && buf_append(out, &k_margin) &&
             buf_append_u64(out, (uint64_t) (level - 1u) * LEVEL_PX) && buf_append(out, &k_px) && gap_css(out, t) &&
             (!t->has_pstyle || css_fmt(out, &t->pstyle)) && tag_css(out, t) && buf_append(out, &k_q);
    }
    if (ok && level && el && au) ok = author_attrs(out, el, au);
    return ok && buf_append(out, &k_gt);
}

/*
* Function: b64_data
*
* Description: Appends the bytes of d in base64 (RFC 4648), read 3072 at a time
*              into a block of this function's and encoded into another - a
*              picture is megabytes, and appending four characters at a time
*              would cost a call each.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        buf *               -               IN/OUT
*       d          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int b64_data(buf *out, const struct dsc64$descriptor *d)
{
    BLK_IN(out, buf);
    DSC64_IN(d);
    static const $DESCRIPTOR(k_abc, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
    uint64_t n = d->dsc64$pq_pointer ? d->dsc64$q_length : 0, off = 0;
    char enc_[4096];
    struct dsc$descriptor enc, piece;
    size_t k, i, o;
    unsigned v;
    int ok = 1;
    dsc_view(&enc, enc_, sizeof enc_);
    /* pieces of 3072 bytes, 4096 characters each: every byte read and every
     * character written through its descriptor (rd_u8, ch_put; the
     * alphabet's characters by ch_at) */
    while (ok && off < n) {
        k = n - off > 3072u ? 3072u : (size_t) (n - off);
        o = 0;
        for (i = 0; i + 3 <= k; i += 3) {
            v = (rd_u8(d, off + i) << 16) | (rd_u8(d, off + i + 1u) << 8) | rd_u8(d, off + i + 2u);
            ch_put(&enc, o++, ch_at(&k_abc, (v >> 18) & 63u));
            ch_put(&enc, o++, ch_at(&k_abc, (v >> 12) & 63u));
            ch_put(&enc, o++, ch_at(&k_abc, (v >> 6) & 63u));
            ch_put(&enc, o++, ch_at(&k_abc, v & 63u));
        }
        /* only the last piece can end in one or two bytes: every other
         * one is 3072 bytes, a multiple of three */
        if (i < k) {
            v = rd_u8(d, off + i) << 16;
            if (i + 1 < k) v |= rd_u8(d, off + i + 1u) << 8;
            ch_put(&enc, o++, ch_at(&k_abc, (v >> 18) & 63u));
            ch_put(&enc, o++, ch_at(&k_abc, (v >> 12) & 63u));
            ch_put(&enc, o++, i + 1 < k ? ch_at(&k_abc, (v >> 6) & 63u) : '=');
            ch_put(&enc, o++, '=');
        }
        dsc_part(&piece, &enc, 0, (unsigned short) o);
        ok = buf_append(out, &piece);
        off += k;
    }
    return ok;
}

/*
* Function: shown_mime
*
* Description: The type of a picture if a browser shows it from a data: URI,
*              else NULL: only PNG and JPEG are drawn (the types onemodel
*              recognises by their signature); anything else is left out rather
*              than handed to the browser under a type it is not.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       mime       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if mime is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *shown_mime(const struct dsc$descriptor *mime)
{
    DSC_IN_OPT(mime);
    static const $DESCRIPTOR(k_png, "image/png");
    static const $DESCRIPTOR(k_jpeg, "image/jpeg");
    if (!mime) return NULL;
    if (str$compare_eql(mime, &k_png) == 0) return &k_png;
    if (str$compare_eql(mime, &k_jpeg) == 0) return &k_jpeg;
    return NULL;
}

/*
* Function: ink_pen
*
* Description: The width a stroke is drawn with, in HIMETRIC: the larger side
*              of its pen's tip (a highlighter's tip is a flat rectangle, and
*              OneNote Online draws its stroke as wide as the long side), at
*              least 1 and at most a metre.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       st         one_stroke *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*
* Copyright: (C) Bruli, 2026
*
*/
static int64_t ink_pen(const one_stroke *st)
{
    float w = st->width > st->height ? st->width : st->height;
    if (!(w >= 1.0f)) return 1;
    if (!(w < 100000.0f)) return 100000;
    return (int64_t) (w + 0.5f);
}

/*
* Function: ink_side
*
* Description: One side of a pen's tip, f in HIMETRIC, as the editing page is
*              told it (ink_lines, data-i): rounded to a whole number, at least
*              1 and at most 5000 - the sides a new stroke's pen may have
*              (onepkg.h, ONE_PEN_SIZE_MIN and _MAX), so that a stroke put on
*              the page again has a pen the writer takes.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       f          float     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (a pen's sides for the editing page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int64_t ink_side(float f)
{
    int64_t v = 1;
    if (f >= 5000.0f) v = 5000;
    else if (f >= 1.0f) v = (int64_t) (f + 0.5f);
    return v;
}

/*
* Function: ink_mask
*
* Description: Counts the strokes with points in the subtree n in *drawn, and
*              of them those laid on the page by MaskPen (one_stroke.rop 9: a
*              highlighter of OneNote for Windows) in *masked. A drawing whose
*              strokes are all such is marked as a whole (ink_svg, class "hl"),
*              so that the style sheet can multiply it with the page under it:
*              a stroke by itself is only multiplied with what its own drawing
*              holds (app.c).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*       drawn      size_t *    -               IN/OUT
*       masked     size_t *    -               IN/OUT
*       depth      int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (a drawing of highlighters marked as a whole)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ink_mask(const one_node *n, size_t *drawn, size_t *masked, int depth)
{
    const one_node *c;
    if (n && depth <= DEPTH_MAX && n->kind == ONE_INK_STROKE) {
        if (n->stroke.n) {
            (*drawn)++;
            if (n->stroke.rop == INK_ROP_MASK) (*masked)++;
        }
    } else if (n && depth <= DEPTH_MAX) {
        for (c = n->first_child; c; c = c->next) ink_mask(c, drawn, masked, depth + 1);
    }
}

/* the box ink_box widens: least x, least y, greatest x, greatest y, in
 * HIMETRIC, and how many strokes it holds (none: the four are not set) */
typedef struct {
    int64_t x0, y0, x1, y1;
    size_t  count;
} inkbox;

/*
* Function: ink_box
*
* Description: Widens box (least x, least y, greatest x, greatest y, in
*              HIMETRIC) by every stroke with points in the subtree n, with
*              half its pen's width around it - so the drawing's edge does not
*              cut a line along its middle - and counts them in box->count. The
*              box is only read once its count is above 0: the first stroke
*              sets it.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*       box        inkbox *    -               IN/OUT
*       depth      int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ink_box(const one_node *n, inkbox *box, int depth)
{
    const one_node *c;
    const one_stroke *st;
    int64_t half;
    if (n && depth <= DEPTH_MAX && n->kind == ONE_INK_STROKE) {
        st = &n->stroke;
        half = (ink_pen(st) + 1) / 2;
        /* a stroke whose table does not hold its points is left out */
        if (st->n && arr_count(&st->xy) >= 2u * (size_t) st->n) {
            if (!box->count || st->min_x - half < box->x0) box->x0 = st->min_x - half;
            if (!box->count || st->min_y - half < box->y0) box->y0 = st->min_y - half;
            if (!box->count || st->max_x + half > box->x1) box->x1 = st->max_x + half;
            if (!box->count || st->max_y + half > box->y1) box->y1 = st->max_y + half;
            box->count++;
        }
    } else if (n && depth <= DEPTH_MAX) {
        for (c = n->first_child; c; c = c->next) ink_box(c, box, depth + 1);
    }
}

/*
* Function: ink_lost
*
* Description: 1 if the subtree n holds a stroke that is not drawn - its path
*              is absent or did not decode (onemodel.c, ink_stroke) - else 0. A
*              page with one says so under the drawing ({{one.ink}}).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*       depth      int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ink_lost(const one_node *n, int depth)
{
    const one_node *c;
    if (!n || depth > DEPTH_MAX) return 0;
    if (n->kind == ONE_INK_STROKE) return !n->stroke.n;
    for (c = n->first_child; c; c = c->next)
        if (ink_lost(c, depth + 1)) return 1;
    return 0;
}

/*
* Function: ink_lines
*
* Description: Appends a <polyline> for every stroke with points in the subtree
*              n: its points as whole HIMETRIC from (x0, y0), the corner of the
*              drawing (ink_svg), in the pen's colour and width, as transparent
*              as the pen (a highlighter is half: OneNote Online lays one
*              colour over another as plain transparency), and with square ends
*              for a rectangular tip (class "sq"). A stroke laid on the page by
*              MaskPen (one_stroke.rop 9: a highlighter of OneNote for Windows)
*              is marked "hl": where the browser can, the view's style sheet
*              draws it as OneNote for Windows does, its colour multiplied with
*              what is under it (app.c) - opaque on white, text and pictures
*              shining through, yellow over blue green -, and as plain
*              transparency where it cannot. A stroke of one point - a dot - is
*              written as that point twice: a line of no length, which the
*              round end of the pen draws as a dot. marks: the drawing can be
*              changed (ink_svg) - each stroke then also says its pen as the
*              file has it (data-i: the tip's width and height in whole
*              HIMETRIC, the tip, the transparency, the raster operation), so
*              that the editing page can put what is left of an erased or moved
*              stroke on the page again with the same pen.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       n          one_node *  const           IN
*       x0         int64_t     -               IN
*       y0         int64_t     -               IN
*       marks      int         -               IN
*       depth      int         -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       Highlighters of OneNote for Windows marked (hl); each stroke's pen (data-i)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ink_lines(buf *out, const one_node *n, int64_t x0, int64_t y0, int marks, int depth)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_line, "<polyline points=\"");
    static const $DESCRIPTOR(k_comma, ",");
    static const $DESCRIPTOR(k_space, " ");
    static const $DESCRIPTOR(k_colour, "\" stroke=\"#");
    static const $DESCRIPTOR(k_width, "\" stroke-width=\"");
    static const $DESCRIPTOR(k_opacity, "\" opacity=\"0.");
    static const $DESCRIPTOR(k_zero, "0");
    static const $DESCRIPTOR(k_class, "\" class=\"");
    static const $DESCRIPTOR(k_sq, "sq");
    static const $DESCRIPTOR(k_sq_hl, "sq hl");
    static const $DESCRIPTOR(k_hl, "hl");
    static const $DESCRIPTOR(k_pen, "\" data-i=\"");
    static const $DESCRIPTOR(k_end, "\"/>\n");
    const one_node *c;
    if (!n || depth > DEPTH_MAX) return 1;
    if (n->kind == ONE_INK_STROKE) {
        const one_stroke *st = &n->stroke;
        uint32_t i, m = st->n == 1 ? 2u : st->n;
        char rgb[6];
        struct dsc$descriptor hex;
        /* a stroke whose table does not hold its points is left out (as
         * ink_box does) */
        if (!st->n || arr_count(&st->xy) < 2u * (size_t) st->n) return 1;
        if (!buf_append(out, &k_line)) return 0;
        for (i = 0; i < m; i++) {
            uint32_t j = i < st->n ? i : 0;
            if ((i && !buf_append(out, &k_space)) ||
                !buf_append_u64(out, (uint64_t) ((int64_t) arr_int(&st->xy, 2u * j) - x0)) ||
                !buf_append(out, &k_comma) ||
                !buf_append_u64(out, (uint64_t) ((int64_t) arr_int(&st->xy, 2u * j + 1u) - y0)))
                return 0;
        }
        dsc_view(&hex, rgb, sizeof rgb);
        rgb_hex(&hex, 0, st->colour);
        if (!buf_append(out, &k_colour) || !buf_append(out, &hex) || !buf_append(out, &k_width) ||
            !buf_append_u64(out, (uint64_t) ink_pen(st)))
            return 0;
        if (st->transparency) {
            /* opacity in hundredths, written "0.nn" */
            unsigned pct = ((255u - st->transparency) * 100u + 127u) / 255u;
            if (!(buf_append(out, &k_opacity) && (pct >= 10 || buf_append(out, &k_zero)) &&
                  buf_append_u64(out, pct)))
                return 0;
        }
        if (st->tip == 1 || st->rop == INK_ROP_MASK) {
            if (!(buf_append(out, &k_class) &&
                  buf_append(out, st->tip != 1 ? &k_hl : st->rop == INK_ROP_MASK ? &k_sq_hl : &k_sq)))
                return 0;
        }
        /* the pen as the file has it (the sides whole HIMETRIC, as the
         * drawing's own numbers are) */
        if (marks && !(buf_append(out, &k_pen) && buf_append_u64(out, (uint64_t) ink_side(st->width)) &&
                       buf_append(out, &k_space) && buf_append_u64(out, (uint64_t) ink_side(st->height)) &&
                       buf_append(out, &k_space) && buf_append_u64(out, st->tip) && buf_append(out, &k_space) &&
                       buf_append_u64(out, st->transparency) && buf_append(out, &k_space) &&
                       buf_append_u64(out, st->rop)))
            return 0;
        return buf_append(out, &k_end);
    }
    for (c = n->first_child; c; c = c->next)
        if (!ink_lines(out, c, x0, y0, marks, depth + 1)) return 0;
    return 1;
}

/*
* Function: ink_svg
*
* Description: Appends the ink container n as an inline <svg> of its strokes,
*              or nothing if none has points. The drawing's coordinates are the
*              strokes' own, HIMETRIC from the corner of their box (ink_box),
*              and the <svg> is sized in CSS pixels to that box times the
*              container's scale: the browser does the scaling, the points are
*              written as the whole numbers they are. placed: the drawing is
*              put on the page canvas at the container's offset plus the box's
*              corner (the points are on the page, onemodel.h); otherwise it
*              stands where it is met (ink inside an outline). A drawing all of
*              whose strokes are highlighters of OneNote for Windows is marked
*              "hl" (ink_mask, ink_lines say why).
*
*              What the editing page may change (a section read from the server
*              packaging or a cobalt answer): a drawing on the page, placed,
*              says its container (data-o, the identity a change takes it away
*              by: onepkg.h, one_pkg_ink) and where its points are on the page
*              (data-b: the page HIMETRIC of the drawing's corner, x and y, and
*              the container's scale in x and y in thousandths) - a point x, y
*              of the drawing is at x0 + x * sx / 1000, y0 + y * sy / 1000 -,
*              and each stroke its pen (ink_lines). Ink inside an outline is
*              not the page's to change and says nothing. z: where a drawing
*              placed lies on the others (z-index), 0 for where it is written
*              (page_stacked says when).
*
*              Why SVG is safe here. The view's policy allows no script and
*              loads nothing (app.c, h_document); an inline <svg> is markup of
*              the page, not a resource, and every byte of it is written here
*              and in ink_lines - numbers and constants, nothing from the file
*              as text.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       n          one_node *  const           IN
*       placed     int         -               IN
*       z          uint64_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       The container and its place for the editing page (data-o, data-b); hl
*   2026-12-21  Bruli       Claude       Where a drawing placed lies on the others (z), when the page says
*
* Copyright: (C) Bruli, 2026
*
*/
static int ink_svg(buf *out, const one_node *n, int placed, uint64_t z)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_svg_open, "<svg class=\"ink");
    static const $DESCRIPTOR(k_hl, " hl");
    static const $DESCRIPTOR(k_box, " data-o=\"");
    static const $DESCRIPTOR(k_at, " data-b=\"");
    static const $DESCRIPTOR(k_q, "\"");
    static const $DESCRIPTOR(k_svg, " viewBox=\"0 0 ");
    static const $DESCRIPTOR(k_space, " ");
    static const $DESCRIPTOR(k_style, "\" preserveAspectRatio=\"none\" style=\"");
    static const $DESCRIPTOR(k_margin, "margin:");
    static const $DESCRIPTOR(k_px_0, "px 0 0 ");
    static const $DESCRIPTOR(k_px_sep, "px;");
    static const $DESCRIPTOR(k_z, "z-index:");
    static const $DESCRIPTOR(k_sep, ";");
    static const $DESCRIPTOR(k_width, "width:");
    static const $DESCRIPTOR(k_height, "px;height:");
    static const $DESCRIPTOR(k_open_end, "px\">\n");
    static const $DESCRIPTOR(k_svg_end, "</svg>\n");
    inkbox box;
    double sx = n->ink_sx, sy = n->ink_sy, ox, oy;
    uint64_t w, h;
    size_t drawn = 0, masked = 0;
    /* the page's to change: a container on the page, of a section the
     * editing page can change */
    int marks = placed && n->src_decl_id == ONE_DECL_PKG;
    mem_fill(&box, 0, sizeof box);
    ink_box(n, &box, 0);
    if (!box.count) return 1;
    ink_mask(n, &drawn, &masked, 0);
    /* a scale that is not a number of sense (none, 0, a NaN, a
     * hundredfold) is taken as none */
    if (!(sx > 0.0 && sx < 100.0)) sx = 1.0;
    if (!(sy > 0.0 && sy < 100.0)) sy = 1.0;
    w = (uint64_t) (box.x1 - box.x0);
    h = (uint64_t) (box.y1 - box.y0);
    /* the drawing's corner on the page in HIMETRIC: the container's
     * offset and the box's corner at the container's scale (never left of
     * or above the page's corner, where the page draws nothing) */
    ox = (n->pos.has_x ? (double) n->pos.x * HALF_INCH_HM : 0.0) + (double) box.x0 * sx;
    oy = (n->pos.has_y ? (double) n->pos.y * HALF_INCH_HM : 0.0) + (double) box.y0 * sy;
    if (!(buf_append(out, &k_svg_open) && (drawn == 0 || drawn != masked || buf_append(out, &k_hl)) &&
          buf_append(out, &k_q)))
        return 0;
    if (marks && !(id_attr(out, &k_box, n) && buf_append(out, &k_at) &&
                   buf_append_u64(out, ox > 0.0 ? (uint64_t) (ox + 0.5) : 0u) && buf_append(out, &k_space) &&
                   buf_append_u64(out, oy > 0.0 ? (uint64_t) (oy + 0.5) : 0u) && buf_append(out, &k_space) &&
                   buf_append_u64(out, (uint64_t) (sx * 1000.0 + 0.5)) && buf_append(out, &k_space) &&
                   buf_append_u64(out, (uint64_t) (sy * 1000.0 + 0.5)) && buf_append(out, &k_q)))
        return 0;
    if (!(buf_append(out, &k_svg) && buf_append_u64(out, w) && buf_append(out, &k_space) &&
          buf_append_u64(out, h) && buf_append(out, &k_style)))
        return 0;
    if (placed) {
        double left = (n->pos.has_x ? (double) n->pos.x * HALF_INCH_PX : 0.0) + (double) box.x0 * sx / HIMETRIC_PX;
        double top = (n->pos.has_y ? (double) n->pos.y * HALF_INCH_PX : 0.0) + (double) box.y0 * sy / HIMETRIC_PX;
        if (!(buf_append(out, &k_margin) && buf_append_u64(out, px_round(top)) && buf_append(out, &k_px_0) &&
              buf_append_u64(out, px_round(left)) && buf_append(out, &k_px_sep)))
            return 0;
        /* where on the others it lies, when the page's order is not the
         * order the view writes (page_stacked) */
        if (z && !(buf_append(out, &k_z) && buf_append_u64(out, z) && buf_append(out, &k_sep))) return 0;
    }
    {
        /* never 0: the box is at least a pen wide, but a scale can make
         * that less than half a pixel */
        uint64_t wpx = px_round((double) w * sx / HIMETRIC_PX), hpx = px_round((double) h * sy / HIMETRIC_PX);
        if (!(buf_append(out, &k_width) && buf_append_u64(out, wpx ? wpx : 1u) && buf_append(out, &k_height) &&
              buf_append_u64(out, hpx ? hpx : 1u) && buf_append(out, &k_open_end)))
            return 0;
    }
    return ink_lines(out, n, box.x0, box.y0, marks, 0) && buf_append(out, &k_svg_end);
}

static int items(buf *out, const one_node *n, int depth, const one_node *el, unsigned level, uint32_t num,
                 int rich, const one_node **au);

/*
* Function: col_width
*
* Description: The width of column i of the table t as its TableColumnWidths
*              holds it (onemodel.h: a count of columns in a byte, then each
*              width, a float of four bytes, least significant first, in
*              half-inches) - the width of what a cell of the column holds; the
*              caller has checked that the value holds column i. A width that
*              is no number or less than nothing is 0.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       t          one_node *  const           IN
*       i          size_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (tables)
*   2026-12-23  Bruli       Claude       The width as the file has it; col_px and col_html make of it what they need
*
* Copyright: (C) Bruli, 2026
*
*/
static float col_width(const one_node *t, size_t i)
{
    uint32_t bits = rd_le32(&t->tbl_widths, 1u + 4u * i);
    float f;
    mem_move(&f, &bits, sizeof f);
    return f > 0.0f ? f : 0.0f;
}

/*
* Function: col_px
*
* Description: How wide column i of the table t is drawn, in CSS pixels, from
*              grid line to grid line: the width of what its cells hold
*              (col_width) and the frame of a cell around it (CELL_FRAME_PX),
*              to the nearest pixel; PX_MAX at most.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       t          one_node *  const           IN
*       i          size_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (tables)
*   2026-12-23  Bruli       Claude       A column is its cells' width and a cell's frame, as OneNote draws it
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t col_px(const one_node *t, size_t i)
{
    float px = col_width(t, i) * HALF_INCH_PX + CELL_FRAME_PX + 0.5f;
    return px < (float) PX_MAX ? (uint64_t) px : PX_MAX;
}

/*
* Function: col_html
*
* Description: Appends column i of the table t to its <colgroup>: how wide it
*              is drawn (col_px), and the width the file has for it in
*              thousandths of a half-inch (data-w, "1.031") - what the editing
*              page sends back for a column it did not widen, so that a table
*              saved again keeps its widths and does not take on the rounded
*              pixels of a screen. 1, or 0 if out did not take it.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       t          one_node *  const           IN
*       i          size_t      -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (a column's own width for the editing page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int col_html(buf *out, const one_node *t, size_t i)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_col, "<col style=\"width:");
    static const $DESCRIPTOR(k_w, "px\" data-w=\"");
    static const $DESCRIPTOR(k_point, ".");
    static const $DESCRIPTOR(k_zero, "0");
    static const $DESCRIPTOR(k_end, "\">");
    float f = col_width(t, i);
    /* thousandths of a half-inch; a width past PX_MAX pixels is PX_MAX */
    uint64_t th = f * HALF_INCH_PX < (float) PX_MAX ? (uint64_t) (f * 1000.0f + 0.5f)
                                                    : (uint64_t) PX_MAX * 1000u / (uint64_t) HALF_INCH_PX;
    return buf_append(out, &k_col) && buf_append_u64(out, col_px(t, i)) && buf_append(out, &k_w) &&
           buf_append_u64(out, th / 1000u) && buf_append(out, &k_point) &&
           (th % 1000u >= 100u || buf_append(out, &k_zero)) && (th % 1000u >= 10u || buf_append(out, &k_zero)) &&
           buf_append_u64(out, th % 1000u) && buf_append(out, &k_end);
}

/*
* Function: table_html
*
* Description: Appends the table t - the content of a paragraph of level level
*              (1 at the outline's edge) - as OneNote shows it: a <table>, its
*              borders where the file shows them (TableBordersVisible; "nb"
*              where not), each column as wide as the file says its cells are
*              and a cell's frame more (TableColumnWidths, half-inches; col_px:
*              as wide at least, wider where what a cell holds needs it, as
*              OneNote widens a column that is not locked), each cell with its
*              shading and its paragraphs as an outline's (items, each cell's
*              own levels from 1; who wrote them is not shown in a cell; who
*              put the table there or changed it last - its element el's - is
*              shown beside it, as a paragraph's: author_attrs). rich: the
*              editing page may rewrite the outline (outline_simple) - the
*              table says its identity (data-t) and level (data-l), its cells'
*              paragraphs theirs, as an outline's do.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       out        buf *        -               IN/OUT
*       t          one_node *   const           IN
*       depth      int          -               IN
*       el         one_node *   const           IN
*       level      unsigned     -               IN
*       rich       int          -               IN
*       au         one_node **  const           IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (tables)
*   2026-12-21  Bruli       Claude       Who put the table there or changed it last (author_attrs)
*   2026-12-22  Bruli       Claude       Its note tags
*   2026-12-23  Bruli       Claude       A column is its cells' width and a cell's frame (col_html)
*
* Copyright: (C) Bruli, 2026
*
*/
static int table_html(buf *out, const one_node *t, int depth, const one_node *el, unsigned level, int rich,
                      const one_node **au)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_open, "<table class=\"tb");
    static const $DESCRIPTOR(k_nb, " nb");
    static const $DESCRIPTOR(k_q, "\"");
    static const $DESCRIPTOR(k_id, " data-t=\"");
    static const $DESCRIPTOR(k_level, " data-l=\"");
    static const $DESCRIPTOR(k_margin, " style=\"margin-left:");
    static const $DESCRIPTOR(k_px, "px;");
    static const $DESCRIPTOR(k_gt, ">");
    static const $DESCRIPTOR(k_cols, "<colgroup>");
    static const $DESCRIPTOR(k_cols_end, "</colgroup>\n");
    static const $DESCRIPTOR(k_tr, "<tr>");
    static const $DESCRIPTOR(k_tr_end, "</tr>\n");
    static const $DESCRIPTOR(k_td, "<td>");
    static const $DESCRIPTOR(k_td_shade, "<td style=\"background:");
    static const $DESCRIPTOR(k_td_shade_end, "\">");
    static const $DESCRIPTOR(k_td_end, "</td>");
    static const $DESCRIPTOR(k_end, "</table>\n");
    const one_node *r, *c;
    size_t i, ncols = t->tbl_widths.dsc64$q_length ? rd_u8(&t->tbl_widths, 0) : 0;
    int ok = buf_append(out, &k_open) && (t->tbl_borders || buf_append(out, &k_nb)) && buf_append(out, &k_q);
    if (ok && rich && level)
        ok = id_attr(out, &k_id, t) && buf_append(out, &k_level) && buf_append_u64(out, level) && buf_append(out, &k_q);
    /* its note tags, and its indent */
    ok = ok && (!level || tag_attr(out, t));
    if (ok && (level > 1u || (level && t->ntags)))
        ok = buf_append(out, &k_margin) && buf_append_u64(out, (uint64_t) (level - 1u) * LEVEL_PX) &&
             buf_append(out, &k_px) && tag_css(out, t) && buf_append(out, &k_q);
    /* who put the table there or changed it last: its element's, as a
     * paragraph's (author_attrs) */
    if (ok && level && el && au) ok = author_attrs(out, el, au);
    ok = ok && buf_append(out, &k_gt);
    /* the widths the file has room for: a count, then a float each */
    if (ok && ncols && 1u + 4u * ncols <= t->tbl_widths.dsc64$q_length) {
        ok = buf_append(out, &k_cols);
        for (i = 0; ok && i < ncols; i++) ok = col_html(out, t, i);
        ok = ok && buf_append(out, &k_cols_end);
    }
    for (r = t->first_child; ok && r; r = r->next) {
        ok = r->kind != ONE_TABLE_ROW || buf_append(out, &k_tr);
        for (c = r->first_child; ok && r->kind == ONE_TABLE_ROW && c; c = c->next) {
            if (c->kind == ONE_TABLE_CELL && c->has_shade)
                ok = buf_append(out, &k_td_shade) && css_colour(out, c->shade) && buf_append(out, &k_td_shade_end);
            else if (c->kind == ONE_TABLE_CELL)
                ok = buf_append(out, &k_td);
            ok = ok && (c->kind != ONE_TABLE_CELL ||
                        (items(out, c, depth + 3, (const one_node *) 0, 0u, 0u, rich, au) &&
                         buf_append(out, &k_td_end)));
        }
        ok = ok && (r->kind != ONE_TABLE_ROW || buf_append(out, &k_tr_end));
    }
    return ok && buf_append(out, &k_end);
}

/*
* Function: items
*
* Description: Appends what n holds as the paragraphs and pictures of a box, in
*              document order: a run as a paragraph (an empty one as an empty
*              line) with its look (para_open, runs_append), a picture as an
*              <img> at its display size - in an outline as a paragraph of its
*              own, with who put it there -, an ink container as its drawing
*              (ink_svg) where it stands. el is the element whose content n is
*              (NULL outside one), level its depth in its outline (1 at the
*              outline's edge, or a table's cell's; 0 outside an outline); a
*              table as table_html writes it; num its place among the numbered
*              list items before it under the same parent (a number list counts
*              on while its items follow each other). rich: the outline's
*              paragraphs may be rewritten by the editing page (outline_simple)
*              - their level, style and list, and a picture's identity (data-c)
*              and level, go into the markup for it. au: the element of the
*              outline's last marked paragraph, for who wrote each (para_open);
*              the caller sets it to NULL for each outline.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       out        buf *        -               IN/OUT
*       n          one_node *   const           IN
*       depth      int          -               IN
*       el         one_node *   const           IN
*       level      unsigned     -               IN
*       num        uint32_t     -               IN
*       rich       int          -               IN
*       au         one_node **  const           IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-06  Bruli       Claude       Ink drawn; sizes in half-inches
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Runs, styles, lists and levels shown; what the editor rewrites marked
*   2026-12-18  Bruli       Claude       One course: no early return (rule 17)
*   2026-12-20  Bruli       Claude       Passes the author of the paragraph before to para_open
*   2026-12-21  Bruli       Claude       A table (table_html); a cell's paragraphs from level 1
*   2026-12-21  Bruli       Claude       A picture in an outline a "pic" paragraph, with who put it there
*   2026-12-22  Bruli       Claude       A picture OneNote for Windows does not show marked (data-r)
*   2026-12-22  Bruli       Claude       A picture's alignment in its paragraph
*   2026-12-22  Bruli       Claude       A picture's note tags
*   2026-12-22  Bruli       Claude       An element as many levels below its parent as it says
*
* Copyright: (C) Bruli, 2026
*
*/
static int items(buf *out, const one_node *n, int depth, const one_node *el, unsigned level, uint32_t num,
                 int rich, const one_node **au)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_p_end, "</p>\n");
    static const $DESCRIPTOR(k_img, "<img alt=\"\"");
    static const $DESCRIPTOR(k_lost, " data-r=\"");
    static const $DESCRIPTOR(k_pic, " data-c=\"");
    static const $DESCRIPTOR(k_pic_level, " data-l=\"");
    static const $DESCRIPTOR(k_q, "\"");
    static const $DESCRIPTOR(k_src, " src=\"data:");
    static const $DESCRIPTOR(k_b64, ";base64,");
    static const $DESCRIPTOR(k_size, "\" style=\"width:");
    static const $DESCRIPTOR(k_h, "px;height:");
    static const $DESCRIPTOR(k_px_end, "px\">\n");
    static const $DESCRIPTOR(k_end, "\">\n");
    static const $DESCRIPTOR(k_pic_open, "<p class=\"pic\"");
    static const $DESCRIPTOR(k_pic_align, " data-al=\"");
    static const $DESCRIPTOR(k_pic_margin, " style=\"margin-left:");
    static const $DESCRIPTOR(k_pic_px, "px;");
    static const $DESCRIPTOR(k_gt, ">");
    static const $DESCRIPTOR(k_img_px_end, "px\">");
    static const $DESCRIPTOR(k_img_end, "\">");
    static const $DESCRIPTOR(k_pic_end, "</p>\n");
    const one_node *c;
    uint32_t seq = 0;
    int ok = 1;
    /* nothing, or nesting deeper than is drawn: nothing to show; ink: its
     * drawing, whose strokes are its children (ink_svg walks them) */
    if (n && depth <= DEPTH_MAX && n->kind == ONE_INK) {
        ok = ink_svg(out, n, 0, 0u);
    } else if (n && depth <= DEPTH_MAX && n->kind == ONE_TABLE) {
        ok = table_html(out, n, depth, el, level, rich, au);
    } else if (n && depth <= DEPTH_MAX) {
        if (n->kind == ONE_RICH_TEXT) {
            /* an empty paragraph is an empty line, as on OneNote's page: the
             * real pages keep one between two pictures, and without it they
             * would touch */
            uint64_t m = shown_len(&n->text);
            ok = para_open(out, n, el, level, num, au) && (m ? runs_append(out, n, m) : buf_append(out, &k_br)) &&
                 buf_append(out, &k_p_end);
        } else if (n->kind == ONE_IMAGE && n->image.dsc64$q_length && shown_mime(n->image_mime)) {
            /* in an outline a picture is a paragraph (its element's: who
             * put it there, as OneNote shows it - author_attrs): a "pic"
             * paragraph around the <img>, its identity (data-c) and level
             * for the editing page where it may rewrite the outline; on
             * the page itself the <img> alone */
            uint64_t w = n->pos.has_w ? px_of(n->pos.w) : 0, h = n->pos.has_h ? px_of(n->pos.h) : 0;
            if (level) {
                ok = buf_append(out, &k_pic_open) && tag_attr(out, n) &&
                     (!rich || (id_attr(out, &k_pic, n) && buf_append(out, &k_pic_level) && buf_append_u64(out, level) &&
                                buf_append(out, &k_q))) &&
                     (n->align == ONE_ALIGN_LEFT ||
                      (buf_append(out, &k_pic_align) && buf_append_u64(out, n->align) && buf_append(out, &k_q))) &&
                     buf_append(out, &k_pic_margin) && buf_append_u64(out, (uint64_t) (level - 1u) * LEVEL_PX) &&
                     buf_append(out, &k_pic_px) && tag_css(out, n) && buf_append(out, &k_q) &&
                     (!el || !au || author_attrs(out, el, au)) && buf_append(out, &k_gt);
            }
            /* one whose file OneNote for Windows does not find says so, with
             * the identity the editing page has it repaired by (web/
             * onenote.js, "a picture OneNote does not show") */
            ok = ok && buf_append(out, &k_img) &&
                 (!n->image_lost || n->src_decl_id != ONE_DECL_PKG || id_attr(out, &k_lost, n)) &&
                 buf_append(out, &k_src) && buf_append(out, shown_mime(n->image_mime)) &&
                 buf_append(out, &k_b64) && b64_data(out, &n->image) &&
                 (w && h ? buf_append(out, &k_size) && buf_append_u64(out, w) && buf_append(out, &k_h) &&
                               buf_append_u64(out, h) && buf_append(out, level ? &k_img_px_end : &k_px_end)
                         : buf_append(out, level ? &k_img_end : &k_end)) &&
                 (!level || buf_append(out, &k_pic_end));
        }
        for (c = n->first_child; ok && c; c = c->next) {
            if (c->kind == ONE_OUTLINE_ELEMENT &&
                (n->kind == ONE_OUTLINE || n->kind == ONE_OUTLINE_ELEMENT || n->kind == ONE_TABLE_CELL)) {
                /* an element: its content at its level - as many below its
                 * parent's as it says, nearly always one; an outline's and a
                 * cell's own from 1 -, a number counting on from the numbered
                 * item just before it */
                seq = c->list == ONE_LIST_NUMBER ? seq + 1u : 0u;
                ok = items(out, c, depth + 1, c, (n->kind == ONE_OUTLINE_ELEMENT ? level : 0u) + c->step, seq, rich,
                           au);
            } else {
                ok = items(out, c, depth + 1, el, level, num, rich, au);
            }
        }
    }
    return ok;
}

/*
* Function: first_shown_run
*
* Description: The first run under n that a reader would see (not empty once
*              trimmed), or NULL.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*       depth      int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static const one_node *first_shown_run(const one_node *n, int depth)
{
    const one_node *c, *r;
    if (!n || depth > DEPTH_MAX) return NULL;
    if (n->kind == ONE_RICH_TEXT && shown_len(&n->text)) return n;
    for (c = n->first_child; c; c = c->next)
        if ((r = first_shown_run(c, depth + 1)) != NULL) return r;
    return NULL;
}

/*
* Function: has_picture
*
* Description: 1 if the subtree n holds a picture this view draws (shown_mime),
*              else 0.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*       depth      int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static int has_picture(const one_node *n, int depth)
{
    const one_node *c;
    if (!n || depth > DEPTH_MAX) return 0;
    if (n->kind == ONE_IMAGE && n->image.dsc64$q_length && shown_mime(n->image_mime)) return 1;
    for (c = n->first_child; c; c = c->next)
        if (has_picture(c, depth + 1)) return 1;
    return 0;
}

/*
* Function: title_rest
*
* Description: Appends the runs of the title block n other than its heading run
*              - the date and the time OneNote writes under a page's title -
*              each a <span> of a line under the heading (the style puts the
*              gap between them, as wide as OneNote Online's); *first says
*              whether one has been written yet (it opens the line then). The
*              caller closes the line if one was opened.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       n          one_node *  const           IN
*       heading    one_node *  const           IN
*       first      int *       -               IN/OUT
*       depth      int         -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-06  Bruli       Claude       Each run a span (the gap is the style's)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int title_rest(buf *out, const one_node *n, const one_node *heading, int *first, int depth)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_when, "<p class=\"when\"><span>");
    static const $DESCRIPTOR(k_next, "</span><span>");
    const one_node *c;
    if (!n || depth > DEPTH_MAX) return 1;
    if (n->kind == ONE_RICH_TEXT && n != heading && shown_len(&n->text)) {
        if (!buf_append(out, *first ? &k_when : &k_next)) return 0;
        *first = 0;
        if (!text_append(out, &n->text, shown_len(&n->text))) return 0;
    }
    for (c = n->first_child; c; c = c->next)
        if (!title_rest(out, c, heading, first, depth + 1)) return 0;
    return 1;
}

/*
* Function: page_title
*
* Description: The title block of page (its child of kind ONE_TITLE), or NULL
*              if it has none.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       page       one_node *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New: the page list needs it too
*
* Copyright: (C) Bruli, 2026
*
*/
static const one_node *page_title(const one_node *page)
{
    const one_node *c;
    for (c = page->first_child; c; c = c->next)
        if (c->kind == ONE_TITLE) return c;
    return (const one_node *) 0;
}

/*
* Function: ink_shown
*
* Description: 1 if the subtree n holds a stroke that is drawn, else 0.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ink_shown(const one_node *n)
{
    inkbox box;
    mem_fill(&box, 0, sizeof box);
    ink_box(n, &box, 0);
    return box.count != 0;
}

/*
* Function: place
*
* Description: Appends "margin:<y>px 0 0 <x>px" for a point x, y in
*              half-inches: where on the page canvas an element begins (the
*              canvas lays every element in one cell of a grid, and its top and
*              left margins are what place it - onehtml.h says why).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       out        buf *     -               IN/OUT
*       x          float     -               IN
*       y          float     -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the page as a canvas)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int place(buf *out, float x, float y)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_margin, "margin:");
    static const $DESCRIPTOR(k_px_0, "px 0 0 ");
    static const $DESCRIPTOR(k_px, "px");
    return buf_append(out, &k_margin) && buf_append_u64(out, px_of(y)) && buf_append(out, &k_px_0) &&
           buf_append_u64(out, px_of(x)) && buf_append(out, &k_px);
}

/*
* Function: box_shown
*
* Description: 1 if the element c of a page shows something a reader would see
*              - text, a picture, ink -, else 0: an empty outline has no box.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       c          one_node *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (taken out of page_html)
*
* Copyright: (C) Bruli, 2026
*
*/
static int box_shown(const one_node *c)
{
    return first_shown_run(c, 0) || has_picture(c, 0) || ink_shown(c);
}

/*
* Function: next_box
*
* Description: The element of page that is written next as a box (an outline, a
*              picture - not the title, not ink): the one with the smallest
*              vertical offset, and of two at one offset the earlier child,
*              after the one at *y, *i (its offset in pixels and its place
*              among the children from 0) - or the first of all if first; *y
*              and *i become the one found's. NULL after the last. The order of
*              their vertical offset is the order a reader and a screen reader
*              take them in; finding the next one each time allocates no list,
*              and a page has tens of elements, not thousands.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       page       one_node *  const           IN
*       title      one_node *  const           IN
*       first      int         -               IN
*       y          uint64_t *  -               IN/OUT
*       i          uint64_t *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (taken out of page_html)
*
* Copyright: (C) Bruli, 2026
*
*/
static const one_node *next_box(const one_node *page, const one_node *title, int first, uint64_t *y,
                                uint64_t *i)
{
    const one_node *c, *next = (const one_node *) 0;
    uint64_t last_y = *y, last_i = *i, next_y = 0, next_i = 0, k = 0, cy;
    for (c = page->first_child; c; c = c->next, k++) {
        cy = c->pos.has_y ? px_of(c->pos.y) : 0;
        if (c != title && c->kind != ONE_INK && (first || cy > last_y || (cy == last_y && k > last_i)) &&
            (!next || cy < next_y || (cy == next_y && k < next_i))) {
            next = c;
            next_y = cy;
            next_i = k;
        }
    }
    if (next) {
        *y = next_y;
        *i = next_i;
    }
    return next;
}

/*
* Function: page_stacked
*
* Description: 1 if what lies on page does not lie in the order the view writes
*              it - the boxes by their vertical offset (next_box), then the ink
*              -, else 0. What lies on a page lies in the order of the page's
*              children, each on top of those before it ([MS-ONE] 2.1.12): ink
*              drawn later on text written earlier, but also what Arrange moved
*              (onepkg.h, one_pkg_arrange). Where the two orders differ the
*              view says each element's place among the children (z-index, from
*              1) - only then, so that a page in its usual order is written as
*              before. The title is none of them: the page holds it apart
*              (StructureElementChildNodes), and whether a file lists that
*              before or after the children (OneNote for Windows did both) says
*              nothing of where it lies; the view writes it first, under
*              everything, and says nothing of it.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       page       one_node *  const           IN
*       title      one_node *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the page's order: Arrange)
*   2026-12-21  Bruli       Claude       The title left out: a file lists it before or after the children
*
* Copyright: (C) Bruli, 2026
*
*/
static int page_stacked(const one_node *page, const one_node *title)
{
    const one_node *c;
    uint64_t y = 0, i = 0, last = 0, k = 1;
    int natural = 1;
    for (c = next_box(page, title, 1, &y, &i); c; c = next_box(page, title, 0, &y, &i)) {
        if (box_shown(c)) {
            natural = natural && i + 1u > last;
            last = i + 1u;
        }
    }
    for (c = page->first_child; c; c = c->next, k++) {
        if (c->kind == ONE_INK && ink_shown(c)) {
            natural = natural && k > last;
            last = k;
        }
    }
    return !natural;
}

/*
* Function: box_html
*
* Description: Appends the element c of a page - an outline, a picture - as a
*              box where the file puts it, with what it holds (items). An
*              outline is as wide as the file says (LayoutMaxWidth) and wider
*              where a picture or a table in it is: Microsoft's Office Online
*              Server shows an outline as wide as what does not fit in it, with
*              its text running to that width (seen on a page whose outline the
*              file gives 421 pixels and whose widest picture has 650), and the
*              view does the same. So an outline's width is the least one
*              (min-width), and the style sheet keeps the text from widening it
*              (the class w; app.c); a picture's is its own. What the editing
*              page may change through cobalt (a section read from the server
*              packaging or a cobalt answer): an outline it can rebuild
*              (outline_simple) says its identity, to rewrite it or take it
*              away (data-o); a picture on the page its identity, to take it
*              away or move it (data-p). z: where the box lies on the others
*              (z-index), 0 for where it is written (page_stacked says when).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       c          one_node *  const           IN
*       z          uint64_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (taken out of page_html; where it lies)
*   2026-12-22  Bruli       Claude       An outline deeper than the editor goes is none it rewrites (levels_fit)
*   2026-12-22  Bruli       Claude       As wide as the file says at least: a picture or table widens it (class w)
*   2026-12-22  Bruli       Claude       Its description names where the widened outline was seen (Office Online Server)
*   2026-12-22  Bruli       Claude       Says where the widened outline was seen: Office Online Server
*
* Copyright: (C) Bruli, 2026
*
*/
static int box_html(buf *out, const one_node *c, uint64_t z)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_el, "<div class=\"el\"");
    static const $DESCRIPTOR(k_el_wide, "<div class=\"el w\"");
    static const $DESCRIPTOR(k_el_outline, " data-o=\"");
    static const $DESCRIPTOR(k_el_picture, " data-p=\"");
    static const $DESCRIPTOR(k_el_style, " style=\"");
    static const $DESCRIPTOR(k_z, ";z-index:");
    static const $DESCRIPTOR(k_w, ";width:");
    static const $DESCRIPTOR(k_min_w, ";min-width:");
    static const $DESCRIPTOR(k_px_end, "px\">\n");
    static const $DESCRIPTOR(k_open_end, "\">\n");
    static const $DESCRIPTOR(k_div_end, "</div>\n");
    const one_node *au = (const one_node *) 0;
    int rich = c->src_decl_id == ONE_DECL_PKG && c->kind == ONE_OUTLINE && outline_simple(c, 0) && levels_fit(c, 0u, 0);
    int wide = c->pos.has_w && px_of(c->pos.w);
    /* an outline's width is the least it has; a picture's is its own */
    int grows = wide && c->kind == ONE_OUTLINE;
    if (!buf_append(out, grows ? &k_el_wide : &k_el)) return 0;
    if (rich && !id_attr(out, &k_el_outline, c)) return 0;
    if (c->src_decl_id == ONE_DECL_PKG && c->kind == ONE_IMAGE && !id_attr(out, &k_el_picture, c)) return 0;
    if (!(buf_append(out, &k_el_style) &&
          place(out, c->pos.has_x ? c->pos.x : 0.0f, c->pos.has_y ? c->pos.y : 0.0f)))
        return 0;
    if (z && !(buf_append(out, &k_z) && buf_append_u64(out, z))) return 0;
    if (wide) {
        if (!(buf_append(out, grows ? &k_min_w : &k_w) && buf_append_u64(out, px_of(c->pos.w)) &&
              buf_append(out, &k_px_end)))
            return 0;
    } else if (!buf_append(out, &k_open_end)) {
        return 0;
    }
    /* each outline's authors from its first paragraph on (para_open) */
    return items(out, c, 0, (const one_node *) 0, 0u, 0u, rich, &au) && buf_append(out, &k_div_end);
}

/* ---- the fonts of a section, marked for the server ---------------------------
 *
 * A text names its font twice (css_fmt): the family, and the family as a
 * rule declares it. For a font the server has, the server's stylesheet has
 * that rule. For any other font the page itself has to bring it - a guess
 * that finds the font on the reader's machine by its full name, which with
 * nearly every font is the family's name (onefont.h says why a font that
 * is installed is otherwise not found by the browsers on Windows). Which
 * of the two it is the worker cannot know: it has the file and nothing of
 * the server. So it writes, after the pages of a section and inside a
 * version's page, a <style> element with a mark for each font the texts
 * name, and the server puts the rule in the mark's place, or nothing
 * (app.c, one_place). The name in a mark is one fmt_font let through:
 * letters, digits, spaces, hyphens and underscores. */

/*
* Function: fonts_note
*
* Description: Notes the font of the format f in marks, as its mark for the
*              server (ONE_FONT_MARK, the name, ONE_FONT_MARK_END): once for
*              each name, and no more of them than FONTS_BYTES hold. A format
*              without a font, or with one whose name a page cannot carry
*              (fmt_font), adds nothing. 1, or 0 if marks did not take it.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       marks      buf *      -               IN/OUT
*       f          one_fmt *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if marks is not
*               a valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (a font the reader has installed is found by its name)
*
* Copyright: (C) Bruli, 2026
*
*/
static int fonts_note(buf *marks, const one_fmt *f)
{
    BLK_IN(marks, buf);
    static const $DESCRIPTOR(k_mark, ONE_FONT_MARK);
    static const $DESCRIPTOR(k_end, ONE_FONT_MARK_END);
    struct dsc$descriptor name;
    $DESCRIPTOR_D(mark);
    int ok = 1;
    if (fmt_font(f, &name)) {
        /* a whole mark is looked for, so a name that is the end of a
         * longer one is not taken for it */
        ok = $VMS_STATUS_SUCCESS(str$concat(&mark, &k_mark, &name, &k_end, DSC_END));
        if (ok && marks->d.dsc64$q_length + mark.dsc$w_length <= FONTS_BYTES &&
            dsc64_find(&marks->d, 0, &mark) == DSC64_NONE)
            ok = buf_append(marks, &mark);
    }
    str$free1_dx(&mark);
    return ok;
}

/*
* Function: fonts_of
*
* Description: Notes in marks (fonts_note) every font that n and what is below
*              it name: a paragraph's style and the formats of its runs - the
*              two places css_fmt writes a font from. More than the view shows
*              does no harm (a mark for a font no text of the page is drawn
*              with is a rule nothing asks for). Nesting deeper than DEPTH_MAX
*              is not looked at, as it is not drawn. 1, or 0 if marks did not
*              take a mark.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       marks      buf *       -               IN/OUT
*       n          one_node *  const           IN
*       depth      int         -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if marks is not
*               a valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (a font the reader has installed is found by its name)
*
* Copyright: (C) Bruli, 2026
*
*/
static int fonts_of(buf *marks, const one_node *n, int depth)
{
    BLK_IN(marks, buf);
    const one_node *c;
    one_fmt f;
    uint32_t k;
    int ok = 1;
    if (!n || depth > DEPTH_MAX) return 1;
    if (n->has_pstyle) ok = fonts_note(marks, &n->pstyle);
    for (k = 0; ok && k < n->nruns; k++) {
        arr_get(&f, sizeof f, &n->run_fmts, k);
        ok = fonts_note(marks, &f);
    }
    for (c = n->first_child; ok && c; c = c->next) ok = fonts_of(marks, c, depth + 1);
    return ok;
}

/*
* Function: fonts_style
*
* Description: Appends the marks of a section's fonts (fonts_of) to out, in a
*              <style> element: the server writes a rule in the place of each,
*              or nothing (app.c, one_place), and what is left is a stylesheet.
*              Nothing where there are no marks. 1, or 0 if out has failed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       out        buf *     -               IN/OUT
*       marks      buf *     const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf or marks is not a valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (a font the reader has installed is found by its name)
*
* Copyright: (C) Bruli, 2026
*
*/
static int fonts_style(buf *out, const buf *marks)
{
    BLK_IN(out, buf);
    BLK_IN(marks, buf);
    static const $DESCRIPTOR(k_open, "<style>");
    static const $DESCRIPTOR(k_close, "</style>\n");
    return !marks->d.dsc64$q_length ||
           (buf_append(out, &k_open) && buf_append64(out, &marks->d) && buf_append(out, &k_close));
}

/*
* Function: page_html
*
* Description: Appends page n of the section (from 1; its place in the view is
*              "{{@}}-n") as OneNote lays it out: a canvas on which every
*              element is where the file puts it (onehtml.h). First the title
*              block - the title over a line, the date and time under it - at
*              the page's margin (PageMarginOriginX/Y) plus the block's own
*              offset; then the outlines and pictures at their offsets from the
*              page's corner (box_html), written in the order of their vertical
*              offset (next_box); then the ink containers, which lie over the
*              rest - unless the page's order of its children says otherwise,
*              when every element says where it lies (page_stacked).
*
*              Why the title is placed from the margin and the rest from the
*              corner. That is how OneNote Online draws the real pages: a title
*              block at offset 0 stands at the margin (48 and 19 pixels in), an
*              outline at offset (1, 2.4) at 48 and 115 pixels - not at 96 and
*              134, as it would if the margin were added - and ink at offset 0
*              exactly where its points say.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       doc        one_doc *   const           IN
*       page       one_node *  const           IN
*       n          size_t      -               IN
*       ver        size_t      -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-06  Bruli       Claude       Its place in the view (id)
*   2026-12-06  Bruli       Claude       Laid out as OneNote does: placed elements, ink
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       What the editing page may change is marked (data-o, data-p)
*   2026-12-20  Bruli       Claude       Starts each outline's author groups anew
*   2026-12-21  Bruli       Claude       Boxes by next_box, box_html; where each lies (page_stacked)
*   2026-12-21  Bruli       Claude       The title says nothing of where it lies (page_stacked)
*   2026-12-22  Bruli       Claude       The title's note tags; the page's definitions of tags
*   2026-12-22  Bruli       Claude       A version's article: its own address and class (ver)
*   2026-12-23  Bruli       Claude       A version carries the marks of its fonts, inside its article
*
* Copyright: (C) Bruli, 2026
*
*/
static int page_html(buf *out, const one_doc *doc, const one_node *page, size_t n, size_t ver)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_art, "<article class=\"page\" id=\"");
    /* a version of page n (ver, from 1): "<page>v<ver>", and the class the
     * editing page knows it by */
    static const $DESCRIPTOR(k_art_ver, "<article class=\"page ver\" id=\"");
    static const $DESCRIPTOR(k_v, "v");
    static const $DESCRIPTOR(k_art_id_end, "\"");
    static const $DESCRIPTOR(k_art_page, " data-g=\"");
    static const $DESCRIPTOR(k_art_cv, "><div class=\"cv\">\n<div class=\"ttl\" style=\"");
    static const $DESCRIPTOR(k_ttl_h3, "\"><h3");
    static const $DESCRIPTOR(k_style, " style=\"");
    static const $DESCRIPTOR(k_gt, ">");
    static const $DESCRIPTOR(k_h3_end, "</h3>");
    static const $DESCRIPTOR(k_when_end, "</span></p>");
    /* the notes are texts of the catalog, named here and filled in by the
     * service in the language of the page (esc_braces says why the
     * section's own text cannot look like them) */
    static const $DESCRIPTOR(k_untitled, "{{one.untitled}}");
    static const $DESCRIPTOR(k_div_end, "</div>\n");
    static const $DESCRIPTOR(k_cv_end, "</div>\n");
    static const $DESCRIPTOR(k_ink, "<p class=\"note\">{{one.ink}}</p>\n");
    static const $DESCRIPTOR(k_art_end, "</article>\n");
    const one_node *c, *title = NULL, *run;
    uint64_t y = 0, i = 0, k = 1;
    buf marks;
    int stacked, ok = 1;
    float mx = page->margin.has_x ? page->margin.x : MARGIN_X;
    float my = page->margin.has_y ? page->margin.y : MARGIN_Y;
    title = page_title(page);
    run = first_shown_run(title, 0);
    stacked = page_stacked(page, title);
    /* a page of a section the editing page may change through cobalt: its
     * identity, which a change names it by (data-g) */
    if (!(buf_append(out, ver ? &k_art_ver : &k_art) && buf_append(out, &k_page_id) &&
          buf_append_u64(out, (uint64_t) n) && (!ver || (buf_append(out, &k_v) && buf_append_u64(out, (uint64_t) ver))) &&
          buf_append(out, &k_art_id_end)))
        return 0;
    if (page->src_decl_id == ONE_DECL_PKG && !id_attr(out, &k_art_page, page)) return 0;
    if (!(buf_append(out, &k_art_cv) &&
          place(out, mx + (title && title->pos.has_x ? title->pos.x : 0.0f),
                my + (title && title->pos.has_y ? title->pos.y : 0.0f))))
        return 0;
    if (!(buf_append(out, &k_ttl_h3) && key_attr(out, run))) return 0;
    if (run && run->ntags &&
        !(tag_attr(out, run) && buf_append(out, &k_style) && tag_css(out, run) && buf_append(out, &k_art_id_end)))
        return 0;
    if (!buf_append(out, &k_gt)) return 0;
    if (run ? !text_append(out, &run->text, shown_len(&run->text)) : !buf_append(out, &k_untitled)) return 0;
    if (!buf_append(out, &k_h3_end)) return 0;
    {
        int none = 1;
        if (!title_rest(out, title, run, &none, 0)) return 0;
        if (!none && !buf_append(out, &k_when_end)) return 0;
    }
    if (!buf_append(out, &k_div_end)) return 0;
    /* the boxes by their vertical offset (next_box); nothing a reader
     * would see (an empty outline): no box */
    for (c = next_box(page, title, 1, &y, &i); c; c = next_box(page, title, 0, &y, &i))
        if (box_shown(c) && !box_html(out, c, stacked ? i + 1u : 0u)) return 0;
    /* the ink, which lies over the rest unless the page's order says
     * otherwise */
    for (c = page->first_child; c; c = c->next, k++)
        if (c->kind == ONE_INK && !ink_svg(out, c, 1, stacked ? k : 0u)) return 0;
    if (!buf_append(out, &k_cv_end)) return 0;
    if (ink_lost(page, 0) && !buf_append(out, &k_ink)) return 0;
    if (page->src_decl_id == ONE_DECL_PKG && !tag_defs(out, doc, page)) return 0;
    if (ver) {
        /* A version is asked for by itself and is one element, its
         * article (web/onenote.js, versionOpen): the marks of its fonts
         * are inside it. A section's pages have theirs once, after the
         * last page (one_html_pages). */
        buf_init(&marks, 0, 0);
        ok = fonts_of(&marks, page, 0) && fonts_style(out, &marks);
        buf_free(&marks);
    }
    return ok && buf_append(out, &k_art_end);
}

/*
* Function: unix_of
*
* Description: The FILETIME when - 100 nanoseconds since 1601-01-01 UTC, as a
*              version's proxy keeps its time - in seconds since 1970-01-01
*              UTC; 0 for a time before that, which is no time a version was
*              made at.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       when       uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page's versions)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t unix_of(uint64_t when)
{
    /* 369 years, 89 of them leap years, between the two beginnings */
    const uint64_t from_1601 = 11644473600u;
    uint64_t s = when / 10000000u;
    return s > from_1601 ? s - from_1601 : 0u;
}

/*
* Function: one_html_page_name
*
* Description: The name the page list gives page i of doc (onehtml.h): the text
*              of the first run of its title a reader would see, as far as a
*              reader sees it (shown_len) - a view of the document's own text
*              in *name, empty for a page without one or a page that is none.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       doc        one_doc *           const           IN
*       i          size_t              -               IN
*       name       dsc64$descriptor *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied: the title its copy is listed by)
*
* Copyright: (C) Bruli, 2026
*
*/
void one_html_page_name(const one_doc *doc, size_t i, struct dsc64$descriptor *name)
{
    const one_node *page = one_doc_page(doc, i);
    const one_node *run = page ? first_shown_run(page_title(page), 0) : (const one_node *) 0;
    dsc64_init(name);
    if (run) dsc64_part(name, &run->text, 0, shown_len(&run->text));
}

/*
* Function: one_html_pages
*
* Description: Appends the section doc to out as the view shows it, the way
*              OneNote's reading view does: first the section's colour as a
*              line the service reads ("<!--colour rrggbb-->", when it has
*              one), then the page list (a <nav> of the pages' titles, each a
*              link to its page, a subpage's marked with its level, a page that
*              can be taken out of the section - alone in its page series, and
*              not the section's only page - with data-x, a page that has
*              versions with their number, data-v, and after it an entry for
*              each version, hidden: its address, its time and who made it),
*              then the pages, each an <article> with the place "{{@}}-n", then
*              the marks of the fonts the pages' texts name, in a <style>
*              element - the service writes a rule in each one's place, or
*              nothing (fonts_note; onefont.h) -, then the rule that marks the
*              link of the page shown. Which page is shown is the browser's to
*              choose from the address (CSS :target - the view runs no script);
*              the section's tab, its name and its place in the notebook are
*              the service's to write, which knows the section's name from the
*              host and puts the section's prefix in place of {{@}}. Returns 1,
*              or 0 if out failed (it is sticky: out->failed).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       doc        one_doc *  const           IN
*       out        buf *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-06  Bruli       Claude       A page list and one page at a time (as OneNote Online)
*   2026-12-06  Bruli       Claude       The section's colour first; a subpage's level
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       Hands the document to page_html, for the tags a page defines
*   2026-12-22  Bruli       Claude       A page that can be taken out of the section says so (data-x)
*   2026-12-22  Bruli       Claude       A page's versions listed after it, hidden (data-v, the class pv)
*   2026-12-22  Bruli       Claude       A page's name through one_html_page_name, which a copy's title uses too
*   2026-12-22  Bruli       Claude       A version's entry names the context its page is in (data-c)
*   2026-12-22  Bruli       Claude       A page that may change its level says so (data-i, data-d)
*   2026-12-22  Bruli       Claude       No data-x where the section node cannot be written anew
*   2026-12-22  Bruli       Claude       data-x also for a subpage and a page with subpages (may_leave)
*   2026-12-23  Bruli       Claude       The marks of the pages' fonts after the pages (fonts_note)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_html_pages(const one_doc *doc, buf *out)
{
    BLK_IN(out, buf);
    /* the section's colour first, as a line the service reads (app.c,
     * nb_section) - it draws the section's tab, which the worker does
     * not write, in it; then the list */
    static const $DESCRIPTOR(k_colour, "<!--colour ");
    static const $DESCRIPTOR(k_colour_end, "-->\n");
    static const $DESCRIPTOR(k_list, "<nav class=\"plist\">\n");
    static const $DESCRIPTOR(k_link, "<a href=\"#");
    /* a subpage's link says its level: the style indents it (app.c) */
    static const $DESCRIPTOR(k_link_l, "<a class=\"l");
    static const $DESCRIPTOR(k_link_lh, "\" href=\"#");
    static const $DESCRIPTOR(k_link_mid, "\">");
    /* a page the editing page may take out of the section (web/onenote.js,
     * the page list's menu; lokworker.c, "unpage"): in a section that keeps
     * a page, one that is alone in its page series, a subpage, or a page
     * whose subpages the page before it can take (onemodel.h,
     * one_doc_page_may_leave) */
    static const $DESCRIPTOR(k_link_out, "\" data-x=\"1");
    /* a page that may be made a subpage, or a level deeper (data-i), and
     * one that may go a level less deep (data-d): what the page list's
     * menu offers as Increase Indent and Decrease Indent (onemodel.h,
     * one_doc_page_may_level; lokworker.c, "level") */
    static const $DESCRIPTOR(k_link_in, "\" data-i=\"1");
    static const $DESCRIPTOR(k_link_de, "\" data-d=\"1");
    /* a page with versions says how many (data-v), and each has an entry
     * after its page's, hidden until the editing page shows the versions
     * (web/onenote.js, "the versions of a page"): its address - the page's
     * with "v" and the version's number, the oldest 1, as Office Online
     * Server counts them -, when it was made (data-t, seconds since 1970
     * UTC; the page writes the date in its language) and who made it */
    static const $DESCRIPTOR(k_link_vers, "\" data-v=\"");
    static const $DESCRIPTOR(k_ver, "<a class=\"pv\" hidden href=\"#");
    static const $DESCRIPTOR(k_ver_v, "v");
    static const $DESCRIPTOR(k_ver_t, "\" data-t=\"");
    /* the context the version's page is in: what names the version to the
     * request that deletes it (its number changes when one before it goes) */
    static const $DESCRIPTOR(k_ver_c, "\" data-c=\"");
    static const $DESCRIPTOR(k_link_end, "</a>\n");
    static const $DESCRIPTOR(k_untitled, "{{one.untitled}}");
    static const $DESCRIPTOR(k_list_end, "</nav>\n");
    /* the number goes with the key: {{one.more|37}} (ui_expand) */
    static const $DESCRIPTOR(k_more, "<p class=\"note\">{{one.more|");
    static const $DESCRIPTOR(k_more_end, "}}</p>\n");
    static const $DESCRIPTOR(k_empty, "<article class=\"page\" id=\"{{@}}-1\"><p class=\"note\">"
                                      "{{one.empty}}</p></article>\n");
    /* the link of the page shown is marked: "#{{@}}-n:target" is the page,
     * the link is the one whose address names it - one selector a page,
     * as CSS has no way to say "the link to the page that is the target" */
    static const $DESCRIPTOR(k_mark, "<style>");
    static const $DESCRIPTOR(k_mark_has, ".sec:has(#");
    static const $DESCRIPTOR(k_mark_a, ":target) .plist a[href=\"#");
    static const $DESCRIPTOR(k_mark_q, "\"]");
    static const $DESCRIPTOR(k_comma, ",\n");
    static const $DESCRIPTOR(k_mark_end, "{background:#fff}</style>\n");
    size_t np = doc ? one_doc_page_count(doc) : 0, i, shown = np < ONE_HTML_MAX_PAGES ? np : ONE_HTML_MAX_PAGES;
    size_t nv, v;
    uint32_t colour = doc ? one_doc_colour(doc) : ONE_NO_COLOUR;
    buf marks;
    int ok = 1;

    if (colour != ONE_NO_COLOUR) {
        /* a COLORREF is 0x00BBGGRR: written as RRGGBB */
        char rgb[6];
        struct dsc$descriptor v;
        dsc_view(&v, rgb, sizeof rgb);
        rgb_hex(&v, 0, colour);
        if (!(buf_append(out, &k_colour) && buf_append(out, &v) && buf_append(out, &k_colour_end))) return 0;
    }
    /* the page list: OneNote's second column, a page's title as its link */
    if (!buf_append(out, &k_list)) return 0;
    for (i = 0; i < shown; i++) {
        struct dsc64$descriptor name;
        unsigned lv = one_doc_page_level(doc, i);
        int out_ok = one_doc_page_may_leave(doc, i);
        if (lv > 1 ? !(buf_append(out, &k_link_l) && buf_append_u64(out, lv) && buf_append(out, &k_link_lh))
                   : !buf_append(out, &k_link))
            return 0;
        nv = one_doc_version_count(doc, i);
        if (!(buf_append(out, &k_page_id) && buf_append_u64(out, (uint64_t) i + 1) &&
              (!out_ok || buf_append(out, &k_link_out)) &&
              (!one_doc_page_may_level(doc, i, 1) || buf_append(out, &k_link_in)) &&
              (!one_doc_page_may_level(doc, i, 0) || buf_append(out, &k_link_de)) &&
              (!nv || (buf_append(out, &k_link_vers) && buf_append_u64(out, (uint64_t) nv))) &&
              buf_append(out, &k_link_mid)))
            return 0;
        one_html_page_name(doc, i, &name);
        if (name.dsc64$q_length ? !text_append(out, &name, name.dsc64$q_length)
                                : !buf_append(out, &k_untitled))
            return 0;
        if (!buf_append(out, &k_link_end)) return 0;
        for (v = 0; v < nv; v++) {
            uint64_t when = 0;
            struct dsc64$descriptor who;
            one_xguid vs, vc;
            if (one_doc_version(doc, i, v, &when, &who, &vs, &vc) &&
                !(buf_append(out, &k_ver) && buf_append(out, &k_page_id) && buf_append_u64(out, (uint64_t) i + 1) &&
                  buf_append(out, &k_ver_v) && buf_append_u64(out, (uint64_t) (nv - v)) &&
                  buf_append(out, &k_ver_t) && buf_append_u64(out, unix_of(when)) && buf_append(out, &k_ver_c) &&
                  key_text(out, &vc) && buf_append(out, &k_link_mid) &&
                  esc_part(out, &who, 0, who.dsc64$q_length) && buf_append(out, &k_link_end)))
                return 0;
        }
    }
    if (np > ONE_HTML_MAX_PAGES &&
        !(buf_append(out, &k_more) && buf_append_u64(out, (uint64_t) (np - ONE_HTML_MAX_PAGES)) &&
          buf_append(out, &k_more_end)))
        return 0;
    if (!buf_append(out, &k_list_end)) return 0;

    /* the pages; a section without any has one that says so, so that the
     * section's tab leads somewhere */
    if (np == 0 && !buf_append(out, &k_empty)) return 0;
    for (i = 0; i < shown; i++) {
        const one_node *page = one_doc_page(doc, i);
        if (page && !page_html(out, doc, page, i + 1, 0)) return 0;
    }
    /* the fonts the pages' texts name, each marked once for the server,
     * which knows whether its stylesheet declares the font or the page
     * has to bring a rule of its own (fonts_note) */
    buf_init(&marks, 0, 0);
    for (i = 0; ok && i < shown; i++) ok = fonts_of(&marks, one_doc_page(doc, i), 0);
    ok = ok && fonts_style(out, &marks);
    buf_free(&marks);
    if (!ok) return 0;
    if (shown) {
        if (!buf_append(out, &k_mark)) return 0;
        for (i = 0; i < shown; i++)
            if (!((i == 0 || buf_append(out, &k_comma)) && buf_append(out, &k_mark_has) &&
                  buf_append(out, &k_page_id) && buf_append_u64(out, (uint64_t) i + 1) &&
                  buf_append(out, &k_mark_a) && buf_append(out, &k_page_id) &&
                  buf_append_u64(out, (uint64_t) i + 1) && buf_append(out, &k_mark_q)))
                return 0;
        if (!buf_append(out, &k_mark_end)) return 0;
    }
    return !out->failed;
}

/*
* Function: one_html_version
*
* Description: Appends a version of a page as the editing page shows it when
*              its entry in the page list is chosen: doc is the version read as
*              a document of its own (onemodel.h, one_doc_open_version), page
*              the place of the page it is a version of among the section's
*              pages (from 1), ver its number (from 1, the oldest). One
*              <article>, with the address "{{@}}-<page>v<ver>" - the service
*              puts the section's prefix in place of {{@}}, as in the section's
*              own page - and the class ver; nothing in it names an object, so
*              nothing of it can be changed. The marks of its fonts are inside
*              the article, as its last element (page_html). 1; 0 if doc has no
*              page or out failed.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       doc        one_doc *  const           IN
*       page       size_t     -               IN
*       ver        size_t     -               IN
*       out        buf *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page's versions)
*   2026-12-23  Bruli       Claude       The marks of the version's fonts are in its article
*
* Copyright: (C) Bruli, 2026
*
*/
int one_html_version(const one_doc *doc, size_t page, size_t ver, buf *out)
{
    BLK_IN(out, buf);
    const one_node *pg = doc && page && ver ? one_doc_page(doc, 0) : (const one_node *) 0;
    return pg && page_html(out, doc, pg, page, ver) && !out->failed;
}
