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

# mkarchive.py - a source archive that builds as a version of its own
#
#   python3 -I tools/mkarchive.py [--rev REVISION] [--out FILE.zip]
#
# A checkout carries the developer values (version 0.2.0, commit "dev", one
# ProductCode), and a package built from them cannot replace an
# installed one (src/common/version.h). The build pipeline gives its builds
# numbers of their own with tools/Set-BuildVersion.ps1. Whoever builds from
# an archive in Visual Studio has no pipeline, and a step that has to be
# remembered is a step that is forgotten: archives were built as 0.2.0
# again and again, a deployment tool reported each package as installed,
# and the server went on running the first one.
#
# So the archive is the tree with its numbers already in it. They follow
# from the revision alone - the same revision gives the same archive:
#
#   version      <major>.<minor>.<10 x the number of commits>
#                Higher for every later revision. In steps of ten, so that
#                a tree which is changed and stamped again by hand
#                (Set-BuildVersion.ps1 without -Build: one more) stays
#                below the archive of the next revision. Below 20000: the
#                numbers from there on belong to the build pipeline
#                (azure-pipelines.yml), whose packages therefore replace
#                those built from archives, and not the other way round.
#   commit       the first twelve digits of the revision's hash
#   ProductCode  made from the hash (a name-based UUID), so that the same
#                revision is the same product to Windows Installer wherever
#                the archive is made. (The PackageCode is WiX's: a new one
#                for every package it builds. Revisions from the time of
#                the Visual Studio setup project stamp one made from the
#                hash as well, into that project.)
#
# What is changed, and how, is not written down a second time here: the
# table $Edits of tools/Set-BuildVersion.ps1 is read from the revision
# being archived and applied with the rules of that script - every pattern
# must match exactly once. Line endings and the byte order mark of the
# files stay as "git archive" delivers them (.gitattributes).
#
# The archive is a zip file with one directory, wopisrv/, and the hash of
# the revision as its comment; file times are the time of the commit.

import argparse, io, os, re, subprocess, sys, tarfile, time, uuid, zipfile

PIPELINE_FIRST = 20000          # azure-pipelines.yml: counter(..., 20000)
STEP = 10
PREFIX = "wopisrv/"
# The namespace of the name-based UUIDs: itself the name-based UUID of a
# URL that belongs to this product, so that nobody else derives the same
# codes from the same hashes by accident.
NAMESPACE = uuid.uuid5(uuid.NAMESPACE_URL, "https://www.systime.ch/open-office-online-server/build")


def git(root, *args, binary=False):
    p = subprocess.run(["git", "-C", root] + list(args), capture_output=True)
    if p.returncode != 0:
        sys.exit("mkarchive: git %s: %s" % (" ".join(args), p.stderr.decode("utf-8", "replace").strip()))
    return p.stdout if binary else p.stdout.decode("utf-8").strip()


def edits_of(script):
    """The entries of $Edits in Set-BuildVersion.ps1: (file, pattern, template)."""
    m = re.search(r"^\$Edits = @\(\n(.*?)^\)\n", script, re.S | re.M)
    if not m:
        sys.exit("mkarchive: tools/Set-BuildVersion.ps1 has no table $Edits")
    entries = re.findall(r"File\s*=\s*'([^']*)'\s*Pattern\s*=\s*'([^']*)'\s*Template\s*=\s*'([^']*)'", m.group(1))
    if not entries or len(entries) != m.group(1).count("@{"):
        sys.exit("mkarchive: an entry of $Edits is not of the form File / Pattern / Template")
    return [(f.replace("\\", "/"), p, t) for f, p, t in entries]


def split_bom(data):
    bom = data.startswith(b"\xef\xbb\xbf")
    return bom, data[3 if bom else 0:].decode("utf-8")


def stamp(files, edits, values):
    """Applies the table to the files (name -> bytes) as the script does."""
    for name in sorted(set(f for f, _, _ in edits)):
        if name not in files:
            sys.exit("mkarchive: the revision has no file " + name)
        bom, text = split_bom(files[name])
        for f, pattern, template in edits:
            if f != name:
                continue
            for key, value in values.items():
                template = template.replace(key, value)
            # the .NET group reference ${1} is \g<1> in Python
            template = re.sub(r"\$\{([0-9]+)\}", r"\\g<\1>", template)
            found = len(re.findall(pattern, text))
            if found != 1 or "$" in template:
                sys.exit("mkarchive: expected one match in %s, found %d, for %s" % (name, found, pattern))
            text = re.sub(pattern, template, text)
        files[name] = (b"\xef\xbb\xbf" if bom else b"") + text.encode("utf-8")


def code(kind, commit):
    """A GUID as Set-BuildVersion.ps1 writes it: upper case, in braces."""
    return "{" + str(uuid.uuid5(NAMESPACE, kind + " " + commit)).upper() + "}"


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser(description="a source archive with version numbers of its own")
    ap.add_argument("--rev", default="HEAD", help="the revision to archive (default: HEAD)")
    ap.add_argument("--out", help="the zip file to write (default: wopisrv-<version><label>-<commit>.zip here)")
    ap.add_argument("--root", default=os.path.dirname(here), help=argparse.SUPPRESS)
    args = ap.parse_args()

    commit = git(args.root, "rev-parse", "--verify", args.rev + "^{commit}")
    count = int(git(args.root, "rev-list", "--count", commit))
    when = int(git(args.root, "show", "-s", "--format=%ct", commit))

    # the tree as "git archive" delivers it: line endings by .gitattributes
    files, modes = {}, {}
    with tarfile.open(fileobj=io.BytesIO(git(args.root, "archive", "--format=tar", commit, binary=True))) as tar:
        for member in tar:
            if member.isfile():
                files[member.name] = tar.extractfile(member).read()
                modes[member.name] = member.mode
            elif not member.isdir() and member.type != tarfile.XGLTYPE:
                # a link would be an entry Windows cannot unpack as it is
                sys.exit("mkarchive: %s is neither a file nor a directory" % member.name)

    _, header = split_bom(files.get("src/common/version.h", b""))
    m = re.search(r'(?m)^#define[ \t]+WOPI_VERSION_STR[ \t]+"([0-9]+)\.([0-9]+)\.([0-9]+)"', header)
    if not m:
        sys.exit("mkarchive: no line #define WOPI_VERSION_STR \"major.minor.build\" in src/common/version.h")
    if m.group(3) != "0" or not re.search(r'(?m)^#define[ \t]+WOPI_BUILD_COMMIT[ \t]+"dev"', header):
        # numbers on top of numbers: nobody could say what the archive is
        sys.exit("mkarchive: the revision carries stamped values already; stamped files are not committed")
    build = STEP * count
    if not 1 <= build < PIPELINE_FIRST:
        sys.exit("mkarchive: build number %d - the numbers from %d on belong to the build pipeline. Raise "
                 "the minor version (src/common/version.h); archives then count "
                 "from the top again" % (build, PIPELINE_FIRST))
    version = "%s.%s.%d" % (m.group(1), m.group(2), build)
    # The label of the release (a candidate's "-rc1"; nothing for the
    # release itself, and nothing in a revision from before there were
    # labels) is in the tree already, and no stamp writes it: it is read for
    # the archive's name and for the line printed about it, so that a
    # candidate's archive says what it is before it is unpacked.
    labelled = re.search(r'(?m)^#define[ \t]+WOPI_VERSION_LABEL[ \t]+"(-[a-z0-9.]+)"', header)
    label = labelled.group(1) if labelled else ""
    values = {"{version}": version, "{rc}": "%s,%s,%d,0" % (m.group(1), m.group(2), build),
              "{commit}": commit[:12], "{productcode}": code("product", commit),
              # for the table of an older revision, which stamped the setup
              # project's PackageCode too; the table of today has no use for it
              "{packagecode}": code("package", commit)}
    _, script = split_bom(files.get("tools/Set-BuildVersion.ps1", b""))
    stamp(files, edits_of(script.replace("\r\n", "\n")), values)

    out = args.out or "wopisrv-%s%s-%s.zip" % (version, label, commit[:7])
    stamp_time = time.gmtime(when)[:6]
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        z.comment = commit.encode("ascii")
        for name in sorted(files):
            info = zipfile.ZipInfo(PREFIX + name, stamp_time)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = (0o100000 | (modes[name] & 0o777)) << 16
            z.writestr(info, files[name])
    print("%s" % out)
    print("  Open Office Online Server %s%s (%s), %d files" % (version, label, commit[:12], len(files)))
    print("  ProductCode %s" % values["{productcode}"])


if __name__ == "__main__":
    main()
