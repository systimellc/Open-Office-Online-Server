/*
 * Copyright (C) Bruli, 2026
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

/*
 * lo_profile.h - LibreOffice user profile for one conversion job
 */
#ifndef WOPI_LO_PROFILE_H
#define WOPI_LO_PROFILE_H

#include "dsc.h"

/* creates <profile>/user/registrymodifications.xcu with the hardened
 * settings; profile is created if needed. aliases: the text of
 * FontAliases ("From=To; From2=To2", may be empty) - its pairs, as
 * font_pair_next() gives them (font.h), become LibreOffice's font
 * replacement table (lo_profile.c says how). */
int lo_profile_write(const struct dsc$descriptor *profile, const struct dsc$descriptor *aliases);

#endif
