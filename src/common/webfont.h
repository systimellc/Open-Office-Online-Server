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
 * webfont.h - a font file as a web page needs it
 *
 * The OneNote page's text is drawn by the browser, and a browser draws
 * with a font it has: one installed on its machine, or one the page's
 * stylesheet gives it (@font-face). The server gives the pages its own
 * fonts that way (app.c, "web fonts"). It never serves a font file of the
 * system: at its start it reads each font file, and what a browser is sent
 * is a file this module wrote from it - a WOFF2 file with the tables of
 * one font - into a directory of the server's own.
 *
 * Three things are read from a font file (TrueType, OpenType/CFF, or a
 * collection of them):
 *
 * - whether it is a font at all: the table directory of each font in the
 *   file, with every table inside the file and no table named twice. A
 *   file that is something else, or cut short, is no font here
 *   (webfont_count 0, webfont_face 0) - an error of the data, never of
 *   the program.
 * - what a stylesheet says of it: the family's name, the weight and
 *   whether it is italic, and for a font that can be drawn in many
 *   weights or widths (a variable font) from where to where
 *   (webfont_axis); the full name and the PostScript name, by which a
 *   browser finds the font on a reader's machine (a rule's local(): app.c,
 *   wf_rule; onefont.h says why the family's name is not enough).
 * - what its maker allows (the embedding permissions of the OS/2 table,
 *   fsType), and whether its character map is one for symbols alone - a
 *   browser draws a text with such a font as Windows does, each letter as
 *   the symbol at its place.
 *
 * What is written (webfont_woff2) is a WOFF2 file (W3C, "WOFF File Format
 * 2.0"): the font's tables as they are - no table is transformed -,
 * without the digital signature, which the new file would not match, in
 * a Brotli stream (RFC 7932) of stored meta-blocks. Stored, not
 * compressed: the file is as large as the font. A browser reads it as any
 * WOFF2 file.
 *
 * Pure (no I/O), so it is unit-tested and run on damaged files
 * (test/webfont_mutate_test.c).
 */
#ifndef WOPI_WEBFONT_H
#define WOPI_WEBFONT_H

#include "dsc.h"
#include "buf.h"

#define WEBFONT_FILE_MAX   (64u * 1024u * 1024u)   /* a font file that is read: bytes  */
#define WEBFONT_FACES_MAX  64u    /* fonts of one collection that are looked at       */
#define WEBFONT_TABLES_MAX 128u   /* tables of one font                               */
#define WEBFONT_FAMILY_MAX 31u    /* characters of a family's name (see
                                   * webfont_family_fits)                             */
#define WEBFONT_LOCAL_MAX  63u    /* ... of a full name and a PostScript name         */

/* What webfont_face says of a font, in one number - 0: not a font this
 * module gives a page. */
#define WEBFONT_IS       0x80000000u    /* a font, with a family's name               */
#define WEBFONT_ITALIC   0x00010000u    /* italic or oblique                          */
#define WEBFONT_SYMBOL   0x00020000u    /* no character map for text (Unicode)        */
#define WEBFONT_PART     0x00040000u    /* its family's name is that of one weight or
                                         * width of a larger family ("Montserrat
                                         * Thin"): the font names the whole as well  */
#define WEBFONT_EMBED    0x00300000u    /* what its maker allows: one of ...          */
#define WEBFONT_EMBED_NO   0x00000000u  /* ... nothing: restricted, bitmaps only, or
                                         * the font does not say                      */
#define WEBFONT_EMBED_VIEW 0x00100000u  /* ... to show and print a document           */
#define WEBFONT_EMBED_EDIT 0x00200000u  /* ... to edit one too, or anything
                                         * (editable, installable)                    */
#define WEBFONT_WEIGHT(look) ((look) & 0x3FFu)   /* 1 to 1000: 400 regular, 700 bold  */

/* an axis of a variable font (webfont_axis) */
#define WEBFONT_AXIS_WEIGHT 0x77676874u          /* 'wght': 400 regular, 700 bold     */
#define WEBFONT_AXIS_WIDTH  0x77647468u          /* 'wdth': per cent of the usual     */
#define WEBFONT_AXIS_IS     0x80000000u          /* the font has it, ...              */
#define WEBFONT_AXIS_LOW(range)  (((range) >> 12) & 0xFFFu)   /* ... from this value  */
#define WEBFONT_AXIS_HIGH(range) ((range) & 0xFFFu)           /* ... to this one      */

/* 1 if name can be the name of a font's family in a OneNote page of this
 * server: 1 to WEBFONT_FAMILY_MAX letters, digits, spaces, hyphens and
 * underscores, and no space first or last. One rule for the three that
 * have to agree on it: what a run of a page carries as its font (the
 * page's script, the worker, the view: onehtml.c writes no other
 * character into a style), what the server answers the font box (app.c,
 * GET onefonts), and which fonts it gives the pages. */
int webfont_family_fits(const struct dsc$descriptor *name);

/* The names a font of that family may have as a single font, on a
 * machine that has it installed: appended to list, a line feed after
 * each. A browser finds an installed font by its family's name - or, in
 * the source of a rule (local()), by the font's own full name or
 * PostScript name, and on Windows that is often the only way: the
 * browsers there file the fonts under other families than OneNote names
 * them by (onefont.h). Of a font nobody has read, the family's name is
 * all that is known, and these are the guesses from it. They rest on how
 * fonts are named: a font has its words three times -
 *
 *   in the family's name, apart by blanks or a hyphen
 *       "Adelboden-Bold", "Linotype Univers 320 CnLight"
 *   in the full name, apart by blanks
 *       "Adelboden Bold"
 *   in the PostScript name, which has no blanks, the style after a
 *   hyphen or after nothing
 *       "AdelbodenBold", "LinotypeUnivers-420Cn"
 *
 * (the examples are the names in font files of this project's owner, in
 * which 1.0.1810, which tried the family's name alone, found neither).
 * So the lines are: the name; the name and " Regular"; and, where the
 * name has more than one word, the words apart by blanks, the words
 * together with a hyphen before the second, the third ... in turn, and
 * the words together - each once, none that is the name again. For the
 * regular font of a family, which is the one a family's name alone
 * stands for. What they cannot find: a font whose other names have other
 * words than its family's - a foundry's short forms spelled out, a
 * number left away. 1, or 0 if list did not take them; family is a name
 * webfont_family_fits has let through. */
int webfont_spellings(const struct dsc$descriptor *family, buf *list);

/* A number that says whether bytes are still what they were: the 64-bit
 * FNV-1a hash of data. The server keeps it for each copy it wrote and
 * sends a copy only if the file it reads back has that number - a file
 * of the temporary directory that something else changed is not sent.
 * Not a signature: it tells a changed file from an unchanged one, not a
 * forged one from a true one. */
uint64_t webfont_sum(const struct dsc64$descriptor *data);

/* How many fonts the file holds that this module can read: 1 for a font
 * file, the number of fonts for a collection (at most WEBFONT_FACES_MAX),
 * 0 for anything else. */
unsigned int webfont_count(const struct dsc64$descriptor *file);

/* The font number index (from 0) of the file: 0 if there is none, it is
 * damaged, has no outlines or no name webfont_family_fits takes;
 * otherwise WEBFONT_IS with its weight, WEBFONT_ITALIC, WEBFONT_SYMBOL,
 * WEBFONT_PART and one of WEBFONT_EMBED_*. family, full and ps (class D) receive the
 * family's name (name 1), the full name (4) and the PostScript name (6) -
 * the English ones of Windows' names where the font has them; full and ps
 * are left empty where they are not 1 to WEBFONT_LOCAL_MAX letters,
 * digits, spaces, hyphens, underscores and full stops. */
uint32_t webfont_face(const struct dsc64$descriptor *file, unsigned int index, struct dsc$descriptor *family,
                      struct dsc$descriptor *full, struct dsc$descriptor *ps);

/* From where to where that font can be drawn along the axis tag
 * (WEBFONT_AXIS_WEIGHT, WEBFONT_AXIS_WIDTH): WEBFONT_AXIS_IS with the two
 * values, whole numbers from 1 to 1000 that leave nothing of the axis out;
 * 0 for a font that has no such axis or one value on it, and for no font. */
uint32_t webfont_axis(const struct dsc64$descriptor *file, unsigned int index, uint32_t tag);

/* That font as a WOFF2 file, appended to out: 1, or 0 if the file has no
 * such font or out could not take it (out then holds a part, which the
 * caller discards). */
int webfont_woff2(const struct dsc64$descriptor *file, unsigned int index, buf *out);

#endif
