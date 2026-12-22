/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onehtml.h - a OneNote section as HTML, for the reading view of a notebook
 *
 * The page tree of onemodel becomes markup that this file writes itself,
 * piece by piece: every text run is escaped, every picture is a data: URI of
 * a type a browser shows (PNG, JPEG), and nothing of the file's own bytes
 * reaches the page as markup. That is what lets the service serve the result
 * with a policy that allows no script at all (app.c, h_document) - the page
 * is made by the sandboxed worker, and the policy is the second wall should
 * the worker ever be made to write something else.
 *
 * Navigation. As in OneNote Online, one page is shown at a time, chosen in
 * the page list of a section chosen in the section tabs. The view runs no
 * script, so the choice is the address's: each link names its page as the
 * fragment, the page so named is the CSS :target, and :has() lets the
 * section of that page show its list. The back button goes back a page.
 *
 * Layout. OneNote places the elements of a page freely on a canvas
 * (offsets and sizes in half-inch increments, [MS-ONE] 2.3), and so does
 * OneNote Online - the view is meant to look as that does, and with ink
 * drawn over a picture or beside text, only the positions keep the drawing
 * where it belongs. So the page is a canvas here too: a CSS grid of one
 * cell in which every element stands, moved to its place by its top and
 * left margins, as wide as OneNote made it. Unlike absolute positioning,
 * the grid's cell grows to hold every element with its margins, so the page
 * scrolls to its last element and the canvas needs no height of its own.
 * The elements are written in the order of their vertical offset - the
 * order a reader and a screen reader take them in - and the ink last, as it
 * lies over the rest. What a canvas gives up is what OneNote gives up: a
 * text that comes out taller in the browser than in OneNote (another font)
 * can run into the element below it, as it would on OneNote's own page.
 *
 * Ink is drawn as inline SVG, one drawing a container, in the strokes' own
 * HIMETRIC coordinates (onemodel.h, one_stroke) - the browser scales them.
 */
#ifndef WOPI_ONEHTML_H
#define WOPI_ONEHTML_H

#include "onemodel.h"
#include "buf.h"

/* the most pages of one section that are written; a section with more says
 * how many were left out */
#define ONE_HTML_MAX_PAGES 2000u

/* Appends the section doc to out as OneNote's reading view lays it out: the
 * section's colour, if it has one, as a first line "<!--colour rrggbb-->"
 * (the service draws the section's tab in it), the page list (<nav
 * class="plist">, a link to each page by its title, a subpage's with
 * class="l2" or "l3"; data-i and data-d on the link of a page that may be
 * made a level deeper or less deep, onemodel.h, one_doc_page_may_level), the
 * pages (<article class="page" id="{{@}}-n">, n from 1, each holding its
 * canvas <div class="cv">: the title block <div class="ttl">, the outlines
 * <div class="el"> and the ink <svg class="ink">), and a style rule that
 * marks the link of the page shown. The service puts the section's
 * prefix in place of {{@}} and writes the section's tab: it knows the
 * section's name from the host, the worker that calls this has only the
 * file. Returns 1, or 0 if out failed (it is sticky: out->failed). */
int one_html_pages(const one_doc *doc, buf *out);

/* The name the page list gives page i of doc (from 0): the text of the
 * first run of its title a reader would see, without the blanks at its end
 * - UTF-8, a view of the document's own text in *name, which lives as long
 * as doc. Empty for a page without a title (the list then says so in the
 * reader's language) and for a page the section does not have. A copy of
 * the page is listed by it (from 1.0.1700: lokworker.c, run_onecopy). */
void one_html_page_name(const one_doc *doc, size_t i, struct dsc64$descriptor *name);

/* A version of a page as an article of the section's page (from 1.0.1690):
 * doc is the version read as a document of its own (onemodel.h,
 * one_doc_open_version), page the place among the section's pages of the
 * page it is a version of (from 1), ver its number (from 1, the oldest) -
 * the article's address is "{{@}}-<page>v<ver>", its class "page ver".
 * Nothing in it names an object: it cannot be changed. 1; 0 if doc has no
 * page or out failed. */
int one_html_version(const one_doc *doc, size_t page, size_t ver, buf *out);

#endif
