#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
"""one_unpage_check.py - what the request that takes a page out of a section
(lokworker.c, "unpage": onepkg.c, one_pkg_remove on the section node, with
the page series onemodel.c names; one_change_test --op unpage writes it)
makes of the section, checked as a host would see it: the request is applied
as a host applies it (one_pack.cobalt_apply), and the section the host then
holds is read back - its structure here, its pages by one_html (the server's
own reader).

    one_unpage_check.py one_html section.one request.bin <page> after.one

Checked:
  1. the host applies it (the expected storage index is the section's own);
  2. one cell changed - the section's root object space, which has a new
     current revision built on the one before, declaring no roots and one
     object group - and no cell is gone: the page's own object space stays
     in the file, as it does in a section OneNote deleted a page of, and
     nothing lists it any more;
  3. read back, the section has one page fewer - the page asked for - and
     every other page reads exactly as before, in the same order;
  4. the request makes no object but the section node again: nothing of the
     page is written anew.
"""
import os
import sys

# python3 -I leaves the script's own directory off the path: one_pack and
# the new page's check are taken from beside this file
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import one_pack as P  # noqa: E402
import one_page_check as N  # noqa: E402

fails = 0


def check(cond, what):
    global fails
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        fails += 1


def main(argv):
    one_html, section, request, page, after = argv[:5]
    page = int(page)
    pkg = open(section, "rb").read()
    req = open(request, "rb").read()
    how, new = P.cobalt_apply(pkg, req)
    check(how == "applied", "the host applies the request: its expected storage index is the section's own (%s)" % how)
    if how != "applied":
        return 1
    open(after, "wb").write(new)
    before, now = N.cells_and_revisions(pkg), N.cells_and_revisions(new)
    changed = [c for c in now if c in before and now[c] != before[c]]
    check(set(now) == set(before), "no cell is new and none is gone: the page's space stays in the file (%d cells)"
          % len(now))
    ok = len(changed) == 1
    if ok:
        top, old = now[changed[0]][0], before[changed[0]][0]
        ok = top[1] == old[0] and top[2] == [] and top[3] == 1 and now[changed[0]][1:] == before[changed[0]]
    check(ok, "one cell changed: a new current revision on the one before, declaring no roots, with one object "
              "group (%d changed)" % len(changed))
    p0, p1 = N.pages(one_html, section), N.pages(one_html, after)
    check(len(p0) >= 2 and 1 <= page <= len(p0), "the section had pages to spare (%d), and the one asked for" % len(p0))
    check(p1 == p0[:page - 1] + p0[page:],
          "read back: one page fewer - page %d - and every other page as it was, in its order (%d -> %d pages)"
          % (page, len(p0), len(p1)))
    objs = P.request_objects(req)
    jcids = sorted(o.get("jcid") for o in objs.values())
    check(jcids == [0x00060007], "the request declares the section node again and nothing else (%s)"
          % ", ".join("%08X" % (j or 0) for j in jcids))
    print("ALL CHECKS PASSED" if not fails else "%d check(s) FAILED" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
