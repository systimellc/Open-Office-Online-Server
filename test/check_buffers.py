#!/usr/bin/env python3
#
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# check_buffers.py - README, "Coding standards", rule 21: no pointer
# arithmetic and no indexing outside the accessors of dscacc.h.
#
# clang's -Wunsafe-buffer-usage names every operation that reaches memory
# through a raw address with an offset - p[i], p + n, p++, a subscript of a
# fixed array, even with a constant index. In the product's sources none is
# allowed: every byte, every element and every character is reached through
# its descriptor (rd_*/wr_*, arr_get/arr_put, ch_at/ch_put), whose one
# implementation stands between "#pragma clang unsafe_buffer_usage begin"
# and "end" in the accessor header(s) the program names. This script
#
#   - compiles every C source of the program's directories (the
#     "check_buffers" section of standards.json: "sources") with clang and
#     that warning only, syntax only - a source that does not compile fails,
#     because clang says nothing about buffers in a file with errors;
#   - counts the warnings by the file they are in (a header's in the
#     header);
#   - fails on any warning in the sources that have been brought to the
#     rule ("strict": a directory or a file, each with why), and lists the
#     count of every other source, so that what is left can be seen;
#   - fails where the pragma that switches the warning off appears in any
#     file but the accessors ("accessors", each with why).
#
# The Windows-only code (src/win, and the worker's own) is compiled for
# Windows by test/wincheck.sh, which runs this script on it with the flags
# of its type check: --windows "<clang flags>" compiles "windows" of the
# section (with "windows_extra", the flags a file needs besides) and holds
# the strict ones of them to the rule the same way.
#
#   python3 -I check_buffers.py            (from test/; make check runs it)
#   python3 -I check_buffers.py --windows "<flags>"   (test/wincheck.sh)

import argparse
import json
import os
import re
import shlex
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..'))
ap = argparse.ArgumentParser()
ap.add_argument('--windows', default=None, help="the Windows type check's clang flags (test/wincheck.sh)")
ARGS = ap.parse_args()

with open(os.path.join(ROOT, 'standards.json'), encoding='utf-8') as fh:
    CFG = json.load(fh).get('check_buffers', {})


def reasons(key):
    """an object of names and their reasons; a name without one is refused,
    as an exception nobody can explain is no exception"""
    out = CFG.get(key, {})
    for name, why in out.items():
        if not isinstance(why, str) or not why.strip():
            sys.exit('check_buffers: "%s": %s has no reason' % (key, name))
    return out


SOURCES = CFG.get('sources', []) if ARGS.windows is None else CFG.get('windows', [])
STRICT = reasons('strict')
ACCESSORS = reasons('accessors')
INCLUDES = CFG.get('includes', [])
EXTRA = CFG.get('windows_extra', {}) if ARGS.windows is not None else {}
for d in SOURCES + list(STRICT) + list(ACCESSORS) + INCLUDES + list(EXTRA):
    if not os.path.exists(os.path.join(ROOT, d)):
        sys.exit('check_buffers: standards.json names %s, which is not in the tree' % d)

CLANG = shutil.which('clang')
if not CLANG:
    sys.exit('check_buffers: clang is needed (16 or later: -Wunsafe-buffer-usage for C) and is not installed')

CHECK = ['-fsyntax-only', '-ferror-limit=0', '-Wno-everything', '-Wunsafe-buffer-usage']
if ARGS.windows is None:
    FLAGS = ['-std=gnu11'] + CHECK + ['-I' + os.path.join(ROOT, d) for d in INCLUDES]
else:
    FLAGS = shlex.split(ARGS.windows) + CHECK
WARN = re.compile(r'^(.*?):(\d+):\d+: warning: unsafe (?:buffer access|pointer arithmetic)')


def rel(p):
    return os.path.relpath(os.path.normpath(os.path.join(HERE, p)), ROOT).replace(os.sep, '/')


def strict(path):
    """is path in a strict directory, or a strict file?"""
    return any(path == s or path.startswith(s.rstrip('/') + '/') for s in STRICT)


files = []
for d in SOURCES:
    if d.endswith('.c'):
        files.append(d)                  # a single file (the worker, for Windows)
    else:
        for name in sorted(os.listdir(os.path.join(ROOT, d))):
            if name.endswith('.c'):
                files.append(d.rstrip('/') + '/' + name)

counts = {}
places = {}
broken = []
for f in files:
    extra = [x.replace('{root}', ROOT) for x in EXTRA.get(f, [])]
    r = subprocess.run([CLANG] + FLAGS + extra + [os.path.join(ROOT, f)], capture_output=True, text=True, cwd=HERE)
    if r.returncode != 0:
        broken.append((f, r.stderr.strip().splitlines()[:3]))
        continue
    seen = set()
    for line in r.stderr.splitlines():
        m = WARN.match(line)
        if not m:
            continue
        p = rel(m.group(1))
        if p.startswith('../') or (p, m.group(2)) in seen:
            continue                     # outside the tree, or a header's warning seen again
        seen.add((p, m.group(2)))
        counts[p] = counts.get(p, 0) + 1
        places.setdefault(p, []).append(int(m.group(2)))

# a header's warnings come once from every source that includes it
for p in places:
    places[p] = sorted(set(places[p]))
    counts[p] = len(places[p])

fails = 0
for f, why in broken:
    print('check_buffers: %s does not compile, so clang reports nothing about it:' % f)
    for w in why:
        print('    ' + w)
    fails += 1

# the pragma that switches the warning off: only in the accessors
pragma = re.compile(r'#\s*pragma\s+clang\s+unsafe_buffer_usage')
for d in [x for x in SOURCES + ['src/common'] if not x.endswith('.c')]:
    for name in sorted(os.listdir(os.path.join(ROOT, d))):
        p = d.rstrip('/') + '/' + name
        if not name.endswith(('.c', '.h')) or p in ACCESSORS:
            continue
        with open(os.path.join(ROOT, p), encoding='utf-8', errors='replace') as fh:
            if pragma.search(fh.read()):
                print('check_buffers: %s switches the check off (#pragma clang unsafe_buffer_usage) - only the '
                      'accessors may (standards.json, check_buffers, "accessors")' % p)
                fails += 1

for p in sorted(counts):
    if strict(p):
        print('check_buffers: %s: %d raw access(es), lines %s - reach the bytes through their descriptor '
              '(dscacc.h)' % (p, counts[p], ', '.join(map(str, places[p][:12]))))
        fails += 1

rest = sorted((p for p in counts if not strict(p)), key=lambda p: -counts[p])
if rest:
    print('check_buffers: still to be brought to the rule: %s' %
          ', '.join('%s %d' % (p, counts[p]) for p in rest))
if fails:
    print('check_buffers: %d failure(s)' % fails)
    sys.exit(1)
print('check_buffers: %d sources compiled%s; no raw access to memory in %s - every byte, element and character '
      'through its descriptor (README, coding standard 21)' %
      (len(files), '' if ARGS.windows is None else ' for Windows', ', '.join(sorted(STRICT))))
