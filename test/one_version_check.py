#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
"""one_version_check.py - a page's versions, as the server reads them out of
a section (onemodel.c, "A page's version history"; onehtml.c,
one_html_pages and one_html_version; lokworker.c, run_oneversion), checked
on the sample with a history (one_pack.py --sample --history): page one has
two versions, each a page of its own in a context of the page's space - with
the identities of the page itself - listed by the space's history context.

    one_version_check.py lokworker plain.one history.one

Checked:
  1. the section's page lists the versions after their page, hidden: the
     page says how many (data-v), each entry its address - the oldest is
     version 1, as Office Online Server counts -, its time in seconds since
     1970 and who made it, a "<" in a name written as text;
  2. the pages themselves read exactly as those of the sample without a
     history: a version's objects, which have the page's identities, take
     nothing from the page;
  3. each version, asked for as the service asks (the parameters beside the
     profile, the output named .onever): one article with the version's
     address and the class ver, its own title and text, and nothing in it
     that names an object - nothing of it could be changed;
  4. a version the page does not have, and a page the section does not
     have: an empty answer, which the service gives as "gone";
  5. parameters that are not the service's: no answer, and a failure.
"""
import hashlib
import os
import re
import subprocess
import sys
import tempfile

# the contexts of the sample's two versions (one_pack.py, Sample: the older
# first), as the view names them in the versions' entries
CTX = [hashlib.md5(t).hexdigest() + ".1" for t in (b"version one", b"version two")]

fails = 0


def check(cond, what):
    global fails
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        fails += 1


def view(lokworker, path, d):
    """the worker's page of the section: (its page list, its articles)"""
    out = os.path.join(d, "view.html")
    subprocess.run([lokworker, "-", os.path.join(d, "profile"), path, out], capture_output=True)
    html = open(out, "rb").read().decode("utf-8", "replace") if os.path.exists(out) else ""
    nav = re.search(r'<nav class="plist">\n(.*?)</nav>', html, re.S)
    return (nav.group(1) if nav else ""), re.findall(r'<article class="page".*?</article>', html, re.S)


def version(lokworker, path, d, params):
    """what the worker answers for the parameters params (the lines of
    "<profile>.version"): (its exit status, its output or None)"""
    out = os.path.join(d, "version.onever")
    if os.path.exists(out):
        os.remove(out)
    with open(os.path.join(d, "profile.version"), "w") as f:
        f.write(params)
    r = subprocess.run([lokworker, "-", os.path.join(d, "profile"), path, out], capture_output=True)
    return r.returncode, (open(out, "rb").read().decode("utf-8", "replace") if os.path.exists(out) else None)


def main(argv):
    lokworker, plain, hist = argv[:3]
    with tempfile.TemporaryDirectory() as d:
        nav0, arts0 = view(lokworker, plain, d)
        nav, arts = view(lokworker, hist, d)
        check(nav.split("\n")[:4] == [
            '<a href="#{{@}}-1" data-v="2">Read from SharePoint</a>',
            '<a class="pv" hidden href="#{{@}}-1v2" data-t="1463479187" data-c="%s">Ada &lt;Example&gt;</a>' % CTX[1],
            '<a class="pv" hidden href="#{{@}}-1v1" data-t="1463055390" data-c="%s">Ben Example</a>' % CTX[0],
            '<a class="l2" href="#{{@}}-2">Second page</a>'],
              "the page list: page one says it has two versions, and each follows it, hidden - the newer first, "
              "the oldest version 1, with its time and who made it (%r)" % nav.split("\n")[:4])
        check('data-v' not in nav0 and 'class="pv"' not in nav0,
              "the sample without a history lists no version")
        check(len(arts) == 2 and arts == arts0,
              "the pages read exactly as those of the sample without a history (%d pages)" % len(arts))
        key = re.search(r'<article class="page" id="\{\{@\}\}-1" data-g="([0-9a-f]{32}\.[0-9]+)"', arts[0] if arts else "")
        key = key.group(1) if key else "0" * 32 + ".1"
        want = {2: ("Read from SharePoint", "Text of the newer version."), 1: ("First title", "Text of the oldest version.")}
        for n in (2, 1):
            rc, v = version(lokworker, hist, d, "oneversion 1\n%s\n1\n%d\n" % (key, n))
            v = v or ""
            check(rc == 0 and v.startswith('<article class="page ver" id="{{@}}-1v%d">' % n) and
                  v.count("<article") == 1 and v.rstrip().endswith("</article>") and
                  re.findall(r"<h3[^>]*>([^<]*)</h3>", v) == [want[n][0]] and
                  re.findall(r"<p [^>]*>([^<]*)</p>", v) == [want[n][1]],
                  "version %d: one article with its address and the class ver, its own title and text (%r)"
                  % (n, re.findall(r"<h3[^>]*>([^<]*)</h3>|<p [^>]*>([^<]*)</p>", v)))
            check(re.search(r' data-(?:g|o|k|c|p|b|t|r|x|d)="', v) is None,
                  "... and nothing in it names an object: no identity the editing page could send back")
        gone = [version(lokworker, hist, d, "oneversion 1\n%s\n1\n3\n" % key),
                version(lokworker, hist, d, "oneversion 1\n%s.7\n1\n1\n" % ("0" * 32)),
                version(lokworker, plain, d, "oneversion 1\n%s\n1\n1\n" % key)]
        check(all(g == (0, "") for g in gone),
              "a version the page does not have, a page the section does not have, a section without a history: "
              "an empty answer (%r)" % [(g[0], None if g[1] is None else len(g[1])) for g in gone])
        bad = [version(lokworker, hist, d, p) for p in ("oneversion 2\n%s\n1\n1\n" % key, "oneversion 1\n%s\n0\n1\n" % key,
                                                        "oneversion 1\n%s\n1\n0\n" % key, "oneversion 1\nnone\n1\n1\n",
                                                        "oneversion 1\n%s\n1\n" % key)]
        check(all(b[0] != 0 and b[1] is None for b in bad),
              "parameters that are not the service's - another form, a place or a version of 0, no identity, a "
              "line missing: a failure, nothing written (%r)" % [b[0] for b in bad])
    print("ALL CHECKS PASSED" if not fails else "%d check(s) FAILED" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
