#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License as published by the Free Software Foundation; either
# version 2.1 of the License, or (at your option) any later version.
#
# This library is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with this library; if not, see
# <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# Checks that every build gets version numbers of its own, as far as that
# is possible without Windows.
#
# tools/Set-BuildVersion.ps1 writes a build's version numbers into
# version.h and the setup project on the build machine. PowerShell does not
# exist where this test suite runs, and a stamping step that quietly stops
# matching brings back what it was written against: builds that cannot
# replace an installed one. So this check
#
#   1. reads the table of edits ($Edits: File / Pattern / Template) out of
#      the script itself and refuses patterns that use anything .NET and
#      Python could read differently,
#   2. applies the table with Python's regular expressions to copies of the
#      two files, with LF and with CRLF line endings, demanding one match
#      per pattern as the script does,
#   3. compares each stamped file with its original line by line: the three
#      intended lines changed, nothing else - line endings and byte order
#      mark included,
#   4. compiles a program against the stamped version.h, once as C sees the
#      file and once as the resource compiler does (RC_INVOKED), and
#      compares what it prints with the stamped values,
#   5. checks what an upgrade relies on in the repository itself: developer
#      values in both files, the UpgradeCode, and the settings of the setup
#      project an upgrade depends on (previous versions are removed, the
#      uninstall action does not run then, the dialog has no defaults).
#
# Stamping in the pipeline was not enough: whoever builds a source archive
# in Visual Studio has no pipeline, built the developer values every time,
# and a server kept the first build while each later package was reported
# as installed. Two more things are therefore checked:
#
#  5a. the guard. The setup project calls tools/Test-BuildStamp.ps1 before
#      it builds, and the three patterns of that script, applied here to
#      the two files as they are and as stamped, tell a tree with developer
#      values from a stamped one and from one whose two files disagree.
#  5b. the archive. tools/mkarchive.py is run on the last commit: the
#      archive holds the files of the commit, differs from "git archive" in
#      the six stamped lines and nothing else, carries the build number the
#      rule gives (below the pipeline's first), codes of its own, and is
#      the same archive when made a second time. (Skipped outside a Git
#      checkout - in an unpacked archive, which also carries stamped values
#      where a checkout must not.)
#
# What it cannot show is that the scripts are valid PowerShell: the first
# pipeline run does that. Two coarse checks stand in as far as they can,
# for all scripts in tools/:
#
#   6. brackets and quotes balance,
#   7. every variable that is read is assigned somewhere. PowerShell reads
#      a misspelt variable as empty without a word, which in a script that
#      nobody has run is the likeliest mistake and the hardest to see.
#
#   8. the same two checks for the inline scripts of azure-pipelines.yml,
#      and that the pipeline uses only variables somebody defines and no
#      task or demand that depends on which Visual Studio versions the
#      server knows.
#
#   9. code signing: that the three places which must call
#      tools/Sign-WopiFiles.ps1 do - the C projects after their build, the
#      setup project after its own, the pipeline before it publishes - and
#      that the script asks for what a signature is worth nothing without:
#      a certificate named by its whole hash, SHA-256, a timestamp. None
#      of it can be run here; what can be lost by an edit is that one of
#      the calls disappears, and then a build is unsigned without anybody
#      being told. (Visual Studio rewrites the setup project whenever a
#      property of it is changed in the IDE.)
#
#   python3 -I check_stamp.py      (run from the test directory)

import io, os, re, subprocess, sys, tarfile, tempfile, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SCRIPT = os.path.join(ROOT, "tools", "Set-BuildVersion.ps1")
GUARD = os.path.join(ROOT, "tools", "Test-BuildStamp.ps1")
MKARCHIVE = os.path.join(ROOT, "tools", "mkarchive.py")

checks = fails = 0

def check(cond, msg):
    global checks, fails
    checks += 1
    if cond:
        print("  ok   " + msg)
    else:
        fails += 1
        print("  FAIL " + msg)
    return cond

def read(path):
    """-> (has a byte order mark, text with its line endings as they are)"""
    with open(path, "rb") as f:
        b = f.read()
    bom = b.startswith(b"\xef\xbb\xbf")
    return bom, b[3 if bom else 0:].decode("utf-8")

# ---------------------------------------------------------------- the table

def edits_of(script):
    """The entries of $Edits, as (file, pattern, template)."""
    m = re.search(r"^\$Edits = @\(\n(.*?)^\)\n", script, re.S | re.M)
    if not check(m is not None, "the script has its table of edits ($Edits = @( ... ))"):
        return []
    block = m.group(1)
    entries = re.findall(r"File\s*=\s*'([^']*)'\s*Pattern\s*=\s*'([^']*)'\s*Template\s*=\s*'([^']*)'", block)
    # an entry written in another form would be an edit this check never sees
    check(len(entries) == block.count("@{") == len(re.findall(r"\bPattern\s*=", block)) and len(entries) > 0,
          "every entry of the table has the form File / Pattern / Template (%d entries)" % len(entries))
    return entries

def portable(pattern):
    """True if the pattern uses only what .NET and Python read alike."""
    if not pattern.startswith("(?m)^"):
        return False
    body = pattern[len("(?m)"):]
    # $ is where the two differ (before \n only, or also at \r\n ...);
    # classes like \d and \s differ in what they count as a digit or blank
    if "$" in body or "(?" in body:
        return False
    for esc in re.findall(r"\\(.)", body):
        if esc not in "trn{}.":
            return False
    return True

def stamp(text, edits, name, values):
    """What the script does to one file. -> (new text, list of match counts)"""
    counts = []
    for f, pattern, template in edits:
        if f.replace("\\", "/") != name:
            continue
        for k, v in values.items():
            template = template.replace(k, v)
        # the .NET group reference ${1} is \g<1> in Python
        template = re.sub(r"\$\{([0-9]+)\}", r"\\g<\1>", template)
        assert "$" not in template, template
        counts.append(len(re.findall(pattern, text)))
        text = re.sub(pattern, template, text)
    return text, counts

def changed_lines(a, b):
    """Lines that differ between two texts with the same number of lines;
    None if the number differs. Line ends (\\r) are part of the lines."""
    la, lb = a.split("\n"), b.split("\n")
    if len(la) != len(lb):
        return None
    return [(x, y) for x, y in zip(la, lb) if x != y]

# ------------------------------------------- the guard of the setup project

def guard_patterns(text):
    """The patterns of Test-BuildStamp.ps1, by the variable each result is
    assigned to: $foundVersion = [regex]::Match($header, '...')"""
    return dict(re.findall(r"(?m)^\s*\$(found[A-Za-z]+) = \[regex\]::Match\(\$[a-z]+, '([^']*)'\)$", text))

def guard_state(patterns, header, vdproj):
    """What the script decides about a tree, worked out with its own
    patterns: 'stamped', 'developer' or 'mismatch' - None if a pattern does
    not find its line exactly once (the script then lets the build go on
    with a warning, which is not what a working check does)."""
    found = {}
    for name, text in (("foundVersion", header), ("foundCommit", header), ("foundPackaged", vdproj)):
        hits = re.findall(patterns.get(name, "(?!)"), text)
        if len(hits) != 1:
            return None
        found[name] = hits[0]
    if not isinstance(found["foundVersion"], tuple) or len(found["foundVersion"]) != 2:
        return None
    version, build = found["foundVersion"]
    if found["foundPackaged"] != version:
        return "mismatch"
    return "developer" if int(build) == 0 else "stamped"

# ------------------------------------------------------ the source archive

def archive_checks(patterns, first_of_pipeline):
    """tools/mkarchive.py, run on the last commit and compared with what
    "git archive" delivers for it."""
    def git(*args, binary=False):
        p = subprocess.run(["git", "-C", ROOT] + list(args), capture_output=True)
        if p.returncode != 0:
            raise RuntimeError("git %s: %s" % (" ".join(args), p.stderr.decode("utf-8", "replace").strip()))
        return p.stdout if binary else p.stdout.decode("utf-8").strip()
    def make(tmp, name, rev):
        out = os.path.join(tmp, name)
        p = subprocess.run([sys.executable, "-I", MKARCHIVE, "--rev", rev, "--out", out],
                           capture_output=True, text=True)
        if p.returncode != 0:
            return None, (p.stderr or p.stdout).strip()[:300]
        with open(out, "rb") as f:
            return f.read(), p.stdout
    try:
        head = git("rev-parse", "HEAD")
        count = int(git("rev-list", "--count", "HEAD"))
        tar = git("archive", "--format=tar", "HEAD", binary=True)
    except (OSError, RuntimeError, ValueError) as e:
        check(False, "the last commit can be read with git (%s)" % e)
        return
    plain = {}
    with tarfile.open(fileobj=io.BytesIO(tar)) as tf:
        for member in tf:
            if member.isfile():
                plain[member.name] = tf.extractfile(member).read()
    with tempfile.TemporaryDirectory() as tmp:
        first, said = make(tmp, "a.zip", "HEAD")
        if not check(first is not None, "mkarchive.py makes an archive of the last commit%s" %
                     ("" if first is not None else " - " + said)):
            return
        second, _ = make(tmp, "b.zip", "HEAD")
        check(first == second, "the same commit gives the same archive, byte for byte")
        z = zipfile.ZipFile(io.BytesIO(first))
        packed = dict((n, z.read(n)) for n in z.namelist())
        check(sorted(packed) == sorted("wopisrv/" + n for n in plain) and z.comment == head.encode("ascii"),
              "the archive holds the %d files of the commit under wopisrv/, and names the commit" % len(plain))
        special = ["installer/WopiServerSetup.vdproj", "src/common/version.h"]
        other = [n for n in plain if n not in special and packed.get("wopisrv/" + n) != plain[n]]
        check(other == [], "every other file is byte for byte what \"git archive\" delivers %s" % other[:3])
        texts = {}
        for n in special:
            a, b = plain[n], packed.get("wopisrv/" + n, b"")
            texts[n] = b[3:].decode("utf-8") if b.startswith(b"\xef\xbb\xbf") else b.decode("utf-8")
            d = changed_lines(a.decode("utf-8"), b.decode("utf-8"))
            check(d is not None and len(d) == 3 and a[:3] == b[:3] and a.count(b"\r") == b.count(b"\r"),
                  "%s: three lines differ from the commit, byte order mark and line endings do not" % n)
        def one(pattern, text):
            found = re.findall(pattern, text)
            return found[0] if len(found) == 1 else None
        h, v = texts["src/common/version.h"], texts["installer/WopiServerSetup.vdproj"]
        version = one(r'(?m)^#define[ \t]+WOPI_VERSION_STR[ \t]+"([^"]*)"', h) or ""
        build = int(version.split(".")[2]) if version.count(".") == 2 and version.split(".")[2].isdigit() else -1
        check(build == 10 * count and 0 < build < first_of_pipeline and
              one(r'(?m)^#define[ \t]+WOPI_BUILD_COMMIT[ \t]+"([^"]*)"', h) == head[:12] and
              one(r'(?m)^#define[ \t]+WOPI_VERSION_RC[ \t]+([0-9,]+)', h) == version.replace(".", ",") + ",0",
              "the archive is build %d: ten times the %d commits, below the pipeline's first (%d), "
              "and names its commit" % (build, count, first_of_pipeline))
        guid = r"\{[0-9A-F]{8}-[0-9A-F]{4}-5[0-9A-F]{3}-[89AB][0-9A-F]{3}-[0-9A-F]{12}\}"
        codes = [one(r'"%s" = "8:(%s)"' % (k, guid), v) for k in ("ProductCode", "PackageCode")]
        _, repo = read(os.path.join(ROOT, "installer", "WopiServerSetup.vdproj"))
        check(None not in codes and codes[0] != codes[1] and all(c not in repo for c in codes) and
              one(r'"ProductVersion" = "8:([^"]*)"', v) == version and
              one(r'"UpgradeCode" = "8:([^"]*)"', v) == one(r'"UpgradeCode" = "8:([^"]*)"', repo),
              "its setup project has the same version, a ProductCode and a PackageCode of its own, and "
              "the UpgradeCode of all packages")
        check(guard_state(patterns, h, v) == "stamped",
              "the setup project's guard takes the archive for what it is: a stamped tree")
        # a later commit is a higher number: the commit before the last
        earlier, said = make(tmp, "c.zip", "HEAD~1")
        if earlier is not None:
            ez = zipfile.ZipFile(io.BytesIO(earlier))
            eh = ez.read("wopisrv/src/common/version.h").decode("utf-8")
            ev = one(r'(?m)^#define[ \t]+WOPI_VERSION_STR[ \t]+"([^"]*)"', eh) or "0.0.0"
            check(int(ev.split(".")[2]) == build - 10 and earlier != first,
                  "the commit before it gives a lower build number (%s) and other codes" % ev)

# ----------------------------------------------- PowerShell, read as text

def ps_strip(text):
    """PowerShell source with comments and the contents of single-quoted
    strings blanked out (lengths and line numbers stay), or an error text.
    Double-quoted strings stay: PowerShell expands the variables in them."""
    out, i, n = list(text), 0, len(text)
    def blank(a, b):
        for k in range(a, b):
            if out[k] != "\n":
                out[k] = " "
    while i < n:
        c = text[i]
        if text.startswith("<#", i):
            j = text.find("#>", i)
            if j < 0:
                return None, "unterminated <# comment"
            blank(i, j + 2)
            i = j + 2
        elif c == "#":
            j = text.find("\n", i)
            j = n if j < 0 else j
            blank(i, j)
            i = j
        elif c == "'":
            j = i + 1
            while True:
                k = text.find("'", j)
                if k < 0 or "\n" in text[i:k]:
                    return None, "line %d: a single-quoted string does not end on its line" % (text.count("\n", 0, i) + 1)
                if text[k + 1:k + 2] == "'":        # '' is a quote inside the string
                    j = k + 2
                    continue
                break
            blank(i + 1, k)
            i = k + 1
        elif c == '"':
            j = i + 1
            while j < n and text[j] != '"':
                if text[j] == "`":
                    j += 1
                if j < n and text[j] == "\n":
                    return None, "line %d: a double-quoted string does not end on its line" % (text.count("\n", 0, i) + 1)
                j += 1
            if j >= n:
                return None, "unterminated double-quoted string"
            i = j + 1
        else:
            i += 1
    return "".join(out), None

def ps_brackets(code):
    """None if (), [] and {} nest properly outside strings, else why not."""
    # what is inside double quotes is text, not structure
    code = re.sub(r'"(?:`.|[^"`])*"', lambda m: '"' + " " * (len(m.group(0)) - 2) + '"', code)
    stack, line = [], 1
    for c in code:
        if c == "\n":
            line += 1
        elif c in "([{":
            stack.append((c, line))
        elif c in ")]}":
            if not stack or stack[-1][0] != "([{"[")]}".index(c)]:
                return "line %d: unexpected %s" % (line, c)
            stack.pop()
    return "line %d: %s is never closed" % (stack[-1][1], stack[-1][0]) if stack else None

PS_AUTOMATIC = {"null", "true", "false", "_", "psscriptroot", "lastexitcode", "matches", "args", "error"}

def ps_unassigned(code):
    """Variables that are read but assigned nowhere in the script (names are
    compared without case, as PowerShell does; scopes are not told apart)."""
    # not after a backtick: `$ in a double-quoted string is a dollar sign
    name = r"(?<!`)\$(?:\{([A-Za-z_][A-Za-z0-9_]*)\}|([A-Za-z_][A-Za-z0-9_]*)(?![A-Za-z0-9_]*:))"
    assigned = set(PS_AUTOMATIC)
    def names_in(fragment):
        return [(a or b).lower() for a, b in re.findall(name, fragment)]
    # parameter lists: param( ... ) and function Name( ... )
    for m in re.finditer(r"(?:\bparam|\bfunction\s+[A-Za-z-]+)\s*\(", code):
        depth, j = 1, m.end()
        while j < len(code) and depth:
            depth += {"(": 1, ")": -1}.get(code[j], 0)
            j += 1
        assigned.update(names_in(code[m.end():j]))
    for a, b in re.findall(name + r"\s*(?:\+\+|--|[-+]?=(?!=))", code):
        assigned.add((a or b).lower())
    for a, b in re.findall(r"\bforeach\s*\(\s*" + name + r"\s+in\b", code):
        assigned.add((a or b).lower())
    return sorted(set(names_in(code)) - assigned)

# ------------------------------------------------------------------- checks

def main():
    with open(SCRIPT, "rb") as f:
        raw = f.read()
    # the script itself: plain ASCII behind the byte order mark, so that
    # Windows PowerShell 5.1 and PowerShell 7 read the same text
    check(raw.startswith(b"\xef\xbb\xbf") and all(c < 128 for c in raw[3:]),
          "Set-BuildVersion.ps1 is ASCII with a byte order mark")
    script = raw[3:].decode("ascii", "replace").replace("\r\n", "\n")
    edits = edits_of(script)
    check(all(portable(p) for _, p, _ in edits),
          "the patterns use only syntax that .NET and Python read alike")
    files = sorted(set(f.replace("\\", "/") for f, _, _ in edits))
    check(files == ["installer/WopiServerSetup.vdproj", "src/common/version.h"],
          "the table edits version.h and the setup project, nothing else")

    hbom, header = read(os.path.join(ROOT, "src", "common", "version.h"))
    vbom, vdproj = read(os.path.join(ROOT, "installer", "WopiServerSetup.vdproj"))

    # the script reads major.minor from version.h with a pattern of its own
    m = re.search(r"\[regex\]::Match\(.*?'([^']*)'\)", script, re.S)
    mm = re.search(m.group(1), header) if m else None
    if not check(mm is not None, "the script's pattern for major.minor matches version.h"):
        return
    major, minor = mm.group(1), mm.group(2)
    # without -Build the script counts on from the number the tree carries:
    # the third group of the same pattern
    check(mm.lastindex == 3 and "if ($Build -eq 0) { $Build = [int]$found.Groups[3].Value + 1 }" in script and
          "param([int]$Build = 0," in script,
          "without -Build the script takes the next number after the one in version.h (%s)" % mm.group(mm.lastindex))

    # the guard of the setup project: its patterns, for the loop below
    with open(GUARD, "rb") as f:
        graw = f.read()
    check(graw.startswith(b"\xef\xbb\xbf") and all(c < 128 for c in graw[3:]),
          "Test-BuildStamp.ps1 is ASCII with a byte order mark")
    guard = graw[3:].decode("ascii", "replace").replace("\r\n", "\n")
    patterns = guard_patterns(guard)
    check(sorted(patterns) == ["foundCommit", "foundPackaged", "foundVersion"] and
          all(portable(q) for q in patterns.values()),
          "Test-BuildStamp.ps1 reads version, commit and package version with patterns .NET and Python read alike")
    # a checkout has the developer values; an unpacked source archive is
    # stamped already (and is then stamped a second time below, which the
    # script must be able to do as well)
    as_found = "developer" if mm.group(3) == "0" else "stamped"
    build, commit = "4321", "0123456789ab"
    version = "%s.%s.%s" % (major, minor, build)
    values = {"{version}": version, "{rc}": "%s,%s,%s,0" % (major, minor, build), "{commit}": commit,
              "{productcode}": "{11111111-2222-3333-4444-555555555555}",
              "{packagecode}": "{AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE}"}
    check(all(k in "".join(t for _, _, t in edits) for k in values),
          "every value the script computes is used by an entry")

    want_h = sorted(['#define WOPI_VERSION_STR  "%s"' % version,
                     "#define WOPI_VERSION_RC   %s,%s,%s,0" % (major, minor, build),
                     '#define WOPI_BUILD_COMMIT "%s"' % commit])
    want_v = sorted(['"ProductCode" = "8:{11111111-2222-3333-4444-555555555555}"',
                     '"PackageCode" = "8:{AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE}"',
                     '"ProductVersion" = "8:%s"' % version])
    stamped_header = None
    # a checkout has LF or CRLF depending on the machine; the script must
    # cope with both and leave them as they are
    for eol in ("\n", "\r\n"):
        label = "CRLF" if eol == "\r\n" else "LF"
        h = header.replace("\r\n", "\n").replace("\n", eol)
        v = vdproj.replace("\r\n", "\n").replace("\n", eol)
        h2, hc = stamp(h, edits, "src/common/version.h", values)
        v2, vc = stamp(v, edits, "installer/WopiServerSetup.vdproj", values)
        check(hc == [1, 1, 1] and vc == [1, 1, 1],
              "%s: every pattern matches exactly once (version.h %s, setup project %s)" % (label, hc, vc))
        dh, dv = changed_lines(h, h2), changed_lines(v, v2)
        check(dh is not None and sorted(y.strip() for _, y in dh) == want_h,
              "%s: version.h - the three lines changed, nothing else" % label)
        check(dv is not None and sorted(y.strip() for _, y in dv) == want_v,
              "%s: setup project - version, ProductCode, PackageCode changed, nothing else" % label)
        check(h2.count("\r") == h.count("\r") and v2.count("\r") == v.count("\r"),
              "%s: the line endings are untouched" % label)
        # the tree as it is, stamped, and with only one of the two files
        # stamped - which is what a stamp by hand in one file would leave
        states = [guard_state(patterns, h, v), guard_state(patterns, h2, v2),
                  guard_state(patterns, h2, v), guard_state(patterns, h, v2)]
        check(states == [as_found, "stamped", "mismatch", "mismatch"],
              "%s: the guard tells the tree as it is (%s) from a stamped one and from one whose files disagree %s"
              % (label, as_found, states))
        if eol == "\n":
            stamped_header = h2

    # --- the stamped header, compiled
    cc = os.environ.get("CC", "cc")
    with tempfile.TemporaryDirectory() as tmp:
        with open(os.path.join(tmp, "version.h"), "w", newline="") as f:
            f.write(stamped_header)
        with open(os.path.join(tmp, "c.c"), "w") as f:
            f.write('#include <stdio.h>\n#include <wchar.h>\n#include "version.h"\n'
                    "int main(void)\n{\n    static const int rc[] = { WOPI_VERSION_RC };\n"
                    '    printf("%s|%d.%d.%d.%d|%s|%s|%ls\\n", WOPI_VERSION_STR, rc[0], rc[1], rc[2], rc[3],\n'
                    "           WOPI_BUILD_COMMIT, WOPI_VERSION_FULL, WOPI_USER_AGENT);\n    return 0;\n}\n")
        # what a resource script uses - and the C-only part must be gone
        with open(os.path.join(tmp, "rc.c"), "w") as f:
            f.write('#include <stdio.h>\n#include "version.h"\n'
                    "#if defined(WOPI_USER_AGENT) || defined(WOPI_VERSION_FULL) || defined(WOPI_WIDE)\n"
                    "#error the C-only part of version.h is visible to the resource compiler\n#endif\n"
                    "int main(void)\n{\n    static const int rc[] = { WOPI_VERSION_RC };\n"
                    '    printf("%s|%d.%d.%d.%d|%s\\n", WOPI_VERSION_STR, rc[0], rc[1], rc[2], rc[3],\n'
                    "           WOPI_PRODUCT_NAME);\n    return 0;\n}\n")
        out = {}
        for name, flags in (("c", []), ("rc", ["-DRC_INVOKED"])):
            exe = os.path.join(tmp, name)
            p = subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", tmp] + flags +
                               ["-o", exe, os.path.join(tmp, name + ".c")], capture_output=True, text=True)
            out[name] = (subprocess.run([exe], capture_output=True, text=True).stdout.strip()
                         if p.returncode == 0 else "does not compile: " + p.stderr.strip()[:300])
        dotted = "%s.%s.%s.0" % (major, minor, build)
        check(out["c"] == "%s|%s|%s|%s (%s)|OpenOfficeOnlineServer/%s" % (version, dotted, commit, version, commit,
                                                                           version),
              "the stamped version.h compiles and carries the stamped values (%s)" % out["c"])
        check(out["rc"] == "%s|%s|Open Office Online Server" % (version, dotted),
              "with RC_INVOKED it offers the resource scripts their three names only (%s)" % out["rc"])

    # --- what an upgrade relies on in the repository
    def one(pattern, text):
        found = re.findall(pattern, text)
        return found[0] if len(found) == 1 else None
    own = one(r'(?m)^#define[ \t]+WOPI_VERSION_STR[ \t]+"([^"]*)"', header)
    in_git = os.path.exists(os.path.join(ROOT, ".git"))
    if in_git or as_found == "developer":
        check(one(r'(?m)^#define[ \t]+WOPI_BUILD_COMMIT[ \t]+"([^"]*)"', header) == "dev" and
              own is not None and own.endswith(".0"),
              "the repository carries developer values: commit \"dev\", build 0 (a stamped tree is not committed, "
              "and every build that is installed is newer than a developer build)")
    else:
        # an unpacked source archive: stamped is what it is meant to be
        check(one(r'(?m)^#define[ \t]+WOPI_BUILD_COMMIT[ \t]+"([^"]*)"', header) != "dev",
              "this tree is a source archive with numbers of its own (%s)" % own)
    check(one(r'"ProductVersion" = "8:([^"]*)"', vdproj) == own,
          "version.h and the setup project name the same version (%s)" % own)
    check(hbom is False and vbom is True,
          "version.h has no byte order mark, the setup project has one (as Visual Studio writes it)")
    # The UpgradeCode is what makes a new package find the installed product.
    # A different value cuts every installed server off: the new version
    # would install beside the old one instead of replacing it.
    check(one(r'"UpgradeCode" = "8:([^"]*)"', vdproj) == "{39EFAFD7-EDA4-4786-84B5-F1ECCEBF4AEC}",
          "the UpgradeCode is the one all released packages carry")
    check(one(r'"RemovePreviousVersions" = "11:([A-Z]*)"', vdproj) == "TRUE" and
          one(r'"DetectNewerInstalledVersion" = "11:([A-Z]*)"', vdproj) == "TRUE",
          "the setup project removes previous versions and refuses to install over a newer one")
    # During an upgrade Windows Installer removes the old product after the
    # new one is in place. If the old product's uninstall action ran then,
    # "wopisvc uninstall" would take away the service, the URL reservations
    # and the proof keys the new version has just set up or taken over.
    actions = re.findall(r'"Condition" = "8:([^"]*)"[^{}]*?"InstallAction" = "3:([0-9])"[^{}]*?'
                         r'"Arguments" = "8:([^"]*)"', vdproj)
    by_phase = dict((phase, (cond, args)) for cond, phase, args in actions)
    check(len(actions) == 4 and by_phase.get("4") == ("NOT UPGRADINGPRODUCTCODE", "uninstall"),
          "the uninstall action does not run when the product is removed by an upgrade")
    inst = by_phase.get("1", ("", ""))[1]
    check(inst.startswith("install ") and by_phase.get("2", ("", ""))[1] == "start",
          "the install and commit actions run \"wopisvc install\" and \"wopisvc start\"")
    # An empty field means "keep the setting". A default in the dialog would
    # be passed on every upgrade and overwrite what the administrator set:
    # the port field once defaulted to 443.
    defaults = re.findall(r'"Name" = "8:Edit[1-4]Value"[^{}]*?"Value" = "8:([^"]*)"', vdproj)
    check(defaults == [""] * 8,
          "no field of the two configuration dialogs has a default that an upgrade would write back %s" % defaults)
    # The guard is worth what its call is worth: Visual Studio rewrites the
    # setup project whenever a property is changed in the IDE. (In the
    # project file a quote is written \" and a backslash \\.)
    before = one(r'"PreBuildEvent" = "8:((?:[^"\\]|\\.)*)"', vdproj) or ""
    before = before.replace('\\"', '"').replace("\\\\", "\\")
    check(before == 'powershell -NoProfile -ExecutionPolicy Bypass -File "$(ProjectDir)..\\tools\\Test-BuildStamp.ps1"',
          "the setup project runs Test-BuildStamp.ps1 before it builds (PreBuildEvent)")
    check("exit 1" in guard and "$env:WOPI_DEV_PACKAGE -eq '1'" in guard and
          guard.index("if ($state -eq 'stamped')") < guard.index("$env:WOPI_DEV_PACKAGE") and
          guard.rstrip().endswith("exit 1"),
          "Test-BuildStamp.ps1 ends with an error for a developer tree, unless WOPI_DEV_PACKAGE says otherwise")

    # --- the scripts as text
    tools = os.path.join(ROOT, "tools")
    for name in sorted(f for f in os.listdir(tools) if f.endswith(".ps1")):
        with open(os.path.join(tools, name), "rb") as f:
            text = f.read().decode("utf-8-sig").replace("\r\n", "\n")
        code, why = ps_strip(text)
        why = why or ps_brackets(code)
        check(why is None, "%s: quotes and brackets balance%s" % (name, "" if why is None else " - " + why))
        missing = ps_unassigned(code) if code else ["?"]
        check(missing == [], "%s: every variable read is assigned somewhere%s" %
              (name, "" if not missing else " - not: " + ", ".join("$" + v for v in missing)))

    # --- the pipeline definition: its inline scripts, read the same way
    with open(os.path.join(ROOT, "azure-pipelines.yml"), "rb") as f:
        yml = f.read().decode("ascii").replace("\r\n", "\n")
    # the lines below "- powershell: |" that are indented deeper than it
    blocks, lines, k = [], yml.split("\n"), 0
    while k < len(lines):
        m = re.match(r"( *)- powershell: \|$", lines[k])
        k += 1
        if not m:
            continue
        body = []
        while k < len(lines) and (not lines[k].strip() or len(lines[k]) - len(lines[k].lstrip()) > len(m.group(1))):
            body.append(lines[k])
            k += 1
        blocks.append("\n".join(body))
    # $(Name) is replaced by the pipeline before PowerShell sees the script
    macro = r"\$\(([A-Za-z][A-Za-z0-9_.]*)\)"
    bad = []
    for n, b in enumerate(blocks):
        code, why = ps_strip(re.sub(macro, "X", b))
        why = why or ps_brackets(code)
        missing = ps_unassigned(code) if code else []
        if why or missing:
            bad.append("script %d: %s" % (n + 1, why or "not assigned: " + ", ".join("$" + v for v in missing)))
    check(len(blocks) == 7 and not bad,
          "azure-pipelines.yml: the %d inline scripts balance and assign what they read %s" % (len(blocks), bad))
    # every $(Name) is a variable of the file, one the server defines, or one
    # a step sets - a name nobody defines is left in the script as it is,
    # and PowerShell then takes "$(...)" for an expression of its own
    declared = set(re.findall(r"(?m)^  ([A-Za-z]+):", yml.split("\njobs:")[0].split("\nvariables:")[1]))
    set_by_steps = set(re.findall(r"##vso\[task\.setvariable variable=([A-Za-z]+)\]", yml + script))
    unknown = sorted(v for v in set(re.findall(macro, yml))
                     if v not in declared and v not in set_by_steps and not v.startswith("Build."))
    check(unknown == [] and {"WopiVersion", "WopiProductCode"} <= set_by_steps,
          "azure-pipelines.yml: every $(variable) is declared, predefined or set by a step %s" % unknown)
    # The build must not depend on what the server's tasks and the agent
    # know of Visual Studio: an on-premises server knows the versions that
    # existed when it was last patched (see the head of the file).
    steps = yml.split("\n    steps:")[1]
    check(re.findall(r"(?m)^ *- task: *(\S+)", steps) == ["PublishBuildArtifacts@1"] and
          re.findall(r"(?m)^ *- (Agent\.OS -equals Windows_NT|\S.*)$", yml.split("demands:")[1].split("\n    #")[0]) ==
          ["Agent.OS -equals Windows_NT"],
          "azure-pipelines.yml: no build task and no demand that depends on the Visual Studio versions the "
          "server knows")

    # --- the numbers of the pipeline and those of the archives do not meet
    with open(MKARCHIVE) as f:
        mk = f.read()
    first = one(r"(?m)^PIPELINE_FIRST = ([0-9]+)\b", mk)
    start = one(r"(?m)^  buildCounter: \$\[counter\('[A-Za-z0-9-]+', ([0-9]+)\)\]$", yml)
    check(first is not None and first == start and 1000 <= int(first) <= 60000,
          "the pipeline counts from %s, and mkarchive.py keeps the archives below that (%s)" % (start, first))
    if in_git:
        archive_checks(patterns, int(first or 0))
    else:
        print("  note not a Git checkout: the checks of tools/mkarchive.py are left out")

    # --- code signing: who calls the script, and what the script asks for
    with open(os.path.join(tools, "Sign-WopiFiles.ps1"), "rb") as f:
        sign = f.read().decode("utf-8-sig").replace("\r\n", "\n")
    call = r'powershell -NoProfile -ExecutionPolicy Bypass -File "%stools\\Sign-WopiFiles\.ps1" -Configuration "\$\(Configuration\)" -Path "%s"'
    _, props = read(os.path.join(ROOT, "projects", "common.props"))
    target = re.search(r'<Target Name="WopiSign" AfterTargets="PostBuildEvent"\s+Condition="([^"]*)">\s*<Exec Command="([^"]*)" />\s*</Target>', props)
    command = target.group(2).replace("&quot;", '"') if target else ""
    check(target is not None and
          target.group(1) == "'$(ConfigurationType)' == 'Application' or '$(ConfigurationType)' == 'DynamicLibrary'" and
          re.fullmatch(call % (r"\$\(SolutionDir\)", r"\$\(TargetPath\)"), command) is not None,
          "common.props: every program is signed after its post-build step (target WopiSign)")
    # all four C projects take their settings from common.props, and with
    # them the target
    projects = sorted(f for f in os.listdir(os.path.join(ROOT, "projects")) if f.endswith(".vcxproj"))
    check(len(projects) == 4 and
          all('<Import Project="common.props" />' in read(os.path.join(ROOT, "projects", f))[1] for f in projects),
          "all %d C projects import common.props" % len(projects))
    # in the setup project a quote is written \" and a backslash \\; the
    # name of the macro for the package is misspelt by Visual Studio itself
    # ("Ouput") - with the missing letter added it expands to nothing
    event = one(r'"PostBuildEvent" = "8:((?:[^"\\]|\\.)*)"', vdproj) or ""
    event = event.replace('\\"', '"').replace("\\\\", "\\")
    check(re.fullmatch(call % (r"\$\(ProjectDir\)\.\.\\", r"\$\(BuiltOuputPath\)"), event) is not None and
          one(r'"RunPostBuildEvent" = "3:([0-9])"', vdproj) == "0",
          "the setup project signs the package it has built (PostBuildEvent, on a successful build)")
    hash_ = one(r"(?m)^\$DefaultThumbprint = '([^']*)'$", sign) or ""
    servers = re.findall(r"'(https?://[^']+)'", one(r"(?m)^\$DefaultTimestampUrls = @\(([^)]*)\)$", sign) or "")
    check(re.fullmatch(r"[0-9A-F]{40}", hash_) is not None and len(servers) >= 1,
          "Sign-WopiFiles.ps1 names the certificate by its whole SHA-1 hash, and %d timestamp servers" % len(servers))
    # /td has to follow /tr, or signtool asks for a SHA-1 timestamp; and
    # there must be no way through the script that signs without /tr
    args = re.findall(r"(?m)^\s*\$arguments (?:\+)?= @\(([^)]*)\)", sign)
    flat = " ".join(args)
    check(len(args) == 2 and "'/sha1', $Hash" in args[0] and
          re.search(r"'/fd', 'SHA256', '/tr', \$url, '/td', 'SHA256'", args[1]) is not None and
          flat.count("'/tr'") == 1 and "'/t'" not in flat and sign.count("& $Tool") == 1,
          "Sign-WopiFiles.ps1 signs with SHA-256 and always asks for an RFC 3161 timestamp")
    check(re.search(r"(?m)^  WOPI_SIGN: 'required'$", yml.split("\njobs:")[0]) is not None and
          re.search(r'Sign-WopiFiles\.ps1" -Verify -Path \$files -Package ', steps) is not None and
          steps.index("Sign-WopiFiles.ps1\" -Verify") < steps.index("- task: PublishBuildArtifacts@1"),
          "azure-pipelines.yml: signing is required, and the signatures are checked before anything is published")

    print("\n%d checks, %d failed" % (checks, fails))
    sys.exit(1 if fails else 0)

main()
