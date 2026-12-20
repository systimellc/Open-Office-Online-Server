#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
"""one_outline_check.py - what a new outline's request (onepkg.c,
one_pkg_new_outline; one_outline_test writes it) makes of a section, checked
as a host would see it: the request is applied to the section as a host
applies it (one_pack.cobalt_apply), and the section the host then holds is
read back - its structure here, its pages by one_html (the server's own
reader).

    one_outline_check.py one_html section.one request.bin PAGE "a|b" [after.one]

PAGE is the page's number from 1, the text the paragraphs, "|" between them
(as one_outline_test takes them). Checked:
  1. the host applies it (the expected storage index is the section's own);
  2. one cell changed - the page's: a new current revision built on the one
     before (its base), declaring no roots of its own, with one object
     group; every other cell is as it was, and no cell is new;
  3. read back, the page has one outline more, at 2 and 6 half-inches from
     its corner (96 and 288 pixels) and 12 wide (576), holding the
     paragraphs in their order, and everything the page had before; every
     other page reads as before. (one_html leaves an empty paragraph out of
     its page: those are compared without it.)
  4. the paragraphs written by "Test Author" (one_outline_test's name): every
     element the request writes references an author object of that name
     as its first and its last author - the one the page already has (the
     title of a page one_page_test made), or else the one author object the
     request makes.
"""
import html
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import one_pack as P  # noqa: E402
from one_page_check import cells_and_revisions  # noqa: E402

fails = 0


def check(cond, what):
    global fails
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        fails += 1


def pages(one_html, path):
    out = subprocess.run([one_html, path], capture_output=True).stdout.decode("utf-8", "replace")
    return re.findall(r'<div class="page">.*?\n</div>', out, re.S)


def main(argv):
    one_html, section, request, page, text = argv[:5]
    after = argv[5] if len(argv) > 5 else section + ".after"
    page = int(page)
    pkg = open(section, "rb").read()
    req = open(request, "rb").read()
    how, new = P.cobalt_apply(pkg, req)
    check(how == "applied", "the host applies the request: its expected storage index is the section's own (%s)" % how)
    if how != "applied":
        return 1
    open(after, "wb").write(new)
    before, now = cells_and_revisions(pkg), cells_and_revisions(new)
    changed = [c for c in before if c in now and now[c] and before[c] and now[c][0][0] != before[c][0][0]]
    check(len(changed) == 1 and now[changed[0]][1:] == before[changed[0]]
          and now[changed[0]][0][1] == before[changed[0]][0][0] and now[changed[0]][0][2] == []
          and now[changed[0]][0][3] == 1 and sorted(now) == sorted(before),
          "one cell has a new current revision on the one before, declaring no roots, with one object group; no "
          "cell is new, every other one as it was")
    p0, p1 = pages(one_html, section), pages(one_html, after)
    paras = [t for t in text.split("|") if t]
    want = '<div class="el" style="left:96.0px;top:288.0px;width:576.0px">'
    ok = len(p1) == len(p0) and 1 <= page <= len(p1) and want in p1[page - 1]
    got = []
    if ok:
        block = p1[page - 1][p1[page - 1].index(want) + len(want):]
        block = block[:block.index("\n  </div>")]
        got = [html.unescape(t) for t in re.findall(r'<div class="run">(.*?)</div>', block, re.S)]
    check(ok and got == paras,
          "read back: page %d has an outline at 96, 288 pixels, 576 wide, with the %d paragraphs in their order (%r)"
          % (page, len(paras), got[:4]))
    old_els = re.findall(r'<div class="el".*?\n  </div>', p0[page - 1], re.S) if p0 else []
    new_els = re.findall(r'<div class="el".*?\n  </div>', p1[page - 1], re.S) if ok else []
    check(ok and all(e in new_els for e in old_els) and len(new_els) == len(old_els) + 1
          and all(p1[i] == p0[i] for i in range(len(p0)) if i != page - 1),
          "everything the page had is still there, and every other page reads as before (%d -> %d outlines)"
          % (len(old_els), len(new_els)))
    objs, olds = P.request_objects(req), P.section_objects(pkg)
    made = [P.author_name(o) for o in objs.values() if o.get("jcid") == P.JCID_AUTHOR]
    had = [k for k, o in olds.items() if P.author_name(o) == "Test Author"]
    elems = [P.object_props(o) or {} for o in objs.values() if o.get("jcid") == P.JCID_ELEMENT]

    def name(ref):
        return P.author_name(objs.get(ref, olds.get(ref, {}))) if ref else None
    check(made == ([] if had else ["Test Author"]) and elems and
          all(name(e.get(P.PRID_AUTHOR_FIRST)) == name(e.get(P.PRID_AUTHOR_LAST)) == "Test Author" for e in elems),
          "the paragraphs written by \"Test Author\" (%d elements): %s" %
          (len(elems), "the page's own author object, none made" if had else "one author object made"))
    print("ALL CHECKS PASSED" if not fails else "%d check(s) FAILED" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
