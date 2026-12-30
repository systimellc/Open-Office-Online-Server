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
#      src/worker, vmsrt_core the farm of vmsrt (base/vmsrt/src/farm*.c),
#      and the base library's base.vcxproj - which the server shares with
#      the mail client, and which its solution builds from base/projects -
#      the vmsrt sources and the modules of base/src/common the test build
#      uses;
#   2. every file a project names exists, spelt as it is named - Windows
#      does not tell upper from lower case, a checkout on Linux does;
#   3. no project compiles two sources with the same name (their objects
#      would be one file);
#   4. the wiring: references between the projects and the solution name
#      each other by the right GUIDs; the package is built after the
#      programs it packs, the wizard after the package it embeds;
#   4c. the language DLLs: wopiui.vcxproj makes one from the string table
#      of one language and from nothing else - no code, no entry point, no
#      library - into a folder of its own language; languages.vcxproj
#      builds it for each language of languages.props; the solution builds
#      that one, after BuildVersion and before the package;
#   5. what the package installs: the three programs, the two licences
#      - the programs', and the one of the VMSRT run-time in them -, the
#      icon and the farm's PowerShell module, and nothing else; that the
#      WiX project signs every program, DLL and PowerShell file of them,
#      and no other file; and that
#      every file of the tree that names a licence names the one of the
#      place it is in. Visual Studio's setup project added to the
#      package every DLL it found the programs to import, unless the project
#      excluded it: 0.2.390 was shipped with the build machine's bcrypt,
#      ncrypt, crypt32, winhttp and httpapi next to the programs - where
#      Windows looks first, and where no update reaches them. The WiX
#      package names its files one by one; this is where a sixth is
#      noticed. Its only DLLs are the language DLLs (Languages.wxs): one
#      for each language, in lang\<tag>\, all in the one feature. And the programs are linked so that they would not load
#      such a copy (common.props: link.exe with /DEPENDENTLOADFLAG) - which
#      nothing here can build, so the check is that the target is written
#      as its comment says: one place, one condition, for the linker and the
#      flag;
#   6. the settings pages of the package (Options.wxs): a field for every
#      setting in the wizard's order, a checkbox for each on/off one, under
#      each the wizard's help text, the rule for lists where there is a
#      list, Next writing what a box shows into its setting, the pages
#      linked from the licence to the ready page, and each box starting as
#      the command line, the registry or the default has it;
#   6b. the settings of an installation, in every place that names them.
#      A setting travels: wizard field -> property of the package ->
#      option of "wopisvc install" -> registry value. Five files spell out
#      that chain (wopisetup.c, Product.wxs, Options.wxs, setup.c, and the
#      installation guide, docs/INSTALL.md),
#      none of them is compiled against another, and a name that differs in
#      one of them is not an error anywhere: the setting is dropped, and the
#      server is installed with a default nobody chose. So: the package's
#      command line has each option once; its options are exactly those
#      setup.c reads; its properties are exactly the wizard's fields, and
#      the package declares each; a checkbox of the wizard starts as the
#      default setup.c writes; the guide lists every property. And a property
#      named after a placeholder of Visual Studio's dialog templates
#      (EDITA1 ...), whose value was "1", stays out.
#   6c. every XML file Windows tools read is well-formed, read by a strict
#      parser: the WiX compiler refuses a file with two hyphens inside a
#      comment (Product.wxs had them, and was never built), Visual Studio
#      a project file. And the WiX project names an output directory,
#      without which its targets build nothing. The wizard is built as
#      OpenOfficeOnlineServer.exe, and asks for administrator rights itself.
#   6d. the numbers of a build reach everything that is built from it. The
#      programs and the package get them from version.h: the WiX project
#      reads version and ProductCode from it when it builds, and the
#      wizard's resource script includes it. The two patterns the WiX
#      project reads with are applied here to the file.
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
#      And no program takes a member of base/src/crypto - the mail
#      client's cryptography, in the base library, which the server does
#      not use and which has not been reviewed for it.
#
#   python3 -I check_projects.py [--objects DIR --nm TOOL]

import glob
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

def rel(path, where="projects"):
    """A path as a project writes it (relative to its directory, where:
    projects/ or base/projects/, backslashes) -> relative to the root of
    the tree, with slashes."""
    return os.path.normpath(os.path.join(where, path.replace("\\", "/"))).replace(os.sep, "/")

# the projects of the solution's C code, and the directory each is in: the
# server's four, and the base library's static library
WHERE = {"base": "base/projects"}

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
        self.where = WHERE.get(name, "projects")
        tree = ET.parse(os.path.join(ROOT, self.where, name + ".vcxproj")).getroot()
        self.guid = tree.find(".//%sProjectGuid" % NS).text.upper()
        self.kind = tree.find(".//%sConfigurationType" % NS).text
        self.sources = [rel(e.get("Include"), self.where) for e in tree.iter(NS + "ClCompile") if e.get("Include")]
        self.named = self.sources + [rel(e.get("Include"), self.where) for tag in ("ClInclude", "ResourceCompile", "None")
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

def main():
    # BuildVersion.vcxproj is no C project: it compiles nothing and stamps
    # the build's version numbers (checked under 4b); languages.vcxproj and
    # wopiui.vcxproj compile nothing either and make the language DLLs
    # (4c)
    names = sorted(os.path.splitext(f)[0] for f in os.listdir(os.path.join(ROOT, "projects"))
                   if f.endswith(".vcxproj") and f not in ("BuildVersion.vcxproj", "languages.vcxproj",
                                                            "wopiui.vcxproj"))
    if not check(names == ["lokworker", "vmsrt_core", "wopicore", "wopisvc"], "the four C projects are there %s" % names):
        return
    names = ["base"] + names
    if not check(os.path.isfile(os.path.join(ROOT, "base", "projects", "base.vcxproj")),
                 "the base library's project is there (base/projects/base.vcxproj)"):
        return
    proj = dict((n, Project(n)) for n in names)

    # --- 1. each project has its part of the tree
    with open(os.path.join(HERE, "Makefile")) as f:
        make = f.read()
    vmsrt = sorted(os.path.normpath(os.path.join("test", p)).replace(os.sep, "/")
                   for p in re.search(r"(?m)^VMSRT\s*=\s*(.*)$", make).group(1).split())
    farm = sorted(p for p in c_files("base/vmsrt/src") if os.path.basename(p).startswith("farm"))
    for name, want, what in (("wopicore", c_files("src/common"), "every source in src/common"),
                             ("wopisvc", c_files("src/win"), "every source in src/win"),
                             ("lokworker", c_files("src/worker"), "every source in src/worker"),
                             ("vmsrt_core", farm, "the farm of vmsrt (base/vmsrt/src/farm*.c)"),
                             ("base", vmsrt + c_files("base/src/common"),
                              "the vmsrt sources and the base modules the test build uses")):
        missing = sorted(set(want) - set(proj[name].sources))
        check(not missing, "%s compiles %s%s" % (name, what, missing and " - NOT " + ", ".join(missing) or ""))
    extra = sorted(set(proj["wopicore"].sources) - set(c_files("src/common")))
    check(not extra, "wopicore compiles nothing else: what the tests cover is what Windows gets%s"
          % (extra and " - but " + ", ".join(extra) or ""))
    extra = sorted(set(proj["vmsrt_core"].sources) - set(farm))
    check(not extra, "vmsrt_core compiles the farm and nothing else: the core of vmsrt is in the base library, and "
                     "one source in two libraries of one program is one symbol defined twice%s"
          % (extra and " - but " + ", ".join(extra) or ""))
    in_base = set(proj["base"].sources)
    twice = sorted(s for n in names if n != "base" for s in proj[n].sources if s in in_base)
    check(not twice, "no project of the server compiles a source of the base library again%s"
          % (twice and " - but " + ", ".join(twice) or ""))
    apps = [n for n in names if proj[n].kind == "Application"]
    unlinked = [n for n in apps if "base" not in [r for r, _ in proj[n].refs]]
    check(apps and not unlinked, "each program links the base library (a reference to base.vcxproj)%s"
          % (unlinked and " - NOT " + ", ".join(unlinked) or ""))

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
    # the entropy daemon (base/entropyd): a program of the base library's
    # tree, built by this solution as well, because the package installs it
    entd = ET.parse(os.path.join(ROOT, "base", "projects", "entropyd.vcxproj")).getroot()
    entd_guid = (entd.find(".//%sProjectGuid" % NS).text or "").upper()
    entd_kind = entd.find(".//%sConfigurationType" % NS).text
    entd_refs = [(os.path.basename(e.get("Include").replace("\\", "/")), (e.find(NS + "Project").text or "").upper())
                 for e in entd.iter(NS + "ProjectReference")]
    check(all(listed.get("%s/%s.vcxproj" % (proj[n].where, n)) == proj[n].guid for n in names) and
          "installer/wix/WopiServerSetupWix.wixproj" in listed and
          "installer/wrapper/wopisetup.vcxproj" in listed and "projects/BuildVersion.vcxproj" in listed and
          "projects/languages.vcxproj" in listed and listed.get("base/projects/entropyd.vcxproj") == entd_guid and
          len(listed) == 10,
          "the solution lists the four C projects, the base library, the entropy daemon, the language DLLs, the "
          "package (WiX), the wizard, and BuildVersion - and no other package: the Visual Studio setup project is "
          "retired")
    # ... into the directory the package takes its programs from: both
    # property sheets put a program below the solution's bin directory
    def outdirs(path):
        return [e.text for e in ET.parse(os.path.join(ROOT, *path)).getroot().iter(NS + "OutDir")]
    with open(os.path.join(ROOT, "base", "Base.sln"), encoding="utf-8-sig") as f:
        base_sln = f.read()
    check(entd_kind == "Application" and entd_refs == [("base.vcxproj", proj["base"].guid)] and
          outdirs(("projects", "common.props")) == outdirs(("base", "projects", "common.props")) ==
          ["$(SolutionDir)bin\\$(Platform)\\$(Configuration)\\"] and entd_guid in base_sln.upper(),
          "the entropy daemon is a program that links the base library, built to where the server's programs are "
          "built (bin\\x64\\<configuration> of the solution it is built by), and still a project of Base.sln")
    # --- 4b. the version numbers of a build come first. BuildVersion
    # stamps them in its pre-build step; every other project depends on it,
    # so nothing is compiled or packaged before - also when projects are
    # built in parallel. (Visual Studio and MSBuild order by these
    # dependencies, not by the order of the file.)
    bv = ET.parse(os.path.join(ROOT, "projects", "BuildVersion.vcxproj")).getroot()
    bv_guid = (bv.find(".//%sProjectGuid" % NS).text or "").upper()
    bv_kind = bv.find(".//%sConfigurationType" % NS).text
    bv_event = [e.text for e in bv.iter(NS + "Command") if e.text]
    bv_fast = [e.text for e in bv.iter(NS + "DisableFastUpToDateCheck")]
    check(listed.get("projects/BuildVersion.vcxproj") == bv_guid and bv_kind == "Utility" and
          not list(bv.iter(NS + "ClCompile")) and bv_fast == ["true"] and
          bv_event == ['powershell -NoProfile -ExecutionPolicy Bypass -File '
                       '"$(MSBuildThisFileDirectory)..\\tools\\Set-BuildVersion.ps1" -PreBuild'],
          "BuildVersion compiles nothing, runs Set-BuildVersion.ps1 -PreBuild before it builds, and is never "
          "skipped as up to date")
    deps = {}
    for m in re.finditer(r'(?ms)^Project\("\{[0-9A-Fa-f-]+\}"\) = "[^"]+", "([^"]+)", "\{[0-9A-Fa-f-]+\}"\n(.*?)^EndProject$',
                         sln.replace("\r\n", "\n")):
        deps[m.group(1).replace("\\", "/")] = set(g.upper() for g in re.findall(r"(\{[0-9A-Fa-f-]+\}) = ", m.group(2)))
    late = sorted(p for p in listed if p != "projects/BuildVersion.vcxproj" and bv_guid not in deps.get(p, set()))
    check(len(deps) == 10 and not late,
          "every other project of the solution depends on BuildVersion%s" % (late and " - NOT " + ", ".join(late) or ""))
    programs = set(proj[n].guid for n in names if proj[n].kind == "Application") | {entd_guid}
    check(deps.get("installer/wix/WopiServerSetupWix.wixproj", set()) >= programs and len(programs) == 3 and
          deps.get("installer/wrapper/wopisetup.vcxproj", set()) >= {listed.get("installer/wix/WopiServerSetupWix.wixproj")},
          "the package is built after the three programs it packs - the service, the worker, the entropy daemon -, "
          "the wizard after the package it embeds")
    # Visual Studio names a project after its file, and a solution holds
    # no two projects of one name. A solution file written by hand can say
    # otherwise and is then not what Visual Studio would have written.
    called = [(m.group(1), os.path.splitext(os.path.basename(m.group(2).replace("\\", "/")))[0])
              for m in re.finditer(r'(?m)^Project\("\{[0-9A-Fa-f-]+\}"\) = "([^"]+)", "([^"]+)", "\{[0-9A-Fa-f-]+\}"', sln)]
    misnamed = sorted("%s (file %s)" % c for c in called if c[0] != c[1])
    check(len(called) == 10 and not misnamed and len(set(n.lower() for n, _ in called)) == 10,
          "each project is listed under the name of its file, and no two have the same%s"
          % (misnamed and " - NOT " + ", ".join(misnamed) or ""))

    # --- 4c. the language DLLs. A DLL with code in it, or one that imports
    # a library, would be one more program in the package - loaded as data
    # it would not run, but nothing would show that it is there. So the
    # project gives the linker the compiled string table and nothing else:
    # no source, no entry point, no default library. Each language its own
    # folder (the names are the same, the folder is the language) and its
    # own intermediate folder, so that the languages can be built side by
    # side. languages.vcxproj builds it once for each language of the
    # generated list, and the solution builds that project, not this one.
    lp = ET.parse(os.path.join(ROOT, "projects", "languages.vcxproj")).getroot()
    ui = ET.parse(os.path.join(ROOT, "projects", "wopiui.vcxproj")).getroot()
    def texts(root, tag):
        return [(e.text or "") for e in root.iter(NS + tag)]
    ui_guid = (ui.find(".//%sProjectGuid" % NS).text or "").upper()
    lp_guid = (lp.find(".//%sProjectGuid" % NS).text or "").upper()
    check(texts(ui, "ConfigurationType") == ["DynamicLibrary"] and not list(ui.iter(NS + "ClCompile")) and
          [e.get("Include") for e in ui.iter(NS + "ResourceCompile") if e.get("Include")] ==
          ["..\\lang\\rc\\$(WopiLang).rc"] and
          texts(ui, "NoEntryPoint") == ["true"] and texts(ui, "IgnoreAllDefaultLibraries") == ["true"] and
          texts(ui, "AdditionalDependencies") == [""] and texts(ui, "TargetName") == ["wopiui"] and
          texts(ui, "TargetMachine") == ["MachineX64"] and texts(ui, "WopiResourceOnly") == ["true"] and
          texts(ui, "OutDir") == ["$(SolutionDir)bin\\$(Platform)\\$(Configuration)\\lang\\$(WopiLang)\\"] and
          "$(WopiLang)" in "".join(texts(ui, "IntDir")) and
          [e.get("Project") for e in ui.iter(NS + "Import") if e.get("Project") == "common.props"] == ["common.props"],
          "wopiui.vcxproj: a DLL of one language's string table and nothing else (no source, no entry point, no "
          "library), for x64 (no object names the machine), in lang\\<tag>\\, built with the settings and the "
          "signature of every program but /DEPENDENTLOADFLAG (WopiResourceOnly)")
    msb = [e for e in lp.iter(NS + "MSBuild")]
    props = ET.parse(os.path.join(ROOT, "projects", "languages.props")).getroot()
    tags = [e.get("Include") for e in props.iter(NS + "WopiLanguage")]
    rcs = sorted(f[:-3] for f in os.listdir(os.path.join(ROOT, "lang", "rc")) if f.endswith(".rc"))
    check(texts(lp, "ConfigurationType") == ["Utility"] and texts(lp, "DisableFastUpToDateCheck") == ["true"] and
          [e.get("Project") for e in lp.iter(NS + "Import") if e.get("Project") == "languages.props"] ==
          ["languages.props"] and len(msb) == 2 and
          all(m.get("Projects", "").startswith("@(") and m.get("BuildInParallel") == "true" and
              "SolutionDir=$(SolutionDir)" in m.get("Properties", "") for m in msb) and
          sorted(m.get("Targets") for m in msb) == ["Build", "Clean"] and
          "WopiLang=%(WopiLanguage.Identity)" in "".join(texts(lp, "AdditionalProperties")) and
          sorted(tags) == rcs and len(tags) == len(set(tags)) and "en-US" not in tags,
          "languages.vcxproj builds and cleans wopiui.vcxproj for each language of languages.props, which are "
          "the languages with a string table (%d), English not among them: the program has it" % len(tags))
    check(ui_guid not in listed.values() and listed.get("projects/languages.vcxproj") == lp_guid and
          bv_guid in deps.get("projects/languages.vcxproj", set()) and
          lp_guid in deps.get("installer/wix/WopiServerSetupWix.wixproj", set()),
          "the solution builds the languages through languages.vcxproj, after BuildVersion (the DLLs carry the "
          "build's version) and before the package that installs them")

    # --- 5. what the package installs: the product's files, nothing of Windows
    def read(*parts):
        with open(os.path.join(ROOT, *parts), encoding="utf-8-sig") as f:
            return f.read()
    W = "{http://schemas.microsoft.com/wix/2006/wi}"
    wxs = read("installer", "wix", "Product.wxs")
    try:
        wix = ET.fromstring(wxs.encode("utf-8"))
    except ET.ParseError as e:
        wix = ET.fromstring(b'<Wix xmlns="http://schemas.microsoft.com/wix/2006/wi"/>')
        check(False, "Product.wxs is well-formed XML - NOT: %s" % e)
    files = dict((e.get("Name"), e.get("Source")) for e in wix.iter(W + "File"))
    want_files = {"wopisvc.exe": "$(var.BinDir)\\wopisvc.exe", "lokworker.exe": "$(var.BinDir)\\lokworker.exe",
                  "entropyd.exe": "$(var.BinDir)\\entropyd.exe",
                  "COPYING.txt": "$(var.RepoRoot)\\COPYING",
                  "COPYING.LESSER.txt": "$(var.RepoRoot)\\base\\vmsrt\\COPYING.LESSER",
                  "systime.ico": "$(var.InstallerDir)\\systime.ico",
                  "WopiFarm.psm1": "$(var.PsModuleDir)\\WopiFarm.psm1", "WopiFarm.psd1": "$(var.PsModuleDir)\\WopiFarm.psd1"}
    check(files == want_files and len(list(wix.iter(W + "File"))) == 8,
          "the package installs the three programs - the service, the worker, the entropy daemon -, the licences "
          "of the programs and of the VMSRT run-time in them, the icon and the PowerShell module of the farm, and "
          "nothing else - no "
          "DLL of Windows as a copy from the build machine (0.2.390 shipped five) %s" % sorted(files))
    # The programs are under the GNU General Public License 3, and the
    # VMSRT run-time they are linked with is under the Lesser one (README,
    # "Licence"). The two texts the package installs are looked at where
    # they are packed from: a text under the other one's name would be
    # installed, and accepted on the licence page, without anything else
    # noticing. The three copies of the first - the tree's, the base
    # library's, the daemon's - are one text. And the package says which
    # licence is whose where an administrator sees it, in its properties.
    gpl = read("COPYING")
    lgpl = read("base", "vmsrt", "COPYING.LESSER")
    packed = [e.get("Comments") for e in wix.iter(W + "Package")]
    check("GNU GENERAL PUBLIC LICENSE" in gpl[:200] and "Version 3" in gpl[:200] and
          "GNU LESSER GENERAL PUBLIC LICENSE" in lgpl[:200] and "Version 2.1" in lgpl[:200] and
          gpl == read("base", "COPYING") == read("base", "entropyd", "COPYING") and
          len(packed) == 1 and "GPL-3.0-only" in packed[0].split(";")[0] and
          "VMSRT" in packed[0].split(";")[-1] and "LGPL-2.1-or-later" in packed[0].split(";")[-1],
          "the programs' licence, the GNU General Public License 3, and that of the VMSRT run-time in them, the "
          "GNU Lesser General Public License 2.1, are the texts installed beside them, and the package names both "
          "%s" % packed)
    # Every file that names its licence names the one of the place it is
    # in: base/vmsrt the Lesser licence, everything else the programs'.
    # The line is one a person copies with the head of a file - a source
    # moved into vmsrt, or taken out of it for another module, would keep
    # the notice of where it came from, and what the tree says of itself
    # would no longer be one thing. Every C source and header has the
    # line; what is built into the programs says under which licence.
    # (The identifier is put together here so that this file, which has to
    # spell both, is not found by its own search. Not read: what a build
    # or a run of the tools leaves behind - the build directories, and
    # Python's compiled copies of the tools, which keep the text of the
    # tool they were made from until it runs again.)
    spdx = re.compile("SPDX-License-" + r"Identifier: ([A-Za-z0-9.+-]+)")
    misnamed, unnamed, named = [], [], 0
    for at, subs, names_ in os.walk(ROOT):
        subs[:] = [s for s in subs if s not in (".git", "node_modules", "__pycache__") and not s.startswith("build")]
        for f in sorted(names_):
            path = os.path.relpath(os.path.join(at, f), ROOT).replace(os.sep, "/")
            ids = set(spdx.findall(open(os.path.join(at, f), encoding="utf-8", errors="replace").read()))
            want = "LGPL-2.1-or-later" if path.startswith("base/vmsrt/") else "GPL-3.0-only"
            named += bool(ids)
            if ids - {want}:
                misnamed.append("%s (%s)" % (path, ", ".join(sorted(ids))))
            if not ids and f.endswith((".c", ".h")):
                unnamed.append(path)
    check(named > 300 and not misnamed and not unnamed,
          "every file that names a licence names the one of its place - LGPL-2.1-or-later in base/vmsrt, "
          "GPL-3.0-only everywhere else -, and every C source and header names one (%d files)%s"
          % (named, (misnamed or unnamed) and " - NOT " + "; ".join(misnamed + ["no licence: " + u for u in unnamed])
             or ""))
    # the module where Windows PowerShell finds it by its name, packed from
    # the copy the WiX project signs - never from the sources
    dirs = dict((d.get("Id"), d) for d in wix.iter(W + "Directory"))
    mod = dirs.get("WopiFarmModuleDir")
    chain = []
    for did in ("ProgramFiles64Folder", "WindowsPowerShellDir", "PsModulesDir", "WopiFarmModuleDir"):
        chain.append(dirs.get(did) is not None)
    nested = (mod is not None and all(chain) and
              mod in list(dirs["PsModulesDir"]) and dirs["PsModulesDir"] in list(dirs["WindowsPowerShellDir"]) and
              dirs["WindowsPowerShellDir"] in list(dirs["ProgramFiles64Folder"]) and
              [dirs[i].get("Name") for i in ("WindowsPowerShellDir", "PsModulesDir", "WopiFarmModuleDir")] ==
              ["WindowsPowerShell", "Modules", "WopiFarm"])
    wixproj_text = read("installer", "wix", "WopiServerSetupWix.wixproj")
    wixproj = ET.fromstring(wixproj_text.encode("utf-8"))
    copies = [(c.get("SourceFiles"), c.get("DestinationFolder")) for t in wixproj.iter(NS + "Target")
              if t.get("Name") == "WopiPowerShellModule" for c in t.iter(NS + "Copy")]
    sources = [i.get("Include") for i in wixproj.iter(NS + "WopiPsModuleFile")]
    check(nested and copies == [("@(WopiPsModuleFile)", "$(WopiPsModuleDir)")] and
          sources == [";".join("$(MSBuildThisFileDirectory)..\\powershell\\WopiFarm\\" + n
                               for n in ("WopiFarm.psm1", "WopiFarm.psd1"))] and
          "PsModuleDir=$(WopiPsModuleDir)" in wixproj_text and
          all(exists_exactly("installer/powershell/WopiFarm/" + n) for n in ("WopiFarm.psm1", "WopiFarm.psd1")),
          "the PowerShell module goes to %ProgramFiles%\\WindowsPowerShell\\Modules\\WopiFarm, packed from the copy "
          "the WiX project makes and signs (targets WopiPowerShellModule, WopiSignPacked)")
    # What the package packs is what its project signs, in one call (the
    # target WopiSignPacked says why it is one). The list of that call is
    # written by hand for the programs and the module, and by the list of
    # the languages for the DLLs; the package's two sources say what is
    # packed. A program added to one and not to the other would be shipped
    # unsigned - found here, and by the pipeline's look into the package.
    packed = []
    for item in (i for t in wixproj.iter(NS + "Target") if t.get("Name") == "WopiSignPacked"
                 for i in t.iter(NS + "WopiPacked")):
        for part in item.get("Include", "").split(";"):
            each = re.fullmatch(r"@\(WopiLanguage->'([^']*)'\)", part)
            packed += [each.group(1).replace("%(Identity)", t) for t in tags] if each else [part]
    packs = []
    for name in ("Product.wxs", "Languages.wxs"):
        try:
            root = ET.fromstring(read("installer", "wix", name).encode("utf-8"))
        except ET.ParseError:
            root = ET.fromstring(b'<Wix xmlns="http://schemas.microsoft.com/wix/2006/wi"/>')
        packs += [f.get("Source", "").replace("$(var.BinDir)", "$(BinDir)").replace("$(var.PsModuleDir)",
                                                                                     "$(WopiPsModuleDir)")
                  for f in root.iter(W + "File")
                  if os.path.splitext(f.get("Source", ""))[1].lower() in (".exe", ".dll", ".psm1", ".psd1", ".ps1")]
    imports = [i.get("Project") for i in wixproj.iter(NS + "Import")]
    check(sorted(packed) == sorted(packs) and len(packed) == len(set(packed)) == 5 + len(tags) and
          imports[0] == "$(MSBuildThisFileDirectory)..\\..\\projects\\languages.props",
          "the WiX project signs what the package packs, no file more and none less: the three programs, the "
          "two files of the module and a DLL for each language of languages.props (%d files; target "
          "WopiSignPacked)" % len(packed))
    feature = [c.get("Id") for f in wix.iter(W + "Feature") for c in f.iter(W + "ComponentRef")]
    comps = [c.get("Id") for c in wix.iter(W + "Component")]
    check(sorted(feature) == sorted(comps) and len(comps) == 8 and
          all(c.get("Win64") == "yes" and c.get("Guid") == "*" for c in wix.iter(W + "Component")),
          "each file is a 64-bit component of its own, with a code WiX derives from its path, and all of them are "
          "in the one feature")
    # the language DLLs: Languages.wxs, which mk_lang.py makes (its --check
    # sees that it is what the catalogs make); here, that it installs what
    # languages.vcxproj builds, where the service looks, in the one feature
    try:
        langs = ET.parse(os.path.join(ROOT, "installer", "wix", "Languages.wxs")).getroot()
    except ET.ParseError as e:
        langs = ET.fromstring(b'<Wix xmlns="http://schemas.microsoft.com/wix/2006/wi"/>')
        check(False, "Languages.wxs is well-formed XML - NOT: %s" % e)
    lang_dir = [d for d in langs.iter(W + "Directory") if d.get("Id") == "LangDir"]
    placed = []
    for d in (lang_dir[0] if lang_dir else []):
        fs = [(f.get("Name"), f.get("Source"), f.get("KeyPath")) for f in d.iter(W + "File")]
        cs = [(c.get("Win64"), c.get("Guid")) for c in d.iter(W + "Component")]
        placed.append((d.get("Name"), fs, cs))
    want = [(t, [("wopiui.dll", "$(var.BinDir)\\lang\\%s\\wopiui.dll" % t, "yes")], [("yes", "*")]) for t in tags]
    group = [c.get("Id") for g in langs.iter(W + "ComponentGroup") if g.get("Id") == "cg_languages"
             for c in g.iter(W + "ComponentRef")]
    lang_comps = [c.get("Id") for c in langs.iter(W + "Component")]
    check(len(lang_dir) == 1 and lang_dir[0].get("Name") == "lang" and placed == want and
          sorted(group) == sorted(lang_comps) and len(lang_comps) == len(tags) and
          [d.get("Id") for d in langs.iter(W + "DirectoryRef")] == ["INSTALLFOLDER"] and
          [g.get("Id") for f in wix.iter(W + "Feature") for g in f.iter(W + "ComponentGroupRef")] == ["cg_languages"],
          "the package installs each language DLL as lang\\<tag>\\wopiui.dll below the program, a 64-bit "
          "component of its own, all of them in the one feature (%d)" % len(placed))
    # what the package and its dialogs take from installer/: they must be
    # there, spelt that way - the WiX linker stops at a missing one, on the
    # build machine
    pictures = dict((v.get("Id"), v.get("Value")) for v in wix.iter(W + "WixVariable"))
    taken = [s.replace("$(var.InstallerDir)\\", "installer/") for s in list(want_files.values()) + list(pictures.values())
             if s.startswith("$(var.InstallerDir)\\")]
    gone = sorted(t for t in taken if not exists_exactly(t.replace("\\", "/")))
    check(sorted(pictures) == ["WixUIBannerBmp", "WixUIDialogBmp", "WixUILicenseRtf"] and len(taken) == 4 and not gone,
          "the banner, the picture of the first and last page, and the licence of the dialogs are files of "
          "installer/ that exist%s" % (gone and " - NOT " + ", ".join(gone) or ""))
    # The licence page: Rich Text, the programs' licence, and in front of
    # it the names the two licences are installed under. The page sends
    # its reader to those files, so they have to be the files the package
    # has. (That the page is COPYING line for line is
    # tools/mk_license.py --check, which make check runs.)
    licence = read("installer", "license.rtf")
    check(licence.startswith("{\\rtf1") and "GNU GENERAL PUBLIC LICENSE\\par" in licence and
          "Version 3, 29 June 2007\\par" in licence and "LESSER GENERAL PUBLIC LICENSE\\par" not in licence and
          all(name in licence and (name == "VMSRT" or name in files)
              for name in ("COPYING.txt", "COPYING.LESSER.txt", "VMSRT")),
          "the licence page shows the programs' licence, the GPL 3, as RTF, and names the VMSRT run-time's and "
          "the two files the package installs")
    import struct
    def bmp(name):
        try:
            with open(os.path.join(ROOT, "installer", name), "rb") as f:
                head = f.read(54)
        except OSError:
            return None
        return struct.unpack("<iiHHI", head[18:34]) if head[:2] == b"BM" and len(head) == 54 else None
    # uncompressed 24 bit, as every version of Windows Installer shows it;
    # the banner the size it has always had, the dialog picture WiX's size
    check(bmp("banner.bmp") == (500, 70, 1, 24, 0) and bmp("dialog.bmp") == (493, 312, 1, 24, 0),
          "the banner is a 500 x 70 bitmap and the dialog picture 493 x 312, 24 bit, uncompressed")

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
    # ... and not to a DLL without code (WopiResourceOnly, the language
    # DLLs): it imports nothing, and link.exe cannot store the flag in an
    # image without the C runtime's load configuration (LNK4266)
    groups = [g.get("Condition") for t in hooks for g in t.iter(NS + "ItemGroup")
              if list(g.iter(NS + "AdditionalOptions"))]
    resource_only = sorted(f for f in os.listdir(os.path.join(ROOT, "projects")) if f.endswith(".vcxproj") and
                           [e.text for e in ET.parse(os.path.join(ROOT, "projects", f)).getroot()
                            .iter(NS + "WopiResourceOnly")] == ["true"])
    check(len(hooks) == 1 and "'$(WopiLinker)' != 'lld'" in (hooks[0].get("Condition") or "") and tool == ["link.exe"] and
          len(opts) == 1 and opts[0].split() == [flag, "%(Link.AdditionalOptions)"] and said == 1 and len(imported) == 2 and
          groups == ["'$(WopiResourceOnly)' != 'true'"] and resource_only == ["wopiui.vcxproj"],
          "common.props: one target sets the linker to link.exe and gives it %s, under one condition that "
          "WopiLinker=lld switches off; both programs import it; the language DLLs, which import nothing, link "
          "without it" % flag)
    # The wizard does not import common.props (it may use the C runtime),
    # so it repeats the linker step: link.exe under the same condition -
    # lld-link prints some 360 warnings about the debug records of the
    # static C runtime the wizard is linked with - and without the flag,
    # which nothing it imports needs (wopisetup.vcxproj says why)
    wiz = ET.parse(os.path.join(ROOT, "installer", "wrapper", "wopisetup.vcxproj")).getroot()
    wiz_hooks = [t for t in wiz.iter(NS + "Target") if t.get("BeforeTargets") == "Link"]
    wiz_tool = [e.text for t in wiz_hooks for e in t.iter(NS + "LinkToolExe")]
    wiz_flag = sum((e.text or "").count("DEPENDENTLOADFLAG") for e in wiz.iter())
    wiz_common = [e.get("Project") for e in wiz.iter(NS + "Import") if (e.get("Project") or "").endswith("common.props")]
    check(len(wiz_hooks) == 1 and (wiz_hooks[0].get("Condition") or "") == "'$(WopiLinker)' != 'lld'" and
          wiz_tool == ["link.exe"] and wiz_flag == 0 and not wiz_common,
          "the wizard, which does not import common.props, is linked with link.exe too, under the same "
          "condition, and without the flag")
    # The worker's threads - LibreOffice's main thread among them, which
    # is where documents are converted - get the stack LibreOffice links
    # its own program with. The linker's default is a tenth of it.
    stack = [e.text for e in ET.parse(os.path.join(ROOT, "projects", "lokworker.vcxproj")).getroot()
             .iter(NS + "StackReserveSize")]
    check(stack == ["10000000"], "lokworker is linked with the stack of soffice.bin, 10000000 bytes %s" % stack)

    # --- 6b. the settings, in every place that names them
    setup_c, wincfg_c = read("src", "win", "setup.c"), read("src", "win", "wincfg.c")
    wizard_c, guide = read("installer", "wrapper", "wopisetup.c"), read("docs", "INSTALL.md")
    # wopisvc install: the option names parse_opts compares with
    body = re.search(r"\nstatic int parse_opts\(.*?\n}\n", setup_c, re.S)
    known = sorted(re.findall(r'static const \$DESCRIPTOR\(o_\w+, "([a-z0-9-]+)"\);', body.group(0))) if body else []
    # the command line the package builds: SetRunInstall joins the parts
    # that the SetInstallArgs<n> actions put into WopiInstallArgs<n>
    # (Product.wxs says why it comes in parts)
    acts = dict((e.get("Id"), e) for e in wix.iter(W + "CustomAction"))
    run = [acts["SetRunInstall"].get("Value")] if "SetRunInstall" in acts else []
    head = '"[#fil_wopisvc]" install '
    nparts = len([a for a in acts if re.fullmatch(r"SetInstallArgs\d+", a)])
    joined = head + " ".join("[WopiInstallArgs%d]" % i for i in range(1, nparts + 1))
    part_ok = all(acts.get("SetInstallArgs%d" % i) is not None and
                  acts["SetInstallArgs%d" % i].get("Property") == "WopiInstallArgs%d" % i and
                  acts["SetInstallArgs%d" % i].get("Execute") == "immediate" for i in range(1, nparts + 1))
    full = " ".join(acts["SetInstallArgs%d" % i].get("Value") or "" for i in range(1, nparts + 1)) if part_ok else ""
    pairs = re.findall(r"--([a-z0-9-]+)=\[([A-Z0-9_]+)\]", full)
    line = " ".join("--%s=[%s]" % p for p in pairs)
    check(len(run) == 1 and nparts > 0 and part_ok and run[0] == joined and full == line and len(pairs) > 20 and
          len(set(o for o, _ in pairs)) == len(pairs) == len(set(q for _, q in pairs)),
          "the package runs the quoted wopisvc.exe with \"install\" and %d options, each once, each with a property "
          "of its own, nothing quoted and nothing else - joined from %d parts" % (len(pairs), nparts))
    # each part set before the line is put together, and all of it only
    # where the package is not being removed; in the order the line has them
    order = [c.get("Action") for c in wix.iter(W + "Custom")]
    conds = dict((c.get("Action"), (c.text or "").strip()) for c in wix.iter(W + "Custom"))
    chain = ["SetInstallArgs%d" % i for i in range(1, nparts + 1)] + ["SetRunInstall", "RunInstall"]
    after = dict((c.get("Action"), c.get("After")) for c in wix.iter(W + "Custom"))
    check(nparts and all(a in order for a in chain) and
          all(after.get(chain[i]) == chain[i - 1] for i in range(1, len(chain))) and
          after.get(chain[0]) == "InstallFiles" and all(conds.get(a) == "NOT REMOVE" for a in chain),
          "the parts are set one after the other after InstallFiles, then the line, then wopisvc install - each only "
          "when the package is not being removed")
    # ICE03: the Target column of the CustomAction table - a property-setting
    # action's value (CustomAction or SetProperty) - holds at most 255
    # characters; a longer one overflows (the light linker warns, LGHT1076).
    # Every WiX source of the package is looked at.
    long_targets = []
    for wxs in sorted(glob.glob(os.path.join(ROOT, "installer", "wix", "*.wxs"))):
        for e in ET.parse(wxs).getroot().iter():
            if e.tag in (W + "CustomAction", W + "SetProperty") and len(e.get("Value") or "") > 255:
                long_targets.append("%s %s (%d)" % (os.path.basename(wxs), e.get("Id"), len(e.get("Value"))))
    check(not long_targets,
          "no custom action's value in the package's WiX sources is longer than the 255 characters of the "
          "CustomAction table's Target column (ICE03)%s" % (long_targets and " - NOT " + ", ".join(long_targets) or ""))
    placeholders = sorted(q for _, q in pairs if re.match(r"(EDIT|CHECKBOX|BUTTON)[A-Z]\d", q))
    check(pairs and not placeholders,
          "no option is passed a property named like a placeholder of Visual Studio's dialog templates - those "
          "held the value \"1\"%s" % (placeholders and " - NOT " + ", ".join(placeholders) or ""))
    options = sorted(o for o, _ in pairs)
    check(known and options == known,
          "the package passes exactly the options \"wopisvc install\" reads (setup.c, parse_opts)%s"
          % (options != known and " - only in the package: %s; only in setup.c: %s"
             % (", ".join(sorted(set(options) - set(known))) or "none", ", ".join(sorted(set(known) - set(options))) or "none") or ""))
    props = sorted(q for _, q in pairs)
    declared = sorted(e.get("Id") for e in wix.iter(W + "Property") if e.get("Secure") == "yes")
    check(declared == props,
          "Product.wxs declares each of these properties, as a secure one, and no other%s"
          % (declared != props and " - not declared: %s; declared and not passed: %s"
             % (", ".join(sorted(set(props) - set(declared))) or "none", ", ".join(sorted(set(declared) - set(props))) or "none") or ""))
    # the wizard: one row per setting - property, registry value it is
    # pre-filled from, label, kind, page, the state a checkbox starts in, and
    # the help text /? shows
    def c_text(literals):
        return "".join(re.findall(r'L"((?:[^"\\]|\\.)*)"', literals)).replace('\\"', '"').replace("\\\\", "\\")
    table = re.search(r"static const field g_fields\[\] = \{\n(.*?)\n\};\n", wizard_c, re.S)
    rows = [(m.group(1), m.group(2), m.group(4), int(m.group(5)), int(m.group(6)), c_text(m.group(7)))
            for m in re.finditer(r'\{\s*L"([A-Z0-9_]+)",\s*L"(\w+)",\s*L"((?:[^"\\]|\\.)*)",\s*(F_TEXT|F_LIST|F_NUM|F_BOOL),'
                                 r'\s*(\d+),\s*(\d+),\s*((?:L"(?:[^"\\]|\\.)*"\s*)+)\}', table.group(1) if table else "")]
    check(table is not None and len(rows) == table.group(1).count("{ L\""),
          "every row of the wizard's table is read (%d)" % len(rows))
    wizard = sorted(r[0] for r in rows)
    check(wizard == props,
          "the wizard has a field for each property of the package, and passes no property it does not take%s"
          % (wizard != props and " - no field: %s; no such property: %s"
             % (", ".join(sorted(set(props) - set(wizard))) or "none", ", ".join(sorted(set(wizard) - set(props))) or "none") or ""))
    # the registry values the service reads (wincfg.c), by the name setup.c
    # uses for them; and the defaults setup.c writes where there is none
    value = dict((name, rv) for rv, name in re.findall(r'const DESCRIPTOR_W\((rv_\w+), L"(\w+)"\);', wincfg_c))
    written = dict((rv, int(v)) for rv, v in re.findall(r"dflt_dw\(k, &(rv_\w+), (\d+)\);", setup_c))
    # The entropy daemon's fields are on a page of their own (ENTD_PAGE)
    # and are pre-filled from the daemon's own key - the values the daemon
    # reads at every start - and, where that has none, from what the
    # product's key keeps for it under "Entropyd" and the same name.
    entd_page = int((re.search(r"#define ENTD_PAGE (\d+)", wizard_c) or [0, "0"])[1])
    unread = sorted(r[1] for r in rows if (r[3] != entd_page and r[1] not in value) or
                    (r[3] == entd_page and "Entropyd" + r[1] not in value))
    check(rows and entd_page and not unread,
          "the wizard pre-fills each field from a registry value of the product (wincfg.c: the service's "
          "settings) - the entropy daemon's from the daemon's own key, and from what the product's key keeps "
          "for it under Entropyd and the name%s" % (unread and " - NOT " + ", ".join(unread) or ""))
    # The entropy daemon's service. It has no command line: the daemon
    # reads its settings from its service's key at every start
    # (base/entropyd/src/entropyd.c, settings; plat_win.c, plat_setting),
    # and the installation writes them there (setup.c, entd_settings). The
    # names are the same in the daemon, the installation and the wizard;
    # the dialogs offer every setting the daemon has on Windows - all but
    # the kernel feed, which Windows has no way for; and each is kept
    # under the product's key, as Entropyd and its name, while there is no
    # service (wincfg.c).
    daemon = read("base", "entropyd", "src", "entropyd.c")
    plat_h = read("base", "entropyd", "src", "plat.h")
    plat_win = read("base", "entropyd", "src", "plat_win.c")
    parse = re.search(r"\nstatic int parse\(.*?\n}\n", daemon, re.S)
    reads = sorted(re.findall(r'static const \$DESCRIPTOR\(o_\w+, "(--[a-z-]+)"\);', parse.group(0))) if parse else []
    settings = re.search(r"\nstatic int settings\(.*?\n}\n", daemon, re.S)
    entd_names = sorted(re.findall(r'static const \$DESCRIPTOR\(s_\w+, "(\w+)"\);', settings.group(0))) if settings else []
    writes = sorted(re.findall(r'static const DESCRIPTOR_W\(pv_\w+, L"(\w+)"\);', setup_c))
    kept = sorted(n[len("Entropyd"):] for n in value if n.startswith("Entropyd") and n != "EntropydService")
    entd_props = sorted(q for q in props if q.startswith("ENTROPYD"))
    entd_rows = [r for r in rows if r[0].startswith("ENTROPYD")]
    key = "SYSTEM\\\\CurrentControlSet\\\\Services\\\\entropyd\\\\Parameters"
    check(reads == ["--credit", "--feed-kernel", "--get", "--log-requests", "--no-log-requests", "--no-ntp", "--no-rdseed",
                    "--ntp", "--raw", "--rdseed", "--reseed-every", "--socket"] and
          entd_names == ["Credit", "LogRequests", "NtpServer", "Pipe", "Rdseed", "ReseedEvery"] and writes == entd_names and
          kept == entd_names and sorted(r[1] for r in entd_rows) == entd_names and
          entd_props == ["ENTROPYDCREDIT", "ENTROPYDLOGREQUESTS", "ENTROPYDNTP", "ENTROPYDPIPE", "ENTROPYDRDSEED",
                         "ENTROPYDRESEED"] and
          len(entd_rows) == 6 and set(r[3] for r in entd_rows) == {entd_page} and
          not any(r[3] == entd_page for r in rows if r not in entd_rows) and
          'L"%s"' % key in plat_win and 'DESCRIPTOR_W(w_entd_params, L"%s")' % key in setup_c and
          '#define ENTD_KEY L"%s"' % key in wizard_c and "Windows: not possible" in daemon,
          "the entropy daemon's settings: the daemon reads, at every start, the values the installation writes into "
          "its service's key - each of the six it has on Windows a property, a field on a page of its own in the "
          "wizard, and a value the product's key keeps while there is no service; not its kernel feed, which "
          "Windows has no way for (daemon reads %s; written %s; kept %s)" % (entd_names, writes, kept))
    exits = dict(re.findall(r"#define PLAT_EXIT_(LOWENT|NOISE|SYSTEM|CONFIG)\s+(\d+)u", plat_h))
    check('DESCRIPTOR_W(w_entd_name, L"entropyd")' in setup_c and 'RegisterServiceCtrlHandlerExW(L"entropyd"' in plat_win and
          "install_service(&w_entd_name, &w_display, &w_desc, &path, &k_noargs," in setup_c and
          "policy_entd_args" not in read("src", "common", "config.c") and len(exits) == 4 and
          exits == dict(re.findall(r"#define ENTD_EXIT_(LOWENT|NOISE|SYSTEM|CONFIG)\s+(\d+)u", setup_c)) and
          "svc_report(SERVICE_START_PENDING, NO_ERROR, 0);\n    st = entd_serve();" in plat_win and
          "if (g_is_service) svc_report(SERVICE_RUNNING, NO_ERROR, 0);" in plat_win,
          "the entropy daemon's service: under the name the daemon gives it, without a command line; \"starting\" "
          "until the daemon serves, and ended with an error number of its own that the installation reads as the "
          "daemon means it (%s)" % ", ".join("%s %s" % (k, exits[k]) for k in sorted(exits)))
    # Its events. The daemon writes every event with the number 1; the
    # installation registers wopisvc.exe as the message file of the
    # source, and message 1 there is "%1": the event's own text.
    mc = read("src", "win", "wopimsg.mc")
    check('RegisterEventSourceW(NULL, L"entropyd")' in plat_win and "0, 1, NULL, 1, 0, strs, NULL);" in plat_win and
          re.search(r"MessageId=1\nSymbolicName=\w+\nLanguage=English\n%1\n\.\n", mc) is not None and
          'DESCRIPTOR_W(w_entd_events, L"SYSTEM\\\\CurrentControlSet\\\\Services\\\\EventLog\\\\Application\\\\entropyd")' in setup_c and
          "eventlog_source(&w_entd_events, 1);" in setup_c and "eventlog_source(&w_entd_events, 0);" in setup_c,
          "the entropy daemon's events: source entropyd, number 1, shown with the message file the installation "
          "registers for the source - wopisvc.exe, whose message 1 is the event's own text")
    # The server's random bytes. Every one is asked for in one place
    # (src/common/rnd.c), which asks the entropy daemon first and the
    # system's generator behind it: a source that called the system's
    # generator itself would be random numbers the daemon never saw, and
    # nobody would see that in a log. And the daemon's protocol, which the
    # Windows client writes out (it links nothing of the daemon), is the
    # daemon's own.
    direct = []
    for sub in ("common", "win", "worker", "one"):
        for f in sorted(os.listdir(os.path.join(ROOT, "src", sub))):
            if f.endswith(".c"):
                # plat_random is defined by the platform and called by
                # rnd.c; Windows' generator is called where it is defined
                src = re.sub(r"(?m)^int plat_random\(.*$", "", read("src", sub, f))
                if (f != "rnd.c" and re.search(r"(?<![A-Za-z_])plat_random\s*\(", src)) or \
                        (f != "winplat.c" and "BCryptGenRandom" in src):
                    direct.append("src/%s/%s" % (sub, f))
    winplat = read("src", "win", "winplat.c")
    if len(re.findall(r"BCryptGenRandom\s*\(", winplat)) != 1:
        direct.append("src/win/winplat.c (more than plat_random's call of BCryptGenRandom)")
    rnd_c = read("src", "common", "rnd.c")
    winrnd = read("src", "win", "winrnd.c")
    proto = dict(re.findall(r"#define (PROTO_\w+|ENT_MAXREQ)\s+(\d+)u", read("base", "entropyd", "src", "proto.h") +
                            read("base", "entropyd", "src", "entd.h")))
    mine = dict(re.findall(r"#define (ENTD_\w+)\s+(\d+)u", winrnd))
    check(not direct and "plat_entropyd(&part, &why)" in rnd_c and "ok = got || plat_random(out);" in rnd_c and
          "#define RND_CHUNK 4096u" in rnd_c and "rnd_start();" in read("src", "common", "app.c"),
          "every random byte of the server is asked for in rnd.c - the entropy daemon first, the system's generator "
          "behind it - and no other source calls the system's generator%s"
          % (direct and " - NOT " + ", ".join(direct) or ""))
    check(proto.get("PROTO_REQLEN") == mine.get("ENTD_REQLEN") == "4" and proto.get("PROTO_OK") == mine.get("ENTD_OK") and
          proto.get("PROTO_UNHEALTHY") == mine.get("ENTD_UNHEALTHY") and
          proto.get("ENT_MAXREQ") == mine.get("ENTD_MAXREQ") == "4096" and mine.get("ENTD_VERSION") == "1" and
          "cr_db(req, 0) == 'E' && cr_db(req, 1) == 1" in read("base", "entropyd", "src", "proto.c") and
          "wr_u8(&io, 0, 'E');" in winrnd and "SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS" in winrnd and
          "IsWellKnownSid(owner, WinLocalServiceSid)" in winrnd and 'L"%s"' % key in winrnd,
          "the server's client of the entropy daemon speaks the daemon's protocol (proto.h), reads the pipe's name "
          "from the daemon's own key, opens the pipe as an anonymous client and asks only a pipe that LocalService, "
          "SYSTEM or the administrators own")
    # A checkbox is passed as 1 or 0, never empty: on a first installation
    # it must start as what "wopisvc install" would have written, or the
    # wizard installs another server than the package alone does (it once
    # switched the three sandbox restrictions off that way).
    # (the entropy daemon's: the default entd_settings writes into the
    # daemon's key, the last number of its line there)
    pv = dict((name, v) for v, name in re.findall(r'static const DESCRIPTOR_W\((pv_\w+), L"(\w+)"\);', setup_c))
    entd_written = dict((v, int(n)) for v, n in re.findall(r"entd_num\(p, &(pv_\w+), [^;]*?, (\d+)\);", setup_c))
    def starts_as(r):
        return entd_written.get(pv.get(r[1]), 0) if r[3] == entd_page else written.get(value.get(r[1]), 0)
    off = sorted("%s starts %d, setup.c writes %d" % (r[0], r[4], starts_as(r))
                 for r in rows if r[2] == "F_BOOL" and r[4] != starts_as(r))
    stray = sorted(r[0] for r in rows if r[2] != "F_BOOL" and r[4] != 0)
    check(rows and not off and not stray and written.get("rv_lowil") == written.get("rv_mitigations") == written.get("rv_sids") == 1 and
          entd_written == {"pv_credit": 4, "pv_rdseed": 1, "pv_every": 1, "pv_logreq": 0},
          "a checkbox of the wizard starts as the default \"wopisvc install\" writes: the sandbox restrictions on, "
          "the optional features off%s" % ((off or stray) and " - NOT " + "; ".join(off + stray) or ""))
    undocumented = sorted(q for q in props if "| `%s` |" % q not in guide)
    check(props and not undocumented,
          "docs/INSTALL.md lists every property in the tables of the wizard's pages%s"
          % (undocumented and " - NOT " + ", ".join(undocumented) or ""))

    # --- 6. the package's own settings pages (Options.wxs)
    # Started by hand, the package shows a field for every setting, a
    # checkbox for each on/off one, with the text that says what it stands
    # for - the same text /? of the wizard gives. Each of these is checked
    # here, because the WiX compiler checks none of it: a field bound to a
    # misspelt property, a box whose Next writes nothing, a page that Next
    # skips - all of it builds, and installs another server than the one on
    # the screen.
    try:
        opt = ET.parse(os.path.join(ROOT, "installer", "wix", "Options.wxs")).getroot()
    except ET.ParseError as e:
        opt = ET.fromstring(b'<Wix xmlns="http://schemas.microsoft.com/wix/2006/wi"/>')
        check(False, "Options.wxs is well-formed XML - NOT: %s" % e)
    wixproj = ET.parse(os.path.join(ROOT, "installer", "wix", "WopiServerSetupWix.wixproj")).getroot()
    compiled = sorted(e.get("Include") for e in wixproj.iter(NS + "Compile"))
    uirefs = [e.get("Id") for e in wix.iter(W + "UIRef")]
    uis = [u for u in opt.iter(W + "UI") if u.get("Id") == "WopiUI"]
    check(compiled == ["Languages.wxs", "Options.wxs", "Product.wxs"] and uirefs == ["WopiUI"] and len(uis) == 1 and
          [e.get("Id") for e in opt.iter(W + "UIRef")] == ["WixUI_Common"],
          "the package is compiled with its settings pages and shows them (UIRef WopiUI), built on WixUI's "
          "common dialogs %s %s" % (compiled, uirefs))
    pages = [d for d in (uis[0].iter(W + "Dialog") if uis else []) if (d.get("Id") or "").startswith("Opt")]
    on_pages, problems = [], []
    by_kind = dict((r[0], r[2]) for r in rows)
    helps = dict((r[0], r[5]) for r in rows)
    for d in pages:
        controls = dict((c.get("Id"), c) for c in d.iter(W + "Control"))
        for c in d.iter(W + "Control"):
            if c.get("Type") == "Edit":
                on_pages.append((c.get("Property"), "Edit", d.get("Id")))
                if c.get("Id") != c.get("Property"):
                    problems.append("%s: field %s sets %s" % (d.get("Id"), c.get("Id"), c.get("Property")))
            elif c.get("Type") == "CheckBox":
                on_pages.append(((c.get("Property") or "")[3:], "CheckBox", d.get("Id")))
                if c.get("Property") != "CB_" + c.get("Id") or c.get("CheckBoxValue") != "1":
                    problems.append("%s: box %s sets %s" % (d.get("Id"), c.get("Id"), c.get("Property")))
            elif c.get("Type") not in ("Text", "PushButton", "Bitmap", "Line"):
                problems.append("%s: a control of the type %s" % (d.get("Id"), c.get("Type")))
        for prop, kind, _ in [x for x in on_pages if x[2] == d.get("Id")]:
            help_ = controls.get(prop + "Help")
            if help_ is None or help_.get("Text") != helps.get(prop):
                problems.append("%s: the text under %s is not the wizard's help text" % (d.get("Id"), prop))
            if kind == "Edit" and (controls.get(prop + "Label") is None or not controls[prop + "Label"].get("Text")):
                problems.append("%s: %s has no label" % (d.get("Id"), prop))
        # what a page with a list shows, and only such a page
        lists = [p for p, _, dd in on_pages if dd == d.get("Id") and by_kind.get(p) == "F_LIST"]
        note = controls.get("ListNote")
        if bool(lists) != (note is not None):
            problems.append("%s: %s the note on lists" % (d.get("Id"), "lacks" if lists else "has, without a list,"))
        elif note is not None and not all(w in note.get("Text", "") for w in ("semicolons (;)", "Not by blanks",
                                                                                "Not by colons")):
            problems.append("%s: the note on lists does not say semicolons, not blanks, not colons" % d.get("Id"))
        # formatted text: [x] would be a property, {x} a style; NoPrefix
        # keeps an ampersand from becoming an access key
        for c in d.iter(W + "Control"):
            t = c.get("Text") or ""
            if c.get("Type") == "Text" and c.get("Id") != "Title" and (re.search(r"[\[\]{}]", t) or c.get("NoPrefix") != "yes"):
                problems.append("%s: %s is not plain text" % (d.get("Id"), c.get("Id")))
        # the content between the banner (44) and the line above the
        # buttons (234), nothing on top of another
        content = sorted((int(c.get("Y")), int(c.get("Y")) + int(c.get("Height")), c.get("Id"))
                         for c in d.iter(W + "Control") if 44 < int(c.get("Y")) < 234)
        for (y0, y1, a), (z0, _, b) in zip(content, content[1:]):
            if z0 < y1:
                problems.append("%s: %s overlaps %s" % (d.get("Id"), a, b))
        if content and (content[0][0] < 48 or max(y1 for _, y1, _ in content) > 232):
            problems.append("%s: the fields leave the space between banner and buttons" % d.get("Id"))
    order = [p for p, _, _ in on_pages]
    kinds_ok = all((k == "CheckBox") == (by_kind.get(p) == "F_BOOL") for p, k, _ in on_pages)
    check(order == [r[0] for r in rows] and kinds_ok,
          "the pages have a field for every setting, in the wizard's order - a checkbox for each on/off "
          "setting, a text field for every other - and nothing else%s"
          % ("" if order == [r[0] for r in rows] else " - NOT: %s" % order))
    check(pages and not problems,
          "each field has its label and the wizard's help text under it, each page with a list says how lists "
          "are written, and the texts are plain and fit the page%s" % (problems and " - NOT " + "; ".join(problems[:6]) or ""))
    # Next writes what a box shows into the setting: 1 or 0, before it
    # leaves the page. Back and Next lead through all the pages, from the
    # licence to the ready page and back.
    chain, wiring = ["LicenseAgreementDlg"] + [d.get("Id") for d in pages] + ["VerifyReadyDlg"], []
    for i, d in enumerate(pages):
        events = dict((c.get("Id"), [(p.get("Property"), p.get("Event"), p.get("Value"), p.get("Order"), (p.text or "").strip())
                                     for p in c.iter(W + "Publish")]) for c in d.iter(W + "Control"))
        boxes = [p for p, k, dd in on_pages if dd == d.get("Id") and k == "CheckBox"]
        want = []
        for n, b in enumerate(boxes):
            want.append((b, None, "1", str(2 * n + 1), "CB_" + b))
            want.append((b, None, "0", str(2 * n + 2), "NOT CB_" + b))
        want.append((None, "NewDialog", chain[i + 2], str(2 * len(boxes) + 1), "1"))
        if events.get("Next") != want:
            wiring.append("%s: Next %s" % (d.get("Id"), events.get("Next")))
        if events.get("Back") != [(None, "NewDialog", chain[i], None, "1")]:
            wiring.append("%s: Back %s" % (d.get("Id"), events.get("Back")))
        if events.get("Cancel") != [(None, "SpawnDialog", "CancelDlg", None, "1")]:
            wiring.append("%s: Cancel" % d.get("Id"))
    ui_pub = [(p.get("Dialog"), p.get("Control"), p.get("Value"), (p.text or "").strip()) for p in uis[0].findall(W + "Publish")] if uis else []
    if ("LicenseAgreementDlg", "Next", chain[1], 'LicenseAccepted = "1"') not in ui_pub:
        wiring.append("the licence does not lead to the first page")
    if ("VerifyReadyDlg", "Back", chain[-2], "NOT Installed") not in ui_pub:
        wiring.append("the ready page does not lead back to the last page")
    check(pages and not wiring,
          "Next on a page writes each of its boxes into its setting as 1 or 0, then leads to the next page; Back "
          "and Next lead from the licence through every page to the ready page and back%s"
          % (wiring and " - NOT " + "; ".join(wiring[:4]) or ""))
    # A box starts as the command line gave its setting, else as the
    # registry has it (an update), else as the default "wopisvc install"
    # writes - so that clicking through keeps the server that is there. The
    # registry is read into a property of its own (REG_...), never into
    # the setting: AppSearch would overwrite what the command line gave.
    regs = dict((p.get("Id"), [(r.get("Root"), r.get("Key"), r.get("Name"), r.get("Type"), r.get("Win64"))
                               for r in p.iter(W + "RegistrySearch")]) for p in opt.iter(W + "Property"))
    sets = dict((s.get("Id"), (s.get("Value"), s.get("After"), s.get("Sequence"), (s.text or "").strip()))
                for s in opt.iter(W + "SetProperty"))
    starts = []
    for r in rows:
        if r[2] != "F_BOOL":
            continue
        p, reg, dflt = r[0], r[1], starts_as(r)
        cond = ('%s="1" OR (%s="" AND REG_%s<>"#0")' if dflt else '%s="1" OR (%s="" AND REG_%s="#1")') % (p, p, p)
        product = "SOFTWARE\\Systime\\Open Office Online Server"
        if r[3] == entd_page:
            # the daemon's own key first; what the product's key keeps for
            # it only where the daemon's key has no such value
            cond = ('%s="1" OR (%s="" AND REG_%s<>"#0" AND NOT (REG_%s="" AND REG_%s_KEPT="#0"))' if dflt else
                    '%s="1" OR (%s="" AND (REG_%s="#1" OR (REG_%s="" AND REG_%s_KEPT="#1")))') % (p, p, p, p, p)
            if regs.get("REG_" + p + "_KEPT") != [("HKLM", product, "Entropyd" + reg, "raw", "yes")]:
                starts.append("REG_%s_KEPT %s" % (p, regs.get("REG_" + p + "_KEPT")))
            product = "SYSTEM\\CurrentControlSet\\Services\\entropyd\\Parameters"
        if regs.get("REG_" + p) != [("HKLM", product, reg, "raw", "yes")]:
            starts.append("REG_%s %s" % (p, regs.get("REG_" + p)))
        if sets.get("CB_" + p) != ("1", "AppSearch", "ui", cond):
            starts.append("CB_%s %s" % (p, sets.get("CB_" + p)))
    private = sorted(e.get("Id") for root_ in (wix, opt) for e in root_.iter(W + "Property")
                     if (e.get("Id") or "").startswith(("CB_", "REG_")) and e.get("Secure") == "yes")
    check(rows and not starts and not private and len(sets) == sum(1 for r in rows if r[2] == "F_BOOL"),
          "a box starts as the command line, else the registry (a property of its own, from the service's value), "
          "else the default of \"wopisvc install\"; set in the dialogs' sequence only%s"
          % ((starts or private) and " - NOT " + "; ".join(starts + private) or ""))
    # What candle accepts on a Control depends on its type: the attributes
    # of a Text control (NoPrefix, NoWrap, FormatSize, UsersLanguage) on any
    # other is an error (CNDL0004, unexpected attribute), which no schema
    # check here would see - a check box once carried NoPrefix. So a check
    # box's label cannot be told to show an ampersand as one: it has none
    # (a doubled one, &&, shows as one).
    text_only = ("NoPrefix", "NoWrap", "FormatSize", "UsersLanguage")
    misplaced = sorted("%s %s (%s)" % (c.get("Id"), a, c.get("Type")) for root_ in (wix, opt)
                       for c in root_.iter(W + "Control") for a in text_only
                       if c.get(a) is not None and c.get("Type") != "Text")
    amp = sorted(c.get("Id") for root_ in (wix, opt) for c in root_.iter(W + "Control")
                 if c.get("Type") == "CheckBox" and "&" in (c.get("Text") or "").replace("&&", ""))
    check(not misplaced and not amp,
          "the attributes of a Text control are on Text controls only (candle refuses them elsewhere), and no "
          "check box label has an ampersand that would become an access key%s"
          % ((misplaced or amp) and " - NOT " + "; ".join(misplaced + amp) or ""))

    # --- 6c. the XML files Windows tools read
    # ElementTree reads with expat, which holds to the XML rules where a
    # browser would not: "--" inside a comment is an error. To the WiX
    # compiler too (CNDL0104), and to MSBuild.
    broken = []
    for top in ("installer", "projects"):
        for at, _, names_ in os.walk(os.path.join(ROOT, top)):
            for f in sorted(names_):
                if f.endswith((".wxs", ".wxi", ".wxl", ".wixproj", ".vcxproj", ".props", ".targets", ".filters", ".manifest")):
                    try:
                        ET.parse(os.path.join(at, f))
                    except ET.ParseError as e:
                        broken.append("%s (%s)" % (f, e))
    check(not broken, "every project, WiX source and manifest is well-formed XML, read strictly%s"
          % (broken and " - NOT " + ", ".join(broken) or ""))
    outs = [e.text for e in wixproj.iter(NS + "OutputPath")]
    guid = [e.text.upper() for e in wixproj.iter(NS + "ProjectGuid")]
    check(len(outs) == 1 and (outs[0] or "").endswith("\\") and
          guid == [listed.get("installer/wix/WopiServerSetupWix.wixproj")],
          "the WiX project names its output directory - without one its targets build nothing - and has the "
          "GUID the solution lists it with %s" % outs)
    wrapper = ET.parse(os.path.join(ROOT, "installer", "wrapper", "wopisetup.vcxproj")).getroot()
    rc = read("installer", "wrapper", "wopisetup.rc")
    manifests = [e.text for e in wrapper.iter(NS + "AdditionalManifestFiles")]
    in_rc = re.findall(r"(?m)^\s*\w+\s+(?:24|RT_MANIFEST)\s", rc)
    check([e.text.upper() for e in wrapper.iter(NS + "ProjectGuid")] == [listed.get("installer/wrapper/wopisetup.vcxproj")] and
          len(manifests) == 1 and "wopisetup.manifest" in manifests[0] and not in_rc and
          re.search(r'(?m)^MSIFILE\s+RCDATA\s+"WopiServerSetup\.msi"', rc) is not None,
          "the wizard has the GUID the solution lists it with, embeds the package, and gets its manifest from "
          "the project alone - one in the resource script as well is a duplicate the linker refuses")
    # The wizard is built as OpenOfficeOnlineServer.exe, and says so in its
    # version resource. Its manifest asks for no administrator rights - /?
    # and /extract need none, and their output could not be redirected
    # otherwise - and is the one place that states the level: the linker
    # writes no entry of its own, which would stop the manifest tool if the
    # two differed. The wizard elevates itself (wopisetup.c, run_elevated).
    manifest = ET.parse(os.path.join(ROOT, "installer", "wrapper", "wopisetup.manifest")).getroot()
    levels = [e.get("level") for e in manifest.iter("{urn:schemas-microsoft-com:asm.v3}requestedExecutionLevel")]
    check([e.text for e in wrapper.iter(NS + "TargetName")] == ["OpenOfficeOnlineServer"] and
          [e.text for e in wrapper.iter(NS + "EnableUAC")] == ["false"] and levels == ["asInvoker"] and
          '"OriginalFilename", "OpenOfficeOnlineServer.exe"' in rc and
          'sei.lpVerb = L"runas";' in wizard_c and "if (!is_elevated()) {" in wizard_c,
          "the wizard is OpenOfficeOnlineServer.exe, asks for administrator rights itself, not in its manifest, "
          "and the manifest alone states the level %s" % levels)

    # --- 6d. the numbers of the build
    def one_text(tag):
        found = [e.text or "" for e in wixproj.iter(NS + tag)]
        return found[0] if len(found) == 1 else ""
    header = read("src", "common", "version.h")
    in_header = re.findall(one_text("WopiVersionPattern") or "$^", header)
    coded_at = re.findall(one_text("WopiProductCodePattern") or "$^", header)
    stamped = re.findall(r'(?m)^#define[ \t]+WOPI_VERSION_STR[ \t]+"([^"]*)"', header)
    coded = re.findall(r'(?m)^#define[ \t]+WOPI_PRODUCT_CODE[ \t]+"([^"]*)"', header)
    target = [t for t in wixproj.iter(NS + "Target") if t.get("Name") == "WopiBuildNumbers"]
    reads = "".join(e.text or "" for t in target for g in t.iter(NS + "PropertyGroup") for e in g)
    guard = [e.get("Command") or "" for t in target for e in t.iter(NS + "Exec")]
    again = one_text("MSBuildAllProjects")
    fixed = [e.tag[len(NS):] for g in wixproj.findall(NS + "PropertyGroup") for e in g
             if e.tag in (NS + "WopiVersion", NS + "WopiProductCode", NS + "DefineConstants")]
    check(len(in_header) == 1 and in_header == stamped and len(coded_at) == 1 and coded_at == coded and
          len(target) == 1 and target[0].get("BeforeTargets") == "PrepareForBuild" and
          "$(WopiVersionPattern)" in reads and "$(WopiProductCodePattern)" in reads and
          "WopiVersion=$(WopiVersion);WopiProductCode=$(WopiProductCode)" in reads and not fixed and
          len(guard) == 1 and "Test-BuildStamp.ps1" in guard[0] and
          again == "$(MSBuildAllProjects);$(WopiVersionHeader)",
          "the WiX package carries the numbers of the build: its project reads version and ProductCode from "
          "version.h when it builds (%s, %s), has no numbers of its own, builds again when the file changes, "
          "and runs the guard against a tree without numbers"
          % (in_header and in_header[0] or "version NOT found", coded_at and coded_at[0] or "ProductCode NOT found"))
    check(re.search(r'(?m)^#include\s+"version\.h"', rc) is not None and
          re.search(r"(?m)^FILEVERSION\s+WOPI_VERSION_RC\s*$", rc) is not None and
          re.search(r"(?m)^PRODUCTVERSION\s+WOPI_VERSION_RC\s*$", rc) is not None and
          len(re.findall(r'VALUE "(?:File|Product)Version",\s+WOPI_VERSION_STR', rc)) == 2 and
          "#define WOPI_VERSION" not in rc and
          any("src\\common" in (e.text or "") for r in wrapper.iter(NS + "ResourceCompile")
              for e in r.iter(NS + "AdditionalIncludeDirectories")) and
          any("src\\common" in (e.text or "") for r in wrapper.iter(NS + "ClCompile")
              for e in r.iter(NS + "AdditionalIncludeDirectories")),
          "the wizard has the version of the programs: its resource script and /? take it from version.h, which "
          "the project puts on the include paths")

    # --- 6e. no C memory function where the tree's own code is written
    # The C library's memory functions are where the faults come from that
    # this project is built against: memory is VMSRT's - its zones, its
    # fill and its copy. The product's objects are held to that by
    # check-syms and wincheck; these are the sources no object check sees.
    # The setup wizard: its buffers from a VMSRT zone (vm_get, vm_put), its
    # structures zeroed with LIB$MOVC5_64 - no malloc, free, memset, memcpy
    # and the like. And memset nowhere: not in the tests and their mock
    # worker, not in VMSRT's tests - they fill with mem_fill or vrt$$fill.
    def calls(text, names):
        bare = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
        bare = re.sub(r'"(?:[^"\\\n]|\\.)*"', '""', bare)
        return sorted(set(m.group(1) for m in re.finditer(r"(?<![\w$])(%s)\s*\(" % "|".join(names), bare)))
    mem_names = ["malloc", "calloc", "realloc", "free", "memset", "memcpy", "memmove", "memcmp", "strdup",
                 "_wcsdup", "wmemset", "wmemcpy", "wmemmove", "_alloca", "alloca"]
    wiz_mem = calls(wizard_c, mem_names)
    check(not wiz_mem, "the wizard calls no C memory function: its buffers come from a VMSRT zone, its structures "
                       "are cleared with LIB$MOVC5_64%s" % (wiz_mem and " - but it calls " + ", ".join(wiz_mem) or ""))
    tree_c = []
    for top in ("src", "installer", "test", os.path.join("base", "vmsrt", "src"), os.path.join("base", "vmsrt", "test")):
        for dirpath, dirs, files in os.walk(os.path.join(ROOT, top)):
            dirs[:] = [d for d in dirs if not d.startswith("build")]
            tree_c += [os.path.join(dirpath, f) for f in files if f.endswith((".c", ".h"))]
    with_memset = sorted(os.path.relpath(p, ROOT) for p in tree_c
                         if calls(open(p, encoding="utf-8", errors="replace").read(), ["memset"]))
    check(not with_memset, "memset is called nowhere in the tree's C sources (%d files: the product, the wizard, the "
                           "tests, VMSRT's tests)%s" % (len(tree_c), with_memset and " - but in " + ", ".join(with_memset)
                                                        or ""))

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
            # base.lib also carries the mail client's own cryptography
            # (base/src/crypto: RSA, AES-GCM, ML-KEM, ...), which nobody has
            # reviewed for the server. The server uses the platform's (CNG,
            # Schannel, BCryptGenRandom) and the farm's own farm_crypto.c,
            # and takes none of it - a linker takes a library member only
            # when a symbol asks for it, so a member of base/src/crypto in
            # a program means some source began to use it. That must be a
            # decision with a review of its own, not an #include that slips
            # in (security review 2026-12-20, finding 6).
            crypto = set(objname(s) for lib in libs for s in proj[lib].sources if s.startswith("base/src/crypto/"))
            took = sorted(set(pulled) & crypto)
            check(not took, "%s takes nothing of base/src/crypto from the base library (%d members there)%s"
                  % (name, len(crypto), took and " - TAKEN: " + ", ".join(took) or ""))
        # The wizard (installer/wrapper) is a program of its own: it links
        # its own source and the VMSRT sources its project names, and no
        # library of the tree. What its source and those VMSRT sources need
        # of the tree has to be among them. It was not: movc.c's
        # LIB$MOVC5_64 calls vrt$$fatal for a descriptor it does not take,
        # which was in vm_zone.c - the wizard did not link until the report
        # had a source of its own (fatal.c). Its own object comes from
        # wincheck (--wizard-object): the wizard is not compiled with the
        # objects of the tree.
        wiz_objs = sorted(set(objname(e.get("Include").replace("\\", "/")) for e in wiz.iter(NS + "ClCompile")
                              if "vmsrt" in (e.get("Include") or "")))
        have = set().union(*(defined.get(o, set()) for o in wiz_objs)) if wiz_objs else set()
        need = set().union(*(undefined.get(o, set()) for o in wiz_objs)) if wiz_objs else set()
        if "--wizard-object" in sys.argv:
            obj = sys.argv[sys.argv.index("--wizard-object") + 1]
            for line in subprocess.run([nm, obj], capture_output=True, text=True).stdout.splitlines():
                part = line.split()
                if len(part) == 2 and part[0] == "U":
                    need.add(part[1])
        lost = sorted((s, home[s]) for s in need - have if s in home)
        check(wiz_objs and all(o in defined for o in wiz_objs) and not lost,
              "wopisetup links: what it and the VMSRT sources it compiles (%s) need of the tree is among them%s"
              % (", ".join(wiz_objs), lost and " - MISSING: " + ", ".join("%s (in %s.c)" % x for x in lost[:8]) or ""))

    print("\n%d checks, %d failed" % (checks, fails))
    sys.exit(1 if fails else 0)

main()
