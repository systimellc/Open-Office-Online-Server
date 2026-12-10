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
# and has rules of its own (vmsrt/README.md). Its zones take their memory
# from mmap and VirtualAlloc, never from malloc; its diagnostics - the
# message about a damaged block, the zone's statistics - are formatted
# with the C library's snprintf and written with fprintf, and it reads
# VRT_VM_CHECK with getenv.
#
# What is not a C library function is not looked at here: vmsrt's
# routines, the product's own, and the operating system's interfaces
# (Windows API functions; on Linux the system calls are reached through
# the C library, hence their names below). Memory that the operating
# system or LibreOffice allocates for the program is accounted for where
# it is received (dsc.h, "Memory", lists the places).
#
#   check_calls.py --platform linux|windows --names FILE --nm NM object...
#
# FILE has the C library's function names, one per line (made by the
# Makefile and wincheck.sh). Exit status 1 if an object calls one that is
# not allowed.
import argparse, subprocess, sys

# what the product may call of the C library, and why
ALLOWED = {
    "linux": {
        # system calls, through the C library's wrappers: none of them
        # allocates; they take descriptors and memory of the caller's
        "open": "file descriptor of a file the worker reads or writes",
        "read": "system call: reads into the caller's buffer",
        "write": "system call: writes from the caller's buffer",
        "close": "system call",
        "access": "system call: does a file exist (the worker's notes)",
        "nanosleep": "system call: the worker's short waits (sleep_ms)",
        "clock_gettime": "system call: the monotonic clock (mono_ms)",
        "_exit": "system call: ends the worker at once, without exit handlers - "
                 "LibreOffice's own shutdown is what must not run",
        # locks: the memory of a mutex is the program's own (a static variable)
        "pthread_mutex_lock": "the worker's lock around what LibreOffice's callbacks write",
        "pthread_mutex_unlock": "the same lock",
        # loading LibreOffice: the loader keeps its own memory - nothing the
        # program could hand it, and LibreOffice allocates with its own
        # allocator in any case
        "dlopen": "loads LibreOfficeKit (lokworker.c, Linux)",
        "dlsym": "finds its entry point",
        "dlerror": "says why it could not be loaded",
        # the fault report of an invalid descriptor (coding standard 15):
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
        "sigaction": "sets the handler of SIGSEGV/SIGBUS, and the default action back (dsc.c)",
        "sigemptyset": "the empty signal mask of that handler (dsc.c)",
        "raise": "the fault's signal again after its report: the default action ends the process (dsc.c)",
        "alarm": "the watchdog of a fault report that hangs (dsc.c, fault_signal)",
        "pause": "a second faulting thread waits for the end the first brings (dsc.c, fault_signal)",
        # compiler support: called by code the compiler adds when a stack
        # canary was overwritten; the process ends
        "__stack_chk_fail": "stack protector (-fstack-protector), compiler-generated",
    },
    "windows": {
        "_exit": "ends the worker at once, without exit handlers - LibreOffice's own "
                 "shutdown is what must not run (lokworker.c, quit)",
        # compiler support: the handler the compiler names for every
        # __try/__except block (structured exception handling); called by
        # Windows when an exception passes through such a block
        "__C_specific_handler": "__try/__except around the worker's stack walk (lokworker.c, "
                                "watch_look), compiler-generated",
    },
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
    ap.add_argument("objects", nargs="+")
    a = ap.parse_args()
    clib = c_library_names(a.names)
    if len(clib) < 500:
        # a list that short is not the C library's: the check would pass
        # for the wrong reason
        raise SystemExit("check_calls: only %d names in %s - not a C library's list" % (len(clib), a.names))
    allowed = ALLOWED[a.platform]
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
