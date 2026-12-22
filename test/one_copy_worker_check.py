#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
"""one_copy_worker_check.py - a page copied into a section, as the service
has the worker do it (lokworker.c, run_onecopy; app.c, h_onenote_copy): the
parameters beside the profile, the section the page goes to as the host's
cobalt answer, the section the page is in as the same bytes or as a file
beside the profile; the request the worker writes is applied as a host
applies it (one_pack.cobalt_apply) and the section the host then holds is
shown by the worker itself.

    one_copy_worker_check.py lokworker target.one source.one

target.one and source.one are packaged sections; source.one's first page is
copied - into target.one from the file beside the profile, given once as
the section's file and once as a host's cobalt answer, and into source.one
itself.

Checked:
  1. a page of another section, that section given as its file: the worker
     says "made" and writes the request; applied and shown, the target lists
     one page more, the last, a page of its own (no subpage) under the name
     its section lists it by, and its article reads as the page's own does -
     the same text, places, authors and picture; only the identities differ,
     and none of the copy's is one of its page's;
  2. the same with the other section given as a host's cobalt answer;
  3. a page of the section itself ("same": no file beside the profile): one
     page more, the page it was copied from unchanged;
  4. "keep": the copy is named by the GUID its page is named by, where its
     page has one - the request's page metadata holds it; "new": it is not;
  5. the title cached for the page list is the name the list gives the page;
  6. a page that is not in its section: the word "gone" and no request;
  7. parameters that are not the service's: a failure, nothing written.
"""
import hashlib
import os
import re
import subprocess
import sys
import tempfile

# python3 -I leaves the script's own directory off the path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import one_pack as P  # noqa: E402

JCID_PAGE_META = 0x00020030
PRID_ENTITY = 0x1C001C30           # NotebookManagementEntityGuid
PRID_TITLE = 0x1C001CF3            # CachedTitleString
# 256 bytes as the service hands them over - here a pattern that does not
# repeat within them, each run's own (the GUIDs are cut from them in turn)
def rnd(seed):
    return hashlib.sha512(b"one_copy_worker_check %d" % seed).hexdigest() * 2 + \
           hashlib.sha512(b"more %d" % seed).hexdigest() * 2
WHEN = "134420688000000000"        # 2026-12-18 12:00 UTC as a FILETIME

fails = 0


def check(cond, what):
    global fails
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        fails += 1


def view(lokworker, path, d):
    """the worker's page of the section: (its page list's lines, its
    articles)"""
    out = os.path.join(d, "view.html")
    if os.path.exists(out):
        os.remove(out)
    subprocess.run([lokworker, "-", os.path.join(d, "profile"), path, out], capture_output=True)
    html = open(out, "rb").read().decode("utf-8", "replace") if os.path.exists(out) else ""
    nav = re.search(r'<nav class="plist">\n(.*?)</nav>', html, re.S)
    return ([l for l in nav.group(1).split("\n") if l] if nav else [],
            re.findall(r'<article class="page".*?</article>', html, re.S))


def keys(article):
    """the identities an article names"""
    return set(re.findall(r'data-[a-z]+="([0-9a-f]{32}\.[0-9]+)"', article))


def bare(article):
    """an article without what names it: its place among the pages and the
    identities of its objects"""
    a = re.sub(r'(data-[a-z]+)="[0-9a-f]{32}\.[0-9]+"', r'\1=""', article)
    return re.sub(r'id="\{\{@\}\}-[0-9]+"', 'id=""', a)


def copy(lokworker, d, answer, params, source=None):
    """the worker run on the cobalt answer of the section the page goes to,
    with the lines params beside the profile and source as the file beside
    it: (its exit status, its word, the request or None)"""
    tin, out = os.path.join(d, "target.one"), os.path.join(d, "copy.onecopy")
    prof = os.path.join(d, "profile")
    for p in (out, prof + ".result", prof + ".from", prof + ".copy"):
        if os.path.exists(p):
            os.remove(p)
    open(tin, "wb").write(answer)
    open(prof + ".copy", "w").write(params)
    if source is not None:
        open(prof + ".from", "wb").write(source)
    r = subprocess.run([lokworker, "-", prof, tin, out], capture_output=True)
    word = open(prof + ".result").read() if os.path.exists(prof + ".result") else None
    return r.returncode, word, (open(out, "rb").read() if os.path.exists(out) else None)


def shown_after(lokworker, d, pkg, req):
    """the section pkg after the host applied req, as the worker shows it:
    (how the host took it, the page list, the articles)"""
    how, new = P.cobalt_apply(pkg, req) if req else ("none", pkg)
    path = os.path.join(d, "after.one")
    open(path, "wb").write(new)
    nav, arts = view(lokworker, path, d)
    return how, nav, arts


def entity(objs):
    out = []
    for o in objs.values():
        props = P.object_props(o) if o.get("jcid") == JCID_PAGE_META else None
        if props and props.get(PRID_ENTITY):
            out.append(props[PRID_ENTITY])
    return out


def main(argv):
    lokworker, target, source = argv[:3]
    tgt, src = open(target, "rb").read(), open(source, "rb").read()
    with tempfile.TemporaryDirectory() as d:
        nav_s, arts_s = view(lokworker, source, d)
        nav_t, arts_t = view(lokworker, target, d)
        key = re.search(r'<article class="page" id="\{\{@\}\}-1" data-g="([0-9a-f]{32}\.[0-9]+)"',
                        arts_s[0] if arts_s else "")
        key = key.group(1) if key else "0" * 32 + ".1"
        name = re.sub(r"<[^>]*>", "", nav_s[0]) if nav_s else None
        check(bool(arts_s) and bool(name), "the source has a first page, named in its list (%r)" % name)
        seeds = iter(range(1, 100))
        RND = rnd(0)
        lines = lambda keep, where, k=key: "onecopy 1\n%s\n%s\n%s\n%s\n%s\n" % (rnd(next(seeds)), WHEN, k, keep,
                                                                                 where)

        for form, given in (("its file", src), ("a host's cobalt answer", P.cobalt_answer(src))):
            rc, word, req = copy(lokworker, d, P.cobalt_answer(tgt), lines("new", "other"), given)
            how, nav, arts = shown_after(lokworker, d, tgt, req)
            last = nav[-1] if nav else ""
            check(rc == 0 and word == "made" and how == "applied",
                  "a page of another section, given as %s: the worker says \"made\", and the host applies the "
                  "request (%r, %r, %s)" % (form, rc, word, how))
            check(len(arts) == len(arts_t) + 1 and arts[:len(arts_t)] == arts_t and len(nav) == len(nav_t) + 1 and
                  nav[:len(nav_t)] == nav_t,
                  "... the target has one page more, and its pages before as they were (%d -> %d)"
                  % (len(arts_t), len(arts)))
            check(re.sub(r"<[^>]*>", "", last) == name and 'class="l' not in last,
                  "... the new page is listed last, a page of its own, under the name its section lists it by (%r)"
                  % last)
            check(bool(arts) and bare(arts[-1]) == bare(arts_s[0]) and not keys(arts[-1]) & keys(arts_s[0])
                  and len(keys(arts[-1])) == len(keys(arts_s[0])) and "<img" in arts[-1],
                  "... and reads as its page does - text, places, authors, the picture - under identities of its "
                  "own (%d, none of them its page's)" % (len(keys(arts[-1])) if arts else 0))
            if req:
                cached = [(P.object_props(o) or {}).get(PRID_TITLE) for o in P.request_objects(req).values()
                          if o.get("jcid") == JCID_PAGE_META]
                check(bool(cached) and all(c == (name + "\0").encode("utf-16-le") for c in cached),
                      "... the title cached for the page list is that name (%d metadata object(s))" % len(cached))

        rc, word, req = copy(lokworker, d, P.cobalt_answer(src), lines("new", "same"))
        how, nav, arts = shown_after(lokworker, d, src, req)
        check(rc == 0 and word == "made" and how == "applied" and len(arts) == len(arts_s) + 1 and
              arts[:len(arts_s)] == arts_s and bare(arts[-1]) == bare(arts_s[0]) and
              not keys(arts[-1]) & keys(arts_s[0]),
              "a page of the section itself: one page more, read as its page, which is unchanged (%r, %r, %s, "
              "%d -> %d)" % (rc, word, how, len(arts_s), len(arts)))

        # a page named by a GUID: the page a request added to the target
        # (one_pkg_new_page writes its metadata) - made here, then moved
        rc, word, req = copy(lokworker, d, P.cobalt_answer(tgt), lines("new", "other"), src)
        _, paged = P.cobalt_apply(tgt, req)
        open(os.path.join(d, "paged.one"), "wb").write(paged)
        nav_p, arts_p = view(lokworker, os.path.join(d, "paged.one"), d)
        k3 = re.search(r'data-g="([0-9a-f]{32}\.[0-9]+)"', arts_p[-1] if arts_p else "")
        k3 = k3.group(1) if k3 else "0" * 32 + ".1"
        had = entity(P.request_objects(req))
        got = {}
        for keep in ("keep", "new"):
            _, w2, r2 = copy(lokworker, d, P.cobalt_answer(tgt), lines(keep, "other", k3), paged)
            got[keep] = (w2, entity(P.request_objects(r2)) if r2 else [])
        check(len(set(had)) == 1 and got["keep"][0] == "made" and set(got["keep"][1]) == set(had),
              "\"keep\": the copy is named by the GUID its page is named by - its metadata and the section's "
              "copy of it hold it")
        check(got["new"][0] == "made" and len(set(got["new"][1])) == 1 and not set(got["new"][1]) & set(had),
              "\"new\": it is named by a GUID of its own")

        rc, word, req = copy(lokworker, d, P.cobalt_answer(tgt), lines("new", "other", "0" * 32 + ".7"), src)
        check(rc == 0 and word == "gone" and req is None,
              "a page that is not in its section: the word \"gone\" and no request (%r, %r)" % (rc, word))
        bad = [copy(lokworker, d, P.cobalt_answer(tgt), p, src) for p in (
            lines("new", "other").replace("onecopy 1", "onecopy 2"), lines("maybe", "other"),
            lines("new", "elsewhere"), lines("new", "other", "none"), "onecopy 1\n%s\n%s\n%s\nnew\n" % (RND, WHEN, key),
            "onecopy 1\nzz\n%s\n%s\nnew\nother\n" % (WHEN, key))]
        check(all(b[0] != 0 and b[2] is None for b in bad),
              "parameters that are not the service's - another form, another word for the GUID or the place, no "
              "identity, a line missing, no random bytes: a failure, nothing written (%r)" % [b[0] for b in bad])
        rc, word, req = copy(lokworker, d, P.cobalt_answer(tgt), lines("new", "other"))
        check(rc != 0 and req is None,
              "\"other\" without the file beside the profile: a failure, nothing written (%r)" % rc)
    print("ALL CHECKS PASSED" if not fails else "%d check(s) FAILED" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
