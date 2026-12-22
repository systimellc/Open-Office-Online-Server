#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
"""one_unversion_check.py - what the request that takes a version off a
page's history (onepkg.c, one_pkg_remove_version: Delete on a version's bar;
one_change_test --op unversion writes it) makes of the section, checked as a
host would see it: the request is applied as a host applies it
(one_pack.cobalt_apply), and the section the host then holds is read back -
its structure here, its pages and versions by the worker itself.

    one_unversion_check.py lokworker section.one request.bin <page> <left> after.one

<left> is how many versions the page lists afterwards.

Checked:
  1. the host applies it (the expected storage index is the section's own);
  2. no cell is new and none is gone - the version's own cell stays in the
     file, as it does in the sections SharePoint keeps - and one cell
     changed: the page's space in the history's context, which has a new
     current revision on the one before, declaring no roots, with one object
     group. The page's cell in the default context is as it was;
  3. the request declares one object, the history's root
     (jcidVersionHistoryContent), and nothing else; with <left> 0 that root
     has no property at all - a history without versions has no list, not a
     list of none;
  4. read back by the worker, the page lists <left> versions - one fewer -,
     numbered anew from the oldest, and every page reads exactly as before;
  5. each version that is left is still read (the worker asked for it), and
     the one after the last is not there.
"""
import os
import re
import sys
import tempfile

# python3 -I leaves the script's own directory off the path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import one_pack as P  # noqa: E402
import one_page_check as N  # noqa: E402
import one_version_check as V  # noqa: E402

JCID_VERSIONS = 0x0006003C         # jcidVersionHistoryContent
HISTORY = P.gbytes("{7111497F-1B6B-4209-9491-C98B04CF4C5A}")
DEFAULT = P.gbytes("{84DEFAB9-AAA3-4A0D-A3A8-520C77AC7073}")

fails = 0


def check(cond, what):
    global fails
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        fails += 1


def context_of(cell):
    """the context of a Cell ID (its first Extended GUID): the GUID's bytes"""
    a, _ = P._xguid(cell, 0)
    return P.xguid_parts(a)[0]


def entries(nav, page):
    """the versions' entries that follow page's link in the page list"""
    lines = [l for l in nav.split("\n") if l]
    at = [k for k, l in enumerate(lines) if 'href="#{{@}}-%d"' % page in l]
    out = []
    for l in lines[at[0] + 1:] if at else []:
        if 'class="pv"' not in l:
            break
        out.append(l)
    return (lines[at[0]] if at else ""), out


def main(argv):
    lokworker, section, request, page, left, after = argv[:6]
    page, left = int(page), int(left)
    pkg = open(section, "rb").read()
    req = open(request, "rb").read()
    how, new = P.cobalt_apply(pkg, req)
    check(how == "applied", "the host applies the request: its expected storage index is the section's own (%s)" % how)
    if how != "applied":
        return 1
    open(after, "wb").write(new)

    before, now = N.cells_and_revisions(pkg), N.cells_and_revisions(new)
    changed = [c for c in now if c in before and now[c] != before[c]]
    check(set(now) == set(before),
          "no cell is new and none is gone: the version's own cell stays in the file (%d cells)" % len(now))
    ok = len(changed) == 1 and context_of(changed[0]) == HISTORY
    if ok:
        top, old = now[changed[0]][0], before[changed[0]][0]
        ok = top[1] == old[0] and top[2] == [] and top[3] == 1 and now[changed[0]][1:] == before[changed[0]]
    check(ok, "one cell changed, the page's space in the history's context: a new current revision on the one "
              "before, declaring no roots, with one object group (%d changed)" % len(changed))
    check(all(now[c] == before[c] for c in now if context_of(c) == DEFAULT),
          "every cell of the default context is as it was: no page is touched")

    objs = P.request_objects(req)
    jcids = sorted(o.get("jcid") for o in objs.values())
    root = [o for o in objs.values() if o.get("jcid") == JCID_VERSIONS]
    props = P.object_props(root[0]) if root else None
    check(jcids == [JCID_VERSIONS] and props is not None and len(root[0].get("refs", [])) == left,
          "the request declares the history's root again and nothing else, with %d version(s) listed (%s)"
          % (left, ", ".join("%08X" % (j or 0) for j in jcids)))
    if left == 0:
        check(props == {}, "a history left without a version has a root without the list, not with a list of "
                           "none (%r)" % (props,))

    with tempfile.TemporaryDirectory() as d:
        nav0, arts0 = V.view(lokworker, section, d)
        nav1, arts1 = V.view(lokworker, after, d)
        link0, vers0 = entries(nav0, page)
        link1, vers1 = entries(nav1, page)
        check(len(vers0) == left + 1 and len(vers1) == left and arts1 == arts0,
              "read back: the page lists %d version(s), one fewer, and every page reads exactly as before "
              "(%d -> %d)" % (left, len(vers0), len(vers1)))
        said = re.search(r'data-v="([0-9]+)"', link1)
        numbers = [int(m.group(1)) for m in (re.search(r'href="#\{\{@\}\}-%dv([0-9]+)"' % page, l) for l in vers1) if m]
        check((int(said.group(1)) if said else 0) == left and numbers == list(range(left, 0, -1)),
              "the page's link says how many it has now, and they are numbered anew, the oldest 1 (%s, %s)"
              % (said.group(1) if said else None, numbers))
        # the entries that are left are those of before, but for the one
        # that went: compared by the context each names
        ctx = lambda l: re.search(r'data-c="([0-9a-f]{32}\.[0-9]+)"', l).group(1)
        check([ctx(l) for l in vers1] == [c for c in (ctx(l) for l in vers0) if c in [ctx(m) for m in vers1]] and
              len(set(ctx(l) for l in vers0) - set(ctx(l) for l in vers1)) == 1,
              "the versions left are those of before in their order, and one is gone")
        key = re.search(r'<article class="page" id="\{\{@\}\}-%d" data-g="([0-9a-f]{32}\.[0-9]+)"' % page,
                        arts1[page - 1] if len(arts1) >= page else "")
        key = key.group(1) if key else "0" * 32 + ".1"
        read = [V.version(lokworker, after, d, "oneversion 1\n%s\n%d\n%d\n" % (key, page, n)) for n in range(1, left + 2)]
        check(all(r[0] == 0 and (r[1] or "").startswith('<article class="page ver"') for r in read[:left]) and
              read[left][0] == 0 and read[left][1] == "",
              "each version that is left is still read, and the one after the last is not there")
    print("ALL CHECKS PASSED" if not fails else "%d check(s) FAILED" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
