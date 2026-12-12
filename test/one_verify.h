/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_verify.h - structural checks on a OneNote section image, shared by the
 * revision tests (one_rev_test.c runs them on a file, one_edit_test.c on every
 * image the writer produces). Test code: libc is fine here.
 *
 * Why these checks and not "it reopens". Our reader is forgiving - it walks a
 * list until the nodes run out and never looks at the transaction log - so an
 * image can reopen in it and still be one OneNote refuses. These checks are
 * the rules of [MS-ONESTORE] that the reader does not enforce, each first
 * shown to hold for the files OneNote itself wrote (run one_rev_test on an
 * untouched section: every check must pass there, or the check is wrong):
 *
 *   - every transaction's sentinel carries the running CRC of the log;
 *   - Header.cbExpectedFileLength is the size of the image;
 *   - every file node list reachable from the root has exactly the number of
 *     FileNodes its last transaction-log entry says (ChunkTerminators not
 *     counted), and every fragment of it carries the list's id and the next
 *     sequence number;
 *   - every ObjectGroupListReference names the id its group starts with, and
 *     the ObjectInfoDependencyOverrides after it carries the CRC of the
 *     reference counts that group declares;
 *   - in a revision manifest list, every rid is unique and every ridDependent
 *     is the rid of an earlier manifest of the same list.
 */
#ifndef ONE_VERIFY_H
#define ONE_VERIFY_H

#include "onestore.h"
#include "one_test.h"
#include "onerev.h"
#include <stdio.h>
#include <string.h>

static uint32_t v_rd32(const uint8_t *p)
{
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}
static uint64_t v_rd64(const uint8_t *p) { return (uint64_t) v_rd32(p) | ((uint64_t) v_rd32(p + 4) << 32); }

typedef struct {
    int fails;
    int quiet;
    unsigned lists, groups, manifests, dependent;
} vstate;

#define VFAIL(v, ...) do { (v)->fails++; if (!(v)->quiet) { printf("  VERIFY FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* -- a group: the reference counts it declares, and the id it starts with -- */
typedef struct { uint32_t reg; uint8_t gid[20]; int has_gid; unsigned decls; } vgroup;

static int vgroup_cb(const onestore *s, const one_filenode *node, void *user)
{
    vgroup *g = (vgroup *) user;
    const uint8_t *d = one_bytes(s);
    size_t used = 0, p;
    uint8_t c[4] = { 0, 0, 0, 0 };
    switch (node->id) {
    case 0x0B4: if (node->fnd_len >= 20) { memcpy(g->gid, d + node->fnd_off, 20); g->has_gid = 1; } return 1;
    case 0x0A4: case 0x0C4: (void) one_fnd_ref(s, node, &used); c[0] = d[node->fnd_off + used + 9]; break;
    case 0x0A5: case 0x0C5: (void) one_fnd_ref(s, node, &used); memcpy(c, d + node->fnd_off + used + 9, 4); break;
    case 0x072: p = node->fnd_off + 8; c[0] = d[p]; break;      /* oid 4, jcid 4, cRef 1 */
    case 0x073: p = node->fnd_off + 8; memcpy(c, d + p, 4); break;
    default: return 1;
    }
    g->reg = one_crc32_run(g->reg, T64(c, 4));
    g->decls++;
    return 1;
}

/* -- one list: count its nodes, check its fragments, recurse into children -- */
typedef struct {
    vstate *v;
    uint32_t nodes;
    /* revision manifest bookkeeping (only meaningful in a manifest list) */
    uint8_t rids[4096][20]; unsigned nrid;
    vgroup lastgroup; int have_group; uint8_t lastgid[20];
} vlist;

static void verify_list(const onestore *s, one_fcr first, vstate *v, int depth);

static int vlist_cb(const onestore *s, const one_filenode *node, void *user)
{
    vlist *l = (vlist *) user;
    const uint8_t *f = one_bytes(s) + node->fnd_off;
    static const uint8_t zero20[20];
    l->nodes++;

    if (node->id == 0x01B || node->id == 0x01E || node->id == 0x01F) {
        unsigned i;
        l->v->manifests++;
        for (i = 0; i < l->nrid; i++)
            if (!memcmp(l->rids[i], f, 20)) VFAIL(l->v, "rid %08x declared twice in one manifest list", v_rd32(f));
        if (memcmp(f + 20, zero20, 20)) {
            l->v->dependent++;
            for (i = 0; i < l->nrid; i++) if (!memcmp(l->rids[i], f + 20, 20)) break;
            if (i == l->nrid) VFAIL(l->v, "ridDependent %08x is not an earlier manifest of the list", v_rd32(f + 20));
        }
        if (l->nrid < 4096) memcpy(l->rids[l->nrid++], f, 20);
    }
    if (node->id == 0x0B0) {
        size_t used = 0;
        one_fcr child = one_fnd_ref(s, node, &used);
        const struct dsc$descriptor *e = NULL;
        mem_fill(&l->lastgroup, 0, sizeof l->lastgroup);
        l->lastgroup.reg = ONE_CRC32_INIT;
        l->have_group = 0;
        if (!one_fcr_is_real(s, child)) VFAIL(l->v, "object group reference is not a real chunk");
        else if (!onestore_walk(s, child, vgroup_cb, &l->lastgroup, &e)) VFAIL(l->v, "object group unreadable: %.*s", WHY_ARGS(e));
        else {
            l->have_group = 1;
            l->v->groups++;
            if (used + 20 > node->fnd_len || !l->lastgroup.has_gid || memcmp(f + used, l->lastgroup.gid, 20))
                VFAIL(l->v, "ObjectGroupListReference id differs from ObjectGroupStart oid");
        }
    }
    if (node->id == 0x084) {
        size_t used = 0;
        one_fcr ref = one_fnd_ref(s, node, &used);
        /* inline data only (the reference is fcrNil); with no overrides the
         * crc is the group's reference counts alone */
        if (ref.stp == UINT64_MAX && used + 12 <= node->fnd_len && l->have_group &&
            v_rd32(f + used) == 0 && v_rd32(f + used + 4) == 0) {
            uint32_t stored = v_rd32(f + used + 8), got = ONE_CRC32_FINAL(l->lastgroup.reg);
            if (stored != got) VFAIL(l->v, "ObjectInfoDependencyOverrides crc 0x%08X, group's reference counts give 0x%08X", stored, got);
        }
        l->have_group = 0;
    }
    if (node->base_type == 2 && l->v->fails < 50) {
        one_fcr child = one_fnd_ref(s, node, (size_t *) 0);
        if (one_fcr_is_real(s, child)) verify_list(s, child, l->v, 0);
    }
    return 1;
}

static void verify_list(const onestore *s, one_fcr first, vstate *v, int depth)
{
    vlist *l = calloc(1, sizeof *l);
    const struct dsc$descriptor *e = NULL;
    uint32_t id, want = 0, seq = 0;
    one_fcr frag = first;
    (void) depth;
    l->v = v;
    v->lists++;
    id = v_rd32(one_bytes(s) + first.stp + 8);

    /* fragments: same list id, sequence 0, 1, 2 ... */
    while (one_fcr_is_real(s, frag) && frag.cb >= ONE_FRAG_MIN && seq < 100000) {
        if (v_rd64(one_bytes(s) + frag.stp) != ONE_FRAG_MAGIC) { VFAIL(v, "list 0x%X fragment %u: bad magic", id, seq); break; }
        if (v_rd32(one_bytes(s) + frag.stp + 8) != id) VFAIL(v, "list 0x%X fragment %u carries id 0x%X", id, seq, v_rd32(one_bytes(s) + frag.stp + 8));
        if (v_rd32(one_bytes(s) + frag.stp + 12) != seq) VFAIL(v, "list 0x%X fragment %u has sequence %u", id, seq, v_rd32(one_bytes(s) + frag.stp + 12));
        if (v_rd64(one_bytes(s) + frag.stp + frag.cb - 8) != ONE_FRAG_FOOTER) VFAIL(v, "list 0x%X fragment %u: bad footer", id, seq);
        {
            size_t nx = (size_t) (frag.stp + frag.cb - 20);
            frag.stp = v_rd64(one_bytes(s) + nx);
            frag.cb = v_rd32(one_bytes(s) + nx + 8);
        }
        seq++;
    }

    if (!onestore_walk(s, first, vlist_cb, l, &e)) VFAIL(v, "list 0x%X unreadable: %.*s", id, WHY_ARGS(e));
    if (!one_txlog_count(s, id, &want)) VFAIL(v, "list 0x%X is not in the transaction log", id);
    else if (want != l->nodes) VFAIL(v, "list 0x%X has %u nodes, the transaction log says %u", id, l->nodes, want);
    free(l);
}

/* Run every check on an image. Returns the number of failures (0 = sound). */
static int verify_store(const uint8_t *d, size_t n, int quiet, vstate *stats)
{
    onestore s;
    one_txinfo tx;
    const struct dsc$descriptor *err = NULL;
    vstate v;
    mem_fill(&v, 0, sizeof v);
    v.quiet = quiet;
    if (!onestore_open(&s, T64(d, n), &err)) { VFAIL(&v, "open: %.*s", WHY_ARGS(err)); goto out; }
    if (!one_txlog_info(&s, &tx)) { VFAIL(&v, "transaction log unusable"); goto out; }
    if (tx.crc_bad) VFAIL(&v, "%u of %u transaction CRCs do not match", tx.crc_bad, tx.ctransactions);
    if (v_rd64(d + ONE_HDR_CB_EXPECTED) != n)
        VFAIL(&v, "cbExpectedFileLength %llu, image is %zu bytes", (unsigned long long) v_rd64(d + ONE_HDR_CB_EXPECTED), n);
    verify_list(&s, s.root_list, &v, 0);
out:
    if (stats) *stats = v;
    return v.fails;
}

#endif /* ONE_VERIFY_H */
