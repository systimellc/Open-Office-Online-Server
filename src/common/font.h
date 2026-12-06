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
 * font.h - font-file validation and the font-alias list
 *
 * The setup step installs admin-provided font files so documents render
 * with the fonts they name (a server has the fonts of Windows, not the
 * ones a company writes its letters in). Only real sfnt font files are
 * installed - the directory is given by an administrator, but a
 * validated magic number keeps an unrelated file from being copied into
 * the system font store.
 *
 * The alias list ("Helvetica=Arial; Calibri=Carlito") maps
 * a font name to the font to draw with instead, so a document naming a
 * font the server has under another name - or does not have - is drawn
 * with a chosen font rather than an arbitrary default. It becomes
 * LibreOffice's font replacement table in the profile of every job
 * (lo_profile.c), which is what the documents are drawn by, and GDI's
 * FontSubstitutes table at installation (src/win/setup.c).
 *
 * Both are pure (no I/O), so they are unit-tested; the installation and
 * the registry writes are the Windows setup's job (src/win/setup.c).
 */
#ifndef WOPI_FONT_H
#define WOPI_FONT_H

#include "dsc.h"

enum { FONT_NONE = 0, FONT_TTF, FONT_OTF, FONT_TTC, FONT_LEGACY };

/* the sfnt kind from the first bytes of a font file (head: four of them or
 * more), or FONT_NONE if the magic is not one of the font signatures */
int font_sfnt_kind(const struct dsc$descriptor *head);

/* 1 if a file of that name is called like a font file: it ends in .ttf,
 * .otf or .ttc, in any mix of upper and lower case, and is more than
 * that ending. What a file is its first bytes say (font_sfnt_kind); this
 * is for telling an administrator that a file he meant as a font was not
 * taken as one. */
int font_file_name(const struct dsc$descriptor *name);

/* iterate "from=to; from2=to2": with *pos starting at 0, each call fills
 * from/to (views into list, trimmed of blanks) and advances *pos, and
 * returns 1 while an entry with a non-empty name and substitute remains, 0
 * at the end. Malformed entries (no '=', empty side) are skipped. */
int font_alias_next(const struct dsc$descriptor *list, int *pos, struct dsc$descriptor *from,
                    struct dsc$descriptor *to);

/* The pairs of that list LibreOffice is given (lo_profile.c writes them
 * into an XML file): the same iteration, less the pairs with a name that
 * is not text - valid UTF-8, no control character - or longer than
 * FONT_PAIR_NAME_MAX bytes, and ending after FONT_PAIRS_MAX of them. *n
 * counts the pairs returned so far and starts at 0 like *pos. One rule,
 * here, for the three that have to agree on it: the profile, the line in
 * the log that says what the profile got, and the worker, which takes a
 * font that has such a pair off the list of the missing ones. */
#define FONT_PAIRS_MAX     32u
#define FONT_PAIR_NAME_MAX 100u
int font_pair_next(const struct dsc$descriptor *list, int *pos, unsigned *n, struct dsc$descriptor *from,
                   struct dsc$descriptor *to);

#endif
