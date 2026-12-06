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
 * cluster.c - cluster edit-lock naming (see cluster.h)
 */
#include "cluster.h"
#include "plat.h"

/*
* Function: cluster_hash
*
* Description: FNV-1a 64-bit of the bytes - a lock-file name, never a security
*              hash
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t cluster_hash(const struct dsc$descriptor *s)
{
    DSC_IN(s);
    const unsigned char *p = (const unsigned char *) s->dsc$a_pointer;
    uint64_t h = 1469598103934665603ULL;      /* FNV-1a offset basis */
    size_t i;
    for (i = 0; i < s->dsc$w_length; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;                 /* FNV-1a prime */
    }
    return h;
}

/*
* Function: cluster_lock_path
*
* Description: build <ClusterLockDir><sep><16 hex of hash(name)>.lock into out;
*              returns 0 when no ClusterLockDir is configured (single node)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       name       dsc$descriptor *  const           IN
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int cluster_lock_path(const config *c, const struct dsc$descriptor *name, struct dsc$descriptor *out)
{
    DSC_IN(name);
    DSC_IN(out);
    static const $DESCRIPTOR(k_sep, PLAT_SEP);
    static const $DESCRIPTOR(k_ext, ".lock");
    static const $DESCRIPTOR(hx, "0123456789abcdef");
    uint64_t h;
    char t[16];
    int i;
    struct dsc$descriptor hexv;
    if (!c->cluster_dir.dsc$w_length) return 0;
    h = cluster_hash(name);
    /* 16 hex digits, most significant first */
    for (i = 0; i < 16; i++) t[15 - i] = hx.dsc$a_pointer[(h >> (4 * i)) & 0xF];
    dsc_view(&hexv, t, 16);
    return $VMS_STATUS_SUCCESS(str$concat(out, &c->cluster_dir, &k_sep, &hexv, &k_ext, DSC_END));
}
