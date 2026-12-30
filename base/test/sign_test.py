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
"""sign_test.py - runs tools/Sign-WopiFiles.ps1 with a stand-in for signtool

The script signs with signtool.exe and a certificate of the Windows
certificate store, and looks at the result with
Get-AuthenticodeSignature. None of the three exists where this test suite
runs. What the script does with them does: which files it gives to
signtool, in how many runs, what it does when a run leaves a file
unsigned, when a timestamp server is down, when the key cannot be used -
and what it then reports and returns. That is run here, under PowerShell 7
(pwsh), with three stand-ins:

    sign_tool.py    for signtool.exe: takes signtool's command line,
                    "signs" a file by writing <file>.sig next to it, fails
                    as the test tells it to, and writes down each of its
                    runs - a run is a process, and a process is what a USB
                    token asks its PIN for
    sign_stubs.ps1  for the certificate store, the search for signtool and
                    the look at a file's signature (signed: <file>.sig is
                    there), and for the three seconds between two runs

The script under test is the one of the tree, unchanged but for one line
put in front of its settings that reads sign_stubs.ps1 - so that its own
functions of those names are replaced and everything else is its own.

    python3 -I sign_test.py [pwsh]      "make check-sign" runs it where
                                        PowerShell is installed
"""
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "..", "tools", "Sign-WopiFiles.ps1")
WORK = os.path.join(HERE, "build", "sign")
# the script's own two timestamp servers, in its order
U1, U2 = "http://timestamp.digicert.com", "http://timestamp.sectigo.com"

checks = fails = 0


def check(ok, what):
    global checks, fails
    checks += 1
    if not ok:
        fails += 1
    print("  %s %s" % ("ok  " if ok else "FAIL", what))


def setup():
    """A new work directory: the script with the stubs read in, a launcher
    for the stand-in of signtool, and the files of a package as the WOPI
    server's has them - three programs, 42 language DLLs of one name in a
    folder each, two files of a PowerShell module - none of them signed.
    Returns the files."""
    shutil.rmtree(WORK, ignore_errors=True)
    os.makedirs(WORK)
    with open(SCRIPT, encoding="utf-8-sig", newline="") as f:
        text = f.read()
    mark = "# ---- settings ---"
    assert text.count(mark) == 1, "the script has no line %r to put the stubs in front of" % mark
    text = text.replace(mark, ". '%s'\r\n%s" % (os.path.join(HERE, "sign_stubs.ps1"), mark))
    with open(os.path.join(WORK, "sign.ps1"), "w", encoding="utf-8-sig", newline="") as f:
        f.write(text)
    # a program PowerShell can start, whatever the mode of sign_tool.py is
    tool = os.path.join(WORK, "signtool")
    with open(tool, "w") as f:
        f.write('#!/bin/sh\nexec "%s" -I "%s" "$@"\n' % (sys.executable, os.path.join(HERE, "sign_tool.py")))
    os.chmod(tool, 0o755)
    names = ["bin/wopisvc.exe", "bin/lokworker.exe", "bin/entropyd.exe"]
    names += ["lang/l%02d/wopiui.dll" % n for n in range(1, 43)]
    names += ["WopiFarm/WopiFarm.psm1", "WopiFarm/WopiFarm.psd1"]
    for n in names:
        os.makedirs(os.path.dirname(os.path.join(WORK, n)), exist_ok=True)
        with open(os.path.join(WORK, n), "w") as f:
            f.write("x")
    return [os.path.join(WORK, n) for n in names]


def sign(pwsh, args, **env):
    """One call of the script. Returns its exit code, what it wrote, and the
    runs of the stand-in: for each the timestamp server and the files."""
    e = dict((k, v) for k, v in os.environ.items()
             if not (k.startswith("WOPI_") or k.startswith("SIGN_TEST_") or k == "TF_BUILD"))
    e["SIGN_TEST_TOOL"] = os.path.join(WORK, "signtool")
    e["SIGN_TEST_LOG"] = os.path.join(WORK, "runs.log")
    e.update(env)
    p = subprocess.run([pwsh, "-NoProfile", "-File", os.path.join(WORK, "sign.ps1")] + args,
                       env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
    runs = []
    if os.path.exists(e["SIGN_TEST_LOG"]):
        with open(e["SIGN_TEST_LOG"]) as f:
            for line in f:
                parts = line.rstrip("\n").split("\t")
                runs.append((parts[0], parts[1:]))
        os.remove(e["SIGN_TEST_LOG"])
    return p.returncode, p.stdout, runs


def signed(files):
    return [f for f in files if os.path.exists(f + ".sig")]


def listfile(files, bom=False, crlf=False):
    """a file for -PathList, as MSBuild's WriteLinesToFile may write it"""
    path = os.path.join(WORK, "list.txt")
    eol = "\r\n" if crlf else "\n"
    with open(path, "w", encoding="utf-8-sig" if bom else "utf-8", newline="") as f:
        f.write("".join(n + eol for n in files))
    return path


def sizes(runs):
    return [(url, len(files)) for url, files in runs]


def main():
    pwsh = sys.argv[1] if len(sys.argv) > 1 else "pwsh"

    files = setup()
    parse = ("$t = $null; $e = $null; [void][System.Management.Automation.Language.Parser]::ParseFile("
             "'%s', [ref]$t, [ref]$e); $e | ForEach-Object { $_.ToString() }; 'errors: ' + $e.Count" % SCRIPT)
    p = subprocess.run([pwsh, "-NoProfile", "-Command", parse], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       universal_newlines=True)
    check(p.stdout.strip() == "errors: 0", "PowerShell's own parser reads the script without an error%s"
          % ("" if p.stdout.strip() == "errors: 0" else " - " + p.stdout.strip()[-300:]))

    print("a call is one process")
    code, out, runs = sign(pwsh, ["-PathList", listfile(files)])
    check(code == 0 and len(runs) == 1 and runs[0] == (U1, files) and signed(files) == files,
          "the 47 files of a list are signed by one run of signtool, in the order of the list (%d runs)" % len(runs))
    check(out.count('signed with "CN=Test"') == 47 and "lang\\l07\\wopiui.dll: signed with" in out and
          "signtool:" not in out,
          "each is reported as signed, a language DLL with its folder; what signtool wrote stays out of the log")
    code, out, runs = sign(pwsh, ["-PathList", listfile(files)])
    check(code == 0 and runs == [] and out.count("already signed and timestamped") == 47,
          "called again: nothing is signed a second time, and signtool is not started")
    for f in files[5:9]:
        os.remove(f + ".sig")
    code, out, runs = sign(pwsh, ["-PathList", listfile(files)])
    check(code == 0 and runs == [(U1, files[5:9])] and out.count("already signed") == 43,
          "four of them unsigned: one run signs those four and no other")

    print("-PathList and -Path")
    files = setup()
    code, out, runs = sign(pwsh, ["-Path", files[0], "-PathList", listfile(files[:3], bom=True, crlf=True)])
    check(code == 0 and runs == [(U1, files[:3])],
          "a list with a byte order mark and CRLF is read; a file named by both is signed once")
    code, out, runs = sign(pwsh, ["-Path", files[3]])
    check(code == 0 and runs == [(U1, [files[3]])],
          "-Path alone with one file, as the package and the wizard are signed")
    code, out, runs = sign(pwsh, ["-PathList", listfile(["", files[4], "  ", "  " + files[5] + "  "])])
    check(code == 0 and runs == [(U1, files[4:6])], "empty lines, and blanks around a name, do not count")
    code, out, runs = sign(pwsh, ["-PathList", os.path.join(WORK, "nolist.txt")])
    check(code == 1 and runs == [] and "error WOPISIGN: could not read the list of files" in out,
          "a list that is not there is an error, and nothing is signed")
    code, out, runs = sign(pwsh, ["-PathList", listfile([files[6], os.path.join(WORK, "bin", "nosuch.exe")])])
    check(code == 1 and runs == [] and "error WOPISIGN: no such file: " in out and signed(files[6:7]) == [],
          "a file of the list that is not there is an error before anything is signed")
    code, out, runs = sign(pwsh, ["-PathList", listfile([])])
    check(code == 1 and runs == [] and "no file to sign (-Path, -PathList)" in out, "an empty list is an error")
    before = signed(files)
    code, out, runs = sign(pwsh, ["-PathList", listfile(files)], WOPI_SIGN="off")
    check(code == 0 and runs == [] and "nothing signed or checked" in out and signed(files) == before,
          "WOPI_SIGN=off: nothing is signed, and that is no error")
    code, out, runs = sign(pwsh, ["-PathList", listfile(files), "-Configuration", "Debug"])
    check(code == 0 and runs == [], "a Debug build is not signed")

    print("what a run leaves is tried again, the timestamp servers in turn")
    files = setup()
    code, out, runs = sign(pwsh, ["-PathList", listfile(files)], SIGN_TEST_FAIL="l07/wopiui.dll=1")
    check(code == 0 and runs == [(U1, files), (U2, [files[9]])] and signed(files) == files,
          "a file the first run left is given to a second run by itself, with the other server; the 46 are "
          "not signed again")
    check("signtool: SignTool Error: The file is being used by another process." in out and
          out.count('signed with "CN=Test"') == 47,
          "what signtool wrote in the run that left a file is in the log, and all 47 are reported as signed")
    files = setup()
    code, out, runs = sign(pwsh, ["-PathList", listfile(files)], SIGN_TEST_DEAD=U1)
    check(code == 0 and sizes(runs) == [(U1, 47), (U2, 47)] and signed(files) == files,
          "a timestamp server that is down costs one run: the next asks the other server")
    files = setup()
    code, out, runs = sign(pwsh, ["-PathList", listfile(files)], SIGN_TEST_FAIL="bin/lokworker.exe=*")
    check(code == 1 and sizes(runs) == [(U1, 47), (U2, 1), (U1, 1), (U2, 1)] and len(signed(files)) == 46,
          "a file that cannot be signed: four runs - each server twice, in turn -, then an error (exit code %d)"
          % code)
    check(("error WOPISIGN: could not sign " + files[1] + ": SignTool Error: The file is being used") in out and
          ("run 4 of at most 4, with the timestamp server " + U2) in out and "lokworker.exe: not signed" in out and
          out.count('signed with "CN=Test"') == 46,
          "the error names the file, what signtool wrote and the run; the 46 others are reported as signed")
    files = setup()
    code, out, runs = sign(pwsh, ["-PathList", listfile(files)], WOPI_SIGN_TIMESTAMP=U2, SIGN_TEST_DEAD=U2)
    check(code == 1 and sizes(runs) == [(U2, 47), (U2, 47)] and
          "error WOPISIGN: could not sign 47 of the 47 files of this call (the lines above name them)" in out and
          out.count(": not signed") == 47,
          "one server given, and down: two runs, then an error that counts the files; the log names each")

    files = setup()
    code, out, runs = sign(pwsh, ["-PathList", listfile(files[:3])], SIGN_TEST_LIE="bin/wopisvc.exe")
    check(code == 1 and sizes(runs) == [(U1, 3), (U2, 1), (U1, 1), (U2, 1)] and signed(files) == files[1:3] and
          ("error WOPISIGN: could not sign " + files[0] + ": ") in out and "signtool exit code 0" in out and
          out.count('signed with "CN=Test"') == 2,
          "signtool's word is not taken for it: a file it calls signed and that is not is tried again, and "
          "is an error in the end")

    print("a key that cannot be used is asked for once")
    files = setup()
    code, out, runs = sign(pwsh, ["-PathList", listfile(files)], SIGN_TEST_KEY="0")
    check(code == 0 and sizes(runs) == [(U1, 47)] and signed(files) == [] and
          "warning WOPISIGN: not signed: 47 of the 47 files of this call" in out and
          "is the USB token plugged in" in out and "0x8010006e" in out,
          "no second run; without WOPI_SIGN a warning, and the build goes on (exit code %d, %d run)"
          % (code, len(runs)))
    files = setup()
    code, out, runs = sign(pwsh, ["-PathList", listfile(files)], SIGN_TEST_KEY="0", WOPI_SIGN="required")
    check(code == 1 and sizes(runs) == [(U1, 47)] and "error WOPISIGN: cannot sign 47 of the 47 files" in out,
          "with WOPI_SIGN=required it is an error")
    files = setup()
    code, out, runs = sign(pwsh, ["-PathList", listfile(files)], SIGN_TEST_KEY="45", WOPI_SIGN="required")
    check(code == 1 and sizes(runs) == [(U1, 47)] and signed(files) == files[:45] and
          out.count('signed with "CN=Test"') == 45 and
          ("error WOPISIGN: cannot sign " + files[45] + ", " + files[46] + ": the private key") in out,
          "a token pulled out after 45 files: those are signed and reported so, the two others named, no new run")

    print("what a call is refused for, as before")
    files = setup()
    code, out, runs = sign(pwsh, ["-Path", files[0]], SIGN_TEST_NOCERT="1")
    check(code == 0 and runs == [] and "warning WOPISIGN: not signed: the code-signing certificate" in out,
          "the certificate not on the machine: a Release build warns and signs nothing")
    code, out, runs = sign(pwsh, ["-Path", files[0]], SIGN_TEST_NOCERT="1", WOPI_SIGN="required")
    check(code == 1 and runs == [] and "error WOPISIGN: cannot sign: the code-signing certificate" in out,
          "with WOPI_SIGN=required that is an error")
    code, out, runs = sign(pwsh, ["-Path", files[0]], WOPI_SIGN_THUMBPRINT="7a6751a35e044819379fa065546b357a30056cd5")
    check(code == 1 and runs == [] and "40 hex digits is the SHA-1 thumbprint" in out,
          "a SHA-1 thumbprint in place of the certificate's SHA-256 hash is refused")

    shutil.rmtree(WORK, ignore_errors=True)
    print("\nsign_test: %d checks, %d failed" % (checks, fails))
    sys.exit(1 if fails else 0)


main()
