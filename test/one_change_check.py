#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
"""one_change_check.py - what a request that changes a page (onepkg.c,
"changes to a page"; one_change_test writes it) makes of a section, checked
as a host would see it: the request is applied to the section as a host
applies it (one_pack.cobalt_apply), and the section the host then holds is
read back - its structure here, its page as the server's own view shows it
(lokworker, onehtml.c), next to the view of the section before.

    one_change_check.py lokworker section.one request.bin OP PAGE after.one

OP is the change one_change_test made (rich, rewrite, rewrite-first,
picture, remove, move, move-outline);
PAGE the page's number from 1. Checked for every change:
  1. the host applies it (the expected storage index is the section's own);
  2. one cell changed - the page's: a new current revision built on the one
     before (its base), declaring no roots of its own, with one object
     group; every other cell is as it was, and no cell is new;
  3. every other page reads as before.
And for each change what the page shows:
  rich     a new outline at 2, 20 half-inches (96, 960 px), 14 wide (672
           px); every paragraph written by "Test Author" (one author object,
           made by the request, both of each element's authors) at the
           change's time; a Heading 1; "Bold" bold, "italic red" italic and red; a
           bullet at level 1 and one at level 2 with "marked" on yellow; a
           paragraph at level 3; "One" and "Two" numbered 1. and 2.; Code
           with "struck" struck through in Courier New at 12 points; an empty
           paragraph; a Heading 2 with "2" in superscript; the outline marked
           as one the editor may rewrite (data-o), and the page's other
           outlines as they were;
  rewrite  the last outline with its first paragraph as it was, by the same
           identity (data-k), then "Rewritten" as a Heading 2 and a bullet at
           level 2 with "new" bold; its old paragraphs after the first gone;
           the outline in the same place with the same identity. Made an hour
           later by "Second Editor" (the Makefile's --author): the kept
           paragraph still "Test Author"'s with its times, "Rewritten" (in
           place of the old second paragraph) first written by "Test Author"
           at the old time and last by "Second Editor" now, the bullet
           "Second Editor"'s alone; one author object made, "Second
           Editor"'s - "Test Author"'s is the one the page has;
  rewrite-first  the sample's own outline with its text replaced - a bold
           word - and the old paragraph gone, its picture kept by its
           identity after it; the text last written by "Test Author" and
           first by nobody (the sample's paragraph has no author, and none
           is made up for it), the picture with no author at all;
  picture  a picture at 3, 20 half-inches (144, 960 px), shown 192 by 96
           px (its box as wide), the file's own bytes (not the web
           version's), marked as one the editor may take away (data-p);
  remove   the page's last box gone, every other box as it was;
  move     the picture at 6, 2 half-inches (288, 96 px), the page's boxes
           otherwise as they were;
  move-outline  the last outline at 5, 30 half-inches (240, 1440 px).
"""
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import one_pack as P  # noqa: E402
from one_page_check import cells_and_revisions, xs  # noqa: E402

PRID_CONTENT = 0x24001C1F   # ContentChildNodes: an element's text or picture
# the times one_change_test gives its changes (CREATED, LATER) as the
# elements keep them
T_CREATED = P.time32(134420688000000000)
T_LATER = P.time32(134420688000000000 + 36000000000)

fails = 0


def check(cond, what):
    global fails
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        fails += 1


def view(lokworker, path):
    """the server's view of the section (lokworker renders a .one): its
    pages' articles, in order"""
    with tempfile.TemporaryDirectory() as d:
        out = os.path.join(d, "view.html")
        subprocess.run([lokworker, "-", os.path.join(d, "profile"), path, out], capture_output=True)
        html = open(out, "rb").read().decode("utf-8", "replace") if os.path.exists(out) else ""
    return re.findall(r'<article class="page".*?</article>', html, re.S)


def boxes(page):
    """the page's boxes: each <div class="el" ...> with what it holds"""
    return re.findall(r'<div class="el"[^>]*>\n.*?</div>\n', page, re.S)


def paras(box):
    """(attributes, inner html) of each paragraph of a box"""
    return re.findall(r'<p([^>]*)>(.*?)</p>', box, re.S)


def view_key(raw):
    """an object's identity (an Extended GUID's bytes) as the view writes it
    (data-k, data-c: the GUID's bytes as stored, in hex, and its number)"""
    g, n = xs(raw)
    return "%s.%d" % (g.hex(), n)


def authorship(request, before):
    """who the request says wrote each paragraph it writes, keyed by the
    identity of the paragraph's text or picture as the view writes it:
    {key: (first author's name, last author's name, created, modified)} -
    a name None where the element has no such author, a time None where it
    has none; an author object looked up among the request's own objects,
    then among the section's before it (an author the page already has)"""
    objs, old = P.request_objects(request), P.section_objects(before)
    out = {}
    for o in objs.values():
        props = P.object_props(o) if o.get("jcid") == P.JCID_ELEMENT else None
        if props is None:
            continue
        names = []
        for prid in (P.PRID_AUTHOR_FIRST, P.PRID_AUTHOR_LAST):
            ref = props.get(prid)
            author = objs.get(ref, old.get(ref)) if ref else None
            names.append(P.author_name(author) if author else None)
        for c in props.get(PRID_CONTENT) or []:
            out[view_key(c)] = (names[0], names[1], props.get(P.PRID_CREATED), props.get(P.PRID_MODIFIED))
    return out


def authors_made(request):
    """the names of the author objects the request makes, in its order"""
    return [P.author_name(o) for o in P.request_objects(request).values() if o.get("jcid") == P.JCID_AUTHOR]


def marks(attrs):
    """who the view says changed a paragraph last (onehtml.c, para_open):
    its data-ac, data-an, data-ai, data-au and data-at, by name without the
    "data-a"; a mark it does not have is not in it"""
    return dict(re.findall(r' data-a([cniut])="([^"]*)"', attrs))


def key_of(attrs):
    """a paragraph's or a picture's identity from its attributes, or None"""
    m = re.search(r' data-[kc]="([0-9a-f]{32}\.[0-9]+)"', attrs)
    return m.group(1) if m else None


def main(argv):
    lokworker, section, request, op, page, after = argv[:6]
    page = int(page)
    pkg = open(section, "rb").read()
    req = open(request, "rb").read()
    how, new = P.cobalt_apply(pkg, req)
    check(how == "applied", "the host applies the request: its expected storage index is the section's own (%s)" % how)
    if how != "applied":
        return 1
    open(after, "wb").write(new)

    # 2. one cell changed: a new revision on the old, no roots, one group
    before, now = cells_and_revisions(pkg), cells_and_revisions(new)
    changed = [c for c in now if c in before and now[c] != before[c]]
    check(set(now) == set(before), "no cell is new and none is gone (%d cells)" % len(now))
    check(len(changed) == 1, "one cell changed: the page's (%d changed)" % len(changed))
    if len(changed) == 1:
        top, old = now[changed[0]][0], before[changed[0]][0]
        check(top[1] == old[0] and not top[2] and top[3] == 1,
              "its new current revision is built on the old one, declares no roots, has one object group")

    v0, v1 = view(lokworker, section), view(lokworker, after)
    check(len(v0) == len(v1) and len(v1) >= page, "the section shows as many pages as before (%d)" % len(v1))
    if len(v1) < page:
        return 1
    check(all(v0[i] == v1[i] for i in range(len(v1)) if i != page - 1), "every other page reads as before")
    b0, b1 = boxes(v0[page - 1]), boxes(v1[page - 1])

    if op == "rich":
        check(len(b1) == len(b0) + 1 and [x for x in b1 if x in b0] == b0,
              "the page's other boxes are as they were, in their order")
        new_box = [b for b in b1 if b not in b0]
        check(len(new_box) == 1, "one box more")
        if len(new_box) != 1:
            return 1
        nb = new_box[0]
        check(re.match(r'<div class="el" data-o="[0-9a-f]{32}\.[0-9]+" style="margin:960px 0 0 96px;width:672px">',
                       nb) is not None,
              "the new outline at 96, 960 px, 672 wide, marked as one the editor may rewrite (data-o)")
        ps = paras(nb)
        attrs = [re.sub(r' data-k="[^"]*"', "", a) for a, _ in ps]
        texts = [t for _, t in ps]
        print("       " + "\n       ".join("%s | %s" % (a, t) for a, t in zip(attrs, texts)))
        check(len(ps) == 10, "ten paragraphs (%d)" % len(ps))
        if len(ps) != 10:
            return 1
        check(all(' data-k="' in a for a, _ in ps[:8]), "each text paragraph carries its run's identity (data-k)")
        check('data-l="1" data-s="1"' in attrs[0] and "font-size:16pt" in attrs[0] and "color:#1e4e79" in attrs[0] and
              texts[0] == "Heading", "a Heading 1 at level 1: Calibri 16 points in its blue")
        check(texts[1] == '<span style="font-weight:bold;">Bold</span> and '
                          '<span style="font-style:italic;color:#ff0000;">italic red</span>',
              "runs: \"Bold\" bold, \"italic red\" italic and red, the rest of the paragraph's look")
        check('data-l="1" data-s="0" data-li="b" data-n="\u2022"' in attrs[2] and texts[2] == "First bullet",
              "a bullet at level 1")
        check('data-l="2" data-s="0" data-li="b" data-n="\u2022"' in attrs[3] and "margin-left:36px" in attrs[3] and
              texts[3] == 'Nested <span style="background-color:#ffff00;">marked</span>',
              "a bullet at level 2, a step in, with \"marked\" on yellow")
        check('data-l="3" data-s="0" style="margin-left:72px;' in attrs[4] and texts[4] == "Third level",
              "a paragraph at level 3, two steps in")
        check('data-li="n" data-n="1."' in attrs[5] and texts[5] == "One" and
              'data-li="n" data-n="2."' in attrs[6] and texts[6] == "Two", "\"One\" and \"Two\" numbered 1. and 2.")
        check('data-s="10"' in attrs[7] and "font-family:'Consolas'" in attrs[7] and
              texts[7] == '<span style="text-decoration: line-through;font-size:12pt;'
                          'font-family:\'Courier New\';">struck</span>',
              "Code (Consolas) with \"struck\" struck through in Courier New at 12 points")
        check(texts[8] == "<br>", "an empty paragraph as an empty line")
        check('data-l="2" data-s="2"' in attrs[9] and
              texts[9] == 'E=mc<span style="vertical-align:super;font-size:smaller;">2</span>',
              "a Heading 2 at level 2 with \"2\" in superscript")
        who = authorship(req, pkg)
        check(authors_made(req) == ["Test Author"], "one author object made: \"Test Author\" (%r)" % authors_made(req))
        check(len(who) == 10 and all(w == ("Test Author", "Test Author", T_CREATED, T_CREATED) for w in who.values()),
              "every paragraph first and last written by \"Test Author\", created and changed at the change's time")
        m = [marks(a) for a, _ in ps]
        at = str(T_CREATED + 315532800)
        check(all(x.get("n") == "Test Author" and x.get("i") == "TA" and x.get("c") == m[0].get("c") and
                  x.get("t") == at for x in m) and m[0].get("c", "u") in "01234567" and
              [x.get("u") for x in m] == ["TA"] + [None] * 9,
              "the view marks every paragraph as OneNote does: \"Test Author\", TA, one colour, the change's time; "
              "the initials once, at the top of the one group (%r)" % m[:2])
    elif op == "rewrite":
        check(len(b1) == len(b0) and b1[:-1] == b0[:-1], "the page's other boxes are as they were")
        o0 = re.match(r'<div class="el"( data-o="[^"]*")? style="([^"]*)"', b0[-1])
        o1 = re.match(r'<div class="el"( data-o="[^"]*")? style="([^"]*)"', b1[-1])
        check(o0 and o1 and o0.group(1) and o0.group(1) == o1.group(1) and o0.group(2) == o1.group(2),
              "the outline keeps its identity and its place")
        p0, p1 = paras(b0[-1]), paras(b1[-1])
        print("       " + "\n       ".join("%s | %s" % (a, t) for a, t in p1))
        check(len(p1) == 3, "three paragraphs now (%d before)" % len(p0))
        if len(p1) != 3:
            return 1
        check(p1[0] == p0[0], "the first paragraph as it was, by the same identity (data-k)")
        check('data-l="1" data-s="2"' in p1[1][0] and p1[1][1] == "Rewritten", "\"Rewritten\" as a Heading 2")
        check('data-l="2" data-s="0" data-li="b"' in p1[2][0] and
              p1[2][1] == 'kept above, <span style="font-weight:bold;">new</span> below',
              "a bullet at level 2 with \"new\" bold")
        check(all(p not in p1 for p in p0[1:]), "the old paragraphs after the first are gone")
        who = authorship(req, pkg)
        k = [key_of(a) for a, _ in p1]
        check(authors_made(req) == ["Second Editor"],
              "one author object made: \"Second Editor\" - \"Test Author\" is the page's (%r)" % authors_made(req))
        check(who.get(k[0]) == ("Test Author", "Test Author", T_CREATED, T_CREATED),
              "the kept paragraph still \"Test Author\"'s, with its times (%r)" % (who.get(k[0]),))
        check(who.get(k[1]) == ("Test Author", "Second Editor", T_CREATED, T_LATER),
              "\"Rewritten\": first written by \"Test Author\" when the paragraph it replaces was, last by "
              "\"Second Editor\" now (%r)" % (who.get(k[1]),))
        check(who.get(k[2]) == ("Second Editor", "Second Editor", T_LATER, T_LATER),
              "the new bullet \"Second Editor\"'s alone, made now (%r)" % (who.get(k[2]),))
        m = [marks(a) for a, _ in p1]
        check([(x.get("n"), x.get("i"), x.get("u")) for x in m] ==
              [("Test Author", "TA", "TA"), ("Second Editor", "SE", "SE"), ("Second Editor", "SE", None)] and
              m[1].get("c") == m[2].get("c") and m[0].get("t") == str(T_CREATED + 315532800) and
              m[1].get("t") == m[2].get("t") == str(T_LATER + 315532800),
              "the view: the kept paragraph TA, then a group of \"Second Editor\" - SE at its top only - changed an "
              "hour later (%r)" % m)
    elif op == "rewrite-first":
        check(len(b1) == len(b0) and b1[1:] == b0[1:], "the page's other boxes are as they were")
        p0, p1 = paras(b0[0]), paras(b1[0])
        img0 = re.findall(r'<img alt="" data-c="[^"]*"[^>]*>', b0[0])
        img1 = re.findall(r'<img alt="" data-c="[^"]*"[^>]*>', b1[0])
        print("       " + "\n       ".join("%s | %s" % (a, t) for a, t in p1))
        check(len(p1) == 1 and p1[0][1] == '<span style="font-weight:bold;">Text</span> of the second revision, '
                                          'which replaces the first.' and p1[0] != p0[0],
              "its text replaced, with a bold word - the old paragraph gone, not left beside the new one")
        check(len(img0) == 1 and img1 == img0 and b1[0].index("<p") < b1[0].index("<img"),
              "its picture kept as it was, by the same identity, after the text")
        who = authorship(req, pkg)
        text = who.get(key_of(p1[0][0])) if p1 else None
        pic = who.get(key_of(img1[0])) if img1 else None
        check(authors_made(req) == ["Test Author"], "one author object made: \"Test Author\" (%r)" % authors_made(req))
        check(text is not None and text[:2] == (None, "Test Author"),
              "the text last written by \"Test Author\", first by nobody: the sample's paragraph has no author "
              "and none is made up for it (%r)" % (text,))
        check(pic is not None and pic[:2] == (None, None), "the kept picture with no author, as before (%r)" % (pic,))
        m = marks(p1[0][0]) if p1 else {}
        check(m.get("n") == "Test Author" and m.get("u") == "TA" and "data-a" not in img1[0] if img1 else False,
              "the view: the text \"Test Author\"'s, who changed it last; the picture without a mark (%r)" % m)
    elif op == "picture":
        check(b1[:-1] == b0, "the page's other boxes are as they were")
        pic = b1[-1] if len(b1) == len(b0) + 1 else ""
        m = re.match(r'<div class="el" data-p="[0-9a-f]{32}\.[0-9]+" style="margin:960px 0 0 144px;width:192px">\n'
                     r'<img alt="" src="data:image/png;base64,([A-Za-z0-9+/=]+)" style="width:192px;height:96px">',
                     pic)
        check(m is not None, "a picture at 144, 960 px, shown 192 by 96 px, marked as one the editor may take away")
        if m:
            import base64
            data = base64.b64decode(m.group(1))
            want = bytearray(120000)
            want[:8] = b"\x89PNG\r\n\x1a\n"
            for i in range(8, 120000):
                want[i] = (i * 7 + (i >> 9)) & 0xFF
            check(data == bytes(want), "its bytes are the picture's file, all 120000 of them, not the web version's")
    elif op == "remove":
        check(len(b1) == len(b0) - 1 and b1 == b0[:-1], "the page's last box is gone, every other one as it was")
    elif op in ("move", "move-outline"):
        # every box as it was but its place - one box at its new place,
        # with the same identity and the same content
        unplaced = lambda b: re.sub(r'margin:[0-9]+px 0 0 [0-9]+px', 'margin:-', b)
        want = "margin:96px 0 0 288px" if op == "move" else "margin:1440px 0 0 240px"
        moved = [b for b in b1 if b not in b0]
        check(len(b1) == len(b0) and sorted(map(unplaced, b1)) == sorted(map(unplaced, b0)),
              "the page's boxes are the same, with the same identities and contents")
        check(len(moved) == 1 and want in moved[0] and
              ('data-p="' in moved[0] if op == "move" else 'data-o="' in moved[0]),
              "one box moved: the %s, now at %s" % ("picture" if op == "move" else "outline", want[7:]))
    else:
        check(False, "a known change (%s)" % op)
    print("ALL CHECKS PASSED" if not fails else "%d check(s) FAILED" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
