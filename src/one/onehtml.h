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
 * Layout. OneNote places the elements of a page freely on a canvas
 * (offsets in centimetres, [MS-ONE] 2.3). A browser cannot know how tall a
 * text block will be until it has laid it out, so absolute positions would
 * let a long paragraph run into the element below it. The elements are
 * therefore written in the order of their vertical offset, each indented by
 * its horizontal offset and as wide as OneNote made it: the reading order
 * and the shape of a page are kept, and no text covers other text.
 */
#ifndef WOPI_ONEHTML_H
#define WOPI_ONEHTML_H

#include "onemodel.h"
#include "buf.h"

/* the most pages of one section that are written; a section with more says
 * how many were left out */
#define ONE_HTML_MAX_PAGES 2000u

/* Appends the pages of the section doc to out, each an <article>. The
 * section's heading and its place in the notebook are the service's to
 * write: it knows the section's name from the host, the worker that calls
 * this has only the file. Returns 1, or 0 if out failed (it is sticky:
 * out->failed). */
int one_html_pages(const one_doc *doc, buf *out);

#endif
