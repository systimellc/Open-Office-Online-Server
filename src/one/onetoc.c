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
#include "onepkg.h"   /* an index as SharePoint keeps it */

/* The TOC's register object and the properties that describe it ([MS-ONE]
 * notebook properties; ids verified against a real .onetoc2). */
#define JCID_TOC_REGISTER   0x00000001u
#define PRID_FILE_NAME      0x1C001D6Bu   /* the .one file's name (UTF-16)     */
#define PRID_FILE_GUID      0x1C001D94u   /* FileIdentityGuid == .one guidFile */
#define PRID_ORDER          0x14001CB9u   /* position within the notebook      */
#define PRID_COLOUR         0x14001CBEu   /* tab colour                        */
/* an entry without a colour: a group's (folders have none), or a section's
 * whose colour is "none" - the value OneNote writes for that */
#define TOC_NO_COLOUR       0xFFFFFFFFu
/* How far into an index SharePoint's packaging is looked for (one_toc_open):
 * the shell in front of it is 1216 bytes in every index SharePoint 2019 gave;
 * the bound only keeps a crafted file from making the search long */
#define PKG_SCAN_MAX        (1024u * 1024u)

struct one_toc {
    blk_head blk;                  /* block id, length (dsc.h, "control blocks") */
    unsigned int  zone;
    struct dsc$descriptor_a regs;  /* one_register elements, from the zone   */
    size_t        nreg;            /* ... of which in use                    */
};

/* The entries as they are read. Every table is an array descriptor of the
 * zone, as long as its room, with the count in use beside it: nothing here
 * is reached by an address and an index (README, coding standard 21). */
typedef struct {
    blk_head blk;                  /* block id, length (dsc.h, "control blocks") */
    unsigned int  zone;
    const onestore *s;
    struct dsc$descriptor_a regs;  /* one_register elements                  */
    size_t nreg;
    /* the packaged form: each entry's object identity (beside regs, same
     * index), and the entries the index's own object lists, in its order */
    struct dsc$descriptor_a keys;  /* one_xguid elements, as long as regs    */
    struct dsc$descriptor_a order; /* one_xguid elements, all in use         */
    int oom;
} tbuilder;
#define tbuilder_BID BLK$K_TBUILDER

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
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid tbuilder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_name(tbuilder *b, struct dsc$descriptor *out, const struct dsc64$descriptor *value)
{
    BLK_IN(b, tbuilder);
    DSC64_IN(value);
    /* the value's code units, read through its descriptor, every offset
     * below len (README, coding standard 21) */
    size_t len = value->dsc64$pq_pointer ? (size_t) value->dsc64$q_length : 0;
    size_t i, n = 0, p = 0;
    struct dsc$descriptor o;
    char *buf;
    /* drop a trailing UTF-16 NUL */
    while (len >= 2 && rd_le16(value, len - 2) == 0) len -= 2;
    for (i = 0; i + 1 < len; i += 2) {
        unsigned c = rd_le16(value, i);
        n += c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
    }
    /* a name a 32-bit descriptor cannot hold is no name (a data error:
     * the entry is left out for want of one) */
    if (n == 0 || n > 0xFFFFu) {
        dsc_view(out, "", 0);
    } else {
        buf = (char *) zalloc(b->zone, n);
        if (!buf) {
            b->oom = 1;
        } else {
            /* the UTF-8, written through a descriptor of the block n long */
            dsc_view(&o, buf, n);
            for (i = 0; i + 1 < len; i += 2) {
                unsigned c = rd_le16(value, i);
                if (c < 0x80) {
                    ch_put(&o, p++, c);
                } else if (c < 0x800) {
                    ch_put(&o, p++, 0xC0 | (c >> 6));
                    ch_put(&o, p++, 0x80 | (c & 0x3F));
                } else {
                    ch_put(&o, p++, 0xE0 | (c >> 12));
                    ch_put(&o, p++, 0x80 | ((c >> 6) & 0x3F));
                    ch_put(&o, p++, 0x80 | (c & 0x3F));
                }
            }
            dsc_view(out, buf, p);
        }
    }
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
*   Date        Designer    Coder        What was changed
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

typedef struct {
    blk_head blk;                  /* block id, length (dsc.h, "control blocks") */
    tbuilder *b;
    one_register *r;
} capctx;
#define capctx_BID BLK$K_TOC_CAPCTX

static int is_group_name(const struct dsc$descriptor *filename);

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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int cap_cb(uint32_t prid, uint8_t type, const struct dsc64$descriptor *value, size_t at, void *user)
{
    DSC64_IN(value);
    capctx *c = (capctx *) user;
    BLK_IN(c, capctx);
    /* the value's length, which each read below is checked against */
    size_t len = value->dsc64$pq_pointer ? (size_t) value->dsc64$q_length : 0;
    (void) at;      /* where the value lives: only the writer needs that */
    if (prid == PRID_FILE_NAME && type == ONE_PT_LEN_DATA) set_name(c->b, &c->r->filename, value);
    else if (prid == PRID_FILE_GUID && type == ONE_PT_LEN_DATA && len == sizeof c->r->guid) {
        rd_get(c->r->guid, sizeof c->r->guid, value, 0);
        c->r->has_guid = 1;
    }
    else if (prid == PRID_ORDER && type == ONE_PT_4BYTES && len == 4) c->r->order = rd_le32(value, 0);
    else if (prid == PRID_COLOUR && type == ONE_PT_4BYTES && len == 4) c->r->colour = rd_le32(value, 0);
    return 1;
}

/*
* Function: reg_add
*
* Description: The index of a new, zeroed entry of b - its register and its
*              identity, in the two tables that grow together, doubling
*              (arr_grow) - or (size_t) -1 with b->oom set where the zone has
*              no room.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          tbuilder *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid tbuilder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       An identity slot beside each entry
*   2026-12-12  Bruli       Claude       Makes the head of the control block it fills (dsc.h, "control blocks")
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t reg_add(tbuilder *b)
{
    BLK_IN(b, tbuilder);
    size_t at = (size_t) -1, room = arr_count(&b->regs);
    unsigned int st = SS$_NORMAL;
    /* both tables grow together: keys[i] is the identity of regs[i] */
    if (b->nreg == room) {
        size_t nc = room ? room * 2u : 16u;
        st = arr_grow(&b->regs, nc, b->zone);
        if ($VMS_STATUS_SUCCESS(st)) st = arr_grow(&b->keys, nc, b->zone);
    }
    if ($VMS_STATUS_SUCCESS(st)) at = b->nreg++;
    else b->oom = 1;
    return at;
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
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       b          tbuilder *      const           IN
*       r          one_register *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid tbuilder or r is not a valid one_register.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int have_guid(const tbuilder *b, const one_register *r)
{
    BLK_IN(b, tbuilder);
    BLK_IN(r, one_register);
    one_register x;
    size_t i;
    int have = 0;
    for (i = 0; !have && i < b->nreg; i++) {
        arr_get(&x, sizeof x, &b->regs, i);
        have = x.has_guid && mem_eq(x.guid, r->guid, sizeof x.guid);
    }
    return have;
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
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Says whether an entry is a section group
*   2026-12-06  Bruli       Claude       An entry without a colour has none, not black
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int build_cb(const onestore *s, const one_filenode *node, void *user)
{
    BLK_IN(s, onestore);
    tbuilder *b = (tbuilder *) user;
    BLK_IN(b, tbuilder);
    if (node->id == 0x02D || node->id == 0x02E || node->id == 0x0A4 || node->id == 0x0A5) {
        size_t used = 0, at;
        one_fcr pset = one_fnd_ref(s, node, &used);
        if (used + 8 <= node->fnd_len) {
            uint32_t jcid = rd_le32(&s->file, node->fnd_off + used + 4);
            if (jcid == JCID_TOC_REGISTER) {
                one_register tmp;
                capctx cx;
                mem_fill(&tmp, 0, sizeof tmp);
                blk_init(&tmp.blk, one_register_BID, sizeof tmp);
                tmp.colour = TOC_NO_COLOUR;      /* until the entry gives one */
                mem_fill(&cx, 0, sizeof cx);
                blk_init(&cx.blk, capctx_BID, sizeof cx);
                cx.b = b;
                cx.r = &tmp;
                one_propset_parse(s, pset, cap_cb, &cx, (const struct dsc$descriptor **) 0);
                /* a register must have a file name; dedupe by identity GUID */
                if (tmp.filename.dsc$w_length && !(tmp.has_guid && have_guid(b, &tmp))) {
                    derive_display(&tmp.name, &tmp.filename);
                    tmp.group = is_group_name(&tmp.filename);
                    /* copied into its slot by arr_put (mem_move, LIB$MOVC5),
                     * not by a struct assignment: one_register is larger than
                     * the size at which the compiler would turn "=" into a
                     * libc memcpy */
                    at = reg_add(b);
                    if (at != (size_t) -1) arr_put(&b->regs, at, &tmp, sizeof tmp);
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
*              enough. The elements move by index through the array descriptor
*              r (arr_get/arr_put, mem_move inside), not by struct assignment,
*              for the same no-libc reason as in build_cb.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       r          dsc$descriptor_a *  const           IN
*       n          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void sort_by_order(const struct dsc$descriptor_a *r, size_t n)
{
    ARR_IN(r);
    size_t i, j;
    one_register key, prev;
    int more;
    /* an insertion sort, each element moved by index through r */
    for (i = 1; i < n; i++) {
        arr_get(&key, sizeof key, r, i);
        j = i;
        more = 1;
        while (more && j > 0) {
            arr_get(&prev, sizeof prev, r, j - 1u);
            more = prev.order > key.order;
            if (more) {
                arr_put(r, j, &prev, sizeof prev);
                j--;
            }
        }
        arr_put(r, j, &key, sizeof key);
    }
}

/*
* Function: is_group_name
*
* Description: 1 if an entry's file name is that of a section group - a folder,
*              whose name does not end in ".one" (in any case) - else 0. The
*              index lists sections and section groups alike, by the name of
*              their file or folder.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       filename   dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if filename is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_group_name(const struct dsc$descriptor *filename)
{
    DSC_IN(filename);
    static const $DESCRIPTOR(ext, ".one");
    struct dsc$descriptor tail;
    if (filename->dsc$w_length < ext.dsc$w_length) return 1;
    dsc_part(&tail, filename, filename->dsc$w_length - ext.dsc$w_length, ext.dsc$w_length);
    return str$case_blind_compare(&tail, &ext) != 0;
}

/*
* Function: pkg_space_cb
*
* Description: onepkg's space: an index has one object space, whose objects are
*              its entries - nothing to note.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       user       void *       -               IN/OUT
*       osid       one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (an index as SharePoint keeps it)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pkg_space_cb(void *user, const one_xguid *osid)
{
    (void) user;
    (void) osid;
    return 1;
}

/*
* Function: pkg_object_cb
*
* Description: onepkg's object, of an index in the packaging: an entry (an
*              object with a file name) is taken into its slot - a later
*              revision's declaration of the same identity replaces the earlier
*              one's, as for a section - and the index's own object (the one
*              that lists the entries: it references objects, and has no file
*              name) gives the order of the entries, which it references in
*              that order. Returns 0 only when memory ran out.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       user       void *            -               IN/OUT
*       po         one_pkg_object *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if po is not a
*               valid one_pkg_object.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (an index as SharePoint keeps it)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pkg_object_cb(void *user, const one_pkg_object *po)
{
    BLK_IN(po, one_pkg_object);
    tbuilder *b = (tbuilder *) user;
    BLK_IN(b, tbuilder);
    one_register tmp;
    one_xguid x;
    capctx cx;
    size_t i, nrefs = arr_count(&po->refs);
    int found = 0, ok = 1;
    /* the packaging gives the whole JCID; the index's objects have the
     * index 1 in it, as the desktop form's declarations say (build_cb) */
    if ((po->jcid & 0xFFFFu) != JCID_TOC_REGISTER) return 1;
    mem_fill(&tmp, 0, sizeof tmp);
    blk_init(&tmp.blk, one_register_BID, sizeof tmp);
    tmp.colour = TOC_NO_COLOUR;                  /* until the entry gives one */
    mem_fill(&cx, 0, sizeof cx);
    blk_init(&cx.blk, capctx_BID, sizeof cx);
    cx.b = b;
    cx.r = &tmp;
    one_propset_parse(b->s, po->pset, cap_cb, &cx, (const struct dsc$descriptor **) 0);
    if (b->oom) return 0;
    /* The index's own object is the one that references objects - its
     * entries, in their order (its property 0x24001CF6, an array of object
     * ids); an entry references none and has a file name. Its references
     * are copied element by element: the reader's table is gone when this
     * callback returns. */
    if (nrefs && !tmp.filename.dsc$w_length) {
        arr_free1(&b->order, b->zone);
        ok = $VMS_STATUS_SUCCESS(arr_get1(&b->order, sizeof(one_xguid), nrefs, b->zone));
        if (!ok) b->oom = 1;
        for (i = 0; ok && i < nrefs; i++) {
            arr_get(&x, sizeof x, &po->refs, i);
            arr_put(&b->order, i, &x, sizeof x);
        }
    }
    if (ok && tmp.filename.dsc$w_length) {
        derive_display(&tmp.name, &tmp.filename);
        tmp.group = is_group_name(&tmp.filename);
        /* the entry of the same identity, where one was read already */
        for (i = 0; !found && i < b->nreg; i++) {
            arr_get(&x, sizeof x, &b->keys, i);
            found = x.n == po->key.n && mem_eq(x.guid, po->key.guid, sizeof x.guid);
        }
        if (found) i--;
        else i = reg_add(b);
        ok = i != (size_t) -1;
        /* arr_put, not an assignment: see build_cb */
        if (ok) {
            arr_put(&b->regs, i, &tmp, sizeof tmp);
            arr_put(&b->keys, i, &po->key, sizeof po->key);
        }
    }
    return ok;
}

/*
* Function: in_index_order
*
* Description: The entries of a packaged index in the order its own object
*              lists them (pkg_object_cb): an entry it lists twice is taken at
*              its first place, and an entry it does not list is left out - an
*              index SharePoint keeps carries entries of sections and groups
*              that were deleted long ago, which the index's object no longer
*              names. With no such object the entries are left in the order of
*              their numbers (sort_by_order), as for the desktop form.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          tbuilder *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid tbuilder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (an index as SharePoint keeps it)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void in_index_order(tbuilder *b)
{
    BLK_IN(b, tbuilder);
    struct dsc$descriptor_a na, used;
    one_register r;
    one_xguid want, key;
    size_t i, j, n = 0, norder = arr_count(&b->order);
    int found;
    arr_view(&na, (void *) 0, sizeof(one_register), 0);
    arr_view(&used, (void *) 0, 1, 0);
    if (!norder || !b->nreg) {
        sort_by_order(&b->regs, b->nreg);
    } else if (!$VMS_STATUS_SUCCESS(arr_get1(&na, sizeof(one_register), b->nreg, b->zone)) ||
               !$VMS_STATUS_SUCCESS(arr_get1(&used, 1, b->nreg, b->zone))) {
        arr_free1(&na, b->zone);
        arr_free1(&used, b->zone);
        b->oom = 1;
    } else {
        /* each identity of the index's own list, in its order: the first
         * entry of that identity not taken yet (arr_get1 zeroed used) */
        for (i = 0; i < norder; i++) {
            arr_get(&want, sizeof want, &b->order, i);
            found = 0;
            for (j = 0; !found && j < b->nreg; j++) {
                arr_get(&key, sizeof key, &b->keys, j);
                found = !arr_u8(&used, j) && key.n == want.n && mem_eq(key.guid, want.guid, sizeof key.guid);
            }
            if (found) {
                arr_set_u8(&used, j - 1u, 1);
                arr_get(&r, sizeof r, &b->regs, j - 1u);
                arr_put(&na, n++, &r, sizeof r);
            }
        }
        arr_free1(&used, b->zone);
        arr_free1(&b->regs, b->zone);
        mem_move(&b->regs, &na, sizeof na);
        b->nreg = n;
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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       The index as SharePoint keeps it (packaging)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    blk_init(&b.blk, tbuilder_BID, sizeof b);
    b.zone = zone;
    arr_view(&b.regs, (void *) 0, sizeof(one_register), 0);
    arr_view(&b.keys, (void *) 0, sizeof(one_xguid), 0);
    arr_view(&b.order, (void *) 0, sizeof(one_xguid), 0);
    if (!file) { ONE_WHY(why, "no image"); return (one_toc *) 0; }
    /* An index SharePoint keeps is a desktop index of no entries - a 1216-byte
     * shell, its one object space without a revision - followed by the
     * notebook's entries in the server packaging ([MS-ONESTORE] 2.8): seen in
     * every index of a SharePoint 2019 library copied out by WebDAV. The
     * packaging is read where the image begins with it, else where it is
     * found after the shell; a desktop index is read as before. */
    {
        struct dsc64$descriptor pkg;
        uint64_t at = 0, end = file->dsc64$q_length;
        int found = one_pkg_is(file);
        if (!found) {
            if (!onestore_open(&s, file, why)) return (one_toc *) 0;
            if (!s.is_toc) { ONE_WHY(why, "not a .onetoc2 (this is a section)"); return (one_toc *) 0; }
            b.s = &s;
            onestore_walk(&s, s.root_list, build_cb, &b, why);
            if (b.oom) { ONE_WHY(why, "out of memory"); return (one_toc *) 0; }
            if (!b.nreg) {
                if (end > PKG_SCAN_MAX) end = PKG_SCAN_MAX;
                /* past the header; the shell's structures are 8-aligned */
                for (at = 1024; !found && at + 64 <= end; at += 8) {
                    dsc64_part(&pkg, file, at, file->dsc64$q_length - at);
                    found = one_pkg_is(&pkg);
                    if (found) break;
                }
            }
        }
        if (found) {
            static const one_pkg_sink sink = { pkg_space_cb, pkg_object_cb, NULL };
            const struct dsc$descriptor *pwhy = (const struct dsc$descriptor *) 0;
            dsc64_part(&pkg, file, at, file->dsc64$q_length - at);
            onestore_view(&s, &pkg);
            b.s = &s;
            if (!one_pkg_read(zone, &pkg, &sink, &b, (one_pkg_stats *) 0, &pwhy)) {
                if (b.oom) ONE_WHY(why, "out of memory");
                else if (why) *why = pwhy;
                return (one_toc *) 0;
            }
            if (b.oom) { ONE_WHY(why, "out of memory"); return (one_toc *) 0; }
            in_index_order(&b);
        } else {
            sort_by_order(&b.regs, b.nreg);
        }
    }
    if (b.oom) { ONE_WHY(why, "out of memory"); return (one_toc *) 0; }

    toc = (one_toc *) zalloc(zone, sizeof *toc);
    if (!toc) { ONE_WHY(why, "out of memory"); return (one_toc *) 0; }
    mem_fill(toc, 0, sizeof *toc);
    blk_init(&toc->blk, one_toc_BID, sizeof *toc);
    toc->zone = zone;
    /* the table goes to the result as it is (its descriptor moved, the zone
     * keeps the memory); the scratch tables go back */
    mem_move(&toc->regs, &b.regs, sizeof b.regs);
    toc->nreg = b.nreg;
    arr_free1(&b.keys, zone);
    arr_free1(&b.order, zone);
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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t one_toc_count(const one_toc *toc)
{
    return toc ? toc->nreg : 0;
}

/*
* Function: one_toc_reg
*
* Description: Copies the i-th entry of the table of contents toc into *out
*              (its descriptors are views of the zone's memory, which lives as
*              long as toc): 1, or 0 - out untouched - if there is none.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       toc        one_toc *       const           IN
*       i          size_t          -               IN
*       out        one_register *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_toc_reg(const one_toc *toc, size_t i, one_register *out)
{
    int have = i < toc->nreg;
    /* the entry copied whole out of the table (its head comes with it) */
    if (have) arr_get(out, sizeof *out, &toc->regs, i);
    return have;
}
