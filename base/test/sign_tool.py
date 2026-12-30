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
"""sign_tool.py - stands in for signtool.exe in sign_test.py

Takes the command line tools/Sign-WopiFiles.ps1 gives signtool, and holds
the script to it: "sign", the certificate by /sha1, SHA-256 for the file,
a timestamp server with /tr and SHA-256 for it with /td after it, the
description, then the files. "Signs" a file by writing <file>.sig, which
is what the test's Get-SignatureState takes for a signature, and writes
what signtool writes: its results to standard output, its errors to
standard error, and an exit code of 1 if a file was left.

Like signtool it goes on to the next file after an error.

The test sets, in the environment:

    SIGN_TEST_LOG    a file that gets a line for each run: the timestamp
                     server and the files, separated by tabs
    SIGN_TEST_FAIL   files that cannot be signed: folder/name=n, several
                     separated by ';' - the file fails in the first n runs
                     of this call of the script, in all of them for n = *
    SIGN_TEST_DEAD   a timestamp server that answers for no file
    SIGN_TEST_LIE    a file (folder/name) that is reported as signed and
                     is not
    SIGN_TEST_KEY    a number n: the key can be used for n files of a run
                     and for none after them (0: for none - the token is
                     not there, or its PIN prompt was cancelled)
"""
import os
import sys


def main():
    args = sys.argv[1:]
    d = args.index("/d")
    options, files = args[:d + 2], args[d + 2:]
    tr = options.index("/tr")
    if not (options[:2] == ["sign", "/sha1"] and options[options.index("/fd") + 1] == "SHA256" and
            options[tr + 2:tr + 4] == ["/td", "SHA256"] and files):
        sys.stderr.write("sign_tool: not the command line of Sign-WopiFiles.ps1: %r\n" % args)
        return 2
    url = options[tr + 1]
    with open(os.environ["SIGN_TEST_LOG"], "a") as f:
        f.write("\t".join([url] + files) + "\n")
    with open(os.environ["SIGN_TEST_LOG"]) as f:
        run = sum(1 for _ in f)

    fail = dict(part.split("=") for part in os.environ.get("SIGN_TEST_FAIL", "").split(";") if part)
    key = os.environ.get("SIGN_TEST_KEY", "")
    dead = os.environ.get("SIGN_TEST_DEAD", "")
    lie = os.environ.get("SIGN_TEST_LIE", "")
    done = errors = 0
    for path in files:
        name = "/".join(path.replace("\\", "/").split("/")[-2:])
        said = ""
        if key != "" and done >= int(key):
            # a cancelled PIN prompt: SCARD_W_CANCELLED_BY_USER
            said = ('SignTool Error: An unexpected internal error has occurred.\n'
                    'Error information: "Error: SignerSign() failed." (-2146434962/0x8010006e)\n')
        elif url == dead:
            said = ("SignTool Error: The specified timestamp server either could not be reached or returned an "
                    "invalid response.\n")
        elif name in fail and (fail[name] == "*" or run <= int(fail[name])):
            said = "SignTool Error: The file is being used by another process.\n"
        if said:
            sys.stderr.write(said + "SignTool Error: An error occurred while attempting to sign: %s\n" % path)
            errors += 1
        else:
            if name != lie:
                with open(path + ".sig", "w") as f:
                    f.write(url)
            sys.stdout.write("Done Adding Additional Store\nSuccessfully signed: %s\n" % path)
            done += 1
    sys.stdout.write("\nNumber of files successfully Signed: %d\nNumber of warnings: 0\nNumber of errors: %d\n"
                     % (done, errors))
    return 1 if errors else 0


sys.exit(main())
