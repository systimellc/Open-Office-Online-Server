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

# Checks that the product's objects call nothing of the C library but what
# is listed below, with the reason it is there.
#
# The rule (src/common/dsc.h, "Memory"): the program's memory comes from
# vmsrt - LIB$GET_VM and its zones, STR$ strings, LIB$MOVC5 and
# LIB$MOVC5_64 for copies -
# and the C library is not used for memory or strings at all. Before
# 0.30.550 the checks had a list of names that must not appear (memcpy,
# malloc, strlen ...). A list of what is forbidden only catches what
# somebody thought of: qsort allocates, so do fopen, strdup's relatives,
# the printf family with some formats, getaddrinfo, opendir; strtol and
# getenv have their own surprises. So this is the other way round: every
# function of the C library is forbidden - every name the C library
# exports (Linux) or declares in its headers (Windows, mingw-w64's C
# runtime headers) - except the few below. A call to anything else fails
# the check with the name of the object and of the function, also one
# that nobody has thought of yet.
#
# vmsrt itself is not checked here: it is the library the rule is about,
# and has a check of its own (vmsrt/calls.txt and calls-cluster.txt, "make
# check-syms" there; vmsrt/README.md, "What VMSRT takes from the C
# library"). Its zones take their memory from mmap and VirtualAlloc, never
# from malloc; every text it puts together - the report of a program
# error, the message about a damaged block, the listing of a zone, the
# name of a resource, the farm's configuration - is made by its own
# routines and written with the system call, and its settings are read
# from the environment without getenv.
#
# What is not a C library function is not looked at here: vmsrt's
# routines, the product's own, and the operating system's interfaces
# (Windows API functions; on Linux the system calls are reached through
# the C library, hence their names below). Memory that the operating
# system or LibreOffice allocates for the program is accounted for where
# it is received (dsc.h, "Memory", lists the places).
#
#   check_calls.py --platform linux|windows --names FILE --nm NM
#                  [--extra ALLOW] object...
#
# FILE has the C library's function names, one per line (made by the
# Makefile and wincheck.sh). ALLOW adds the calls one program makes beyond
# the library's, each with its reason: "name  reason", one per line, #
# for comments - the entropy daemon's system calls (entropyd/calls.txt).
# Exit status 1 if an object calls one that is not allowed, or if ALLOW
# names one without a reason.
import argparse, subprocess, sys

# what the base library may call of the C library, and why. A program that
# uses the library adds its own calls with --extra, each with its reason
# (the WOPI server: test/calls-linux.txt and test/calls-windows.txt; the
# entropy daemon: entropyd/calls.txt).
ALLOWED = {
    "linux": {
        # the fault report of an invalid descriptor (coding standard 15):
        # written to stderr with the system call, which takes the caller's
        # buffer and allocates nothing (dsc.c, stderr_line)
        "write": "system call: the fault report written to stderr (dsc.c)",
        # the loader names the module and the nearest symbol of a return
        # address from its own tables - nothing is allocated, and the
        # process ends right after the report (dsc.c, stack_lines)
        "dladdr": "module and symbol of a return address in the fault report (dsc.c)",
        # the report of a segmentation fault (dsc.c, dsc_fault_init): the
        # handler of SIGSEGV and SIGBUS is set and taken down with the
        # system calls; the signal is raised again after the report, so the
        # process ends by its default action; a watchdog alarm ends a report
        # that hangs; a second faulting thread waits for that end. None of
        # it allocates.
        "sigaction": "sets the handler of SIGSEGV/SIGBUS and the default action back, and the handler of a "
                     "report's time limit (dsc.c, fault_signal, report_limit)",
        "sigemptyset": "the empty signal mask of that handler (dsc.c)",
        "raise": "the fault's signal again after its report: the default action ends the process (dsc.c)",
        "alarm": "the time limit of a fault report that hangs: of a segmentation fault's and of a program "
                 "error's (dsc.c, fault_signal, report_limit)",
        "pause": "a second faulting thread waits for the end the first brings (dsc.c, fault_signal)",
        # compiler support: called by code the compiler adds when a stack
        # canary was overwritten; the process ends
        "__stack_chk_fail": "stack protector (-fstack-protector), compiler-generated",
    },
    # on Windows the library's fault report calls the system, not the C
    # library: nothing of it is allowed
    "windows": {},
}


def c_library_names(path):
    names = set()
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            n = line.strip().split("@")[0]
            if n:
                names.add(n)
    return names


def undefined(nm, obj):
    out = subprocess.run([nm, "-u", obj], capture_output=True, text=True)
    if out.returncode != 0:
        raise SystemExit("check_calls: %s -u %s failed: %s" % (nm, obj, out.stderr.strip()))
    for line in out.stdout.splitlines():
        parts = line.split()
        if not parts:
            continue
        name = parts[-1]
        # Windows: a function of a DLL is called through its import entry
        if name.startswith("__imp_"):
            name = name[len("__imp_"):]
        yield name


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--platform", choices=sorted(ALLOWED), required=True)
    ap.add_argument("--names", required=True, help="the C library's function names, one per line")
    ap.add_argument("--nm", default="nm")
    ap.add_argument("--extra", help="further allowed calls of one program, each with its reason")
    ap.add_argument("objects", nargs="+")
    a = ap.parse_args()
    clib = c_library_names(a.names)
    if len(clib) < 500:
        # a list that short is not the C library's: the check would pass
        # for the wrong reason
        raise SystemExit("check_calls: only %d names in %s - not a C library's list" % (len(clib), a.names))
    allowed = dict(ALLOWED[a.platform])
    if a.extra:
        with open(a.extra, encoding="utf-8") as f:
            for line in f:
                line = line.split("#", 1)[0].strip()
                if not line:
                    continue
                parts = line.split(None, 1)
                if len(parts) != 2:
                    raise SystemExit("check_calls: %s: %s has no reason" % (a.extra, parts[0]))
                allowed[parts[0]] = parts[1]
    bad, used = [], {}
    for obj in a.objects:
        for name in undefined(a.nm, obj):
            if name in clib:
                if name in allowed:
                    used.setdefault(name, set()).add(obj.rsplit("/", 1)[-1])
                else:
                    bad.append((obj, name))
    for obj, name in bad:
        print("check_calls: %s calls %s of the C library, which the product does not use "
              "(test/check_calls.py, dsc.h \"Memory\")" % (obj, name))
    if bad:
        return 1
    print("check_calls: %d objects call of the C library only %s" %
          (len(a.objects), ", ".join(sorted(used)) if used else "nothing"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
