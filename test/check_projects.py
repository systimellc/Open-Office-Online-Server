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

# Checks the Visual Studio projects against the sources.
#
# The product is built on Windows from four .vcxproj files that name their
# sources one by one. The tests are built here by a Makefile that takes
# src/common/*.c. So a source file added on Linux, and not added to a
# project by hand, compiles and passes every test here - and the solution
# then fails to link on Windows, which is where somebody else finds out
# (font.c: "undefined symbol: font_alias_next").
#
# Without arguments (make check):
#
#   1. each project compiles the sources that are its part of the tree:
#      wopicore all of src/common, wopisvc all of src/win, lokworker all of
#      src/worker, vmsrt_core the vmsrt sources the test build uses;
#   2. every file a project names exists, spelt as it is named - Windows
#      does not tell upper from lower case, a checkout on Linux does;
#   3. no project compiles two sources with the same name (their objects
#      would be one file);
#   4. the wiring: references between the projects, the solution, and the
#      setup project name each other by the right GUIDs, and the setup
#      project packages the two programs;
#   5. the setup project packages nothing that belongs to Windows. Visual
#      Studio looks at what the two programs import and adds every DLL it
#      finds on the build machine to the package as a "detected
#      dependency", unless the project says of that DLL: excluded. It says
#      "should be excluded" in the build log and packages it all the same.
#      Version 0.2.390 was shipped that way, with the build machine's
#      bcrypt, ncrypt, crypt32, winhttp and httpapi next to the programs -
#      where Windows looks first, and where no update reaches them. So
#      every import library a program is linked with needs its DLL
#      excluded in the setup project, and this is where a new one is
#      noticed: here, and not in a build log on another machine. And the
#      programs are linked so that they would not load such a copy
#      (common.props: link.exe with /DEPENDENTLOADFLAG) - which nothing
#      here can build, so the check is that the target is written as its
#      comment says: one place, one condition, for the linker and the flag;
#   6. the dialogs of the setup project: in the order Visual Studio wants,
#      their fields under names that say what they are, and all of them
#      passed to the installation
#   6a. (the rest of 6:) the dialogs in the order Visual Studio wants
#      them, and with texts that are this product's.
#
# With --objects DIR --nm TOOL (wincheck.sh, which has compiled every
# source for Windows into DIR/<name>.o):
#
#   7. each program links from what its project gives the linker: its own
#      objects, and from the libraries it references the members a symbol
#      asks for - which is how a linker takes a library. A symbol that is
#      still undefined then, and that some other source of the tree
#      defines, is a source missing from a project. Symbols nobody in the
#      tree defines are Windows' and the C runtime's and are not looked at.
#
#   python3 -I check_projects.py [--objects DIR --nm TOOL]

import os, re, subprocess, sys
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
NS = "{http://schemas.microsoft.com/developer/msbuild/2003}"
checks = fails = 0

def check(cond, msg):
    global checks, fails
    checks += 1
    print(("  ok   " if cond else "  FAIL ") + msg)
    if not cond:
        fails += 1
    return cond

def rel(path):
    """A path as a project writes it (relative to projects/, backslashes)
    -> relative to the root of the tree, with slashes."""
    return os.path.normpath(os.path.join("projects", path.replace("\\", "/"))).replace(os.sep, "/")

def exists_exactly(path):
    """Is there a file with exactly this spelling? (os.path.exists would
    say yes to another case on a file system that ignores it.)"""
    at = ROOT
    for part in path.split("/"):
        try:
            if part not in os.listdir(at):
                return False
        except OSError:
            return False
        at = os.path.join(at, part)
    return os.path.isfile(at)

class Project:
    def __init__(self, name):
        self.name = name
        tree = ET.parse(os.path.join(ROOT, "projects", name + ".vcxproj")).getroot()
        self.guid = tree.find(".//%sProjectGuid" % NS).text.upper()
        self.kind = tree.find(".//%sConfigurationType" % NS).text
        self.sources = [rel(e.get("Include")) for e in tree.iter(NS + "ClCompile") if e.get("Include")]
        self.named = self.sources + [rel(e.get("Include")) for tag in ("ClInclude", "ResourceCompile", "None")
                                     for e in tree.iter(NS + tag) if e.get("Include")]
        # the import libraries the linker is given by name ("a.lib;b.lib;
        # %(AdditionalDependencies)"), lower case and without ".lib"
        self.libs = sorted(set(l.strip()[:-4].lower() for e in tree.iter(NS + "AdditionalDependencies")
                               for l in (e.text or "").split(";") if l.strip().lower().endswith(".lib")))
        self.refs = []
        for e in tree.iter(NS + "ProjectReference"):
            guid = e.find(NS + "Project")
            self.refs.append((os.path.splitext(os.path.basename(e.get("Include").replace("\\", "/")))[0],
                              guid.text.upper() if guid is not None else ""))

def c_files(directory):
    return sorted("%s/%s" % (directory, f) for f in os.listdir(os.path.join(ROOT, directory)) if f.endswith(".c"))

def objname(source):
    return os.path.splitext(os.path.basename(source))[0]

def pragma_libs(sources):
    """The libraries sources ask for themselves: #pragma comment(lib, "x")."""
    found = set()
    for src in sources:
        try:
            with open(os.path.join(ROOT, src), encoding="utf-8", errors="replace") as f:
                text = f.read()
        except OSError:
            continue
        for lib in re.findall(r'#\s*pragma\s+comment\s*\(\s*lib\s*,\s*"([^"]+)"\s*\)', text):
            lib = lib.lower()
            found.add(lib[:-4] if lib.endswith(".lib") else lib)
    return found

# Import libraries whose DLLs Visual Studio's setup projects do not pick
# up as dependencies: both programs are linked with them, and the build of
# 0.2.390 - the one that packaged five others - neither named nor packaged
# them. A library that is not in this list needs its DLL excluded in the
# setup project (check 5); one that is added here needs a build log that
# shows the same of it.
LEFT_ALONE = set(["kernel32", "user32", "advapi32", "ole32", "oleaut32", "shell32", "ws2_32"])

def main():
    names = sorted(os.path.splitext(f)[0] for f in os.listdir(os.path.join(ROOT, "projects")) if f.endswith(".vcxproj"))
    if not check(names == ["lokworker", "vmsrt_core", "wopicore", "wopisvc"], "the four C projects are there %s" % names):
        return
    proj = dict((n, Project(n)) for n in names)

    # --- 1. each project has its part of the tree
    with open(os.path.join(HERE, "Makefile")) as f:
        make = f.read()
    vmsrt = sorted(os.path.normpath(os.path.join("test", p)).replace(os.sep, "/")
                   for p in re.search(r"(?m)^VMSRT\s*=\s*(.*)$", make).group(1).split())
    for name, want, what in (("wopicore", c_files("src/common"), "every source in src/common"),
                             ("wopisvc", c_files("src/win"), "every source in src/win"),
                             ("lokworker", c_files("src/worker"), "every source in src/worker"),
                             ("vmsrt_core", vmsrt, "the vmsrt sources the test build uses")):
        missing = sorted(set(want) - set(proj[name].sources))
        check(not missing, "%s compiles %s%s" % (name, what, missing and " - NOT " + ", ".join(missing) or ""))
    extra = sorted(set(proj["wopicore"].sources) - set(c_files("src/common")))
    check(not extra, "wopicore compiles nothing else: what the tests cover is what Windows gets%s"
          % (extra and " - but " + ", ".join(extra) or ""))

    # --- 2. and 3.
    for name in names:
        gone = sorted(p for p in proj[name].named if not exists_exactly(p))
        check(not gone, "%s: every file it names exists, spelt that way%s" % (name, gone and " - NOT " + ", ".join(gone) or ""))
        objs = [objname(s) for s in proj[name].sources]
        twice = sorted(set(o for o in objs if objs.count(o) > 1))
        check(not twice, "%s: no two sources share a name%s" % (name, twice and " - " + ", ".join(twice) or ""))

    # --- 4. the wiring
    bad = ["%s -> %s" % (n, r) for n in names for r, g in proj[n].refs if r not in proj or proj[r].guid != g]
    check(not bad and all(proj[n].refs for n in names if proj[n].kind == "Application"),
          "project references name existing projects by their GUIDs%s" % (bad and " - NOT " + ", ".join(bad) or ""))
    with open(os.path.join(ROOT, "WopiServer.sln"), encoding="utf-8-sig") as f:
        sln = f.read()
    listed = dict((m.group(2).replace("\\", "/"), m.group(3).upper())
                  for m in re.finditer(r'(?m)^Project\("\{[0-9A-Fa-f-]+\}"\) = "([^"]+)", "([^"]+)", "(\{[0-9A-Fa-f-]+\})"', sln))
    check(all(listed.get("projects/%s.vcxproj" % n) == proj[n].guid for n in names) and
          "installer/WopiServerSetup.vdproj" in listed and len(listed) == 5,
          "the solution lists the four projects with their GUIDs, and the setup project")
    with open(os.path.join(ROOT, "installer", "WopiServerSetup.vdproj"), encoding="utf-8-sig") as f:
        vd = f.read()
    packaged = set(g.upper() for g in re.findall(r'"OutputProjectGuid" = "8:(\{[0-9A-Fa-f-]+\})"', vd))
    programs = set(proj[n].guid for n in names if proj[n].kind == "Application")
    check(packaged == programs and len(programs) == 2,
          "the setup project packages the output of the two programs, and of nothing else")
    # The files it packages besides the programs. Visual Studio resolves
    # their paths from the project's directory, and a file that is not
    # there stops the build of the package - on the build machine, which
    # is the first place that would notice.
    # A "File" entry is one of two things: a file the project packages,
    # or a dependency Visual Studio detected and the project excludes (5.).
    entries = dict((m.group(1), dict(re.findall(r'"(\w+)" = "\d+:([^"]*)"', m.group(2))))
                   for m in re.finditer(r'"\{1FB2D0AE-D3B9-43D4-B9DD-F88EC61E35DE\}:(_[0-9A-F]+)"\s*\{([^{}]*)\}', vd))
    files = dict((k, e.get("SourcePath", "").replace("\\\\", "/")) for k, e in entries.items()
                 if e.get("Exclude") == "FALSE" and e.get("IsDependency") == "FALSE")
    excluded = dict((e.get("SourcePath", "").lower(), k) for k, e in entries.items()
                    if e.get("Exclude") == "TRUE" and e.get("IsDependency") == "TRUE")
    gone = sorted(p for p in files.values()
                  if not exists_exactly(os.path.normpath(os.path.join("installer", p)).replace(os.sep, "/")))
    check(len(files) >= 3 and not gone,
          "the setup project: every file it packages exists, spelt that way%s" % (gone and " - NOT " + ", ".join(gone) or ""))
    # What points at one of those files by its key: the icon of the product
    # in "Apps & features" and the banner of every dialog. A key that names
    # no file is no error to the editor - the build fails, or the dialogs
    # come out without a picture.
    listed_keys = set(re.findall(r'"MsmKey" = "8:(_[0-9A-F]+)"', vd))
    icon = re.findall(r'"ARPPRODUCTICON" = "8:([^"]*)"', vd)
    banners = re.findall(r'"Name" = "8:BannerBitmap"[^{}]*?"Setting" = "3:([0-9])"(?:\s*"Value" = "8:([^"]*)")?', vd)
    check(len(icon) == 1 and files.get(icon[0], "").endswith(".ico") and icon[0] in listed_keys,
          "the setup project: the product's icon is a file it packages (%s)" % files.get(icon[0] if icon else "", "none"))
    check(len(banners) == 12 and all(s == "2" and files.get(v, "").endswith(".bmp") and v in listed_keys for s, v in banners),
          "the setup project: each of its %d dialogs shows the banner, a file it packages" % len(banners))
    # the banner itself: the size the dialogs are made for (another one is
    # stretched), uncompressed 24 bit as every version of Windows Installer
    # shows it
    try:
        with open(os.path.join(ROOT, "installer", "banner.bmp"), "rb") as f:
            head = f.read(54)
        import struct
        size = struct.unpack("<iiHHI", head[18:34]) if head[:2] == b"BM" and len(head) == 54 else None
    except OSError:
        size = None
    check(size == (500, 70, 1, 24, 0), "the banner is a 500 x 70 bitmap, 24 bit, uncompressed%s" % ("" if size else " - NOT readable"))

    # --- 5. nothing of Windows in the package
    # An entry that is neither packaged nor an excluded dependency is a
    # detected dependency somebody saved without excluding it: packaged.
    odd = sorted(e.get("SourcePath", "?") for k, e in entries.items() if k not in files and k not in excluded.values())
    programs_in = sorted(set(n for k in files for n in (entries[k].get("SourcePath", ""), entries[k].get("TargetName", ""))
                             if n.lower().endswith((".dll", ".exe", ".sys", ".ocx"))))
    check(not odd and not programs_in and len(entries) == len(files) + len(excluded),
          "the setup project packages no program or DLL besides the two outputs%s"
          % ((odd or programs_in) and " - but " + ", ".join(odd + programs_in) or ""))
    # the key of each program's output in the setup project, and who is
    # recorded as needing which file ("Hierarchy")
    outputs = dict((g.upper(), k) for k, g in re.findall(
        r'"\{5259A561-127C-4D43-A0A1-72F10C7B3BF8\}:(_[0-9A-F]+)"\s*\{[^{}]*?"OutputProjectGuid" = "8:(\{[0-9A-Fa-f-]+\})"', vd))
    owned = set(re.findall(r'"MsmKey" = "8:(_[0-9A-F]+)"\s*"OwnerKey" = "8:(_[0-9A-F]+)"', vd))
    wanted, missing = set(), []
    for name in names:
        p = proj[name]
        if p.kind != "Application":
            continue
        # what the linker is given by name, and what the sources of the
        # program and of the libraries it references ask for themselves
        libs = set(p.libs) | pragma_libs(p.sources + [s for r, _ in p.refs if r in proj for s in proj[r].sources])
        for lib in sorted(libs - LEFT_ALONE):
            dll = lib + ".dll"
            wanted.add(dll)
            key = excluded.get(dll)
            e = entries.get(key, {})
            if key is None or e.get("TargetName", "").lower() != dll or (key, outputs.get(p.guid)) not in owned:
                missing.append("%s of %s" % (dll, name))
    check(len(outputs) == 2 and wanted and not missing,
          "the setup project excludes the DLL of every import library the programs are linked with (%s)%s"
          % (", ".join(sorted(wanted)), missing and " - NOT " + ", ".join(missing) or ""))
    stale = sorted(set(excluded) - wanted)
    check(not stale, "and excludes nothing else: every exclusion has a program that imports the DLL%s"
          % (stale and " - NOT " + ", ".join(stale) or ""))

    # The linker and its flag (common.props). The flag must reach link.exe
    # and no other linker - an older lld-link fails on it - so it is added
    # where LinkToolExe is set, under the one condition, and nowhere else;
    # and both programs must get the file that does it.
    props = ET.parse(os.path.join(ROOT, "projects", "common.props")).getroot()
    hooks = [t for t in props.iter(NS + "Target") if t.get("BeforeTargets") == "Link"]
    tool = [e.text for t in hooks for e in t.iter(NS + "LinkToolExe")]
    opts = [e.text or "" for t in hooks for l in t.iter(NS + "Link") for e in l.iter(NS + "AdditionalOptions")]
    flag = "/DEPENDENTLOADFLAG:0x800"
    said = sum((e.text or "").count("DEPENDENTLOADFLAG") for e in props.iter()
               if e.tag in (NS + "AdditionalOptions", NS + "LinkToolExe", NS + "UseLldLink")) + \
           sum(v.count("DEPENDENTLOADFLAG") for e in props.iter() for k, v in e.attrib.items() if k != "Text")
    imported = [n for n in names if proj[n].kind == "Application" and
                any(e.get("Project") == "common.props"
                    for e in ET.parse(os.path.join(ROOT, "projects", n + ".vcxproj")).getroot().iter(NS + "Import"))]
    check(len(hooks) == 1 and "'$(WopiLinker)' != 'lld'" in (hooks[0].get("Condition") or "") and tool == ["link.exe"] and
          len(opts) == 1 and opts[0].split() == [flag, "%(Link.AdditionalOptions)"] and said == 1 and len(imported) == 2,
          "common.props: one target sets the linker to link.exe and gives it %s, under one condition that "
          "WopiLinker=lld switches off; both programs import it" % flag)
    # The worker's threads - LibreOffice's main thread among them, which
    # is where documents are converted - get the stack LibreOffice links
    # its own program with. The linker's default is a tenth of it.
    stack = [e.text for e in ET.parse(os.path.join(ROOT, "projects", "lokworker.vcxproj")).getroot()
             .iter(NS + "StackReserveSize")]
    check(stack == ["10000000"], "lokworker is linked with the stack of soffice.bin, 10000000 bytes %s" % stack)

    # --- 6. the dialogs
    # "All custom dialogs must precede the 'Installation Folder' dialog",
    # says Visual Studio when it builds the package. Each group of dialogs
    # (installation, administrative installation; start, progress, end)
    # begins with a key of this kind; within one, a lower sequence number
    # comes first.
    late = []
    for group in vd.split('"{DF760B10-853B-4699-99F2-AFF7185B4A62}:')[1:]:
        dialogs = re.findall(r'"Sequence" = "3:(\d+)"\s*"DisplayName" = "8:([^"]*)"\s*"UseDynamicProperties" = "11:\w+"\s*'
                             r'"IsDependency" = "11:\w+"\s*"SourcePath" = "8:[^"]*?(\w+)\.wid"', group)
        folder = [int(q) for q, _, wid in dialogs if wid in ("VsdFolderDlg", "VsdAdminFolderDlg")]
        late += [n.strip() for q, n, wid in dialogs if wid.startswith("VsdCustom") and folder and int(q) > min(folder)]
    check(len(vd.split('.wid"')) == 13 and not late,
          "the setup project: its 12 dialogs are there, and a dialog of its own comes before the folder dialog%s"
          % (late and " - NOT " + ", ".join(late) or ""))
    # The options of the setup. A field of a dialog sets a property of the
    # package, and that property is what an unattended installation names
    # on its command line (msiexec /i ... EXTERNALURL=...). Visual Studio
    # calls them EDITA1, EDITA2, ...; they have names that say what they
    # are. A field that is shown must not be left with a designer's name,
    # and the install action has to pass every option - under the old
    # names as well, and those first: wopisvc takes the last value that is
    # not empty, so a command line written for an older package still
    # means what it meant.
    fields = {}
    for dlg, body in re.findall(r'"DisplayName" = "8:(Textboxes\s+\(\w\))"(.*?)\n                    \}', vd, re.S):
        for n in "1234":
            prop = re.search(r'"Name" = "8:Edit%sProperty".*?"Value" = "8:(\w+)"' % n, body, re.S)
            shown = re.search(r'"Name" = "8:Edit%sVisible".*?"Value" = "3:(\d)"' % n, body, re.S)
            if prop and shown and shown.group(1) == "1":
                fields[prop.group(1)] = " ".join(dlg.split())
    want = {"EXTERNALURL": "Textboxes (A)", "ALLOWEDHOSTS": "Textboxes (A)", "CERTHASH": "Textboxes (A)",
            "PORT": "Textboxes (A)", "EDITING": "Textboxes (B)"}
    check(fields == want,
          "the setup project: the fields of its dialogs set properties with names of their own - EXTERNALURL, "
          "ALLOWEDHOSTS, CERTHASH, PORT, and EDITING for editing in the browser - and none that is shown has a "
          "name Visual Studio gave it %s" % sorted(fields.items()))
    args = re.findall(r'"Arguments" = "8:(install [^"]*)"', vd)
    check(args == ["install --external-url=[EDITA1] --allowed-hosts=[EDITA2] --cert=[EDITA3] --port=[EDITA4] "
                   "--external-url=[EXTERNALURL] --allowed-hosts=[ALLOWEDHOSTS] --cert=[CERTHASH] --port=[PORT] "
                   "--editing=[EDITING] --viewer-hosts=[ONLINEVIEWERHOSTS] --viewer-http=[ONLINEVIEWERHTTP]"],
          "the setup project: the installation passes every option to wopisvc, under the names the options had "
          "before 0.30 and then under their own, which count if they are given - and, from 0.30.570, the "
          "Online Viewers' hosts and their http setting, which have no field in a dialog %s" % args)
    # What the Welcome dialogs say. Two texts: the greeting, which is
    # Visual Studio's own and names the product by its property, and the
    # box below it - by default a threat of prosecution for copying, which
    # is the opposite of this product's licence, and once a text left over
    # from the project this one was started from. Both dialogs (the
    # installation and the administrative one) state the licence.
    said = re.findall(r'"Name" = "8:(CopyrightWarning|Welcome)"[^{}]*?"Setting" = "3:(\d)"\s*"Value" = "8:([^"]*)"', vd)
    wrong = sorted(set(n for n, setting, value in said
                       if not (n == "Welcome" and setting == "1" and value == "#1203") and
                       not (n == "CopyrightWarning" and setting == "2" and value.startswith("Open Office Online Server is") and
                            "GNU Lesser General Public License, version 2.1 or any later version" in value and
                            "COPYING.LESSER.txt" in value and
                            files.get("_F84F9984CE99A9CA3125020C208EBB48") == "../COPYING.LESSER")))
    check(len(said) == 4 and not wrong,
          "the setup project: both Welcome dialogs greet in Visual Studio's words and state the licence, whose text is packaged%s"
          % (wrong and " - NOT " + ", ".join(wrong) or ""))

    # --- 7. link closure, on Windows objects
    if "--objects" in sys.argv:
        objdir = sys.argv[sys.argv.index("--objects") + 1]
        nm = sys.argv[sys.argv.index("--nm") + 1] if "--nm" in sys.argv else "nm"
        defined, undefined = {}, {}
        for f in sorted(os.listdir(objdir)):
            if not f.endswith(".o"):
                continue
            d, u = set(), set()
            for line in subprocess.run([nm, os.path.join(objdir, f)], capture_output=True, text=True).stdout.splitlines():
                part = line.split()
                if len(part) == 2 and part[0] == "U":
                    u.add(part[1])
                elif len(part) == 3 and part[1] != "U" and part[1].isupper():
                    d.add(part[2])                 # an external definition
            defined[f[:-2]], undefined[f[:-2]] = d, u
        home = {}                                  # symbol -> the source that defines it
        for o in defined:
            for s in defined[o]:
                home.setdefault(s, o)
        all_sources = set(objname(s) for n in names for s in proj[n].sources)
        check(all_sources <= set(defined) and len(defined) > 0,
              "wincheck compiled every source a project names (%d objects)" % len(defined))
        for name in names:
            p = proj[name]
            if p.kind != "Application":
                continue
            # the libraries a program is linked with: those it references,
            # and those they reference
            libs, todo = [], [r for r, _ in p.refs]
            while todo:
                r = todo.pop()
                if r in proj and r not in libs:
                    libs.append(r)
                    todo += [x for x, _ in proj[r].refs]
            member = {}                            # symbol -> library member that has it
            for lib in libs:
                for s in proj[lib].sources:
                    for sym in defined.get(objname(s), ()):
                        member.setdefault(sym, objname(s))
            linked = set(objname(s) for s in p.sources if objname(s) in defined)
            have = set().union(*(defined[o] for o in linked)) if linked else set()
            need = set().union(*(undefined[o] for o in linked)) if linked else set()
            pulled = []
            while True:                            # what a linker does with a library
                more = sorted(set(member[s] for s in need - have if s in member) - linked)
                if not more:
                    break
                for o in more:
                    linked.add(o)
                    pulled.append(o)
                    have |= defined[o]
                    need |= undefined[o]
            lost = sorted((s, home[s]) for s in need - have if s in home)
            check(not lost, "%s links: nothing it needs is defined only in a source no project gives it "
                            "(%d own objects, %d taken from %s)%s"
                  % (name, len(p.sources), len(pulled), " and ".join(libs),
                     lost and " - MISSING: " + ", ".join("%s (in %s.c)" % x for x in lost[:8]) or ""))

    print("\n%d checks, %d failed" % (checks, fails))
    sys.exit(1 if fails else 0)

main()
