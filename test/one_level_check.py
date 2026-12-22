#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
"""one_level_check.py - what the request that makes a page a level deeper or
a level less deep (onepkg.c, one_pkg_page_level: Increase Indent and
Decrease Indent of the page list's menu; one_change_test --op level writes
it) makes of the section, checked as a host would see it: the request is
applied as a host applies it (one_pack.cobalt_apply), and the section the
host then holds is read back - its structure here, its page list by the
worker itself.

    one_level_check.py lokworker section.one request.bin <page> <in|out> <levels> after.one

<levels> is the level of every page afterwards, in the section's order,
a digit each: 1221.

Checked:
  1. the host applies it (the expected storage index is the section's own);
  2. no cell is new and none is gone, and two cells changed - the section's
     root space and the page's own space, each with a new current revision
     on the one before that declares no roots and has one object group: the
     level is written in both in one request, or in neither;
  3. what the request declares: the page's own metadata and every copy of
     it that the series the page is in afterwards lists - a series can
     list several copies of one page's metadata -, and, where the page
     crosses between the levels 1 and 2, the section node and the page
     series that change (one where a page becomes a subpage, two where a
     subpage becomes a page), nothing else;
  4. the section as it stands then: the pages in the order they had; the
     levels asked for, and only the page named has another one; every page
     series the section lists begins with a page of level 1 and holds
     subpages after it; each page's own series lists a copy of its
     metadata, and every copy it lists of it says the page's level; no
     series lists a copy of a page of another series, if none did before;
     no copy that was listed is lost, and none is listed twice; no page is
     more than one level below the page before it;
  5. a series that takes pages keeps its identity, its
     NotebookManagementEntityGuid and the time it was made; a series that
     is new has an identity and a GUID no other series has, and is made at
     the time of the change;
  6. read back by the worker: as many pages, each article exactly as before
     (a level is not in a page), the list's links in their order with the
     levels (class l2, l3), and data-i and data-d on the links of the pages
     that may go a level deeper or less deep by the rule the writer follows.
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

JCID_SECTION = 0x00060007          # jcidSectionNode
JCID_SERIES = 0x00060008           # jcidPageSeriesNode
JCID_META = 0x00020030             # jcidPageMetaData
PRID_LEVEL = 0x14001DFF            # PageLevel
PRID_ENTITY = 0x1C001C30           # NotebookManagementEntityGuid
PRID_COPIES = 0x24003442           # MetaDataObjectsAboveGraphSpace
PRID_MADE = 0x18001C65             # TopologyCreationTimeStamp
DEFAULT = P.gbytes("{84DEFAB9-AAA3-4A0D-A3A8-520C77AC7073}")
CREATED = 134420688000000000       # the time one_change_test gives a change (a FILETIME)

fails = 0


def check(cond, what):
    global fails
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        fails += 1


def spaces(pkg):
    """the object spaces of the default context as the file has them now:
    {space (an Extended GUID's bytes): {identity: object}} - each cell's
    object groups from its first revision to its current one, a later
    declaration of an object in place of the earlier (one_pack.group_objects)"""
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
            groups = []
            for q in parts[1:]:
                _, typ, _, _, k = P._hdr(q, 0)
                if typ == 0x19:
                    groups.append(P._xguid(q, k)[0])
            revs[rid] = (base, groups)
        elif t == 0x03:
            _, _, _, _, k = P._hdr(parts[0], 0)
            cms[gid] = P._xguid(parts[0], k)[0]
    out = {}
    for key, m in P._mappings(byid[(si, 0x01)][0]):
        if key[0] != "cell":
            continue
        _, _, _, _, k = P._hdr(m, 0)
        ctx, p = P._xguid(m, k)
        space, p = P._xguid(m, p)
        cm, _ = P._xguid(m, p)
        if P.xguid_parts(ctx)[0] != DEFAULT:
            continue
        chain, r = [], cms.get(cm)
        while r in revs and len(chain) < 4096:
            chain.append(revs[r][1])
            r = revs[r][0]
        objs = {}
        for groups in reversed(chain):
            for g in groups:
                if (g, 5) in byid:
                    for ident, o in P.group_objects(byid[(g, 5)][0]).items():
                        objs.setdefault(ident, {}).update(o)
        out[space] = objs
    return out


def section(pkg):
    """the section's page series as its node lists them: a list of
    {"key", "entity", "pages": [{"space", "meta" (the identity of the page's
    own metadata), "entity", "level"}], "copies": [{"key", "entity",
    "level"}]}, and the object space the section node is in"""
    sp = spaces(pkg)
    root = [s for s, objs in sp.items() if any(o.get("jcid") == JCID_SECTION for o in objs.values())]
    if len(root) != 1:
        return [], None
    objs = sp[root[0]]
    node = [o for o in objs.values() if o.get("jcid") == JCID_SECTION][0]
    out = []
    for ref in node.get("refs", []):
        o = objs.get(ref, {})
        if o.get("jcid") != JCID_SERIES:
            continue
        props = P.object_props(o) or {}
        pages = []
        for _, space in o.get("cells", []):
            own = [(k, m) for k, m in sp.get(space, {}).items() if m.get("jcid") == JCID_META]
            mp = (P.object_props(own[-1][1]) or {}) if own else {}
            pages.append({"space": space, "meta": own[-1][0] if own else None, "entity": mp.get(PRID_ENTITY),
                          "level": mp.get(PRID_LEVEL)})
        copies = []
        for c in props.get(PRID_COPIES) or []:
            cp = P.object_props(objs.get(c, {})) or {}
            copies.append({"key": c, "entity": cp.get(PRID_ENTITY), "level": cp.get(PRID_LEVEL)})
        out.append({"key": ref, "entity": props.get(PRID_ENTITY), "made": props.get(PRID_MADE), "pages": pages,
                    "copies": copies})
    return out, root[0]


def may(levels, heads, i, deeper):
    """whether page i of a list with these levels may go a level deeper or
    less deep (heads: the pages that begin a page series) - the rule of
    onemodel.c, one_doc_page_may_level, said again here"""
    lv = levels[i]
    last = i + 1 == len(levels) or heads[i + 1]
    if deeper:
        return (lv == 1 and heads[i] and i > 0) or (lv == 2 and not heads[i] and levels[i - 1] >= 2)
    return (lv == 2 and not heads[i] and (last or levels[i + 1] < 3)) or (lv == 3 and not heads[i])


def main(argv):
    lokworker, path, request, page, way, levels, after = argv[:7]
    page, deeper = int(page), way == "in"
    want = [int(x) for x in levels]
    pkg = open(path, "rb").read()
    req = open(request, "rb").read()
    how, new = P.cobalt_apply(pkg, req)
    check(how == "applied", "the host applies the request: its expected storage index is the section's own (%s)" % how)
    if how != "applied":
        return 1
    open(after, "wb").write(new)

    was, root0 = section(pkg)
    now, root1 = section(new)
    pages0 = [p for s in was for p in s["pages"]]
    pages1 = [p for s in now for p in s["pages"]]
    named = pages0[page - 1] if 0 < page <= len(pages0) else {}
    old = [p["level"] for p in pages0]
    crosses = named.get("level") == (1 if deeper else 2)
    # the copies of the page's metadata that its series lists, by the
    # page's NotebookManagementEntityGuid
    its = sorted(set(c["key"] for s in was if named in s["pages"] for c in s["copies"]
                     if c["entity"] == named.get("entity")))

    # 2. the cells
    before, cells = N.cells_and_revisions(pkg), N.cells_and_revisions(new)
    changed = [c for c in cells if c in before and cells[c] != before[c]]
    check(set(cells) == set(before), "no cell is new and none is gone (%d cells)" % len(cells))
    ok = len(changed) == 2
    for c in changed:
        top, base = cells[c][0], before[c][0]
        ok = ok and top[1] == base[0] and top[2] == [] and top[3] == 1 and cells[c][1:] == before[c]
    check(ok, "two cells changed, each with a new current revision on the one before, declaring no roots, with one "
              "object group (%d changed)" % len(changed))
    spaces_changed = sorted(P._xguid(c, len(P._xguid(c, 0)[0]))[0] for c in changed)
    check(spaces_changed == sorted([root0, named.get("space")]),
          "the two are the section's root space and the page's own space: the level is written in both at once")

    # 3. what the request declares
    objs = P.request_objects(req)
    jcids = sorted(o.get("jcid") or 0 for o in objs.values())
    expect = sorted([JCID_META] * (1 + len(its)) + ([JCID_SECTION, JCID_SERIES] + ([] if deeper else [JCID_SERIES])
                                                    if crosses else []))
    check(len(its) >= 1 and jcids == expect and
          sorted(k for k, o in objs.items() if o.get("jcid") == JCID_META) == sorted(its + [named.get("meta")]),
          "the request declares the page's own metadata and the %d cop%s of it its series lists%s, nothing else (%s)"
          % (len(its), "y" if len(its) == 1 else "ies",
             ", the section node and the %s" % ("series that takes the page's" if deeper else "two series the "
                                                "page's becomes") if crosses else "",
             ", ".join("%08X" % j for j in jcids)))
    metas = [o for o in objs.values() if o.get("jcid") == JCID_META]
    check(all((P.object_props(o) or {}).get(PRID_LEVEL) == want[page - 1] and not o.get("refs") and not o.get("cells")
              for o in metas) and
          len(set((P.object_props(o) or {}).get(PRID_ENTITY) for o in metas)) == 1,
          "each says the new level, all are the same page's (one NotebookManagementEntityGuid) and reference nothing")

    # 4. the section as it stands then
    check([p["space"] for p in pages1] == [p["space"] for p in pages0] and
          [p["meta"] for p in pages1] == [p["meta"] for p in pages0],
          "the pages are in the order they had, each with its own metadata object (%d pages)" % len(pages1))
    got = [p["level"] for p in pages1]
    check(got == want, "the levels are those asked for (%s)" % ",".join(str(x) for x in got))
    check([k for k in range(len(old)) if k < len(got) and old[k] != got[k]] == [page - 1],
          "only the page named has another level than before (%s -> %s)" % (old[page - 1] if page <= len(old) else None,
                                                                             got[page - 1] if page <= len(got) else None))
    check(all(s["pages"] and s["pages"][0]["level"] == 1 and all(p["level"] in (2, 3) for p in s["pages"][1:])
              for s in now),
          "every page series the section lists begins with a page of level 1, and the pages after it in the series "
          "are subpages (%s)" % " ".join("[%s]" % ",".join(str(p["level"]) for p in s["pages"]) for s in now))
    ok = True
    for s in now:
        for p in s["pages"]:
            cps = [c for c in s["copies"] if c["entity"] == p["entity"]]
            ok = ok and p["entity"] is not None and len(cps) >= 1 and all(c["level"] == p["level"] for c in cps)
    check(ok, "each page's own series lists a copy of its metadata, and every copy it lists of it says the page's "
              "level")
    astray = lambda sec: sum(1 for s in sec for c in s["copies"]
                             if any(c["entity"] == p["entity"] for t in sec if t is not s for p in t["pages"]))
    check(astray(now) <= astray(was), "no series lists a copy of a page of another series that did not before (%d, "
                                      "%d before)" % (astray(now), astray(was)))
    copies0 = sorted(c["key"] for s in was for c in s["copies"])
    copies1 = sorted(c["key"] for s in now for c in s["copies"])
    check(copies1 == copies0 and len(set(copies1)) == len(copies1),
          "no copy that was listed is lost, and none is listed twice (%d)" % len(copies1))
    check(all(got[k] <= (got[k - 1] if k else 0) + 1 for k in range(len(got))),
          "no page is more than one level below the page before it")

    # 5. the series
    keys0, keys1 = [s["key"] for s in was], [s["key"] for s in now]
    ents0, ents1 = [s["entity"] for s in was], [s["entity"] for s in now]
    made0, made1 = {s["key"]: s["made"] for s in was}, {s["key"]: s["made"] for s in now}
    check(all(made1[k] == made0[k] for k in keys1 if k in made0) and all(made1[k] is not None for k in keys1),
          "every series the section listed before has the time it was made, also one that is declared again")
    if not crosses:
        check(keys1 == keys0 and ents1 == ents0, "the section lists the series it listed, in their order")
    elif deeper:
        gone = [k for k in keys0 if k not in keys1]
        check(len(keys1) == len(keys0) - 1 and len(gone) == 1 and keys1 == [k for k in keys0 if k not in gone] and
              ents1 == [e for k, e in zip(keys0, ents0) if k not in gone],
              "the section lists one series fewer - the page's is gone from the list -, the others under their "
              "identities and NotebookManagementEntityGuids, in their order")
    else:
        fresh = [k for k in keys1 if k not in keys0]
        at = keys1.index(fresh[0]) if len(fresh) == 1 else -1
        check(len(keys1) == len(keys0) + 1 and at > 0 and keys1[:at] + keys1[at + 1:] == keys0 and
              ents1[:at] + ents1[at + 1:] == ents0 and ents1[at] is not None and ents1[at] not in ents0 and
              now[at]["pages"][0]["space"] == named.get("space") and now[at]["made"] == CREATED,
              "the section lists one series more, right after the page's old one and beginning with the page, "
              "under an identity and a NotebookManagementEntityGuid no other series has, made at the time of "
              "the change; the others are as they were")

    # 6. read back by the worker
    with tempfile.TemporaryDirectory() as d:
        nav0, arts0 = V.view(lokworker, path, d)
        nav1, arts1 = V.view(lokworker, after, d)
    check(len(arts1) == len(want) and arts1 == arts0,
          "read back: as many pages, and every page reads exactly as before (%d)" % len(arts1))
    links0 = [l for l in nav0.split("\n") if l.startswith("<a ") and 'class="pv"' not in l]
    links1 = [l for l in nav1.split("\n") if l.startswith("<a ") and 'class="pv"' not in l]
    name = lambda l: re.sub(r"<[^>]*>", "", l)
    shown = [int(m.group(1)) if m else 1 for m in (re.search(r'<a class="l([0-9])"', l) for l in links1)]
    check([name(l) for l in links1] == [name(l) for l in links0] and shown == want,
          "the page list names the pages as before, with the new levels (%s)" % ",".join(str(x) for x in shown))
    heads = [k == 0 for s in now for k in range(len(s["pages"]))]
    said = [('data-i="1"' in l, 'data-d="1"' in l) for l in links1]
    rule = [(may(want, heads, i, True), may(want, heads, i, False)) for i in range(len(want))]
    check(said == rule, "the list marks the pages that may go a level deeper (data-i) and less deep (data-d) by the "
                        "writer's rule (%s)" % " ".join(("i" if a else "-") + ("d" if b else "-") for a, b in said))
    print("ALL CHECKS PASSED" if not fails else "%d check(s) FAILED" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
