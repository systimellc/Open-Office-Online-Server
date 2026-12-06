/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onetoc.c - parse a .onetoc2 notebook index into its register list
 * (onetoc.h). Clean-room from [MS-ONESTORE]/[MS-ONE]; the property ids were
 * confirmed against a real index file. No libc - zone memory, mem_* copies,
 * STR$ descriptors, like the rest of src/one.
 */
#include "onetoc.h"

/* The TOC's register object and the properties that describe it ([MS-ONE]
 * notebook properties; ids verified against a real .onetoc2). */
#define JCID_TOC_REGISTER   0x00000001u
#define PRID_FILE_NAME      0x1C001D6Bu   /* the .one file's name (UTF-16)     */
#define PRID_FILE_GUID      0x1C001D94u   /* FileIdentityGuid == .one guidFile */
#define PRID_ORDER          0x14001CB9u   /* position within the notebook      */
#define PRID_COLOUR         0x14001CBEu   /* tab colour                        */

struct one_toc {
    unsigned int  zone;
    one_register *regs;
    size_t        nreg;
};

typedef struct {
    unsigned int  zone;
    const onestore *s;
    one_register *regs;
    size_t nreg, capreg;
    int oom;
} tbuilder;

/*
* Function: rd32
*
* Description: The little-endian 32-bit number at p, read a byte at a time.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       p          uint8_t *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

/*
* Function: set_name
*
* Description: UTF-16LE -> UTF-8 in the zone, as a class S view (BMP, like
*              onemodel). The stored name keeps OneNote's trailing NUL; it is
*              dropped here so the name is clean for display and for building a
*              sibling URL.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          tbuilder *          -               IN/OUT
*       out        dsc$descriptor *    -               OUT
*       value      dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_name(tbuilder *b, struct dsc$descriptor *out, const struct dsc64$descriptor *value)
{
    DSC64_IN(value);
    /* the value's bytes, read in this function only, every index against len */
    const uint8_t *data = (const uint8_t *) value->dsc64$pq_pointer;
    size_t len = data ? (size_t) value->dsc64$q_length : 0;
    size_t i, n = 0, p = 0;
    char *buf;
    /* drop a trailing UTF-16 NUL */
    while (len >= 2 && data[len - 2] == 0 && data[len - 1] == 0) len -= 2;
    for (i = 0; i + 1 < len; i += 2) {
        unsigned c = (unsigned) data[i] | ((unsigned) data[i + 1] << 8);
        n += c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
    }
    if (n == 0) { dsc_view(out, "", 0); return; }
    buf = (char *) zalloc(b->zone, n);
    if (!buf) { b->oom = 1; return; }
    for (i = 0; i + 1 < len; i += 2) {
        unsigned c = (unsigned) data[i] | ((unsigned) data[i + 1] << 8);
        if (c < 0x80) buf[p++] = (char) c;
        else if (c < 0x800) { buf[p++] = (char) (0xC0 | (c >> 6)); buf[p++] = (char) (0x80 | (c & 0x3F)); }
        else { buf[p++] = (char) (0xE0 | (c >> 12)); buf[p++] = (char) (0x80 | ((c >> 6) & 0x3F)); buf[p++] = (char) (0x80 | (c & 0x3F)); }
    }
    dsc_view(out, buf, p);
}

/*
* Function: derive_display
*
* Description: a display name is the filename without a trailing
*              ".one"/".onetoc2". The result is a view into the same zone bytes
*              as the filename (a shorter length), so nothing is copied.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  -               OUT
*       filename   dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if filename is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void derive_display(struct dsc$descriptor *name, const struct dsc$descriptor *filename)
{
    DSC_IN(filename);
    static const $DESCRIPTOR(ext1, ".one");
    static const $DESCRIPTOR(ext2, ".onetoc2");
    size_t n = filename->dsc$w_length;
    struct dsc$descriptor tail;
    /* the name's last bytes as a string, compared with each extension.
     * dsc_part clamps, so a name shorter than the extension gives a tail of
     * another length, which cannot compare equal. */
    dsc_part(&tail, filename, n >= ext2.dsc$w_length ? n - ext2.dsc$w_length : 0, ext2.dsc$w_length);
    if (str$compare_eql(&tail, &ext2) == 0) {
        n -= ext2.dsc$w_length;
    } else {
        dsc_part(&tail, filename, n >= ext1.dsc$w_length ? n - ext1.dsc$w_length : 0, ext1.dsc$w_length);
        if (str$compare_eql(&tail, &ext1) == 0) n -= ext1.dsc$w_length;
    }
    dsc_part(name, filename, 0, n);
}

typedef struct { tbuilder *b; one_register *r; } capctx;

/*
* Function: cap_cb
*
* Description: The properties of a section's entry that the table of contents
*              needs. Each is taken only in the type and length it must have -
*              a GUID of 16 bytes, a 4-byte number - so a property of the same
*              id with another shape is passed over instead of being read as
*              something it is not.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       prid       uint32_t            -               IN
*       type       uint8_t             -               IN
*       value      dsc64$descriptor *  const           IN
*       at         size_t              -               IN
*       user       void *              -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int cap_cb(uint32_t prid, uint8_t type, const struct dsc64$descriptor *value, size_t at, void *user)
{
    DSC64_IN(value);
    capctx *c = (capctx *) user;
    /* the value's bytes for the fixed-size reads below, each behind a test
     * of len */
    const uint8_t *data = (const uint8_t *) value->dsc64$pq_pointer;
    size_t len = data ? (size_t) value->dsc64$q_length : 0;
    (void) at;      /* where the value lives: only the writer needs that */
    if (prid == PRID_FILE_NAME && type == ONE_PT_LEN_DATA) set_name(c->b, &c->r->filename, value);
    else if (prid == PRID_FILE_GUID && type == ONE_PT_LEN_DATA && len == 16) {
        mem_move(c->r->guid, data, 16);
        c->r->has_guid = 1;
    }
    else if (prid == PRID_ORDER && type == ONE_PT_4BYTES && len == 4) c->r->order = rd32(data);
    else if (prid == PRID_COLOUR && type == ONE_PT_4BYTES && len == 4) c->r->colour = rd32(data);
    return 1;
}

/*
* Function: reg_slot
*
* Description: grow the register array by doubling (no libc: zalloc + mem_move
*              + zfree)
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          tbuilder *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static one_register *reg_slot(tbuilder *b)
{
    if (b->nreg == b->capreg) {
        size_t nc = b->capreg ? b->capreg * 2 : 16;
        one_register *na = (one_register *) zalloc(b->zone, nc * sizeof(one_register));
        if (!na) { b->oom = 1; return (one_register *) 0; }
        if (b->regs) { mem_move(na, b->regs, b->nreg * sizeof(one_register)); zfree(b->zone, b->regs); }
        b->regs = na;
        b->capreg = nc;
    }
    {
        one_register *r = &b->regs[b->nreg++];   /* take the slot and count it */
        mem_fill(r, 0, sizeof *r);
        return r;
    }
}

/*
* Function: have_guid
*
* Description: has a register with this identity already been taken? OneNote
*              keeps revisions newest-first, so the first one seen is the
*              current entry; a later duplicate (same guid) is skipped.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       b          tbuilder *   const           IN
*       g          uint8_t[16]  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int have_guid(const tbuilder *b, const uint8_t g[16])
{
    size_t i;
    for (i = 0; i < b->nreg; i++)
        if (b->regs[i].has_guid && mem_eq(b->regs[i].guid, g, 16)) return 1;
    return 0;
}

/*
* Function: build_cb
*
* Description: The file node callback of the walk through the notebook's table
*              of contents: for every object declaration of a section register
*              (jcid JCID_TOC_REGISTER) reads its file name and identity and
*              adds it to the list - once per identity GUID, and only with a
*              file name; a register that finds no room is left out. Follows
*              child lists. Always 1: every node is visited.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       s          onestore *      const           IN
*       node       one_filenode *  const           IN
*       user       void *          -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int build_cb(const onestore *s, const one_filenode *node, void *user)
{
    tbuilder *b = (tbuilder *) user;
    if (node->id == 0x02D || node->id == 0x02E || node->id == 0x0A4 || node->id == 0x0A5) {
        size_t used = 0;
        one_fcr pset = one_fnd_ref(s, node, &used);
        if (used + 8 <= node->fnd_len) {
            uint32_t jcid = rd32(one_bytes(s) + node->fnd_off + used + 4);
            if (jcid == JCID_TOC_REGISTER) {
                one_register tmp;
                capctx cx;
                mem_fill(&tmp, 0, sizeof tmp);
                cx.b = b; cx.r = &tmp;
                one_propset_parse(s, pset, cap_cb, &cx, (const struct dsc$descriptor **) 0);
                /* a register must have a file name; dedupe by identity GUID */
                if (tmp.filename.dsc$w_length && !(tmp.has_guid && have_guid(b, tmp.guid))) {
                    one_register *r = reg_slot(b);
                    if (r) {
                        /* copy via mem_move, not a struct assignment: one_register
                         * is larger than the size at which the compiler would turn
                         * "=" into a libc memcpy. mem_move (LIB$MOVC5, DSC/DSC64)
                         * has no such size limit. */
                        mem_move(r, &tmp, sizeof tmp);
                        derive_display(&r->name, &r->filename);
                    }
                }
            }
        }
    }
    if (node->base_type == 2) {
        one_fcr child = one_fnd_ref(s, node, (size_t *) 0);
        if (one_fcr_is_real(s, child)) {
            onestore_walk(s, child, build_cb, b, (const struct dsc$descriptor **) 0);
        }
    }
    return 1;
}

/*
* Function: sort_by_order
*
* Description: insertion sort by order (notebooks have few registers); stable
*              enough. The element moves go through mem_move, not struct
*              assignment, for the same no-libc reason as in reg_slot's caller.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       r          one_register *  -               IN/OUT
*       n          size_t          -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void sort_by_order(one_register *r, size_t n)
{
    size_t i, j;
    one_register key;
    for (i = 1; i < n; i++) {
        mem_move(&key, &r[i], sizeof key);
        for (j = i; j > 0 && r[j - 1].order > key.order; j--) mem_move(&r[j], &r[j - 1], sizeof r[j]);
        mem_move(&r[j], &key, sizeof key);
    }
}

/*
* Function: one_toc_open
*
* Description: A walk that ends early on damage still leaves the registers
*              found up to there, and those are returned: a table of contents
*              with a damaged tail should list what can be listed. Only running
*              out of memory makes the result unusable.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
one_toc *one_toc_open(unsigned int zone, const struct dsc64$descriptor *file, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    tbuilder b;
    onestore s;
    one_toc *toc;

    mem_fill(&b, 0, sizeof b);
    b.zone = zone;
    if (!file) { ONE_WHY(why, "no image"); return (one_toc *) 0; }
    if (!onestore_open(&s, file, why)) return (one_toc *) 0;
    if (!s.is_toc) { ONE_WHY(why, "not a .onetoc2 (this is a section)"); return (one_toc *) 0; }
    b.s = &s;
    onestore_walk(&s, s.root_list, build_cb, &b, why);
    if (b.oom) { ONE_WHY(why, "out of memory"); return (one_toc *) 0; }

    sort_by_order(b.regs, b.nreg);

    toc = (one_toc *) zalloc(zone, sizeof *toc);
    if (!toc) { ONE_WHY(why, "out of memory"); return (one_toc *) 0; }
    mem_fill(toc, 0, sizeof *toc);
    toc->zone = zone;
    toc->regs = b.regs;
    toc->nreg = b.nreg;
    return toc;
}

/*
* Function: one_toc_count
*
* Description: The number of sections in the table of contents toc (0 for
*              NULL).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       toc        one_toc *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
size_t one_toc_count(const one_toc *toc) { return toc ? toc->nreg : 0; }

/*
* Function: one_toc_reg
*
* Description: The i-th section of the table of contents toc, or NULL if there
*              is none.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       toc        one_toc *  const           IN
*       i          size_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
const one_register *one_toc_reg(const one_toc *toc, size_t i)
{
    return (toc && i < toc->nreg) ? &toc->regs[i] : (const one_register *) 0;
}
