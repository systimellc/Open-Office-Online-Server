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

/* 96 CSS pixels to the inch, 2.54 cm to the inch */
#define CM_PX        37.795f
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

/*
* Function: px_of
*
* Description: A length in centimetres as whole CSS pixels, 0 for anything not
*              a positive number (a NaN compares false) and at most PX_MAX.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       cm         float     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t px_of(float cm)
{
    float px;
    if (!(cm > 0.0f)) return 0;
    px = cm * CM_PX + 0.5f;
    if (!(px < (float) PX_MAX)) return PX_MAX;
    return (uint64_t) px;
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
*   Date        Author      Implementor  What was changed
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
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*
* Copyright: (C) Bruli, 2026
*
*/
static int esc_braces(buf *out, const struct dsc$descriptor *s)
{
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
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static int esc_part(buf *out, const struct dsc64$descriptor *t, uint64_t off, uint64_t len)
{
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
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static int text_append(buf *out, const struct dsc64$descriptor *t, uint64_t n)
{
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
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static int b64_data(buf *out, const struct dsc64$descriptor *d)
{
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
*   Date        Author      Implementor  What was changed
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
* Function: items
*
* Description: Appends the text runs and pictures of the subtree n in document
*              order: a run as a paragraph, a picture as an <img> at its
*              display size.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       n          one_node *  const           IN
*       depth      int         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static int items(buf *out, const one_node *n, int depth)
{
    static const $DESCRIPTOR(k_p, "<p>");
    static const $DESCRIPTOR(k_p_end, "</p>\n");
    static const $DESCRIPTOR(k_img, "<img alt=\"\" src=\"data:");
    static const $DESCRIPTOR(k_b64, ";base64,");
    static const $DESCRIPTOR(k_size, "\" style=\"width:");
    static const $DESCRIPTOR(k_h, "px;height:");
    static const $DESCRIPTOR(k_px_end, "px\">\n");
    static const $DESCRIPTOR(k_end, "\">\n");
    const one_node *c;
    if (!n || depth > DEPTH_MAX) return 1;
    if (n->kind == ONE_RICH_TEXT) {
        uint64_t m = shown_len(&n->text);
        if (m && !(buf_append(out, &k_p) && text_append(out, &n->text, m) && buf_append(out, &k_p_end))) return 0;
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
*   Date        Author      Implementor  What was changed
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
*   Date        Author      Implementor  What was changed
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
* Function: has_ink
*
* Description: 1 if the subtree n holds ink with strokes, which this view does
*              not draw yet (its geometry, [MS-ISF], is not interpreted), else
*              0.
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
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static int has_ink(const one_node *n, int depth)
{
    const one_node *c;
    if (!n || depth > DEPTH_MAX) return 0;
    if (n->kind == ONE_INK && n->ink.dsc64$q_length) return 1;
    for (c = n->first_child; c; c = c->next)
        if (has_ink(c, depth + 1)) return 1;
    return 0;
}

/*
* Function: title_rest
*
* Description: Appends the runs of the title block n other than its heading run
*              - the date and the time OneNote writes under a page's title -
*              separated by two spaces; *first says whether one has been
*              written yet (it opens the line with k_when then).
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static int title_rest(buf *out, const one_node *n, const one_node *heading, int *first, int depth)
{
    static const $DESCRIPTOR(k_when, "<p class=\"when\">");
    static const $DESCRIPTOR(k_gap, "&#160; ");
    const one_node *c;
    if (!n || depth > DEPTH_MAX) return 1;
    if (n->kind == ONE_RICH_TEXT && n != heading && shown_len(&n->text)) {
        if (!buf_append(out, *first ? &k_when : &k_gap)) return 0;
        *first = 0;
        if (!text_append(out, &n->text, shown_len(&n->text))) return 0;
    }
    for (c = n->first_child; c; c = c->next)
        if (!title_rest(out, c, heading, first, depth + 1)) return 0;
    return 1;
}

/*
* Function: page_html
*
* Description: Appends one page: its title as the heading, the title block's
*              other runs (date and time) under it, then its elements in the
*              order of their vertical offset (onehtml.h says why not
*              positioned), found by choosing the next one each time - no list
*              is allocated, and a page has tens of elements, not thousands.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       out        buf *       -               IN/OUT
*       page       one_node *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static int page_html(buf *out, const one_node *page)
{
    static const $DESCRIPTOR(k_art, "<article class=\"page\"><h3>");
    static const $DESCRIPTOR(k_h3_end, "</h3>\n");
    /* the notes are texts of the catalog, named here and filled in by the
     * service in the language of the page (esc_braces says why the
     * section's own text cannot look like them) */
    static const $DESCRIPTOR(k_untitled, "{{one.untitled}}");
    static const $DESCRIPTOR(k_el, "<div class=\"el\" style=\"margin-left:");
    static const $DESCRIPTOR(k_w, "px;width:");
    static const $DESCRIPTOR(k_px_end, "px\">\n");
    static const $DESCRIPTOR(k_div_end, "</div>\n");
    static const $DESCRIPTOR(k_ink, "<p class=\"note\">{{one.ink}}</p>\n");
    static const $DESCRIPTOR(k_art_end, "</article>\n");
    const one_node *c, *title = NULL, *run;
    uint64_t last_y = 0, last_i = 0;
    int first = 1;
    for (c = page->first_child; c; c = c->next)
        if (c->kind == ONE_TITLE) { title = c; break; }
    run = first_shown_run(title, 0);
    if (!buf_append(out, &k_art)) return 0;
    if (run ? !text_append(out, &run->text, shown_len(&run->text)) : !buf_append(out, &k_untitled)) return 0;
    if (!buf_append(out, &k_h3_end)) return 0;
    {
        static const $DESCRIPTOR(k_when_end, "</p>\n");
        int none = 1;
        if (!title_rest(out, title, run, &none, 0)) return 0;
        if (!none && !buf_append(out, &k_when_end)) return 0;
    }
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
        if (!first_shown_run(next, 0) && !has_picture(next, 0)) continue;
        if (!(buf_append(out, &k_el) && buf_append_u64(out, next->pos.has_x ? px_of(next->pos.x) : 0))) return 0;
        if (next->pos.has_w && px_of(next->pos.w)) {
            if (!(buf_append(out, &k_w) && buf_append_u64(out, px_of(next->pos.w)))) return 0;
        }
        if (!(buf_append(out, &k_px_end) && items(out, next, 0) && buf_append(out, &k_div_end))) return 0;
    }
    if (has_ink(page, 0) && !buf_append(out, &k_ink)) return 0;
    return buf_append(out, &k_art_end);
}

/*
* Function: one_html_pages
*
* Description: Appends the pages of the section doc to out, each an <article>.
*              The section's heading and its place in the notebook are the
*              service's to write: it knows the section's name from the host,
*              the worker that calls this has only the file. Returns 1, or 0 if
*              out failed (it is sticky: out->failed).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       doc        one_doc *  const           IN
*       out        buf *      -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_html_pages(const one_doc *doc, buf *out)
{
    static const $DESCRIPTOR(k_empty, "<p class=\"note\">{{one.empty}}</p>\n");
    /* the number goes with the key: {{one.more|37}} (ui_expand) */
    static const $DESCRIPTOR(k_more, "<p class=\"note\">{{one.more|");
    static const $DESCRIPTOR(k_more_end, "}}</p>\n");
    size_t np = doc ? one_doc_page_count(doc) : 0, i;
    if (np == 0 && !buf_append(out, &k_empty)) return 0;
    for (i = 0; i < np && i < ONE_HTML_MAX_PAGES; i++) {
        const one_node *page = one_doc_page(doc, i);
        if (page && !page_html(out, page)) return 0;
    }
    if (np > ONE_HTML_MAX_PAGES &&
        !(buf_append(out, &k_more) && buf_append_u64(out, (uint64_t) (np - ONE_HTML_MAX_PAGES)) &&
          buf_append(out, &k_more_end)))
        return 0;
    return !out->failed;
}
