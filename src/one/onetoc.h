/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onetoc.h - the notebook index (.onetoc2), the file a WOPI host opens for a
 * notebook.
 *
 * Why this is separate from onemodel. On SharePoint a OneNote notebook is a
 * FOLDER, not a file: an "Open Notebook.onetoc2" index plus one .one per
 * register (section). The host opens the .onetoc2, so that is the file this
 * server is handed. The .onetoc2 is the same [MS-ONESTORE] container as a
 * section, but its objects are not pages - they are the notebook's list of
 * registers. onemodel turns a section into a page tree; this turns the index
 * into the register list a landing page shows and that links to each section.
 *
 * What a register entry carries ([MS-ONE] notebook properties, read from a
 * real index): a file name (prid 0x1C001D6B, "Unknown Register.one"), a file
 * identity GUID (0x1C001D94) equal to that .one's Header.guidFile, an order
 * (0x14001CB9) and a tab colour (0x14001CBE). The GUID is what ties an index
 * entry to its section file independently of the name.
 *
 * Fetching the sections themselves needs their bytes, which WOPI only serves
 * per file (the host opened the index, not the folder); assembling the whole
 * notebook therefore depends on folder access the server may not have. This
 * layer models the index alone; the registers are named so the server can
 * address each one when it can.
 */
#ifndef WOPI_ONETOC_H
#define WOPI_ONETOC_H

#include <stddef.h>
#include <stdint.h>
#include "onestore.h"
#include "dsc.h"
#include "wopiblk.h"   /* the server's control block ids */

/* One register (section) of the notebook, as the index lists it. Strings are
 * class S views of UTF-8 in the document's zone; they live until the zone is
 * reset or freed. */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor filename;  /* "Unknown Register.one" (as stored)    */
    struct dsc$descriptor name;      /* display name: filename without .one    */
    uint32_t order;                  /* sort key within the notebook           */
    uint32_t colour;                 /* tab colour, a COLORREF as stored;
                                      * 0xFFFFFFFF none (a group, or a section
                                      * of no colour)                         */
    uint8_t  guid[16];               /* FileIdentityGuid == the .one guidFile  */
    int      has_guid;
    int      group;                  /* a section group: the entry names a
                                      * folder (its name does not end in .one) */
} one_register;
#define one_register_BID BLK$K_ONE_REGISTER

typedef struct one_toc one_toc;
#define one_toc_BID BLK$K_ONE_TOC

/* Parse a .onetoc2 image into the register list, allocating from the vmsrt
 * zone. The image is passed as a 64-bit descriptor (dsc.h); its memory is
 * borrowed and must outlive the result. Both forms are read: the desktop
 * index, and the index as SharePoint keeps it - a desktop shell of no entries
 * with the entries in the server packaging after it ([MS-ONESTORE] 2.8). The
 * entries are the sections and the section groups (folders) of the notebook,
 * or of the group the index is in: in the order the index's own object lists
 * them where the packaging gives it (it leaves out entries of sections that no
 * longer exist, which SharePoint's index still carries), else in the order of
 * their numbers. An entry may name a section or folder that is not there: the
 * caller matches the names against the files it has. NULL on failure, with a
 * reason in *why. */
one_toc *one_toc_open(unsigned int zone, const struct dsc64$descriptor *file, const struct dsc$descriptor **why);

/* The number of entries, and a copy of entry i into *out (1), or 0 where
 * there is none: the entries are read by index through the table's
 * descriptor, never by an address into it (README, coding standard 21). */
size_t one_toc_count(const one_toc *toc);
int    one_toc_reg(const one_toc *toc, size_t i, one_register *out);

#endif /* WOPI_ONETOC_H */
