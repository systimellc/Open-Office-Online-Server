#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
"""one_page_check.py - what a new page's request (onepkg.c, one_pkg_new_page;
one_page_test writes it) makes of a section, checked as a host would see it:
the request is applied to the section as a host applies it
(one_pack.cobalt_apply), and the section the host then holds is read back -
its structure here, its pages by one_html (the server's own reader).

    one_page_check.py one_html section.one request.bin "Title" [after.one]

Checked:
  1. the host applies it (the expected storage index is the section's own);
  2. the section's root object space has a new current revision built on
     the one before (its base), declaring no roots of its own - they stay
     the first revision's - and one object group;
  3. there is one new cell - the default context and a new object space -
     whose one revision has no base and declares two roots: role 1 (the
     page manifest) and role 2 (the page's metadata);
  4. read back, the section has one page more, the new one last, titled
     Title, and every page it had before reads exactly as before;
  5. the title written by "Test Author" (one_page_test's own name when no
     --author is given), as OneNote shows beside it: the request makes one
     author object, with that name, and every element it writes - the
     title's - references it as both its first and its last author.
"""
import os
import re
import subprocess
import sys

# python3 -I leaves the script's own directory off the path: one_pack is
# taken from beside this file, as the other checks take it
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import one_pack as P  # noqa: E402

fails = 0


def check(cond, what):
    global fails
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        fails += 1


def xs(raw):
    """an Extended GUID's bytes as (guid bytes, n), whichever its form
    (one_pack.xguid_parts, which the other checks share)"""
    return P.xguid_parts(raw)


def cells_and_revisions(pkg):
    """{cell id bytes: [(revision, base, roots, groups), ...] newest first}"""
    si, _, elems = P._packaging(pkg)
    byid = {}
    for e in elems:
        gid, t, j = P._elem(e)
        byid[(gid, t)] = (e, j)
    revs, cms = {}, {}
    for (gid, t), (e, j) in byid.items():
        parts, _ = P._objects(e, j)
        if t == 0x04:
            _, _, _, _, k = P._hdr(parts[0], 0)
            rid, p = P._xguid(parts[0], k)
            base, p = P._xguid(parts[0], p)
            roots, groups = [], 0
            for q in parts[1:]:
                _, typ, _, _, k = P._hdr(q, 0)
                if typ == 0x0A:
                    r, p2 = P._xguid(q, k)
                    o, _ = P._xguid(q, p2)
                    roots.append((xs(r)[1], o))
                elif typ == 0x19:
                    groups += 1
            revs[rid] = (base, roots, groups)
        elif t == 0x03:
            _, _, _, _, k = P._hdr(parts[0], 0)
            cms[gid] = P._xguid(parts[0], k)[0]
    out = {}
    for key, m in P._mappings(byid[(si, 0x01)][0]):
        if key[0] != "cell":
            continue
        _, _, _, _, k = P._hdr(m, 0)
        _, p = P._xguid(m, k)
        _, p = P._xguid(m, p)
        cm, _ = P._xguid(m, p)
        chain, r = [], cms.get(cm)
        while r in revs and len(chain) < 4096:
            chain.append((r,) + revs[r])
            r = revs[r][0]
        out[key[1]] = chain
    return out


def pages(one_html, path):
    out = subprocess.run([one_html, path], capture_output=True).stdout.decode("utf-8", "replace")
    return re.findall(r'<div class="page">.*?\n</div>', out, re.S)


def main(argv):
    one_html, section, request, title = argv[:4]
    after = argv[4] if len(argv) > 4 else None
    pkg = open(section, "rb").read()
    req = open(request, "rb").read()
    how, new = P.cobalt_apply(pkg, req)
    check(how == "applied", "the host applies the request: its expected storage index is the section's own (%s)" % how)
    if how != "applied":
        return 1
    if after:
        open(after, "wb").write(new)
    before, now = cells_and_revisions(pkg), cells_and_revisions(new)
    root = [c for c in before if c in now and now[c] and before[c] and now[c][0][0] != before[c][0][0]]
    added = [c for c in now if c not in before]
    check(len(root) == 1 and now[root[0]][1:] == before[root[0]] and now[root[0]][0][1] == before[root[0]][0][0]
          and now[root[0]][0][2] == [] and now[root[0]][0][3] == 1,
          "the root object space has a new current revision on the one before, declaring no roots, with one "
          "object group; every other cell is as it was")
    ctx = (P.gbytes("{84DEFAB9-AAA3-4A0D-A3A8-520C77AC7073}"), 1)
    ok = len(added) == 1 and len(now[added[0]]) == 1
    if ok:
        a, p = P._xguid(added[0], 0)
        b, _ = P._xguid(added[0], p)
        rev, base, roots, groups = now[added[0]][0]
        ok = xs(a) == ctx and base == b"\x00" and [r for r, _ in roots] == [1, 2] and groups == 1
    check(ok, "one new cell: the default context and a new object space, one revision without a base declaring "
              "role 1 (the page manifest) and role 2 (the page's metadata), one object group")
    p0, p1 = pages(one_html, section), pages(one_html, after if after else section)
    if not after:
        with open(section + ".after", "wb") as f:
            f.write(new)
        p1 = pages(one_html, section + ".after")
    last = re.findall(r'<div class="title">([^<]*)</div>', p1[-1]) if p1 else []
    check(len(p1) == len(p0) + 1 and last == [title] and p1[:len(p0)] == p0,
          "read back: one page more, the new one last, titled %r, every page before it as it was (%d -> %d pages, "
          "last title %r)" % (title, len(p0), len(p1), last[0] if last else None))
    objs = P.request_objects(req)
    made = [P.author_name(o) for o in objs.values() if o.get("jcid") == P.JCID_AUTHOR]
    elems = [P.object_props(o) or {} for o in objs.values() if o.get("jcid") == P.JCID_ELEMENT]
    mine = [k for k, o in objs.items() if P.author_name(o) == "Test Author"]
    check(made == ["Test Author"] and elems and
          all(e.get(P.PRID_AUTHOR_FIRST) == mine[0] and e.get(P.PRID_AUTHOR_LAST) == mine[0] for e in elems),
          "the title written by \"Test Author\": one author object made, both authors of its %d element(s) (%r)"
          % (len(elems), made))
    print("ALL CHECKS PASSED" if not fails else "%d check(s) FAILED" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
