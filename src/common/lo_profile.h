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
