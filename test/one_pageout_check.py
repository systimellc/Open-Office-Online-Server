#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
"""one_pageout_check.py - what the request that takes a page out of a page
series it shares with others (onepkg.c, one_pkg_page_out: Delete of the page
list's menu for a subpage and for a page that has subpages; one_change_test
--op pageout writes it) makes of the section, checked as a host would see
it: the request is applied as a host applies it (one_pack.cobalt_apply), and
the section the host then holds is read back - its structure here, its page
list by the worker itself.

    one_pageout_check.py lokworker section.one request.bin <page> <levels> after.one

<levels> is the level of every page that is left, in the section's order, a
digit each: 122.

Checked:
  1. the host applies it (the expected storage index is the section's own);
  2. no cell is new and none is gone - the page's own object space stays in
     the file, as it does in the sections SharePoint keeps -, and one cell
     changed: the section's root space, with a new current revision on the
     one before that declares no roots and has one object group;
  3. the request declares the section node and one page series, nothing
     else;
  4. the section as it stands then: the pages that were there but the one
     named, in their order, each with the level it had - the levels asked
     for; every page series the section lists begins with a page of level 1
     and holds subpages after it; no page is more than one level below the
     page before it; each page's own series lists a copy of its metadata,
     and every copy it lists of it says the page's level; no series lists
     the page's object space or a copy of its metadata any more, and every
     other copy that was listed is listed still, once;
  5. the series: a subpage gone, the section lists the series it listed,
     each under its identity, its NotebookManagementEntityGuid and the time
     it was made; a page with subpages gone, the section lists its series
     no more, and the series before it holds the subpages;
  6. read back by the worker: one page fewer, every other page's article
     exactly as before, the list's links without the page's, with the
     levels, and data-x on the links of the pages that may go by the rule
     the writer follows.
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
import one_level_check as L  # noqa: E402

fails = 0


def check(cond, what):
    global fails
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        fails += 1


def may_leave(levels, heads, kept, i):
    """whether page i of a list with these levels may be taken out (heads:
    the pages that begin a page series; kept: whether the series of each
    page has a GUID and the copies) - the rule of onemodel.c,
    one_doc_page_may_leave, said again here"""
    n = len(levels)
    last = i + 1 == n or heads[i + 1]
    if n < 2:
        return False
    if heads[i] and last:
        return True
    if not kept[i]:
        return False
    if not heads[i]:
        return levels[i] > 1 and (last or levels[i + 1] <= levels[i - 1] + 1)
    return levels[i] == 1 and i > 0 and kept[i - 1] and not last and levels[i + 1] == 2


def body(article):
    """an article without what places it in the section: its address, which
    counts the pages before it"""
    return re.sub(r' id="\{\{@\}\}-[0-9]+"', "", article)


def main(argv):
    lokworker, path, request, page, levels, after = argv[:6]
    page = int(page)
    want = [int(x) for x in levels]
    pkg = open(path, "rb").read()
    req = open(request, "rb").read()
    how, new = P.cobalt_apply(pkg, req)
    check(how == "applied", "the host applies the request: its expected storage index is the section's own (%s)" % how)
    if how != "applied":
        return 1
    open(after, "wb").write(new)

    was, root0 = L.section(pkg)
    now, root1 = L.section(new)
    pages0 = [p for s in was for p in s["pages"]]
    pages1 = [p for s in now for p in s["pages"]]
    named = pages0[page - 1] if 0 < page <= len(pages0) else {}
    mine = [k for k, s in enumerate(was) if named in s["pages"]]
    headed = bool(mine) and was[mine[0]]["pages"][0] is named
    rest = pages0[:page - 1] + pages0[page:]

    # 2. the cells
    before, cells = N.cells_and_revisions(pkg), N.cells_and_revisions(new)
    changed = [c for c in cells if c in before and cells[c] != before[c]]
    check(set(cells) == set(before),
          "no cell is new and none is gone: the page's own object space stays in the file (%d cells)" % len(cells))
    ok = len(changed) == 1
    for c in changed:
        top, base = cells[c][0], before[c][0]
        ok = ok and top[1] == base[0] and top[2] == [] and top[3] == 1 and cells[c][1:] == before[c]
        ok = ok and P._xguid(c, len(P._xguid(c, 0)[0]))[0] == root0
    check(ok, "one cell changed, the section's root space: a new current revision on the one before, declaring no "
              "roots, with one object group (%d changed)" % len(changed))

    # 3. what the request declares
    objs = P.request_objects(req)
    jcids = sorted(o.get("jcid") or 0 for o in objs.values())
    check(jcids == [L.JCID_SECTION, L.JCID_SERIES],
          "the request declares the section node and one page series, nothing else (%s)"
          % ", ".join("%08X" % j for j in jcids))

    # 4. the section as it stands then
    check([p["space"] for p in pages1] == [p["space"] for p in rest] and
          [p["meta"] for p in pages1] == [p["meta"] for p in rest],
          "the pages are those that were there but the one named, in their order (%d -> %d)"
          % (len(pages0), len(pages1)))
    got = [p["level"] for p in pages1]
    check(got == want and got == [p["level"] for p in rest],
          "each has the level it had - the levels asked for (%s)" % ",".join(str(x) for x in got))
    check(all(s["pages"] and s["pages"][0]["level"] == 1 and all(p["level"] in (2, 3) for p in s["pages"][1:])
              for s in now),
          "every page series the section lists begins with a page of level 1, and the pages after it in the series "
          "are subpages (%s)" % " ".join("[%s]" % ",".join(str(p["level"]) for p in s["pages"]) for s in now))
    check(all(got[k] <= (got[k - 1] if k else 0) + 1 for k in range(len(got))),
          "no page is more than one level below the page before it")
    ok = True
    for s in now:
        for p in s["pages"]:
            cps = [c for c in s["copies"] if c["entity"] == p["entity"]]
            ok = ok and p["entity"] is not None and len(cps) >= 1 and all(c["level"] == p["level"] for c in cps)
    check(ok, "each page's own series lists a copy of its metadata, and every copy it lists of it says the page's "
              "level")
    its = sorted(c["key"] for s in was if named in s["pages"] for c in s["copies"] if c["entity"] == named.get("entity"))
    copies0 = sorted(c["key"] for s in was for c in s["copies"])
    copies1 = sorted(c["key"] for s in now for c in s["copies"])
    left = list(copies0)
    for k in its:
        left.remove(k)
    check(len(its) >= 1 and copies1 == left and len(set(copies1)) == len(copies1) and
          not any(c["entity"] == named.get("entity") for s in now for c in s["copies"]) and
          not any(p["space"] == named.get("space") for p in pages1),
          "no series lists the page's object space or a copy of its metadata any more (%d cop%s), and every other "
          "copy that was listed is listed still, once (%d)" % (len(its), "y" if len(its) == 1 else "ies", len(copies1)))

    # 5. the series
    keys0, keys1 = [s["key"] for s in was], [s["key"] for s in now]
    ents0, ents1 = [s["entity"] for s in was], [s["entity"] for s in now]
    made0, made1 = {s["key"]: s["made"] for s in was}, {s["key"]: s["made"] for s in now}
    same = all(made1[k] == made0.get(k) for k in keys1)
    if not headed:
        check(keys1 == keys0 and ents1 == ents0 and same,
              "a subpage gone: the section lists the series it listed, each under its identity, its "
              "NotebookManagementEntityGuid and the time it was made")
    else:
        at = mine[0]
        check(at > 0 and keys1 == keys0[:at] + keys0[at + 1:] and ents1 == ents0[:at] + ents0[at + 1:] and same and
              [p["space"] for p in now[at - 1]["pages"]] ==
              [p["space"] for p in was[at - 1]["pages"]] + [p["space"] for p in was[at]["pages"][1:]],
              "a page with subpages gone: the section lists its series no more, and the series before it - under "
              "its identity, its GUID and the time it was made - holds its own pages and then the subpages")

    # 6. read back by the worker
    with tempfile.TemporaryDirectory() as d:
        nav0, arts0 = V.view(lokworker, path, d)
        nav1, arts1 = V.view(lokworker, after, d)
    check(len(arts1) == len(arts0) - 1 and [body(a) for a in arts1] == [body(a) for a in arts0[:page - 1] + arts0[page:]],
          "read back: one page fewer, and every other page reads exactly as before (%d)" % len(arts1))
    links0 = [l for l in nav0.split("\n") if l.startswith("<a ") and 'class="pv"' not in l]
    links1 = [l for l in nav1.split("\n") if l.startswith("<a ") and 'class="pv"' not in l]
    name = lambda l: re.sub(r"<[^>]*>", "", l)
    shown = [int(m.group(1)) if m else 1 for m in (re.search(r'<a class="l([0-9])"', l) for l in links1)]
    check([name(l) for l in links1] == [name(l) for l in links0[:page - 1] + links0[page:]] and shown == want,
          "the page list names the pages that are left, with their levels (%s)" % ",".join(str(x) for x in shown))
    heads = [k == 0 for s in now for k in range(len(s["pages"]))]
    kept = [s["entity"] is not None and len(s["copies"]) >= len(s["pages"]) for s in now for _ in s["pages"]]
    said = ['data-x="1"' in l for l in links1]
    rule = [may_leave(want, heads, kept, i) for i in range(len(want))]
    check(said == rule, "the list marks the pages that may be taken out (data-x) by the writer's rule (%s)"
          % "".join("x" if a else "-" for a in said))
    print("ALL CHECKS PASSED" if not fails else "%d check(s) FAILED" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
