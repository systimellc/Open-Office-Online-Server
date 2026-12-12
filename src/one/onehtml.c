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

/* [MS-ONE] gives offsets and sizes in half-inch increments; a CSS pixel is
 * a 96th of an inch */
#define HALF_INCH_PX 48.0f
/* ink is in HIMETRIC (onemodel.h, one_stroke): 2540 to the inch */
#define HIMETRIC_PX  (2540.0 / 96.0)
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
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t shown_len(const struct dsc64$descriptor *t)
{
    DSC64_IN(t);
    const uint8_t *p = (const uint8_t *) t->dsc64$pq_pointer;
    uint64_t n = p ? t->dsc64$q_length : 0, k = 0;
    while (k < n && p[k] != 0) k++;
    while (k > 0 && (p[k - 1] == ' ' || p[k - 1] == '\t' || p[k - 1] == '\r' || p[k - 1] == '\n' ||
                     p[k - 1] == 0x0B))
        k--;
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int esc_braces(buf *out, const struct dsc$descriptor *s)
{
    BLK_IN(out, buf);
    DSC_IN(s);
    static const $DESCRIPTOR(k_brace, "&#123;");
    unsigned short i, from = 0;
    for (i = 0; i < s->dsc$w_length; i++) {
        struct dsc$descriptor part;
        if (s->dsc$a_pointer[i] != '{') continue;
        dsc_part(&part, s, from, i - from);
        if (!buf_append_esc(out, &part) || !buf_append(out, &k_brace)) return 0;
        from = (unsigned short) (i + 1);
    }
    {
        struct dsc$descriptor rest;
        dsc_part(&rest, s, from, s->dsc$w_length - from);
        return buf_append_esc(out, &rest);
    }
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int esc_part(buf *out, const struct dsc64$descriptor *t, uint64_t off, uint64_t len)
{
    BLK_IN(out, buf);
    DSC64_IN(t);
    const uint8_t *p = (const uint8_t *) t->dsc64$pq_pointer;
    struct dsc$descriptor piece;
    while (len > 0) {
        uint64_t k = len > PIECE ? PIECE : len;
        /* back to the start of a character, but never to an empty piece:
         * a run of continuation bytes longer than a character is damage,
         * and it is cut where it is */
        if (k < len) {
            uint64_t b = k;
            while (b > k - 3 && (p[off + b] & 0xC0) == 0x80) b--;
            if ((p[off + b] & 0xC0) != 0x80) k = b;
        }
        if (!$VMS_STATUS_SUCCESS(dsc64_text(&piece, t, off, k)) || !esc_braces(out, &piece)) return 0;
        off += k;
        len -= k;
    }
    return 1;
}

/*
* Function: text_append
*
* Description: Appends the first n bytes of the run t, escaped; a vertical tab
*              - the line break inside a paragraph (Shift+Enter in OneNote) -
*              becomes <br>.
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int text_append(buf *out, const struct dsc64$descriptor *t, uint64_t n)
{
    BLK_IN(out, buf);
    DSC64_IN(t);
    const uint8_t *p = (const uint8_t *) t->dsc64$pq_pointer;
    uint64_t i, from = 0;
    for (i = 0; i <= n; i++) {
        if (i < n && p[i] != 0x0B) continue;
        if (i > from && !esc_part(out, t, from, i - from)) return 0;
        if (i < n && !buf_append(out, &k_br)) return 0;
        from = i + 1;
    }
    return 1;
}

/*
* Function: key_attr
*
* Description: Appends the attribute that marks a run whose text can be edited
*              (one_node_editable): data-k="<GUID>.<n>", the run's object
*              identity - its GUID's 16 bytes as 32 lower-case hex digits, in
*              the order they are stored, and its number. An editing page
*              (web/onenote.js) sends the identity back with a change, and the
*              worker finds the run by it in a freshly fetched copy of the
*              section (lokworker.c, run_onesave): by identity, not by place,
*              so that a run is still found where the section changed around
*              it. Nothing for a run that cannot be edited - a page without
*              script ignores the attribute, a page with it offers no edit that
*              a save could not carry. 1, or 0 if out has failed.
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int key_attr(buf *out, const one_node *n)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_attr, " data-k=\"");
    static const $DESCRIPTOR(k_dot, ".");
    static const $DESCRIPTOR(k_q, "\"");
    static const $DESCRIPTOR(k_hexd, "0123456789abcdef");
    char hex[32];
    struct dsc$descriptor v;
    unsigned i;
    if (!one_node_editable(n)) return 1;
    for (i = 0; i < 16u; i++) {
        hex[2 * i] = k_hexd.dsc$a_pointer[n->oid_guid[i] >> 4];
        hex[2 * i + 1] = k_hexd.dsc$a_pointer[n->oid_guid[i] & 0xFu];
    }
    return $VMS_STATUS_SUCCESS(dsc_view(&v, hex, sizeof hex)) && buf_append(out, &k_attr) &&
           buf_append(out, &v) && buf_append(out, &k_dot) && buf_append_u64(out, (uint64_t) n->oid_n) &&
           buf_append(out, &k_q);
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int b64_data(buf *out, const struct dsc64$descriptor *d)
{
    BLK_IN(out, buf);
    DSC64_IN(d);
    static const $DESCRIPTOR(k_abc, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
    const char *abc = k_abc.dsc$a_pointer;
    uint64_t n = d->dsc64$pq_pointer ? d->dsc64$q_length : 0, off = 0;
    uint8_t in[3072];
    char enc[4096];
    struct dsc$descriptor piece;
    while (off < n) {
        size_t k = n - off > sizeof in ? sizeof in : (size_t) (n - off), i, o = 0;
        if (!dsc64_get(in, k, d, off)) return 0;
        for (i = 0; i + 3 <= k; i += 3) {
            unsigned v = ((unsigned) in[i] << 16) | ((unsigned) in[i + 1] << 8) | in[i + 2];
            enc[o++] = abc[(v >> 18) & 63];
            enc[o++] = abc[(v >> 12) & 63];
            enc[o++] = abc[(v >> 6) & 63];
            enc[o++] = abc[v & 63];
        }
        /* only the last piece can end in one or two bytes: every other
         * one is 3072 bytes, a multiple of three */
        if (i < k) {
            unsigned v = (unsigned) in[i] << 16;
            if (i + 1 < k) v |= (unsigned) in[i + 1] << 8;
            enc[o++] = abc[(v >> 18) & 63];
            enc[o++] = abc[(v >> 12) & 63];
            enc[o++] = i + 1 < k ? abc[(v >> 6) & 63] : '=';
            enc[o++] = '=';
        }
        if (!$VMS_STATUS_SUCCESS(dsc_view(&piece, enc, o)) || !buf_append(out, &piece)) return 0;
        off += k;
    }
    return 1;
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
* Function: ink_box
*
* Description: Widens box (least x, least y, greatest x, greatest y, in
*              HIMETRIC) by every stroke with points in the subtree n, with
*              half its pen's width around it - so the drawing's edge does not
*              cut a line along its middle - and counts them in *count. The box
*              is only read once *count is above 0: the first stroke sets it.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*       box        int64_t *   -               IN/OUT
*       count      size_t *    -               IN/OUT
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
static void ink_box(const one_node *n, int64_t *box, size_t *count, int depth)
{
    const one_node *c;
    if (!n || depth > DEPTH_MAX) return;
    if (n->kind == ONE_INK_STROKE) {
        const one_stroke *st = &n->stroke;
        int64_t half = (ink_pen(st) + 1) / 2;
        if (!st->n || !st->xy) return;
        if (!*count || st->min_x - half < box[0]) box[0] = st->min_x - half;
        if (!*count || st->min_y - half < box[1]) box[1] = st->min_y - half;
        if (!*count || st->max_x + half > box[2]) box[2] = st->max_x + half;
        if (!*count || st->max_y + half > box[3]) box[3] = st->max_y + half;
        (*count)++;
        return;
    }
    for (c = n->first_child; c; c = c->next) ink_box(c, box, count, depth + 1);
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
*              colour over another as plain transparency, and so does this),
*              and with square ends for a rectangular tip. A stroke of one
*              point - a dot - is written as that point twice: a line of no
*              length, which the round end of the pen draws as a dot.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       n          one_node *  const           IN
*       x0         int64_t     -               IN
*       y0         int64_t     -               IN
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int ink_lines(buf *out, const one_node *n, int64_t x0, int64_t y0, int depth)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_line, "<polyline points=\"");
    static const $DESCRIPTOR(k_comma, ",");
    static const $DESCRIPTOR(k_space, " ");
    static const $DESCRIPTOR(k_colour, "\" stroke=\"#");
    static const $DESCRIPTOR(k_width, "\" stroke-width=\"");
    static const $DESCRIPTOR(k_opacity, "\" opacity=\"0.");
    static const $DESCRIPTOR(k_zero, "0");
    static const $DESCRIPTOR(k_square, "\" class=\"sq");
    static const $DESCRIPTOR(k_end, "\"/>\n");
    static const $DESCRIPTOR(k_hex, "0123456789abcdef");
    const one_node *c;
    if (!n || depth > DEPTH_MAX) return 1;
    if (n->kind == ONE_INK_STROKE) {
        const one_stroke *st = &n->stroke;
        uint32_t i, m = st->n == 1 ? 2u : st->n;
        char rgb[6];
        struct dsc$descriptor hex;
        int k;
        if (!st->n || !st->xy) return 1;
        if (!buf_append(out, &k_line)) return 0;
        for (i = 0; i < m; i++) {
            uint32_t j = i < st->n ? i : 0;
            if ((i && !buf_append(out, &k_space)) ||
                !buf_append_u64(out, (uint64_t) ((int64_t) st->xy[2 * j] - x0)) || !buf_append(out, &k_comma) ||
                !buf_append_u64(out, (uint64_t) ((int64_t) st->xy[2 * j + 1] - y0)))
                return 0;
        }
        /* a COLORREF is 0x00BBGGRR: red is the low byte */
        for (k = 0; k < 3; k++) {
            unsigned v = (unsigned) (st->colour >> (8 * k)) & 0xFFu;
            rgb[2 * k] = k_hex.dsc$a_pointer[v >> 4];
            rgb[2 * k + 1] = k_hex.dsc$a_pointer[v & 15u];
        }
        if (!$VMS_STATUS_SUCCESS(dsc_view(&hex, rgb, sizeof rgb)) || !buf_append(out, &k_colour) ||
            !buf_append(out, &hex) || !buf_append(out, &k_width) || !buf_append_u64(out, (uint64_t) ink_pen(st)))
            return 0;
        if (st->transparency) {
            /* opacity in hundredths, written "0.nn" */
            unsigned pct = ((255u - st->transparency) * 100u + 127u) / 255u;
            if (!(buf_append(out, &k_opacity) && (pct >= 10 || buf_append(out, &k_zero)) &&
                  buf_append_u64(out, pct)))
                return 0;
        }
        if (st->tip == 1 && !buf_append(out, &k_square)) return 0;
        return buf_append(out, &k_end);
    }
    for (c = n->first_child; c; c = c->next)
        if (!ink_lines(out, c, x0, y0, depth + 1)) return 0;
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
*              stands where it is met (ink inside an outline).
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
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ink_svg(buf *out, const one_node *n, int placed)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_svg, "<svg class=\"ink\" viewBox=\"0 0 ");
    static const $DESCRIPTOR(k_space, " ");
    static const $DESCRIPTOR(k_style, "\" preserveAspectRatio=\"none\" style=\"");
    static const $DESCRIPTOR(k_margin, "margin:");
    static const $DESCRIPTOR(k_px_0, "px 0 0 ");
    static const $DESCRIPTOR(k_px_sep, "px;");
    static const $DESCRIPTOR(k_width, "width:");
    static const $DESCRIPTOR(k_height, "px;height:");
    static const $DESCRIPTOR(k_open_end, "px\">\n");
    static const $DESCRIPTOR(k_svg_end, "</svg>\n");
    int64_t box[4];
    size_t count = 0;
    double sx = n->ink_sx, sy = n->ink_sy;
    uint64_t w, h;
    box[0] = box[1] = box[2] = box[3] = 0;
    ink_box(n, box, &count, 0);
    if (!count) return 1;
    /* a scale that is not a number of sense (none, 0, a NaN, a
     * hundredfold) is taken as none */
    if (!(sx > 0.0 && sx < 100.0)) sx = 1.0;
    if (!(sy > 0.0 && sy < 100.0)) sy = 1.0;
    w = (uint64_t) (box[2] - box[0]);
    h = (uint64_t) (box[3] - box[1]);
    if (!(buf_append(out, &k_svg) && buf_append_u64(out, w) && buf_append(out, &k_space) &&
          buf_append_u64(out, h) && buf_append(out, &k_style)))
        return 0;
    if (placed) {
        double left = (n->pos.has_x ? (double) n->pos.x * HALF_INCH_PX : 0.0) + (double) box[0] * sx / HIMETRIC_PX;
        double top = (n->pos.has_y ? (double) n->pos.y * HALF_INCH_PX : 0.0) + (double) box[1] * sy / HIMETRIC_PX;
        if (!(buf_append(out, &k_margin) && buf_append_u64(out, px_round(top)) && buf_append(out, &k_px_0) &&
              buf_append_u64(out, px_round(left)) && buf_append(out, &k_px_sep)))
            return 0;
    }
    {
        /* never 0: the box is at least a pen wide, but a scale can make
         * that less than half a pixel */
        uint64_t wpx = px_round((double) w * sx / HIMETRIC_PX), hpx = px_round((double) h * sy / HIMETRIC_PX);
        if (!(buf_append(out, &k_width) && buf_append_u64(out, wpx ? wpx : 1u) && buf_append(out, &k_height) &&
              buf_append_u64(out, hpx ? hpx : 1u) && buf_append(out, &k_open_end)))
            return 0;
    }
    return ink_lines(out, n, box[0], box[1], 0) && buf_append(out, &k_svg_end);
}

/*
* Function: items
*
* Description: Appends the text runs, pictures and ink of the subtree n in
*              document order: a run as a paragraph (an empty one as an empty
*              line), a picture as an <img> at its display size, an ink
*              container as its drawing (ink_svg) where it stands.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       n          one_node *  const           IN
*       depth      int         -               IN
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int items(buf *out, const one_node *n, int depth)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_p, "<p");
    static const $DESCRIPTOR(k_gt, ">");
    static const $DESCRIPTOR(k_p_end, "</p>\n");
    static const $DESCRIPTOR(k_img, "<img alt=\"\" src=\"data:");
    static const $DESCRIPTOR(k_b64, ";base64,");
    static const $DESCRIPTOR(k_size, "\" style=\"width:");
    static const $DESCRIPTOR(k_h, "px;height:");
    static const $DESCRIPTOR(k_px_end, "px\">\n");
    static const $DESCRIPTOR(k_end, "\">\n");
    const one_node *c;
    if (!n || depth > DEPTH_MAX) return 1;
    if (n->kind == ONE_INK) return ink_svg(out, n, 0);
    if (n->kind == ONE_RICH_TEXT) {
        /* an empty paragraph is an empty line, as on OneNote's page: the
         * real pages keep one between two pictures, and without it they
         * would touch */
        uint64_t m = shown_len(&n->text);
        if (!(buf_append(out, &k_p) && key_attr(out, n) && buf_append(out, &k_gt) &&
              (m ? text_append(out, &n->text, m) : buf_append(out, &k_br)) && buf_append(out, &k_p_end)))
            return 0;
    } else if (n->kind == ONE_IMAGE && n->image.dsc64$q_length) {
        const struct dsc$descriptor *mime = shown_mime(n->image_mime);
        if (mime) {
            uint64_t w = n->pos.has_w ? px_of(n->pos.w) : 0, h = n->pos.has_h ? px_of(n->pos.h) : 0;
            if (!(buf_append(out, &k_img) && buf_append(out, mime) && buf_append(out, &k_b64) &&
                  b64_data(out, &n->image)))
                return 0;
            if (w && h) {
                if (!(buf_append(out, &k_size) && buf_append_u64(out, w) && buf_append(out, &k_h) &&
                      buf_append_u64(out, h) && buf_append(out, &k_px_end)))
                    return 0;
            } else if (!buf_append(out, &k_end)) {
                return 0;
            }
        }
    }
    for (c = n->first_child; c; c = c->next)
        if (!items(out, c, depth + 1)) return 0;
    return 1;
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int ink_shown(const one_node *n)
{
    int64_t box[4];
    size_t count = 0;
    ink_box(n, box, &count, 0);
    return count != 0;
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
* Function: page_html
*
* Description: Appends page n of the section (from 1; its place in the view is
*              "{{@}}-n") as OneNote lays it out: a canvas on which every
*              element is where the file puts it (onehtml.h). First the title
*              block - the title over a line, the date and time under it - at
*              the page's margin (PageMarginOriginX/Y) plus the block's own
*              offset; then the outlines at their offsets from the page's
*              corner, each as wide as OneNote made it, written in the order of
*              their vertical offset (the order a reader and a screen reader
*              take them in), found by choosing the next one each time - no
*              list is allocated, and a page has tens of elements, not
*              thousands; then the ink containers, which lie over the rest.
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
*       page       one_node *  const           IN
*       n          size_t      -               IN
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int page_html(buf *out, const one_node *page, size_t n)
{
    BLK_IN(out, buf);
    static const $DESCRIPTOR(k_art, "<article class=\"page\" id=\"");
    static const $DESCRIPTOR(k_art_cv, "\"><div class=\"cv\">\n<div class=\"ttl\" style=\"");
    static const $DESCRIPTOR(k_ttl_h3, "\"><h3");
    static const $DESCRIPTOR(k_gt, ">");
    static const $DESCRIPTOR(k_h3_end, "</h3>");
    static const $DESCRIPTOR(k_when_end, "</span></p>");
    /* the notes are texts of the catalog, named here and filled in by the
     * service in the language of the page (esc_braces says why the
     * section's own text cannot look like them) */
    static const $DESCRIPTOR(k_untitled, "{{one.untitled}}");
    static const $DESCRIPTOR(k_el, "<div class=\"el\" style=\"");
    static const $DESCRIPTOR(k_w, ";width:");
    static const $DESCRIPTOR(k_px_end, "px\">\n");
    static const $DESCRIPTOR(k_open_end, "\">\n");
    static const $DESCRIPTOR(k_div_end, "</div>\n");
    static const $DESCRIPTOR(k_cv_end, "</div>\n");
    static const $DESCRIPTOR(k_ink, "<p class=\"note\">{{one.ink}}</p>\n");
    static const $DESCRIPTOR(k_art_end, "</article>\n");
    const one_node *c, *title = NULL, *run;
    uint64_t last_y = 0, last_i = 0;
    int first = 1;
    float mx = page->margin.has_x ? page->margin.x : MARGIN_X;
    float my = page->margin.has_y ? page->margin.y : MARGIN_Y;
    title = page_title(page);
    run = first_shown_run(title, 0);
    if (!(buf_append(out, &k_art) && buf_append(out, &k_page_id) && buf_append_u64(out, (uint64_t) n) &&
          buf_append(out, &k_art_cv) &&
          place(out, mx + (title && title->pos.has_x ? title->pos.x : 0.0f),
                my + (title && title->pos.has_y ? title->pos.y : 0.0f)) &&
          buf_append(out, &k_ttl_h3) && key_attr(out, run) && buf_append(out, &k_gt)))
        return 0;
    if (run ? !text_append(out, &run->text, shown_len(&run->text)) : !buf_append(out, &k_untitled)) return 0;
    if (!buf_append(out, &k_h3_end)) return 0;
    {
        int none = 1;
        if (!title_rest(out, title, run, &none, 0)) return 0;
        if (!none && !buf_append(out, &k_when_end)) return 0;
    }
    if (!buf_append(out, &k_div_end)) return 0;
    for (;;) {
        const one_node *next = NULL;
        uint64_t next_y = 0, next_i = 0, i = 0;
        /* the element with the smallest (y, place) after the last one */
        for (c = page->first_child; c; c = c->next, i++) {
            uint64_t y;
            if (c == title || c->kind == ONE_INK) continue;
            y = c->pos.has_y ? px_of(c->pos.y) : 0;
            if (!first && (y < last_y || (y == last_y && i <= last_i))) continue;
            if (!next || y < next_y || (y == next_y && i < next_i)) {
                next = c;
                next_y = y;
                next_i = i;
            }
        }
        if (!next) break;
        first = 0;
        last_y = next_y;
        last_i = next_i;
        /* nothing a reader would see (an empty outline): no box */
        if (!first_shown_run(next, 0) && !has_picture(next, 0) && !ink_shown(next)) continue;
        if (!(buf_append(out, &k_el) && place(out, next->pos.has_x ? next->pos.x : 0.0f,
                                               next->pos.has_y ? next->pos.y : 0.0f)))
            return 0;
        if (next->pos.has_w && px_of(next->pos.w)) {
            if (!(buf_append(out, &k_w) && buf_append_u64(out, px_of(next->pos.w)) && buf_append(out, &k_px_end)))
                return 0;
        } else if (!buf_append(out, &k_open_end)) {
            return 0;
        }
        if (!(items(out, next, 0) && buf_append(out, &k_div_end))) return 0;
    }
    for (c = page->first_child; c; c = c->next)
        if (c->kind == ONE_INK && !ink_svg(out, c, 1)) return 0;
    if (!buf_append(out, &k_cv_end)) return 0;
    if (ink_lost(page, 0) && !buf_append(out, &k_ink)) return 0;
    return buf_append(out, &k_art_end);
}

/*
* Function: one_html_pages
*
* Description: Appends the section doc to out as the view shows it, the way
*              OneNote's reading view does: first the section's colour as a
*              line the service reads ("<!--colour rrggbb-->", when it has
*              one), then the page list (a <nav> of the pages' titles, each a
*              link to its page, a subpage's marked with its level), then the
*              pages, each an <article> with the place "{{@}}-n", then the rule
*              that marks the link of the page shown. Which page is shown is
*              the browser's to choose from the address (CSS :target - the view
*              runs no script); the section's tab, its name and its place in
*              the notebook are the service's to write, which knows the
*              section's name from the host and puts the section's prefix in
*              place of {{@}}. Returns 1, or 0 if out failed (it is sticky:
*              out->failed).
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
    uint32_t colour = doc ? one_doc_colour(doc) : ONE_NO_COLOUR;

    if (colour != ONE_NO_COLOUR) {
        /* a COLORREF is 0x00BBGGRR: written as RRGGBB */
        static const $DESCRIPTOR(k_hexd, "0123456789abcdef");
        char rgb[6];
        struct dsc$descriptor v;
        unsigned k, c;
        for (k = 0; k < 3; k++) {
            c = (colour >> (8u * k)) & 0xFFu;
            rgb[2 * k] = k_hexd.dsc$a_pointer[c >> 4];
            rgb[2 * k + 1] = k_hexd.dsc$a_pointer[c & 0xFu];
        }
        if (!$VMS_STATUS_SUCCESS(dsc_view(&v, rgb, sizeof rgb)) ||
            !(buf_append(out, &k_colour) && buf_append(out, &v) && buf_append(out, &k_colour_end)))
            return 0;
    }
    /* the page list: OneNote's second column, a page's title as its link */
    if (!buf_append(out, &k_list)) return 0;
    for (i = 0; i < shown; i++) {
        const one_node *page = one_doc_page(doc, i);
        const one_node *run = page ? first_shown_run(page_title(page), 0) : (const one_node *) 0;
        unsigned lv = one_doc_page_level(doc, i);
        if (lv > 1 ? !(buf_append(out, &k_link_l) && buf_append_u64(out, lv) && buf_append(out, &k_link_lh))
                   : !buf_append(out, &k_link))
            return 0;
        if (!(buf_append(out, &k_page_id) && buf_append_u64(out, (uint64_t) i + 1) && buf_append(out, &k_link_mid)))
            return 0;
        if (run ? !text_append(out, &run->text, shown_len(&run->text)) : !buf_append(out, &k_untitled)) return 0;
        if (!buf_append(out, &k_link_end)) return 0;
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
        if (page && !page_html(out, page, i + 1)) return 0;
    }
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
