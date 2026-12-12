#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# Checks that the Windows programs call nothing outside this source tree but
# what os_calls.txt lists - function by function, with the objects that call
# it (README, "Calls into the operating system"; "Coding standards", rule 18).
#
# The rule: every call into the operating system is a way in for whatever is
# wrong or hostile on the other side, so there are as few of them as the
# program can do with, each is known, and none is added without being seen.
# A list of what is forbidden would only hold what somebody thought of; so
# this is the other way round, as check_calls.py is for the C library:
# everything is forbidden that is not on the list.
#
# What is compared: the symbols the objects leave undefined and no object of
# the tree defines - the functions of the Windows API and of the C runtime,
# and the few symbols the compiler refers to by itself. For each, the list
# names the objects that may refer to it. The check fails
#
#   - where an object refers to a function the list does not give it: a new
#     call into the system. Do without it; or, if the program cannot, put it
#     on the list, in the section that says what it is for;
#   - where the list gives an object a function it no longer refers to: the
#     list is the inventory, and it is exact. Take the entry out - that is
#     how the list gets shorter.
#
# A function that is looked up by its name at run time leaves no symbol in an
# object. The worker does that (lokworker.c, sym) for what it uses of user32
# and GDI - the libraries LibreOffice has brought into the process - and for
# LibreOfficeKit's entry. Those calls are read from the source instead
# (--by-name): the second argument of every sym() call is a $DESCRIPTOR
# constant with the function's name, and the list has it with the object
# "lokworker(by-name)".
#
# What it cannot see: what LibreOffice itself calls - it is a guest in the
# worker's process, kept in by the sandbox and not by this list; and how
# often a function is called, or with what. It counts the doors, not the
# traffic.
#
#   check_oscalls.py --nm NM [--by-name source.c] [--write] --list os_calls.txt object...
#
# --write: put the list in step with the objects - the entries that are
# there keep their sections, new functions go to a section "not yet
# sorted", from which they are moved by hand, to the reason they have.
import argparse
import os
import re
import subprocess
import sys

# sym(lib, &k_name) or sym((void *) lib, &k_name), and the constant it names
SYM_CALL = re.compile(r'\bsym\(\s*(?:\(\s*void\s*\*\s*\)\s*)?\w+\s*,\s*&(\w+)\s*\)')
CONSTANT = re.compile(r'\$DESCRIPTOR\(\s*(\w+)\s*,\s*"([^"]*)"\s*\)')


def imports(nm, objects):
    """{function: {object, ...}} of what the objects refer to and none of them defines."""
    defined, undefined = set(), {}
    for path in objects:
        out = subprocess.run([nm, path], capture_output=True, text=True, check=True).stdout
        name = os.path.basename(path)
        name = name[:-2] if name.endswith('.o') else name
        for line in out.splitlines():
            parts = line.split()
            if len(parts) == 2 and parts[0] == 'U':
                undefined.setdefault(parts[1], set()).add(name)
            elif len(parts) == 3 and parts[1] in 'TtDdBbRrCc':
                defined.add(parts[2])
    # a function of a DLL is referred to through its import slot (__imp_X)
    # or by its name, depending on how it is declared: the same function
    found = {}
    for symbol, objs in undefined.items():
        if symbol not in defined:
            found.setdefault(symbol[6:] if symbol.startswith('__imp_') else symbol, set()).update(objs)
    return found


def by_name(path):
    """{function: {'<source>(by-name)'}} of what a source looks up by name at
    run time: for every sym() call, the text of the $DESCRIPTOR constant it
    passes - the nearest one of that name above the call."""
    with open(path, encoding='utf-8', newline='') as f:
        text = f.read()
    who = os.path.splitext(os.path.basename(path))[0] + '(by-name)'
    found = {}
    for call in SYM_CALL.finditer(text):
        texts = [c.group(2) for c in CONSTANT.finditer(text, 0, call.start()) if c.group(1) == call.group(1)]
        if not texts:
            # not understood is not the same as not there: say so, loudly
            sys.exit('check_oscalls: %s: sym(..., &%s): no $DESCRIPTOR constant of that name above the call'
                     % (path, call.group(1)))
        found.setdefault(texts[-1], set()).add(who)
    return found


def read_list(path):
    """The list: ({function: {object, ...}}, its lines as they are)."""
    listed, lines = {}, []
    with open(path, encoding='utf-8', newline='') as f:
        # splitlines: a checkout on Windows may have given the list CRLF
        for line in f.read().splitlines():
            lines.append(line)
            text = line.strip()
            if text and not text.startswith('#'):
                parts = text.split()
                listed[parts[0]] = set(parts[1:])
    return listed, lines


def entry(function, objects):
    return '%-44s %s' % (function, ' '.join(sorted(objects)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--nm', default='nm')
    ap.add_argument('--list', required=True)
    ap.add_argument('--write', action='store_true')
    ap.add_argument('--by-name', action='append', default=[])
    ap.add_argument('objects', nargs='+')
    a = ap.parse_args()
    found = imports(a.nm, a.objects)
    for source in a.by_name:
        for function, who in by_name(source).items():
            found.setdefault(function, set()).update(who)
    listed, lines = read_list(a.list)

    if a.write:
        out, seen = [], set()
        for line in lines:
            text = line.strip()
            if text and not text.startswith('#'):
                function = text.split()[0]
                seen.add(function)
                if function in found:
                    out.append(entry(function, found[function]))
            else:
                out.append(line)
        new = sorted(set(found) - seen, key=str.lower)
        if new:
            while out and not out[-1].strip():
                out.pop()
            out += ['', '# ---- not yet sorted ' + '-' * 52,
                    '# New since the list was last written: each belongs in the section that says what',
                    '# it is for - or out of the program.']
            out += [entry(f, found[f]) for f in new]
        with open(a.list, 'w', encoding='utf-8', newline='') as f:
            f.write('\n'.join(out) + '\n')
        print('check_oscalls: %s written: %d functions, %d of them new' % (a.list, len(found), len(new)))
        return 0

    bad = []
    for function in sorted(set(found) | set(listed), key=str.lower):
        have, may = found.get(function, set()), listed.get(function, set())
        for obj in sorted(have - may):
            bad.append('%s calls %s, which os_calls.txt does not give it: a new call into the operating '
                       'system - do without it, or list it with what it is for' % (obj, function))
        for obj in sorted(may - have):
            bad.append('%s no longer calls %s: take the entry out of os_calls.txt' % (obj, function))
    for line in bad:
        print('check_oscalls: ' + line)
    if bad:
        return 1
    pairs = sum(len(v) for v in found.values())
    print('check_oscalls: %d objects call %d functions outside the tree (%d calls by object), each as '
          'os_calls.txt lists it' % (len(a.objects), len(found), pairs))
    return 0


if __name__ == '__main__':
    sys.exit(main())
