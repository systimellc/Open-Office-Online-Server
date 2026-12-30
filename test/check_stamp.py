#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# This program is free software: you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the Free
# Software Foundation, version 3.
#
# This program is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
# or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
# for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: GPL-3.0-only

# Checks that every build gets version numbers of its own, as far as that
# is possible without Windows.
#
# tools/Set-BuildVersion.ps1 writes a build's version numbers and its
# ProductCode into version.h on the build machine. PowerShell does not
# exist where this test suite runs, and a stamping step that quietly stops
# matching brings back what it was written against: builds that cannot
# replace an installed one. So this check
#
#   1. reads the table of edits ($Edits: File / Pattern / Template) out of
#      the script itself and refuses patterns that use anything .NET and
#      Python could read differently,
#   2. applies the table with Python's regular expressions to a copy of
#      version.h, with LF and with CRLF line endings, demanding one match
#      per pattern as the script does,
#   3. compares the stamped file with its original line by line: the four
#      intended lines changed, nothing else - line endings and byte order
#      mark included,
#   4. compiles a program against the stamped version.h, once as C sees the
#      file and once as the resource compiler does (RC_INVOKED), and
#      compares what it prints with the stamped values,
#   5. checks what an upgrade relies on in the repository itself: developer
#      values in version.h, and in the package (installer/wix/Product.wxs)
#      the UpgradeCode, the removal of previous versions, and an uninstall
#      action that does not run then.
#
# Stamping in the pipeline was not enough: whoever builds a source archive
# in Visual Studio has no pipeline, built the developer values every time,
# and a server kept the first build while each later package was reported
# as installed. Two more things are therefore checked:
#
#  5a. the guard. The WiX project calls tools/Test-BuildStamp.ps1 before it
#      builds, and the two patterns of that script, applied here to
#      version.h as it is and as stamped, tell a tree with developer values
#      from a stamped one.
#  5b. the archive. tools/mkarchive.py is run on the last commit: the
#      archive holds the files of the commit, differs from "git archive" in
#      the stamped lines and nothing else, carries the build number the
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
#   9. code signing: that the places which must call
#      base/tools/Sign-WopiFiles.ps1 do, and no other - the WiX project
#      for what the package packs, before it packs it, and for the package
#      before it hands it to the wizard, the wizard's project after its
#      build, the base library's sheet where Base.sln builds, the pipeline
#      before it publishes - and that the script asks for what a signature
#      is worth nothing without: a certificate named by its whole SHA-256
#      hash, found and checked by it, SHA-256 digests, a timestamp.
#      Three calls for a build, and one signtool process for all the files
#      of a call: a USB token asks for its PIN in every process, and up to
#      1.0.1940 a build had 49. The projects cannot be built here; what an
#      edit can lose is a call - then a build is unsigned without anybody
#      being told - and what it can add is one - then a token asks once
#      more. (The script's own logic is run by base/test/sign_test.py,
#      where PowerShell is installed.)
#
#   python3 -I check_stamp.py      (run from the test directory)

import io, os, re, shutil, subprocess, sys, tarfile, tempfile, zipfile
import xml.etree.ElementTree as ET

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

# --------------------------------------------- the guard of the package

def guard_patterns(text):
    """The patterns of Test-BuildStamp.ps1, by the variable each result is
    assigned to: $foundVersion = [regex]::Match($header, '...')"""
    return dict(re.findall(r"(?m)^\s*\$(found[A-Za-z]+) = \[regex\]::Match\(\$[a-z]+, '([^']*)'\)$", text))

def guard_state(patterns, header):
    """What the script decides about a tree, worked out with its own
    patterns: 'stamped' or 'developer' - None if a pattern does not find its
    line exactly once (the script then lets the build go on with a warning,
    which is not what a working check does)."""
    found = {}
    for name in ("foundVersion", "foundCommit"):
        hits = re.findall(patterns.get(name, "(?!)"), header)
        if len(hits) != 1:
            return None
        found[name] = hits[0]
    if not isinstance(found["foundVersion"], tuple) or len(found["foundVersion"]) != 2:
        return None
    _, build = found["foundVersion"]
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
        # the files the commit's own table stamps, and how many lines in each
        # (mkarchive.py applies the table of the revision it archives: the
        # commit may be older than this tree's script)
        script = plain.get("tools/Set-BuildVersion.ps1", b"")
        script = (script[3:] if script.startswith(b"\xef\xbb\xbf") else script).decode("utf-8").replace("\r\n", "\n")
        table = re.search(r"^\$Edits = @\(\n(.*?)^\)\n", script, re.S | re.M)
        stamped_in = re.findall(r"File\s*=\s*'([^']*)'", table.group(1)) if table else []
        special = sorted(set(f.replace("\\", "/") for f in stamped_in))
        other = [n for n in plain if n not in special and packed.get("wopisrv/" + n) != plain[n]]
        check(special != [] and other == [],
              "every other file is byte for byte what \"git archive\" delivers %s" % other[:3])
        texts = {}
        for n in special:
            a, b = plain.get(n, b""), packed.get("wopisrv/" + n, b"")
            texts[n] = b[3:].decode("utf-8") if b.startswith(b"\xef\xbb\xbf") else b.decode("utf-8")
            d = changed_lines(a.decode("utf-8"), b.decode("utf-8"))
            lines = sum(1 for f in stamped_in if f.replace("\\", "/") == n)
            check(d is not None and len(d) == lines and a[:3] == b[:3] and a.count(b"\r") == b.count(b"\r"),
                  "%s: %d lines differ from the commit, byte order mark and line endings do not" % (n, lines))
        def one(pattern, text):
            found = re.findall(pattern, text)
            return found[0] if len(found) == 1 else None
        h = texts.get("src/common/version.h", "")
        version = one(r'(?m)^#define[ \t]+WOPI_VERSION_STR[ \t]+"([^"]*)"', h) or ""
        build = int(version.split(".")[2]) if version.count(".") == 2 and version.split(".")[2].isdigit() else -1
        check(build == 10 * count and 0 < build < first_of_pipeline and
              one(r'(?m)^#define[ \t]+WOPI_BUILD_COMMIT[ \t]+"([^"]*)"', h) == head[:12] and
              one(r'(?m)^#define[ \t]+WOPI_VERSION_RC[ \t]+([0-9,]+)', h) == version.replace(".", ",") + ",0",
              "the archive is build %d: ten times the %d commits, below the pipeline's first (%d), "
              "and names its commit" % (build, count, first_of_pipeline))
        # the ProductCode: a name-based UUID made from the commit, where the
        # table of the commit puts it - version.h, or in a commit from the
        # time of the Visual Studio setup project, that project
        guid = r"\{[0-9A-F]{8}-[0-9A-F]{4}-5[0-9A-F]{3}-[89AB][0-9A-F]{3}-[0-9A-F]{12}\}"
        code = one(r'(?m)^#define[ \t]+WOPI_PRODUCT_CODE[ \t]+"(%s)"' % guid, h)
        if code is None and "installer/WopiServerSetup.vdproj" in texts:
            code = one(r'"ProductCode" = "8:(%s)"' % guid, texts["installer/WopiServerSetup.vdproj"])
        check(code is not None and all(code.encode("ascii") not in plain.get(n, b"") for n in special),
              "the archive has a ProductCode of its own (%s)" % code)
        check(guard_state(patterns, h) == "stamped",
              "the package's guard takes the archive for what it is: a stamped tree")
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

PS_AUTOMATIC = {"null", "true", "false", "_", "psscriptroot", "lastexitcode", "matches", "args", "error",
                # an advanced function's own object (CmdletBinding): the
                # module's cmdlets ask it ShouldProcess
                "pscmdlet"}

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
    check(files == ["src/common/version.h"] and len(edits) == 4,
          "the table edits four lines of version.h, nothing else - the package reads its numbers from there")

    hbom, header = read(os.path.join(ROOT, "src", "common", "version.h"))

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

    # the guard of the package: its patterns, for the loop below
    with open(GUARD, "rb") as f:
        graw = f.read()
    check(graw.startswith(b"\xef\xbb\xbf") and all(c < 128 for c in graw[3:]),
          "Test-BuildStamp.ps1 is ASCII with a byte order mark")
    guard = graw[3:].decode("ascii", "replace").replace("\r\n", "\n")
    patterns = guard_patterns(guard)
    check(sorted(patterns) == ["foundCommit", "foundVersion"] and
          all(portable(q) for q in patterns.values()),
          "Test-BuildStamp.ps1 reads version and commit with patterns .NET and Python read alike")
    # a checkout has the developer values; an unpacked source archive is
    # stamped already (and is then stamped a second time below, which the
    # script must be able to do as well)
    as_found = "developer" if mm.group(3) == "0" else "stamped"
    build, commit = "4321", "0123456789ab"
    version = "%s.%s.%s" % (major, minor, build)
    code = "{11111111-2222-3333-4444-555555555555}"
    values = {"{version}": version, "{rc}": "%s,%s,%s,0" % (major, minor, build), "{commit}": commit,
              "{productcode}": code}
    check(all(k in "".join(t for _, _, t in edits) for k in values) and
          "'{productcode}' = [guid]::NewGuid().ToString('B').ToUpperInvariant()" in script,
          "every value the script computes is used by an entry; the ProductCode is a new GUID, upper case, in "
          "braces")

    want_h = sorted(['#define WOPI_VERSION_STR  "%s"' % version,
                     "#define WOPI_VERSION_RC   %s,%s,%s,0" % (major, minor, build),
                     '#define WOPI_BUILD_COMMIT "%s"' % commit,
                     '#define WOPI_PRODUCT_CODE "%s"' % code])
    stamped_header = None
    # a checkout has LF or CRLF depending on the machine; the script must
    # cope with both and leave them as they are
    for eol in ("\n", "\r\n"):
        label = "CRLF" if eol == "\r\n" else "LF"
        h = header.replace("\r\n", "\n").replace("\n", eol)
        h2, hc = stamp(h, edits, "src/common/version.h", values)
        check(hc == [1, 1, 1, 1], "%s: every pattern matches exactly once %s" % (label, hc))
        dh = changed_lines(h, h2)
        check(dh is not None and sorted(y.strip() for _, y in dh) == want_h,
              "%s: version.h - the four lines changed, nothing else" % label)
        check(h2.count("\r") == h.count("\r"), "%s: the line endings are untouched" % label)
        states = [guard_state(patterns, h), guard_state(patterns, h2)]
        check(states == [as_found, "stamped"],
              "%s: the guard tells the tree as it is (%s) from a stamped one %s" % (label, as_found, states))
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
                    '    printf("%s|%d.%d.%d.%d|%s|%s|%ls|%s\\n", WOPI_VERSION_STR, rc[0], rc[1], rc[2], rc[3],\n'
                    "           WOPI_BUILD_COMMIT, WOPI_VERSION_FULL, WOPI_USER_AGENT, WOPI_PRODUCT_CODE);\n"
                    "    return 0;\n}\n")
        # what a resource script uses - and the C-only part must be gone
        with open(os.path.join(tmp, "rc.c"), "w") as f:
            f.write('#include <stdio.h>\n#include "version.h"\n'
                    "#if defined(WOPI_USER_AGENT) || defined(WOPI_VERSION_FULL) || defined(WOPI_WIDE) || "
                    "defined(WOPI_VERSION_SHOWN)\n"
                    "#error the C-only part of version.h is visible to the resource compiler\n#endif\n"
                    "int main(void)\n{\n    static const int rc[] = { WOPI_VERSION_RC };\n"
                    '    printf("%s|%d.%d.%d.%d|%s\\n", WOPI_VERSION_STR, rc[0], rc[1], rc[2], rc[3],\n'
                    "           WOPI_PRODUCT_NAME);\n    return 0;\n}\n")
        # The same header as a release candidate's tree has it: with a label
        # in the one line no stamp writes. The release itself has none, and
        # what a label does - and does not do - is to be seen whichever of the
        # two this tree is.
        cand = os.path.join(tmp, "candidate")
        os.mkdir(cand)
        as_candidate, labels = re.subn(r'(?m)^(#define[ \t]+WOPI_VERSION_LABEL[ \t]+)"[^"]*"', r'\1"-rc9"',
                                       stamped_header)
        with open(os.path.join(cand, "version.h"), "w", newline="") as f:
            f.write(as_candidate)
        shutil.copy(os.path.join(tmp, "c.c"), os.path.join(cand, "cand.c"))
        out = {}
        for name, at, flags in (("c", tmp, []), ("rc", tmp, ["-DRC_INVOKED"]), ("cand", cand, [])):
            exe = os.path.join(tmp, name)
            p = subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", at] + flags +
                               ["-o", exe, os.path.join(at, name + ".c")], capture_output=True, text=True)
            out[name] = (subprocess.run([exe], capture_output=True, text=True).stdout.strip()
                         if p.returncode == 0 else "does not compile: " + p.stderr.strip()[:300])
        dotted = "%s.%s.%s.0" % (major, minor, build)
        # The label of the release (a candidate's "-rc1"; nothing for the
        # release itself) is no stamped value: the tree has it, and the stamp
        # leaves it alone ("the four lines changed, nothing else", above). It
        # stands beside the number where a person reads the version, and not
        # in what the server calls itself towards a host.
        release = re.search(r'(?m)^#define[ \t]+WOPI_VERSION_LABEL[ \t]+"(-[a-z0-9.]+|)"', stamped_header)
        release = release.group(1) if release else "no WOPI_VERSION_LABEL line"
        check(out["c"] == "%s|%s|%s|%s%s (%s)|OpenOfficeOnlineServer/%s|%s" % (version, dotted, commit, version, release,
                                                                                commit, version, code),
              "the stamped version.h compiles and carries the stamped values, with the release's label beside the "
              "number in the full version and not in the User-Agent (%s)" % out["c"])
        check(labels == 1 and out["cand"] == "%s|%s|%s|%s-rc9 (%s)|OpenOfficeOnlineServer/%s|%s"
              % (version, dotted, commit, version, commit, version, code),
              "a release candidate's label (\"-rc9\" in that line) stands beside the number in the full version, "
              "and the numbers and the User-Agent are as without it (%s)" % out["cand"])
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
    check(one(r'(?m)^#define[ \t]+WOPI_PRODUCT_CODE[ \t]+"(\{[0-9A-F]{8}(?:-[0-9A-F]{4}){3}-[0-9A-F]{12}\})"', header)
          is not None and hbom is False,
          "version.h carries a ProductCode as the script writes it (upper case, in braces), and has no byte "
          "order mark")
    # The package. Its UpgradeCode is what makes a new package find the
    # installed product. A different value cuts every installed server off:
    # the new version would install beside the old one instead of replacing
    # it.
    W = "{http://schemas.microsoft.com/wix/2006/wi}"
    wxs = ET.parse(os.path.join(ROOT, "installer", "wix", "Product.wxs")).getroot()
    product = list(wxs.iter(W + "Product"))
    check(len(product) == 1 and product[0].get("UpgradeCode") == "{39EFAFD7-EDA4-4786-84B5-F1ECCEBF4AEC}" and
          product[0].get("Id") == "$(var.WopiProductCode)" and product[0].get("Version") == "$(var.WopiVersion)",
          "the package has the UpgradeCode all released packages carry, and the version and ProductCode of the build")
    # MajorUpgrade removes the versions before it and refuses to go back to
    # an older one. Its default place, after InstallValidate, removes the old
    # version before the new files are installed: a package of the retired
    # Visual Studio setup project has other component codes for the same
    # files, and removed after the new ones were in place it would take them
    # along (tools/Test-SetupPackage.ps1 prints where the package has it).
    major = list(wxs.iter(W + "MajorUpgrade"))
    check(len(major) == 1 and major[0].get("DowngradeErrorMessage") and
          major[0].get("Schedule") in (None, "afterInstallValidate") and
          major[0].get("AllowDowngrades") in (None, "no") and major[0].get("AllowSameVersionUpgrades") in (None, "no"),
          "the package removes previous versions before it installs, and refuses to install over a newer one")
    # During an upgrade Windows Installer removes the old product. If the
    # old product's uninstall action ran then, "wopisvc uninstall" would
    # take away the service, the URL reservations and the proof keys the
    # new version keeps or has just set up.
    custom = dict((c.get("Action"), (c.text or "").strip()) for c in wxs.iter(W + "Custom"))
    check(custom.get("RunUninstall") == 'REMOVE~="ALL" AND NOT UPGRADINGPRODUCTCODE' and
          custom.get("SetRunUninstall") == custom.get("RunUninstall") and
          custom.get("RunInstall") == "NOT REMOVE" and custom.get("SetRunInstall") == "NOT REMOVE",
          "the uninstall action does not run when the product is removed by an upgrade; the install action runs "
          "on every installation but a removal")
    # An empty property means "keep the setting". A value of the package's
    # own would be passed on every upgrade and overwrite what the
    # administrator set: the port field of the setup project once started
    # as 443.
    valued = sorted(e.get("Id") for e in wxs.iter(W + "Property")
                    if e.get("Secure") == "yes" and (e.get("Value") is not None or (e.text or "").strip() or len(e)))
    check(not valued, "no setting of the package has a value of its own that an upgrade would write back%s"
          % (valued and " - NOT " + ", ".join(valued) or ""))
    # The guard is worth what its call is worth: the WiX project runs it
    # when it reads the numbers of the build (check_projects.py, 6d, has
    # the rest of that target).
    wixproj = ET.parse(os.path.join(ROOT, "installer", "wix", "WopiServerSetupWix.wixproj")).getroot()
    NS = "{http://schemas.microsoft.com/developer/msbuild/2003}"
    numbers = [t for t in wixproj.iter(NS + "Target") if t.get("Name") == "WopiBuildNumbers"]
    guard_call = [e.get("Command") for t in numbers for e in t.iter(NS + "Exec")]
    check(guard_call == ['powershell -NoProfile -ExecutionPolicy Bypass -File '
                         '"$(MSBuildThisFileDirectory)..\\..\\tools\\Test-BuildStamp.ps1"'],
          "the WiX project runs Test-BuildStamp.ps1 before it builds the package")
    check("exit 1" in guard and "$env:WOPI_DEV_PACKAGE -eq '1'" in guard and
          guard.index("if ($state -eq 'stamped')") < guard.index("$env:WOPI_DEV_PACKAGE") and
          guard.rstrip().endswith("exit 1"),
          "Test-BuildStamp.ps1 ends with an error for a developer tree, unless WOPI_DEV_PACKAGE says otherwise")

    # --- the scripts as text: the server's, and the base library's that its
    # build runs (base/tools/check-syms.ps1, after every C project) - the
    # base has no check of its own for PowerShell
    tools = os.path.join(ROOT, "tools")
    scripts = [os.path.join(tools, f) for f in sorted(os.listdir(tools)) if f.endswith(".ps1")]
    base_tools = os.path.join(ROOT, "base", "tools")
    scripts += [os.path.join(base_tools, f) for f in sorted(os.listdir(base_tools)) if f.endswith(".ps1")]
    for path in scripts:
        name = os.path.relpath(path, ROOT).replace(os.sep, "/")
        with open(path, "rb") as f:
            text = f.read().decode("utf-8-sig").replace("\r\n", "\n")
        code, why = ps_strip(text)
        why = why or ps_brackets(code)
        check(why is None, "%s: quotes and brackets balance%s" % (name, "" if why is None else " - " + why))
        missing = ps_unassigned(code) if code else ["?"]
        check(missing == [], "%s: every variable read is assigned somewhere%s" %
              (name, "" if not missing else " - not: " + ", ".join("$" + v for v in missing)))

    # --- the PowerShell module the package installs, read the same way, and
    # plain ASCII behind a byte order mark as the scripts: Windows
    # PowerShell 5.1 reads a file without one in the computer's code page
    module = os.path.join(ROOT, "installer", "powershell", "WopiFarm")
    for name in ("WopiFarm.psm1", "WopiFarm.psd1"):
        with open(os.path.join(module, name), "rb") as f:
            raw = f.read()
        text = raw[3:].decode("ascii", "replace").replace("\r\n", "\n")
        code, why = ps_strip(text)
        why = why or ps_brackets(code)
        missing = ps_unassigned(code) if code else ["?"]
        check(raw.startswith(b"\xef\xbb\xbf") and all(c < 128 for c in raw[3:]) and why is None and missing == [],
              "%s: ASCII with a byte order mark, quotes and brackets balance, every variable read is assigned%s" %
              (name, "" if why is None and not missing else " - " + (why or ", ".join("$" + v for v in missing))))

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
    check(len(blocks) == 6 and not bad,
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
    # The script is the base library's (base/tools), so that Base.sln signs
    # what it builds as the server's solution does. The first %s of a call
    # is the way to base\tools\ from the file that calls it.
    with open(os.path.join(base_tools, "Sign-WopiFiles.ps1"), "rb") as f:
        sign = f.read().decode("utf-8-sig").replace("\r\n", "\n")
    call = r'powershell -NoProfile -ExecutionPolicy Bypass -File "%sSign-WopiFiles\.ps1" -Configuration "\$\(Configuration\)" %s'
    from_solution = r"\$\(SolutionDir\)base\\tools\\"
    from_wix = r"\$\(MSBuildThisFileDirectory\)\.\.\\\.\.\\base\\tools\\"
    one_file = r'-Path "\$\(TargetPath\)"'

    # A Release build of the server calls the script three times and no
    # more: for what the package packs, for the package, for the wizard.
    # The number is what is checked here. A call is a signtool process, and
    # where the key of the certificate is on a USB token, Windows asks for
    # the token's PIN in every process that uses the key. Up to 1.0.1940
    # every program was signed by its own project - 49 calls, 49 times the
    # PIN. So: no project and no sheet of the server calls the script but
    # the WiX project (twice) and the wizard's (once); the base library's
    # sheet does, for Base.sln alone (below).
    callers = {}
    for top in ("projects", os.path.join("base", "projects"), "installer"):
        for folder, _, names in os.walk(os.path.join(ROOT, top)):
            for n in names:
                if os.path.splitext(n)[1] in (".vcxproj", ".props", ".targets", ".wixproj"):
                    # a call, as a project file writes it - not a comment
                    # that names the script
                    _, text = read(os.path.join(folder, n))
                    if "Sign-WopiFiles.ps1&quot; " in text:
                        where = os.path.relpath(os.path.join(folder, n), ROOT).replace(os.sep, "/")
                        callers[where] = text.count("Sign-WopiFiles.ps1&quot; ")
    check(callers == {"base/projects/common.props": 1, "installer/wix/WopiServerSetupWix.wixproj": 2,
                      "installer/wrapper/wopisetup.vcxproj": 1},
          "a Release build of the solution calls Sign-WopiFiles.ps1 three times - the WiX project for what the "
          "package packs and for the package, the wizard's project for the wizard - and no C project of the "
          "server for its own program%s" % ("" if len(callers) == 3 else " - NOT: " + ", ".join(sorted(callers))))
    # The base library's sheet signs a program after its post-build step,
    # the script found from the sheet's own directory - when Base.sln
    # builds: its projects\ is the sheet's directory. In the server's
    # solution the condition does not hold, and the package's project signs
    # entropyd.exe with what else it packs.
    _, base_props = read(os.path.join(ROOT, "base", "projects", "common.props"))
    base_target = re.search(r'<Target Name="WopiSign" AfterTargets="PostBuildEvent"\s+Condition="([^"]*)">\s*'
                       r'<Exec Command="([^"]*)" />\s*</Target>', base_props)
    check(base_target is not None and
          base_target.group(1) == "'$(SolutionDir)projects\\' == '$(MSBuildThisFileDirectory)' and "
                             "('$(ConfigurationType)' == 'Application' or "
                             "'$(ConfigurationType)' == 'DynamicLibrary')" and
          re.fullmatch(call % (r"\$\(MSBuildThisFileDirectory\)\.\.\\tools\\", one_file),
                       base_target.group(2).replace("&quot;", '"')) is not None and
          os.path.isfile(os.path.join(ROOT, "base", "Base.sln")) and
          not os.path.exists(os.path.join(ROOT, "Base.sln")),
          "base/projects/common.props: the base library's programs are signed after their post-build step when "
          "Base.sln builds them (the solution whose projects\\ holds the sheet), the script found from the "
          "sheet's own directory")
    # What the package packs is signed before it is packed, all of it in one
    # call: the names go to the script in a file, which the target writes
    # anew each time. The copies of the module have to be there first.
    # (That the list is what the package packs: check_projects.py.)
    sign_packed = [t for t in wixproj.iter(NS + "Target") if t.get("Name") == "WopiSignPacked"]
    sign_steps = [(e.tag[len(NS):], dict(e.attrib)) for t in sign_packed for e in t]
    check(len(sign_packed) == 1 and sign_packed[0].get("DependsOnTargets") == "WopiPowerShellModule" and
          sign_packed[0].get("BeforeTargets") == "Compile" and
          [s[0] for s in sign_steps] == ["ItemGroup", "WriteLinesToFile", "Exec"] and
          sign_steps[1][1] == {"File": "$(WopiSignList)", "Lines": "@(WopiPacked)", "Overwrite": "true"} and
          re.fullmatch(call % (from_wix, r'-PathList "\$\(WopiSignList\)"'), sign_steps[2][1].get("Command", ""))
          is not None and
          [e.text for e in wixproj.iter(NS + "WopiSignList")] ==
          ["$(MSBuildThisFileDirectory)obj\\$(Configuration)\\packed-files.txt"],
          "the WiX project signs what the package packs before it packs it, in one call: the files are named "
          "in a list the target writes (target WopiSignPacked, after the copies of the module are made)")
    # The package is signed before the wizard gets it, and the wizard after
    # its own build (both after everything is written that the signature
    # covers). In the project files a quote is written &quot;.
    copy_target = [t for t in wixproj.iter(NS + "Target") if t.get("Name") == "CopyMsiToWrapper"]
    msi_steps = [(e.tag[len(NS):], e.get("Command") or e.get("SourceFiles"), e.get("DestinationFiles"))
                 for t in copy_target for e in t]
    check(len(copy_target) == 1 and copy_target[0].get("AfterTargets") == "Build" and len(msi_steps) == 2 and
          msi_steps[0][0] == "Exec" and
          re.fullmatch(call % (from_wix, one_file), msi_steps[0][1] or "") is not None and
          msi_steps[1] == ("Copy", "$(TargetPath)", "$(MSBuildThisFileDirectory)..\\wrapper\\WopiServerSetup.msi"),
          "the WiX project signs the package it has built, then copies it to the wizard (target CopyMsiToWrapper)")
    wrapper = ET.parse(os.path.join(ROOT, "installer", "wrapper", "wopisetup.vcxproj")).getroot()
    wsign = [t for t in wrapper.iter(NS + "Target") if t.get("Name") == "WopiSign"]
    wcall = [e.get("Command") or "" for t in wsign for e in t.iter(NS + "Exec")]
    check(len(wsign) == 1 and wsign[0].get("AfterTargets") == "PostBuildEvent" and len(wcall) == 1 and
          re.fullmatch(call % (from_solution, one_file), wcall[0]) is not None,
          "the wizard is signed after its build, the package already in it (target WopiSign)")
    # the solution's own stamp, and what keeps it from stamping over the
    # pipeline's numbers
    check("[switch]$PreBuild" in script and
          "if ($PreBuild -and $env:WOPI_BUILD_STAMPED -eq '1') {" in script and
          script.index("if ($PreBuild -and") < script.index("$root = Split-Path") and
          "##vso[task.setvariable variable=WOPI_BUILD_STAMPED]1" in script,
          "Set-BuildVersion.ps1 -PreBuild keeps the numbers the pipeline stamped (WOPI_BUILD_STAMPED), which the "
          "pipeline's own call sets")
    hash_ = one(r"(?m)^\$DefaultCertificateHash = '([^']*)'$", sign) or ""
    servers = re.findall(r"'(https?://[^']+)'", one(r"(?m)^\$DefaultTimestampUrls = @\(([^)]*)\)$", sign) or "")
    check(re.fullmatch(r"[0-9A-F]{64}", hash_) is not None and len(servers) >= 1 and
          "if ($certHash.Length -ne 64) {" in sign,
          "Sign-WopiFiles.ps1 names the certificate by its whole SHA-256 hash, takes no other length, and %d "
          "timestamp servers" % len(servers))
    # The certificate is known by its SHA-256 hash everywhere: it is found
    # by it, and a signature counts only if its signer has it. signtool
    # selects by SHA-1 alone; what it gets is the found certificate's own.
    check("$sha = [System.Security.Cryptography.SHA256]::Create()" in sign and
          "$digest = $sha.ComputeHash($Certificate.RawData)" in sign and
          "Where-Object { (Get-CertificateHash $_) -eq $Hash })" in sign and
          "$signer = Get-CertificateHash $signature.SignerCertificate" in sign and
          "if ($signer -ne $Hash) {" in sign and
          "$selector = [string]$certificate.Certificate.Thumbprint" in sign and
          ".Thumbprint" not in sign.replace("$certificate.Certificate.Thumbprint", "") and
          "$certificate = Find-Certificate $certHash" in sign,
          "Sign-WopiFiles.ps1 finds the certificate by its SHA-256 hash and checks the signer by it; signtool "
          "gets the SHA-1 hash of the certificate found, and no other")
    # /td has to follow /tr, or signtool asks for a SHA-1 timestamp; and
    # there must be no way through the script that signs without /tr
    args = re.findall(r"(?m)^\s*\$arguments (?:\+)?= @\(([^)]*)\)", sign)
    flat = " ".join(args)
    check(len(args) == 2 and "'/sha1', $Thumbprint" in args[0] and
          re.search(r"'/fd', 'SHA256', '/tr', \$url, '/td', 'SHA256'", args[1]) is not None and
          flat.count("'/tr'") == 1 and "'/t'" not in flat and sign.count("& $Tool") == 1,
          "Sign-WopiFiles.ps1 signs with SHA-256 and always asks for an RFC 3161 timestamp")
    # One signtool process signs all the files of a call - the script is
    # called once for 47 files, and one process means one PIN prompt of a
    # token: every file that is left goes onto the one command line, the
    # script calls its signing function once, not in a loop over the
    # files, and takes the names of many files from a list. What a run
    # leaves is judged by a look at each file, not by signtool's exit
    # code, and the timestamp servers are asked in turn.
    # (base/test/sign_test.py runs all of this, where PowerShell is.)
    check("foreach ($entry in $left) { $arguments += $entry.File }" in sign and
          len(re.findall(r"(?m)^\$result = Invoke-Signing \$tool \$todo ", sign)) == 1 and
          sign.count("Invoke-Signing $") == 1 and
          "param([string[]]$Path = @(),\n      [string]$PathList = ''," in sign and
          "$listed = [System.IO.File]::ReadAllLines(" in sign and
          "if ($after.State -ne 'signed') { $still += @{ File = $entry.File; State = $after.State } }" in sign and
          "$servers = @($Urls) + @($Urls)" in sign,
          "Sign-WopiFiles.ps1 gives all the files of a call to one signtool process (-PathList names many), "
          "looks at each file afterwards, and asks the timestamp servers in turn")
    # A key on a USB token: a failure of the token (not plugged in, PIN
    # prompt cancelled or answered wrongly) ends the signing - a further
    # run would ask for the PIN again, and wrong PINs lock a token - and
    # for "auto" it is a warning, like a certificate that is not there
    check("$key = (($lines -join ' ') -match '0x8010[0-9A-Fa-f]{4}|0x80090016|0x800704[Cc]7')" in sign and
          "while ($left.Count -gt 0 -and -not $key -and $run -lt $servers.Count) {" in sign and
          sign.index("while ($left.Count -gt 0 -and -not $key") < sign.index("& $Tool") <
          sign.index("return @{ Left = $left; Said = $said; Key = $key }") and
          re.search(r"\nif \(\$result\.Key\) \{.*?if \(\$mode -eq 'required'\) \{.*?exit 1\s*\}"
                    r"\s*Write-Problem 'warning' .*?exit 0\s*\}", sign, re.S) is not None,
          "Sign-WopiFiles.ps1 asks a USB token only once: after a smart card error or a cancelled PIN prompt "
          "there is no further run - an error with WOPI_SIGN=required, a warning otherwise")
    check(re.search(r"(?m)^  WOPI_SIGN: 'required'$", yml.split("\njobs:")[0]) is not None and
          re.search(r'\\base\\tools\\Sign-WopiFiles\.ps1" -Verify -Path \$files -Package ', steps) is not None and
          steps.index("Sign-WopiFiles.ps1\" -Verify") < steps.index("- task: PublishBuildArtifacts@1"),
          "azure-pipelines.yml: signing is required, and the signatures are checked before anything is published")

    print("\n%d checks, %d failed" % (checks, fails))
    sys.exit(1 if fails else 0)

main()
