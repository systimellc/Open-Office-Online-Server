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
picture, picture-in, refile, link, settext, remove, move, move-outline, ink, ink-move, arrange,
table, table-keep);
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
           is made up for it), the picture with no author at all - shown
           as nobody's ("Unknown"), as a paragraph without one is;
  picture  a picture at 3, 20 half-inches (144, 960 px), shown 192 by 96
           px, as OneNote inserts one: the one paragraph of an outline of
           its own, as wide, which the editor may rewrite (data-o, the
           picture's data-c); the file's own bytes (not the web version's);
           written by "Test Author" and marked so; the request's objects
           an outline, an element, the picture and its two files;
  picture-in  the outline rewritten with a picture after its first
           paragraph, shown 96 by 48 px, written by "Test Author", then a
           new paragraph;
  refile   the page as it was - the picture's files alone are new, their
           bytes the old ones', each BLOB named by its file's GUID and each
           extension ended by a null, as OneNote writes them; the picture's
           node declared again with the property set it had. Where the
           section had them in the form of 1.0.1220 to 1.0.1540 the view
           marked the picture (data-r), and does no more;
  link     the outline rewritten with two links and an address typed as
           text (onehtml.c, link_open): each shown as a link, its field code
           hidden, opened in a page of its own where a browser may; the
           request's formats as OneNote writes them;
  settext  the paragraph with the mail link reading "E-Mail: ... (at work)",
           the link still over its address alone; every other one as it was;
  remove   the page's last box gone, every other box as it was;
  move     the picture's outline at 6, 2 half-inches (288, 96 px), the
           page's boxes otherwise as they were;
  move-outline  the last outline at 5, 30 half-inches (240, 1440 px);
  ink      the sample's drawing gone - and with it the note that some of
           its ink is not shown -, three drawings in its place, each a
           container of the request's own (data-o) with one stroke: the
           line with its pen, the highlighter's stroke drawn as one of
           OneNote for Windows ("hl"), the dot with the line's pen; each
           says where its points are on the page (data-b) and its pen
           (data-i); the page's boxes as they were. And the request's
           objects as OneNote for Windows writes ink: two pens (the
           highlighter's with its rectangular tip, MaskPen and half
           transparency), for each stroke its stroke, ink data and
           container with their properties, the paths the points;
  ink-move the dot's drawing gone and one with the dot 2 cm to the right,
           the other two as they were;
  arrange  the page's drawings under its title and boxes: the boxes and the
           drawings as they were but for where each lies, which the view now
           says of every box and drawing (z-index: onehtml.c, page_stacked,
           as the page's order is no longer the order it writes them in) -
           every drawing lower than every box, the drawings in their order
           among themselves; the title, which the page holds apart from its
           children, says nothing and lies under all; the request the page
           node again, nothing new;
  table    a new outline at 2, 30 half-inches (96, 1440 px), 14 wide: a
           paragraph, a table with its borders, its columns' cells 1.031,
           3 and 2.5 half-inches wide (drawn a cell's frame wider: 56, 151
           and 127 px), two rows of three cells,
           each with its row and column as text, the middle one of the second
           row with a bullet a level deeper, the last one an empty line, the
           table marked as one the editor may rewrite (data-t, data-l); a
           paragraph after it. The request's objects as OneNote for Windows
           writes a table: one table with its properties in OneNote's order
           (its size, borders, widths, no column locked, its rows), two rows
           of three cells each, every cell with the properties of an outline's
           layout and its paragraphs' elements, written by "Test Author" -
           the table marked as theirs in the view;
  table-keep  that outline with its first paragraph changed and its table
           kept: the same table (identity and cells) shown, no table, row or
           cell object in the request.
"""
import os
import re
import struct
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


def font_marks(lokworker, path):
    """the fonts the view marks for the server (onehtml.c, fonts_note: the
    server writes a rule in each mark's place where its stylesheet has none
    for the font - src/common/onefont.h): (the names, whether the marks stand
    in one <style> element after the last page)"""
    with tempfile.TemporaryDirectory() as d:
        out = os.path.join(d, "view.html")
        subprocess.run([lokworker, "-", os.path.join(d, "profile"), path, out], capture_output=True)
        html = open(out, "rb").read().decode("utf-8", "replace") if os.path.exists(out) else ""
    style = re.findall(r'<style>((?:\{\{@font [A-Za-z0-9 _-]{1,31}\}\})+)</style>', html)
    names = re.findall(r'\{\{@font ([^}]*)\}\}', html)
    return names, len(style) == 1 and html.rfind("</article>") < html.find("<style>{{@font ")


def boxes(page):
    """the page's boxes: each <div class="el" ...> - "el w" for an outline
    with a width - with what it holds"""
    return re.findall(r'<div class="el(?: w)?"[^>]*>\n.*?</div>\n', page, re.S)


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


def inks(page):
    """the page's drawings (onehtml.c, ink_svg): (the <svg>'s attributes,
    [each <polyline>'s attributes]) in their order"""
    return [(a, re.findall(r'<polyline ([^>]*)/>', body))
            for a, body in re.findall(r'<svg class="ink([^>]*)>\n(.*?)</svg>', page, re.S)]


def path_points(path):
    """a stroke's path decoded (onemodel.h, one_stroke): its points"""
    vals, i = [], 0
    while i < len(path):
        u, sh = 0, 0
        while True:
            b = path[i]
            i += 1
            u |= (b & 0x7F) << sh
            sh += 7
            if not b & 0x80:
                break
        vals.append(-(u >> 1) if u & 1 else u >> 1)
    n = vals[0] // 2
    xs_, ys_, acc = [], [], 0
    for v in vals[1:1 + n]:
        acc += v
        xs_.append(acc)
    acc = 0
    for v in vals[1 + n:1 + 2 * n]:
        acc += v
        ys_.append(acc)
    return list(zip(xs_, ys_)) if len(vals) == 1 + 2 * n else None


def file_data(request):
    """the file data objects a Put Changes request makes ([MS-ONESTORE]
    2.7.6) - for each (its FileDataObject_GUID, its extension's bytes, the
    GUID and number of the BLOB its declaration names) - and the identities
    (GUID, number) of the request's Object Data BLOB data elements (type
    0x0A). OneNote for Windows finds a file's bytes in the BLOB named by
    the file's GUID, numbered 1, as every file data object of OneNote's is
    written: the pictures of 1.0.1220 to 1.0.1540, whose BLOBs were
    numbered under the request's GUID, showed there as a red cross"""
    parsed = P._put_request(request)
    files, blobs = [], set()
    for e in (parsed[3] if parsed else []):
        gid, t, j = P._elem(e)
        if t == 0x0A:
            blobs.add(P.xguid_parts(gid))
        decls, datas = [], []
        for o in (P._objects(e, j)[0] if t == 5 else []):
            _, typ, n, _, k = P._hdr(o, 0)
            if typ == 0x1D:
                decls = P._objects(o, k + n)[0]
            elif typ == 0x1E:
                datas = P._objects(o, k + n)[0]
        named = {}
        for d in decls:
            _, dt, _, _, k = P._hdr(d, 0)
            if dt == 0x05:
                key, q = P._xguid(d, k)
                named[key] = P._xguid(d, q)[0]
        objs = P.group_objects(e) if t == 5 else {}
        for key, bx in named.items():
            props = P.object_props(objs.get(key, {})) or {}
            files.append((props.get(0x1C00343E), props.get(0x1C003424), P.xguid_parts(bx)))
    return files, blobs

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
        check(re.match(r'<div class="el w" data-o="[0-9a-f]{32}\.[0-9]+" style="margin:960px 0 0 96px;min-width:672px">',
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
        check('data-s="10"' in attrs[7] and "font-family:'Consolas','Consolas @face';" in attrs[7] and
              texts[7] == '<span style="text-decoration: line-through;font-size:12pt;'
                          'font-family:\'Courier New\',\'Courier New @face\',\'Courier\';">struck</span>',
              "Code (Consolas) with \"struck\" struck through in Courier New at 12 points - each font named as "
              "the family and as the family a rule declares, and after them the family its name begins with")
        marked, placed = font_marks(lokworker, after)
        check({"Calibri", "Consolas", "Courier New"} <= set(marked) and len(marked) == len(set(marked)) and placed,
              "the view marks each font its texts name for the server, once, in one <style> element after the "
              "last page: the server writes the rule for it there, or has one %s" % (sorted(marked),))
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
        o0 = re.match(r'<div class="el(?: w)?"( data-o="[^"]*")? style="([^"]*)"', b0[-1])
        o1 = re.match(r'<div class="el(?: w)?"( data-o="[^"]*")? style="([^"]*)"', b1[-1])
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
        p0 = [x for x in paras(b0[0]) if 'class="pic"' not in x[0]]
        p1 = [x for x in paras(b1[0]) if 'class="pic"' not in x[0]]
        # a picture of an outline: a "pic" paragraph around it (onehtml.c,
        # items), its identity and who put it there on that
        img0 = re.findall(r'<p class="pic" data-c="[^"]*"[^>]*><img alt="" [^>]*></p>', b0[0])
        img1 = re.findall(r'<p class="pic" data-c="[^"]*"[^>]*><img alt="" [^>]*></p>', b1[0])
        print("       " + "\n       ".join("%s | %s" % (a, t) for a, t in p1))
        check(len(p1) == 1 and p1[0][1] == '<span style="font-weight:bold;">Text</span> of the second revision, '
                                          'which replaces the first.' and p1[0] != p0[0],
              "its text replaced, with a bold word - the old paragraph gone, not left beside the new one")
        # who put it there (data-a*) is the new element's to say: the
        # picture itself as it was
        unmarked = lambda xs: [re.sub(r' data-a[a-z]="[^"]*"', '', x) for x in xs]
        check(len(img0) == 1 and unmarked(img1) == unmarked(img0) and b1[0].index("<p") < b1[0].index('<p class="pic"'),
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
        mp = marks(img1[0][:img1[0].index(">")]) if img1 else {}
        check(m.get("n") == "Test Author" and m.get("u") == "TA" and mp.get("n") == "{{one.unknown}}" and
              mp.get("u") == "{{one.unknown}}",
              "the view: the text \"Test Author\"'s, who changed it last; the picture, which says no author, "
              "marked as nobody's - \"Unknown\", as a paragraph without one is (%r %r)" % (m, mp))
    elif op == "picture":
        check(b1[:-1] == b0, "the page's other boxes are as they were")
        pic = b1[-1] if len(b1) == len(b0) + 1 else ""
        m = re.match(r'<div class="el w" data-o="[0-9a-f]{32}\.[0-9]+" style="margin:960px 0 0 144px;min-width:192px">\n'
                     r'<p class="pic" data-c="([0-9a-f]{32}\.[0-9]+)" data-l="1" style="margin-left:0px;"([^>]*)>'
                     r'<img alt="" src="data:image/png;base64,([A-Za-z0-9+/=]+)" style="width:192px;height:96px"></p>'
                     r'\n</div>\n$', pic)
        check(m is not None, "a picture at 144, 960 px, shown 192 by 96 px - as OneNote inserts one, the one paragraph "
                             "of an outline of its own, as wide, which the editor may rewrite")
        who = authorship(req, pkg)
        mk = marks(m.group(2)) if m else {}
        check(m is not None and who.get(m.group(1), (None, None))[:2] == ("Test Author", "Test Author") and
              mk.get("n") == "Test Author" and mk.get("u") == "TA",
              "the picture's paragraph written by \"Test Author\", and the view marks it so, as a paragraph (%r %r)"
              % (who.get(m.group(1)) if m else None, mk))
        objs = P.request_objects(req)
        jc = sorted(o.get("jcid") for o in objs.values() if o.get("jcid"))
        check(jc.count(0x0006000C) == 1 and jc.count(0x0006000D) == 1 and jc.count(0x00060011) == 1 and
              jc.count(0x00080039) == 2,
              "the request's objects: an outline, its paragraph's element, the picture, its two files (%s)"
              % [hex(j) for j in jc])
        files, blobs = file_data(req)
        check(len(files) == 2 and all(g is not None and (g, 1) == b and b in blobs for g, _, b in files) and
              len(blobs) == 2,
              "each file's BLOB named by the file's GUID, numbered 1, and sent under that name - where OneNote for "
              "Windows looks for a file's bytes (%r, %r)" % ([(g.hex() if g else None, b[0].hex(), b[1])
                                                               for g, _, b in files], len(blobs)))
        check(len(files) == 2 and all(x == ".png\x00".encode("utf-16-le") for _, x, _ in files),
              "each file's extension \".png\" ended by a 16-bit null, as OneNote writes it (%r)"
              % [x for _, x, _ in files])
        if m:
            import base64
            data = base64.b64decode(m.group(3))
            want = bytearray(120000)
            want[:8] = b"\x89PNG\r\n\x1a\n"
            for i in range(8, 120000):
                want[i] = (i * 7 + (i >> 9)) & 0xFF
            check(data == bytes(want), "its bytes are the picture's file, all 120000 of them, not the web version's")
    elif op == "picture-in":
        ol0 = [b for b in b0 if b not in b1]
        ol1 = [b for b in b1 if b not in b0]
        pics = re.findall(r'<p class="pic" data-c="([0-9a-f]{32}\.[0-9]+)" data-l="1"[^>]*>'
                          r'<img alt="" src="data:image/png;base64,([A-Za-z0-9+/=]+)" style="width:96px;height:48px">'
                          r'</p>', ol1[0]) if len(ol1) == 1 else []
        ps = paras(ol1[0]) if len(ol1) == 1 else []
        texts = [t for a, t in ps if 'class="pic"' not in a]
        check(len(ol0) == 1 and len(ol1) == 1 and len(pics) == 1 and len(texts) == 2 and
              texts[1] == "Below the picture" and ol1[0].index(texts[0]) < ol1[0].index('class="pic"') <
              ol1[0].index("Below the picture") and texts[0] in ol0[0],
              "the outline: its first paragraph kept, the picture after it, shown 96 by 48 px, then the new "
              "paragraph (%s)" % texts)
        import base64
        check(pics and base64.b64decode(pics[0][1])[:8] == b"\x89PNG\r\n\x1a\n",
              "the picture's bytes the PNG's")
        who = authorship(req, pkg)
        check(pics and who.get(pics[0][0], (None, None))[:2] == ("Test Author", "Test Author"),
              "the picture's paragraph written by \"Test Author\" (%r)" % (who.get(pics[0][0]) if pics else None,))
        files, blobs = file_data(req)
        check(len(files) >= 1 and len(blobs) == len(files) and
              all(g is not None and (g, 1) == b and b in blobs and x is not None and x.endswith(b"\x00\x00")
                  for g, x, b in files),
              "its file's BLOB named by the file's GUID, numbered 1, its extension ended by a null, as OneNote "
              "writes a file data object (%r)" % [(g.hex() if g else None, x, b[1]) for g, x, b in files])
    elif op == "refile":
        plain = lambda bs: [re.sub(r' data-r="[^"]*"', "", b) for b in bs]
        lost = [b for b in b0 if ' data-r="' in b]
        check(plain(b0) == b1 and not any(' data-r="' in b for b in b1),
              "the page as it was, its picture at its place, of its size and whose it was; none marked as one OneNote "
              "for Windows does not find (%d before)" % len(lost))
        files, blobs = file_data(req)
        check(1 <= len(files) <= 2 and len(blobs) == len(files) and
              all(g is not None and (g, 1) == b and b in blobs and x is not None and x.endswith(b"\x00\x00")
                  for g, x, b in files),
              "its files anew: each BLOB named by the file's GUID, numbered 1, the extension ended by a null (%r)"
              % [(g.hex() if g else None, x, b[1]) for g, x, b in files])
        objs = P.request_objects(req)
        kinds = sorted(o.get("jcid") for o in objs.values())
        check(kinds == [0x00060011] + [0x00080039] * len(files),
              "the request: the picture's node again and its files, nothing else (%s)" % ["%08X" % k for k in kinds])
    elif op in ("tags", "tags-rewrite"):
        ol1 = [b for b in b1 if b not in b0]
        ps = paras(ol1[0]) if len(ol1) == 1 else []
        tags = lambda a: [g.split(" ") for x in re.findall(r' data-tg="([^"]*)"', a) for g in x.split(";")]
        states = lambda a: [tuple(map(int, g[1:])) for g in tags(a)]
        defs = {d: (int(sh), int(ty), hl, lb) for d, sh, ty, hl, lb in
                re.findall(r'<i class="td" hidden data-d="([^"]*)" data-sh="(\d+)" data-ty="(\d+)" data-hl="([^"]*)" '
                           r'data-lb="([^"]*)"></i>', v1[page - 1])}
        named = lambda a: [defs.get(g[0], (0, 0, "", "?"))[3] for g in tags(a)]
        table = re.search(r'<table[^>]*>', ol1[0]) if len(ol1) == 1 else None
        made = [P.object_props(o) or {} for o in P.request_objects(req).values() if o.get("jcid") == 0x00120043]
        texts = [P.object_props(o) or {} for o in P.request_objects(req).values() if o.get("jcid") == 0x0006000E]
        text_of = lambda x: x.get(0x1C001C22, b"")[:-2].decode("utf-16-le")
        check('data-o="' in ol1[0], "the outline is one the page edits")
        if op == "tags":
            check([(t, named(a), states(a)) for a, t in ps] ==
                  [("Buy milk", ["To Do"], [(3, 0, T_CREATED, 0)]),
                   ("Pay the bill", ["To Do", "Important"], [(3, 1, 1000, T_CREATED), (13, 1, 2000, 2000)]),
                   ("Look here again", ["Remember for later"], [(0, 1, T_CREATED, T_CREATED)]),
                   ("In a cell", ["To Do"], [(3, 0, 4000, 0)])],
                  "each paragraph with its tags: what they are, whether done, when put there and done (%r)" %
                  [(t, named(a), states(a)) for a, t in ps])
            check(table is not None and named(table.group(0)) == ["Important"] and
                  "--tn:1;background-image:var(--t13d,var(--t13,var(--tx)));" in table.group(0), "the table with its star")
            check("--tn:1;background-image:var(--t3,var(--tx));" in ps[0][0] and
                  "--tn:2;background-image:var(--t3d,var(--t3,var(--tx))),var(--t13d,var(--t13,var(--tx)));" in ps[1][0] and
                  "--tn:0;background-color:#ffff00;" in ps[2][0],
                  "drawn beside it: a box, a ticked box and a star; a tag with no drawing by its colour")
            check(sorted(defs.values()) == [(0, 3, "ffff00", "Remember for later"), (3, 0, "", "To Do"), (13, 1, "", "Important")],
                  "three definitions, which the paragraphs share (%r)" % sorted(defs.values()))
            check(sorted((x.get(0x0C003473), x.get(0x10003463), x.get(0x10003464), x.get(0x14003467), x.get(0x14003465),
                          x.get(0x1C003468)) for x in made) ==
                  [(0, 0, 3, 9, None, "To Do\0".encode("utf-16-le")), (0, 1, 13, 9, None, "Important\0".encode("utf-16-le")),
                   (0, 3, 0, 5, 0xFFFF, "Remember for later\0".encode("utf-16-le"))],
                  "each as OneNote writes one: version, number, shape, what counts of it, colour, label")
            two = [x for x in texts if text_of(x) == "Pay the bill"]
            check(len(two) == 1 and [list(g) for g in two[0].get(0x40003489, [])] ==
                  [[0x20003488, 0x1400346E, 0x1400346F, 0x10003470]] * 2 and
                  [(g[0x1400346E], g[0x1400346F], g[0x10003470]) for g in two[0][0x40003489]] ==
                  [(1000, T_CREATED, 1), (2000, 2000, 1)],
                  "its NoteTagStates: a set a tag, its definition, the two times, its status")
        else:
            check([(t, named(a), states(a)) for a, t in ps] ==
                  [("Buy bread", ["To Do"], [(3, 1, T_CREATED, T_LATER)]),
                   ("Pay the bill", ["To Do", "Important"], [(3, 1, 1000, T_CREATED), (13, 1, 2000, 2000)]),
                   ("And butter", ["To Do", "Idea"], [(3, 0, T_LATER, 0), (21, 1, T_LATER, T_LATER)])],
                  "the first ticked now and put there when it was, the kept one as it was, the new one with its two (%r)" %
                  [(t, named(a), states(a)) for a, t in ps])
            check(len({g[0] for a, _ in ps for g in tags(a) if g[1] == "3"}) == 1 and len(made) == 1 and
                  made[0].get(0x1C003468) == "Idea\0".encode("utf-16-le"),
                  "one To Do for them all, the page's own: only the tag it had not is made (%d made)" % len(made))
    elif op == "longest":
        ol1 = [b for b in b1 if b not in b0]
        ps = paras(ol1[0]) if len(ol1) == 1 else []
        text = re.sub(r"<[^>]*>", "", ps[0][1]) if len(ps) == 1 else ""
        check(len(ps) == 1 and text == "x" * 8000 and ps[0][1].count("<span") == 32 and ' data-al="1"' in ps[0][0] and
              len(re.search(r' data-tg="([^"]*)"', ps[0][0]).group(1).split(";")) == 9 and "--tn:9;" in ps[0][0],
              "one paragraph: 8000 characters, every second run bold, centred, nine tags (%d characters)" % len(text))
    elif op == "nested":
        seen = lambda bs: [(int(re.search(r' data-l="(\d+)"', a).group(1)), re.search(r'margin-left:(\d+)px', a).group(1), t)
                           for b in bs if "Parent" in b for a, t in paras(b)]
        want = [(1, "0", "Parent"), (3, "72", "Two levels below"), (2, "36", "Below it"), (1, "0", "After it")]
        check(seen(b0) == want, "before: the paragraph the others stand below comes first, one two levels in (%r)" % seen(b0))
        check(seen(b1) == want[:2] + [(2, "36", "Right below it")] + want[3:],
              "after: the text changed, the order and the levels as they were (%r)" % seen(b1))
        els = {k: P.object_props(o) or {} for k, o in P.request_objects(req).items() if o.get("jcid") == 0x0006000D}
        check(sorted(x.get(0x0C001C03) for x in els.values()) == [1, 1, 1, 2] and
              sorted(len(x.get(0x24001C20, [])) for x in els.values()) == [0, 0, 0, 2],
              "four elements, two of them below one, one of these two levels in")
    elif op == "align":
        ol1 = [b for b in b1 if b not in b0]
        ps = paras(ol1[0]) if len(ol1) == 1 else []
        check([(re.findall(r' data-al="([0-9])"', a), t) for a, t in ps] ==
              [([], "At the left"), (["1"], "In the middle"), (["2"], "At the right")] and
              'data-l="1" data-s="1" data-al="1" style="' in ps[1][0],
              "three paragraphs, one centred and one at the right, the first with no word of it (%r)" % (ps,))
        # as OneNote writes one: the text's own alignment and the layout's
        # twice, 1 to 3 there; nothing for the left, which is the default
        props = [P.object_props(o) or {} for o in P.request_objects(req).values() if o.get("jcid") == 0x0006000E]
        got = sorted((x.get(0x0C003477), x.get(0x14001C3E), x.get(0x14001C84)) for x in props if 0x0C003477 in x)
        check(len(props) == 3 and got == [(1, 2, 2), (2, 3, 3)] and
              sum(not {0x0C003477, 0x14001C3E, 0x14001C84} & set(x) for x in props) == 1,
              "the texts' ParagraphAlignment, LayoutAlignmentInParent and LayoutAlignmentSelf (%r)" % got)
    elif op == "space":
        # the room around a paragraph's lines: shown by its margins and its
        # line's height, and said in data-sp as the bits of the section's
        # floats, so that the page can send it back as it was
        ol1 = [b for b in b1 if b not in b0]
        ps = paras(ol1[0]) if len(ol1) == 1 else []
        sp = [(re.findall(r' data-sp="([^"]*)"', a), re.findall(r'(margin-top|margin-bottom|line-height):([0-9]+)px', a), t)
              for a, t in ps]
        check(sp == [([], [], "Close"),
                     (["1054168405 1054168405 1054168406"],
                      [("margin-top", "20"), ("margin-bottom", "20"), ("line-height", "20")], "<span>Roomy</span>"),
                     (["- 1045779797 -"], [("margin-bottom", "10")], "Room after")],
              "three paragraphs: none, all three lengths - its text in a span, for which the line's height is the "
              "least - and the space after alone, in pixels and bit for bit (%r)"
              % (sp,))
        check(ol1[0].startswith('<div class="el w" data-o="') and ';min-width:672px">' in ol1[0].split("\n")[0],
              "the outline's width is the least it has: a picture in it may widen it")
        # in the request: each float on its text, the very bits, and no
        # property for a length not given
        props = [P.object_props(o) or {} for o in P.request_objects(req).values() if o.get("jcid") == 0x0006000E]
        got = sorted(((x.get(0x1400342E), x.get(0x1400342F), x.get(0x14003430)) for x in props),
                     key=lambda v: [w or 0 for w in v])
        check(got == [(None, None, None), (None, 0x3E555555, None), (0x3ED55555, 0x3ED55555, 0x3ED55556)],
              "the texts' ParagraphSpaceBefore, ParagraphSpaceAfter and ParagraphLineSpacingExact (%r)" % (got,))
    elif op == "link":
        # the links as OneNote shows them (onehtml.c, link_open): the field
        # code kept in data-f and hidden, the address the tooltip, the
        # mailto link one to open in a page of its own, the javascript one
        # never opened (no href) - and the outline still one to edit
        ol1 = [b for b in b1 if b not in b0]
        box = ol1[0] if len(ol1) == 1 else ""
        mail = ('Mail: <a data-f="HYPERLINK &quot;mailto:martin@example.com&quot;" title="mailto:martin@example.com" '
                'href="mailto:martin@example.com" target="_blank" rel="noopener noreferrer">martin@example.com</a> '
                '(work)</p>')
        js = ('<a data-f="HYPERLINK &quot;javascript:alert(1)&quot;" title="javascript:alert(1)">click</a></p>')
        check(len(ol1) == 1 and mail in box, "the mail link: its field code hidden (data-f), its address shown as the "
                                             "tooltip and opened in a page of its own, \" (work)\" after it")
        check(js in box and "javascript:alert(1)\"" not in box.replace('title="javascript:alert(1)"', ""),
              "the javascript link shown and kept, never one to open: no href")
        check('See <a data-u="1" href="http://example.org/page" target="_blank" rel="noopener noreferrer">'
              'http://example.org/<span style="font-weight:bold;">page</span></a> too</p>' in box,
              "the address typed as text one link, its bold word in it (data-u: no field code)")
        check("\ufddf" not in box and "HYPERLINK" not in re.sub(r'data-f="[^"]*"', "", box),
              "no field code in the text shown")
        check(re.match(r'<div class="el w" data-o="', box) is not None, "the outline is still one the page edits")
        objs = P.request_objects(req)
        flags = []
        for o in objs.values():
            if o.get("jcid") == 0x0012004D:
                pr = P.object_props(o) or {}
                flags.append((pr.get(0x08001E16, False), pr.get(0x08001E14, False), pr.get(0x08001E19, False)))
        # one format object for each look the runs share (w_fmt_object):
        # the field codes' one, the link texts' one, plain text's, the
        # address's two (one of them bold)
        check(flags.count((True, True, True)) == 1 and flags.count((False, True, True)) == 1 and
              flags.count((False, True, False)) == 2 and
              all(f in ((True, True, True), (False, True, True), (False, True, False), (False, False, False))
                  for f in flags),
              "the request: the field codes' run format Hidden, Hyperlink and HyperlinkProtected, the link texts' "
              "Hyperlink and HyperlinkProtected, the address's Hyperlink alone, as OneNote writes them; no other text "
              "hidden or a link (%r)" % flags)
    elif op == "settext":
        ol0 = [b for b in b0 if b not in b1]
        ol1 = [b for b in b1 if b not in b0]
        ps0 = paras(ol0[0]) if len(ol0) == 1 else []
        ps1 = paras(ol1[0]) if len(ol1) == 1 else []
        new = [t for t in ps1 if t not in ps0]
        check(len(ps0) == len(ps1) and len(new) == 1 and
              re.sub(r"<[^>]*>", "", new[0][1]) == "E-Mail: martin@example.com (at work)",
              "one paragraph changed, to \"E-Mail: martin@example.com (at work)\" (%r)" % (new,))
        check(len(ol1) == 1 and 'E-Mail: <a data-f="HYPERLINK &quot;mailto:martin@example.com&quot;"' in ol1[0] and
              '>martin@example.com</a> (at work)</p>' in ol1[0],
              "its link over the address alone, its field code still hidden")
    elif op == "remove":
        check(len(b1) == len(b0) - 1 and b1 == b0[:-1], "the page's last box is gone, every other one as it was")
    elif op in ("move", "move-outline"):
        # every box as it was but its place - one box at its new place,
        # with the same identity and the same content. Where a box moved
        # above another that comes before it among the page's children,
        # the order the view writes them in (by their offset) is no longer
        # the order they lie in, and each says where it lies (z-index:
        # onehtml.c, page_stacked): that is not their place
        unz = lambda b: re.sub(r';z-index:[0-9]+', '', b)
        b0, b1 = list(map(unz, b0)), list(map(unz, b1))
        unplaced = lambda b: re.sub(r'margin:[0-9]+px 0 0 [0-9]+px', 'margin:-', b)
        want = "margin:96px 0 0 288px" if op == "move" else "margin:1440px 0 0 240px"
        moved = [b for b in b1 if b not in b0]
        check(len(b1) == len(b0) and sorted(map(unplaced, b1)) == sorted(map(unplaced, b0)),
              "the page's boxes are the same, with the same identities and contents")
        check(len(moved) == 1 and want in moved[0] and 'data-o="' in moved[0] and
              (op != "move" or '<p class="pic"' in moved[0]),
              "one box moved: the %s, now at %s" % ("picture's outline" if op == "move" else "outline", want[7:]))
    elif op == "table":
        tb = b1[-1] if len(b1) == len(b0) + 1 else ""
        check(b1[:-1] == b0 and tb.startswith('<div class="el w" data-o="') and
              'style="margin:1440px 0 0 96px;min-width:672px">' in tb,
              "the page's other boxes as they were; the new outline at 96, 1440 px, 672 px wide, one the editor may "
              "rewrite")
        tab = re.search(r'<table class="tb" data-t="[0-9a-f]{32}\.[0-9]+" data-l="1"([^>]*)><colgroup>(.*?)</colgroup>\n'
                        r'(.*?)</table>', tb, re.S)
        cols = re.findall(r'<col style="width:([0-9]+)px" data-w="([0-9]+\.[0-9]{3})">', tab.group(2)) if tab else []
        rows = re.findall(r'<tr>(.*?)</tr>', tab.group(3), re.S) if tab else []
        cells = [re.findall(r'<td>(.*?)</td>', r, re.S) for r in rows]
        texts = [[[t for _, t in paras(c)] for c in r] for r in cells]
        print("       %s | %s" % (cols, texts))
        check(cols == [("56", "1.031"), ("151", "3.000"), ("127", "2.500")] and len(rows) == 2 and
              [len(r) for r in cells] == [3, 3],
              "a table with its borders, its columns as wide as their cells' 1.031, 3 and 2.5 half-inches and a "
              "cell's frame more - 56, 151 and 127 px -, two rows of three cells")
        check(texts == [[["R1 C1"], ["R1 C2"], ["R1 C3"]], [["R2 C1"], ["R2 C2", "nested"], ["<br>"]]] and
              'data-l="2"' in cells[1][1] and paras(cells[1][1])[0][0].count('data-l="1"') == 1,
              "each cell with its text; the second row's middle cell with a paragraph a level deeper; the last an "
              "empty line")
        ps = paras(re.sub(r'<table.*?</table>\n', '', tb, flags=re.S))
        check([t for _, t in ps] == ["Above the table", "Below the table"] and tb.index("Above") < tb.index("<table") <
              tb.index("Below"), "a paragraph above the table, one below it")
        objs = P.request_objects(req)
        by = {}
        for k, o in objs.items():
            by.setdefault(o.get("jcid"), []).append((k, o))
        tables, trs, tds = by.get(0x00060022, []), by.get(0x00060023, []), by.get(0x00060024, [])
        tp = P.object_props(tables[0][1]) if len(tables) == 1 else {}
        f32 = lambda v: struct.pack("<f", v)
        check(list(tp) == [0x14001D7A, 0x14001D57, 0x14001D58, 0x08001D5E, 0x1C001D66, 0x1C001D7D, 0x24001C20] and
              tp[0x14001D57] == 2 and tp[0x14001D58] == 3 and tp[0x08001D5E] is True and
              tp[0x1C001D66] == b"\x03" + f32(1.031) + f32(3.0) + f32(2.5) and tp[0x1C001D7D] == b"\x03\x00" and
              tp[0x24001C20] == [k for k, _ in trs],
              "one table, as OneNote for Windows writes one: its time, size, borders, widths, no column locked, its "
              "two rows (%r)" % {hex(k): v for k, v in tp.items()})
        rp = [P.object_props(o) for _, o in trs]
        check(len(trs) == 2 and all(list(r) == [0x14001D7A, 0x24001C20] and len(r[0x24001C20]) == 3 for r in rp) and
              sum((r[0x24001C20] for r in rp), []) == [k for k, _ in tds],
              "two rows, each its time and its three cells")
        cp = [P.object_props(o) for _, o in tds]
        indents = bytes.fromhex("04000000" "0000003f" "00000000" "0000403f" "0000403f")
        check(len(tds) == 6 and all(list(c) == [0x14001D7A, 0x24001C20, 0x1C001C12, 0x0C001C13, 0x0C001C03, 0x08001C91]
                                    and c[0x1C001C12] == indents and c[0x0C001C13] == 0 and c[0x0C001C03] == 1 and
                                    c[0x08001C91] is True and len(c[0x24001C20]) == 1 for c in cp),
              "six cells, each with its time, its paragraph's element and the layout of an outline (indents, "
              "alignment, child level, structure), as OneNote writes a cell")
        who = authorship(req, pkg)
        cellkeys = [key_of(a) for c in sum(cells, []) for a, _ in paras(c) if 'data-k="' in a]
        tm = marks(tab.group(1)) if tab else {}
        check(tm.get("n") == "Test Author" and tm.get("i") == "TA" and "u" not in tm,
              "the table marked as \"Test Author\"'s, who put it there - its paragraph's element -, in the group "
              "the paragraph above it begins (%r)" % tm)
        check(len(cellkeys) == 7 and all(who.get(k, (None, None))[:2] == ("Test Author", "Test Author")
                                         for k in cellkeys),
              "every paragraph of the cells - six cells, one with two - written by \"Test Author\" (%d)"
              % len(cellkeys))
    elif op == "table-keep":
        t0 = re.search(r'<table class="tb" data-t="([^"]+)".*?</table>', "".join(b0), re.S)
        t1 = re.search(r'<table class="tb" data-t="([^"]+)".*?</table>', "".join(b1), re.S)
        strip = lambda t: re.sub(r' data-a[a-z]="[^"]*"', '', t)
        objs = P.request_objects(req)
        jcids = [o.get("jcid") for o in objs.values()]
        check(t0 and t1 and t0.group(1) == t1.group(1) and strip(t0.group(0)) == strip(t1.group(0)),
              "the table kept: the same identity, the same cells")
        check(">Above the kept table</p>" in "".join(b1) and ">Below the table</p>" in "".join(b1),
              "its first paragraph changed, its last as it was")
        check(not any(j in (0x00060022, 0x00060023, 0x00060024) for j in jcids),
              "no table, row or cell object in the request (%s)" % sorted(set(hex(j) for j in jcids if j)))
    elif op == "arrange":
        # where an element lies: ";z-index:N" before its next property or
        # the style's end (onehtml.c, box_html, ink_svg, page_html)
        unz = lambda b: re.sub(r';z-index:[0-9]+(?=[;"])', '', b)
        zs = lambda t: [int(z) for z in re.findall(r'z-index:([0-9]+)', t)]
        d0, d1 = inks(v0[page - 1]), inks(v1[page - 1])
        ttl = re.search(r'<div class="ttl" style="[^"]*"', v1[page - 1])
        tz, bz, dz = zs(ttl.group(0)) if ttl else [], [zs(b[:b.index(">")]) for b in b1], \
            [zs(a) for a, _ in d1]
        check("z-index" not in v0[page - 1], "before: the page in the order the view writes it, no element saying "
              "where it lies")
        check(list(map(unz, b1)) == b0 and [(unz(a), ls) for a, ls in d1] == d0,
              "the boxes and the drawings as they were, but for where each lies")
        check(all(len(z) == 1 for z in bz + dz) and len(dz) == len(d0) >= 2,
              "every box and drawing now says where it lies: %d box(es), %d drawings" % (len(bz), len(dz)))
        flat = lambda zz: [z[0] for z in zz if z]
        # the title is none of the children Arrange moves: the page holds
        # it apart (StructureElementChildNodes), and the view writes it
        # first, under everything, saying nothing of where it lies
        check(tz == [] and flat(dz) == sorted(flat(dz)) and max(flat(dz) or [0]) < min(flat(bz) or [0]),
              "every drawing under every box, the drawings in their order among themselves, the title saying "
              "nothing - under all (title %r, boxes %r, drawings %r)" % (tz, flat(bz), flat(dz)))
        objs = P.request_objects(req)
        check(len(objs) == 1 and [o.get("jcid") for o in objs.values()] == [0x0006000B],
              "the request: the page node again, with its children in their new order - nothing new")
    elif op in ("ink", "ink-move"):
        check(b1 == b0, "the page's boxes are as they were")
        d0, d1 = inks(v0[page - 1]), inks(v1[page - 1])
        # where each stands: its corner in HIMETRIC (data-b) and in pixels
        # (96 to the inch, 2540 HIMETRIC each), its size in both
        line = ('" data-b="2515 12675 1000 1000" viewBox="0 0 5130 1320" preserveAspectRatio="none" '
                'style="margin:479px 0 0 95px;width:194px;height:50px"',
                ['points="25,25 2565,1295 5105,25" stroke="#102040" stroke-width="50" data-i="50 50 0 0 0"'])
        mark = (' hl" data-b="2290 14990 1000 1000" viewBox="0 0 8120 500" preserveAspectRatio="none" '
                'style="margin:567px 0 0 87px;width:307px;height:19px"',
                ['points="250,250 7870,250" stroke="#faf320" stroke-width="500" opacity="0.50" class="sq hl" '
                 'data-i="500 70 1 127 9"'])
        dot = lambda x: ('" data-b="%d 15215 1000 1000" viewBox="0 0 50 50" preserveAspectRatio="none" '
                         'style="margin:575px 0 0 %dpx;width:2px;height:2px"' % (x - 25, round((x - 25) * 96 / 2540)),
                         ['points="25,25 25,25" stroke="#102040" stroke-width="50" data-i="50 50 0 0 0"'])
        unkeyed = lambda d: [(re.sub(r' data-o="[0-9a-f]{32}\.[0-9]+"', "", a), ls) for a, ls in d]
        keys = [re.search(r'data-o="([^"]+)"', a).group(1) for a, _ in d1 if 'data-o="' in a]
        if op == "ink":
            check(len(d0) == 1 and 'data-o="' in d0[0][0] and "{{one.ink}}" in v0[page - 1],
                  "before: the sample's drawing, marked as one the page may change, and the note that some of its "
                  "ink is not shown")
            check(unkeyed(d1) == [line, mark, dot(12700)],
                  "after: three drawings in its place - the line with its pen, the highlighter's stroke as one of "
                  "OneNote for Windows, the dot - each with where its points are and its pen (%r)" % unkeyed(d1))
            check(len(keys) == 3 and len(set(keys)) == 3 and d0[0][0] not in "".join(a for a, _ in d1),
                  "each its own container, none the sample's")
            check("{{one.ink}}" not in v1[page - 1], "the note is gone with the ink it was about")
            objs = P.request_objects(req)
            by = {}
            for k, o in objs.items():
                by.setdefault(o.get("jcid"), []).append((k, o))
            pens, strokes = by.get(0x00120048, []), by.get(0x00020047, [])
            datas, boxes_ = by.get(0x0002003B, []), by.get(0x00060014, [])
            check(len(pens) == 2 and len(strokes) == 3 and len(datas) == 3 and len(boxes_) == 3 and
                  len(objs) == 12 and len(by.get(0x0006000B, [])) == 1,
                  "the request's objects: the page node again, two pens and, for each stroke, its stroke, ink data "
                  "and container (%d objects)" % len(objs))
            dims = (bytes.fromhex("8f6a8a59c052a04b93afaf357411a561") + bytes.fromhex("00000080ffffff7f0200000000007a44") +
                    bytes.fromhex("759f3fb5e0049844a7eec30dbb5a9011") + bytes.fromhex("00000080ffffff7f0200000000007a44"))
            f32 = lambda v: struct.unpack("<I", struct.pack("<f", v))[0]
            want_pen = {0x08003410: True, 0x0C003413: 0, 0x1400340C: f32(50.0), 0x1400340D: f32(50.0),
                        0x1400340F: 0x00402010, 0x1C00340A: dims}
            want_hl = {0x08003410: True, 0x0C003412: 1, 0x0C003413: 9, 0x0C003414: 127, 0x1400340C: f32(500.0),
                       0x1400340D: f32(70.0), 0x1400340F: 0x0020F3FA, 0x1C00340A: dims}
            got = [P.object_props(o) for _, o in pens]
            check(got == [want_pen, want_hl] and [list(g) for g in got] == [list(want_pen), list(want_hl)],
                  "the pens as OneNote for Windows writes them, in its order of properties: the pen's colour, size "
                  "and dimensions; the highlighter's rectangular tip, MaskPen and half transparency")
            pen_keys = [k for k, _ in pens]
            sp = [P.object_props(o) for _, o in strokes]
            check([list(p) for p in sp] == [[0x0C00341C, 0x1000341B, 0x1C00340B, 0x20003409]] * 3 and
                  all(p[0x0C00341C] == 2 and p[0x1000341B] == 0 for p in sp) and
                  [p[0x20003409] for p in sp] == [pen_keys[0], pen_keys[1], pen_keys[0]],
                  "each stroke with the two numbers OneNote writes on every stroke, its path and its pen - the dot "
                  "the line's")
            check([path_points(p[0x1C00340B]) for p in sp] ==
                  [[(2540, 12700), (5080, 13970), (7620, 12700)], [(2540, 15240), (10160, 15240)], [(12700, 15240)]],
                  "the paths hold the points, on the page, in HIMETRIC")
            stroke_keys = [k for k, _ in strokes]
            dp = [P.object_props(o) for _, o in datas]
            check([p for p in dp] == [{0x24003416: [k]} for k in stroke_keys],
                  "each ink data lists its one stroke")
            data_keys = [k for k, _ in datas]
            bp = [P.object_props(o) for _, o in boxes_]
            check(bp == [{0x14001C14: 0, 0x14001C15: 0, 0x14001C46: f32(1.0), 0x14001C47: f32(1.0), 0x20003415: k}
                         for k in data_keys] and [view_key(k) for k, _ in boxes_] == keys,
                  "each container at the page's corner, at the scale 1, with its ink data - the drawings' "
                  "identities its own")
        else:
            check(len(d0) == 3 and unkeyed(d0) == [line, mark, dot(12700)], "before: the three drawings of op ink")
            check(unkeyed(d1) == [line, mark, dot(14700)] and d1[:2] == d0[:2] and d1[2][0] != d0[2][0],
                  "after: the line and the highlighter's stroke as they were, the dot 2 cm to the right in a "
                  "container of its own (%r)" % unkeyed(d1))
    else:
        check(False, "a known change (%s)" % op)
    print("ALL CHECKS PASSED" if not fails else "%d check(s) FAILED" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
