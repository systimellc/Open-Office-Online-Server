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
 * onefont.h - how a OneNote page names a font to the browser
 *
 * A run of a OneNote page carries its font by a name: the name of the
 * font's family as Windows' older text interface (GDI) lists it, which is
 * what OneNote's font box shows and writes. The browser draws the run,
 * and it has to find the font by that name. There are three ways it can,
 * and a fourth for a font that is nowhere; a page offers them in this
 * order.
 *
 * 1. The family itself: font-family:'Times New Roman'. That is the font
 *    of the reader's machine, where the browser knows it by that name.
 *
 * 2. The font of the reader's machine by another name. The browsers on
 *    Windows do not ask GDI. They ask DirectWrite, which sorts the fonts
 *    into families of its own: a font whose family is "Gill Sans Ultra
 *    Bold" to GDI, and to OneNote, is the weight 900 of "Gill Sans"
 *    there, and font-family:'Gill Sans Ultra Bold' finds nothing - the
 *    font is installed, OneNote draws with it, and the browser draws
 *    Times New Roman. (Chromium knows a few such names by itself - a
 *    family's name with " Light", " Black", " Condensed" after a blank -
 *    and no others: not "Adelboden-Black", not a foundry's "Blk" or
 *    "Cn".) What a browser does find an installed font by, whatever its
 *    family, is the font's own full name or PostScript name, in a rule:
 *    @font-face{...;src:local("...")}.
 *
 * 3. The server's copy of the font (app.c, "web fonts"; webfont.h), for a
 *    reader whose machine does not have it at all - where the server has
 *    the font and its maker allows giving it.
 *
 * 4. Another font of the same family, where the reader's machine has the
 *    font by none of its names and there is no copy: the families the
 *    name begins with, the longest first (onehtml.c, font_kin). OneNote
 *    for Windows does that itself - a text in "Linotype Univers 320
 *    CnLight" on a machine that has the 420, 620 and 720 of Linotype
 *    Univers and not the 320 is drawn with the 420 there, and not in
 *    OneNote's default font -, and a page that showed such a text in
 *    Times New Roman did not look like the notebook. On Windows this way
 *    also reaches the family a font is filed under that is installed
 *    and that way 2 did not find - the name without its words of weight
 *    and width. Which font of the family is drawn with goes by the
 *    text's weight then, not by those words: it may be a sister of the
 *    one that was meant.
 *
 * 2 and 3 need a rule, and a rule declares a family. It is never declared
 * under the family's own name: a stylesheet that declares a font under
 * the name of an installed one does not add to that font, it takes its
 * place, the whole family's, and whatever the stylesheet has of the family
 * is then all the browser draws with (1.0.1760 declared the copies that
 * way; a family the server had in part, or in one weight of many, was
 * drawn wrongly on machines that have it complete). So the rules declare
 * the family's name and ONE_FONT_FACE, and wherever a page says which font
 * a text has, it names the two, and after them the families of way 4 -
 *
 *     font-family:'Times New Roman','Times New Roman @face','Times New','Times'
 *
 * The browser takes the first it has. With the font installed and known
 * by its family that is the reader's own, as if there were no rules at
 * all, and nothing is fetched.
 *
 * Who declares the second name. One of two, never both:
 *
 * - The server's stylesheet (onefonts.css), for every font the server has
 *   read: under the font's exact names on a reader's machine - local(),
 *   the full name and the PostScript name from the font's own name table
 *   - and after them, where the font may be given, the server's copy. A
 *   font the server has and may not give (its maker allows no embedding)
 *   is declared all the same, with the names alone: the reader who has
 *   it installed sees it, and no byte of it leaves the server.
 * - The page, for a font the server knows nothing of: a guess from the
 *   one thing the page has, the name. A font has its words three times -
 *   in the family's name, in the full name and in the PostScript name -,
 *   each written its own way: "Adelboden-Bold", "Adelboden Bold",
 *   "AdelbodenBold". So the guess is the family's name written each of
 *   those ways (webfont.h, webfont_spellings; 1.0.1810 tried the name as
 *   it is, and that with " Regular", and found neither of the two fonts
 *   it was made for). The worker, which writes the page (onehtml.c), does
 *   not know which fonts the server has, so it writes a mark for each
 *   font a section's texts name - ONE_FONT_MARK, the name,
 *   ONE_FONT_MARK_END -, and the server puts the guess in its place
 *   where its own stylesheet has no rule for that font, and nothing
 *   where it has (app.c, one_place). Never both: a browser chooses a
 *   rule of a family by weight and style first and does not try another
 *   rule of the family when the chosen one finds no font - a guess for
 *   the regular weight would hide the server's rule for a family whose
 *   only font is, say, of weight 900 (tried in Chromium).
 *
 * Until 1.0.1800 the second name was the family's and " @server", it
 * stood for the server's copy alone, and it was written for every font -
 * also for one the server did not give, where it named nothing. A font a
 * reader had installed, and the server did not give, was then drawn only
 * if the browser knew it by its family's name (way 1).
 *
 * Four writers have to agree on the second name: the view (onehtml.c
 * writes a run's style), the server's stylesheets (app.c: the page's own
 * fonts and the rules of onefonts.css), the server where it writes a
 * page's guess (app.c, one_place), and the page's script when it sets a
 * font (web/onenote.js, FONT_FACE and fontCss). A reader of a style takes
 * the first name and nothing else (web/onenote.js, family): the second is
 * never a font's name in a file.
 *
 * The addition has a character no family's name can have here (a name is
 * of letters, digits, spaces, hyphens and underscores:
 * webfont_family_fits), so no font is ever taken for another one's rule.
 * The mark begins like the mark of a section's place, {{@}} (onehtml.c):
 * no text of a section can hold either, a brace of the text is written
 * as &#123;. The name in a mark is at most ONE_FONT_MARK_NAME bytes - what
 * a run's format holds of a font's name (onepkg.h, ONE_FMT_FONT_MAX;
 * onehtml.c holds the two together) -, and the server looks no further
 * for the mark's end.
 */
#ifndef WOPI_ONEFONT_H
#define WOPI_ONEFONT_H

#define ONE_FONT_FACE     " @face"
#define ONE_FONT_MARK     "{{@font "
#define ONE_FONT_MARK_END "}}"
#define ONE_FONT_MARK_NAME 32u

#endif
