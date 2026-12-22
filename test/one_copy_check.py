#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
"""one_copy_check.py - what the request that copies a page into a section
(onepkg.c, one_pkg_copy_page: Move/copy of the page list's menu;
one_change_test --op copy writes it) makes of the section, checked as a host
would see it: the request is applied as a host applies it
(one_pack.cobalt_apply), and the section the host then holds is read back -
its structure here, its pages by one_html (the server's own reader).

    one_copy_check.py one_html target.one request.bin source.one <page> after.one [kept|new]

target.one is the section the request was made for, source.one the section
the page was taken from (the same file for a copy within a section), <page>
the page's number in the source.

Checked:
  1. the host applies it (the expected storage index is the target's own);
  2. the target's root object space has a new current revision on the one
     before, and one cell is new: the copy's page space, one revision
     declaring role 1 (the page manifest) and role 2 (the page's metadata);
     every other cell is as it was;
  3. read back, the target has one page more, the last, and it reads
     exactly as the source's page does - text, places, the picture's bytes -,
     and every page before it as it did;
  4. the request's objects: the section node again, one page series, one
     page manifest, one page node, and the copy's are closed - every
     reference is null or names an object the request declares -, under
     identities
     neither section has (but the section node's own): the server's reader
     keys a section's objects by identity alone, and a copy with its page's
     identities, in its page's section, would not be shown;
  5. each file the page holds: a file data object with a GUID of its own -
     none of the source's - and an Object Data BLOB named by that GUID,
     numbered 1, with bytes;
  6. with "kept" the new page's metadata - and the section's copy of it -
     names the page by a GUID the source's page metadata holds (a page that
     is moved), with "new" by one the source does not hold.
What this cannot check is SharePoint itself, and OneNote for Windows.
"""
import os
import sys

# python3 -I leaves the script's own directory off the path: one_pack and
# the new page's check are taken from beside this file
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import one_pack as P  # noqa: E402
import one_page_check as N  # noqa: E402

JCID_SECTION = 0x00060007
JCID_SERIES = 0x00060008
JCID_PAGE = 0x0006000B
JCID_MANIFEST = 0x00060037
JCID_PAGE_META = 0x00020030
JCID_FILE_DATA = 0x00080000        # the bit that marks a file data object
PRID_FDO_GUID = 0x1C00343E
PRID_ENTITY = 0x1C001C30           # NotebookManagementEntityGuid
DE_BLOB = 0x0A

fails = 0


def check(cond, what):
    global fails
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        fails += 1


def entity(objs):
    """the NotebookManagementEntityGuid values the page metadata objects
    among objs hold"""
    out = []
    for o in objs.values():
        props = P.object_props(o) if o.get("jcid") == JCID_PAGE_META else None
        if props and props.get(PRID_ENTITY):
            out.append(props[PRID_ENTITY])
    return out


def main(argv):
    one_html, target, request, source, page, after = argv[:6]
    mode = argv[6] if len(argv) > 6 else None
    page = int(page)
    pkg = open(target, "rb").read()
    src = open(source, "rb").read()
    req = open(request, "rb").read()
    how, new = P.cobalt_apply(pkg, req)
    check(how == "applied", "the host applies the request: its expected storage index is the target's own (%s)" % how)
    if how != "applied":
        return 1
    open(after, "wb").write(new)

    before, now = N.cells_and_revisions(pkg), N.cells_and_revisions(new)
    root = [c for c in before if c in now and now[c] and before[c] and now[c][0][0] != before[c][0][0]]
    added = [c for c in now if c not in before]
    check(len(root) == 1 and now[root[0]][1:] == before[root[0]] and now[root[0]][0][1] == before[root[0]][0][0]
          and now[root[0]][0][2] == [] and now[root[0]][0][3] == 1,
          "the root object space has a new current revision on the one before, declaring no roots, with one "
          "object group; every other cell is as it was")
    ok = len(added) == 1 and len(now[added[0]]) == 1
    if ok:
        _, base, roots, groups = now[added[0]][0]
        ok = base == b"\x00" and [r for r, _ in roots] == [1, 2] and groups == 1
    check(ok, "one new cell: the copy's page space, one revision without a base declaring role 1 (the page "
              "manifest) and role 2 (the page's metadata), one object group")

    p0, p1, ps = N.pages(one_html, target), N.pages(one_html, after), N.pages(one_html, source)
    check(1 <= page <= len(ps), "the source has the page asked for (%d of %d)" % (page, len(ps)))
    if not 1 <= page <= len(ps):
        return 1
    check(len(p1) == len(p0) + 1 and p1[:len(p0)] == p0,
          "read back: one page more, and every page before it as it was (%d -> %d pages)" % (len(p0), len(p1)))
    check(bool(p1) and p1[-1] == ps[page - 1],
          "the new page, the last, reads exactly as the source's page %d does (%d bytes of it)"
          % (page, len(ps[page - 1])))

    objs = P.request_objects(req)
    count = lambda j: len([o for o in objs.values() if o.get("jcid") == j])
    check(count(JCID_SECTION) == 1 and count(JCID_SERIES) == 1 and count(JCID_MANIFEST) == 1
          and count(JCID_PAGE) == 1,
          "the request declares the section node again, one page series, one page manifest and one page node "
          "(%d objects)" % len(objs))
    # the section node names its other page series too, which stay where
    # they are: its references are not the copy's
    loose = [r for o in objs.values() if o.get("jcid") != JCID_SECTION
             for r in o.get("refs", []) if r != b"\x00" and r not in objs]
    check(not loose, "the copy's objects are closed: every reference is null or names an object the request "
                     "declares (%d that do not)" % len(loose))
    manifest = [o for o in objs.values() if o.get("jcid") == JCID_MANIFEST]
    node = [k for k, o in objs.items() if o.get("jcid") == JCID_PAGE]
    check(len(manifest) == 1 and len(node) == 1 and node[0] in manifest[0].get("refs", []),
          "the page manifest names the page node")
    held = dict(P.section_objects(pkg))
    held.update(P.section_objects(src))
    section = [k for k, o in objs.items() if o.get("jcid") == JCID_SECTION]
    reused = [k for k in objs if k in held and k not in section]
    check(not reused, "but for the section node, no object has an identity either section holds (%d that have)"
          % len(reused))

    parsed = P._put_request(req)
    blobs = {}
    for e in parsed[3]:
        gid, t, j = P._elem(e)
        if t == DE_BLOB:
            blobs[P.xguid_parts(gid)] = len(e) - j
    files = [P.object_props(o) or {} for o in objs.values() if (o.get("jcid") or 0) & JCID_FILE_DATA]
    theirs = set()
    for o in P.section_objects(src).values():
        if (o.get("jcid") or 0) & JCID_FILE_DATA:
            theirs.add((P.object_props(o) or {}).get(PRID_FDO_GUID))
    named = [f.get(PRID_FDO_GUID) for f in files]
    check(len(blobs) == len(files) and all(g and (g, 1) in blobs and blobs[(g, 1)] > 8 for g in named)
          and not [g for g in named if g in theirs] and len(set(named)) == len(named),
          "each file of the page: a file data object with a GUID of its own - none of the source's - and an "
          "Object Data BLOB named by it, numbered 1, with bytes (%d file(s), %d BLOB(s))" % (len(files), len(blobs)))

    if mode in ("kept", "new"):
        # the GUIDs the source's pages are named by - of all its pages: a
        # kept one must be among them, a new one must not
        mine, had = entity(objs), entity(P.section_objects(src))
        if mode == "kept":
            check(len(mine) >= 1 and len(set(mine)) == 1 and mine[0] in had,
                  "the new page's metadata names the page by a GUID the source's metadata holds: the page keeps "
                  "it, as a page that is moved does")
        else:
            check(len(mine) >= 1 and len(set(mine)) == 1 and mine[0] not in had,
                  "the new page's metadata names the page by a GUID of its own, none the source holds")
    print("ALL CHECKS PASSED" if not fails else "%d check(s) FAILED" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
