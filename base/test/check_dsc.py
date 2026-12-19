#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# Checks the rule on how strings are passed (src/common/dsc.h, "a string's
# bytes, without handing out its pointer"; README, "Strings and memory"):
#
#   a string goes from one function to another as a descriptor, by
#   reference; dsc$a_pointer is taken out of a descriptor only by the
#   routines that implement strings, by a byte loop over one string inside
#   one function, and at a call into the system or LibreOffice - and where
#   such a callee wants a C string, through an accessor that checks the NUL.
#
# The same holds for data longer than a string (65535 bytes): it is a 64-bit
# descriptor (struct dsc64$descriptor, dsc.h "data past 65535 bytes") and
# goes by reference too - never an address with a length beside it.
#
# A source check, because the compiler cannot make it: passing a pointer and
# a length is valid C. Four things are looked for, each the form the rule's
# violations took before the review of 0.50:
#
#   1. the pointer and the length of ONE descriptor passed side by side
#      ("f(x.dsc$a_pointer, x.dsc$w_length)") to anything but the callees
#      listed below, which are the system's or the string routines' own;
#   2. a string constant declared as a C array ("static const char k[] =
#      ...") instead of a $DESCRIPTOR;
#   3. a function of ours that takes "const char *" or "char *" - a C
#      string to read, or a place to write characters to that comes without
#      its length - except the ones listed with the reason: they stand where
#      text arrives from LibreOffice or the system and give it its
#      descriptor. (Up to 0.53.1090 only "const char *" was looked for, and
#      two functions that wrote into a caller's "char *" got past.)
#   4. a function of ours that takes an address and, right after it, a
#      length ("const unsigned char *p, size_t n") - except the ones listed
#      with the reason: the routines that MAKE descriptors and copy bytes
#      (dsc.c), and the few doors where memory enters from outside.
#      Everything else takes a descriptor: 32-bit for a string, 64-bit for
#      data that can pass 65535 bytes.
#   5. a local variable of a control block type (dsc.h, "control blocks": a
#      structure whose first member is a blk_head) that something uses
#      before it is made. Its first use has to make it: blk_init(&x.blk,
#      ...) - after a mem_fill of the whole of it, if there is one -, a
#      call of a function that makes the block it is given (one whose body
#      makes it, found to a fixed point: url_init, buf_init, rq_begin,
#      onestore_open, ...), or a mem_move of a whole block into it (a copy
#      of a block that was made). Arrays of blocks are not looked at: their
#      elements are made one by one where they are filled.
#   6. a structure that holds a descriptor - or a control block - by value
#      and is not a control block itself: its first member is no blk_head
#      (README, coding standard 19: "a structure that holds descriptors - or
#      holds structures that do"). Rule 5 looks at the types that have a
#      head; this one finds the type that should have one. A pointer to a
#      descriptor is not a descriptor held: what it points to is checked
#      where it is used.
#
# The number of the program's control block types is also compared with the
# one its README names (the WOPI server's: coding standard 19): a sentence
# about the code that nothing checks is wrong the first time the code
# changes.
#
# What it cannot see: a pointer copied into a local variable first and
# passed on later. That is what review is for; this keeps the plain forms
# from coming back.
#
# The script belongs to the base library and checks any program built on
# it: which directories, and which exceptions with which reasons, is the
# program's standards.json (below). Not looked at: vmsrt, which has rules
# of its own, and the tests; the WOPI server leaves its setup wizard
# (installer/wrapper) out on purpose.
#
#   python3 -I test/check_dsc.py                            (the base library)
#   python3 -I base/test/check_dsc.py --config standards.json   (a program, from its root)

import argparse
import glob
import os
import re
import sys

# standards.py, in the base library's tools/: -I keeps the module path to
# the standard library, so the directory is named here
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import standards  # noqa: E402

# Where it looks, and the exceptions with their reasons, are the program's:
# the "check_dsc" section of its standards.json (tools/standards.py):
#
#   sources    the program's directories: every rule is checked there
#   context    directories that are read, not checked: the library the
#              program builds on (its control block types, the functions
#              that make them)
#   skip       files of those directories that are not looked at, and why
#   pair_ok    1. callees that may be given a descriptor's pointer and
#              length together - the system's, and the one place in the
#              string routines that takes a descriptor apart - each with the
#              files it may be called so in ("files") and why
#   cstr_ok    3. functions that take a C string, and why
#   ptrlen_ok  4. functions that take an address and a length, and why; a
#              name allowed only in some files names them ("files")
#   copy_ok    5. functions besides mem_move that copy a whole block into
#              the place their first argument points to - a program's
#              checked copy of an element out of its table (the WOPI
#              server's arr_get) - and why; such a call, given the block
#              and its whole size (sizeof x), makes the block as mem_move
#              does
#   readme     where the program's README says how many types are control
#              blocks: its file and a pattern whose group is the number
#              (absent: no README to compare with)
ap = argparse.ArgumentParser()
ap.add_argument('--config', default='', help="the program's standards.json (default: the base library's own)")
args = ap.parse_args()
ROOT, CFG = standards.load(args.config, 'check_dsc')


def dirs_files(key):
    out = []
    for d in CFG.get(key, []):
        if not os.path.isdir(os.path.join(ROOT, d)):
            sys.exit('check_dsc: %s names %s, which is no directory under %s' % (args.config or 'standards.json', d, ROOT))
        out += sorted(glob.glob(os.path.join(ROOT, d, '*.c')))
        out += sorted(glob.glob(os.path.join(ROOT, d, '*.h')))
    return out


SKIP = set(standards.reasons(CFG, 'skip', 'check_dsc'))
SOURCES = [p for p in dirs_files('sources') if os.path.relpath(p, ROOT).replace(os.sep, '/') not in SKIP]
CONTEXT = [p for p in dirs_files('context') if p not in SOURCES]

PAIR_FILES = standards.files_of(CFG, 'pair_ok', 'check_dsc')
PAIR_OK = set(PAIR_FILES)
CSTR_OK = set(standards.reasons(CFG, 'cstr_ok', 'check_dsc'))
PTRLEN_OK = set(standards.reasons(CFG, 'ptrlen_ok', 'check_dsc'))
PTRLEN_FILES = {n: set(v['files']) for n, v in standards.reasons(CFG, 'ptrlen_ok', 'check_dsc').items()
                if isinstance(v, dict) and v.get('files')}
COPY_OK = set(standards.reasons(CFG, 'copy_ok', 'check_dsc'))

pair = re.compile(r'((?:[\w\[\]]+(?:\.|->))+)dsc\$a_pointer\s*,\s*(?:\([^()]*\)\s*)?\1dsc\$w_length')
pair64 = re.compile(r'((?:[\w\[\]]+(?:\.|->))+)dsc64\$pq_pointer\s*,\s*(?:\([^()]*\)\s*)?\1dsc64\$q_length')

# an address parameter followed at once by a parameter that is a length by
# its name (a pointer followed by some other number - a value to store, a
# depth, an id - is not a pair)
ptr_len = re.compile(
    r'(?:const\s+)?(?:unsigned\s+char|char|uint8_t|void|wchar_t|WCHAR|BYTE)\s*\*+\s*(?:const\s+)?\w+\s*,\s*'
    r'(?:const\s+)?(?:size_t|uint64_t|uint32_t|unsigned\s+int|unsigned\s+short|unsigned|int|DWORD|ULONG)\s+'
    r'(?:n|len|\w*len|length|\w*size|size\w*|cap|max|count|cb|cb\w+|nbytes|bytes|avail|npx|\w*_n|n_\w+)\b')


def callee_of(text, at):
    """the function whose argument list the position at is in: back to the
    nearest parenthesis that is still open there, and the name before it"""
    depth = 0
    i = at - 1
    while i >= 0:
        c = text[i]
        if c == ')':
            depth += 1
        elif c == '(':
            if depth == 0:
                m = re.search(r'(\w+)\s*$', text[:i])
                return m.group(1) if m else ''
            depth -= 1
        elif c in ';{}':
            break
        i -= 1
    return ''


carray = re.compile(r'^\s*(?:static\s+)?const\s+char\s+\w+\s*\[\s*\]\s*=\s*"')
fndef = re.compile(r'^(?:static\s+)?(?:inline\s+)?[A-Za-z_][\w \*\$]*?\b(\w+)\s*\(([^;{]*)')

fails = 0
checked = 0


def strip_comments(text):
    """comments replaced by blanks, and so is what stands inside string and
    character literals (a ';' or a parenthesis in a string is no C); line
    structure kept"""
    text = re.sub(r'/\*.*?\*/', lambda m: re.sub(r'[^\n]', ' ', m.group(0)), text, flags=re.S)
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c in '"\'':
            j = i + 1
            while j < n and text[j] != c and text[j] != '\n':
                j += 2 if text[j] == '\\' else 1
            out.append(c + ' ' * max(0, j - i - 1) + (c if j < n and text[j] == c else ''))
            i = j + 1
        else:
            out.append(c)
            i += 1
    return ''.join(out)


for path in SOURCES:
    name = os.path.basename(path)
    raw = open(path, encoding='utf-8', errors='replace').read()
    text = strip_comments(raw)
    lines = text.split('\n')
    checked += 1

    # 1. pointer and length of one descriptor, side by side
    joined = text
    for rx in (pair, pair64):
        for m in rx.finditer(joined):
            callee = callee_of(joined, m.start())
            line_no = joined.count('\n', 0, m.start()) + 1
            if callee in PAIR_OK and (callee not in PAIR_FILES or name in PAIR_FILES[callee]):
                continue
            print('check_dsc: %s:%d: %s() is given the pointer and the length of one descriptor - '
                  'pass the descriptor' % (os.path.relpath(path, ROOT), line_no, callee))
            fails += 1

    for i, line in enumerate(lines):
        # 2. C array string constants
        if carray.match(line):
            print('check_dsc: %s:%d: string constant as a C array - use static const $DESCRIPTOR' %
                  (os.path.relpath(path, ROOT), i + 1))
            fails += 1
        # 3. functions of ours taking a C string
        # a definition (or a prototype that runs over several lines) starts
        # in the first column; a one-line prototype ends in a semicolon and
        # is covered by its definition
        if line[:1] in (' ', '\t', '#', '') or (line.rstrip().endswith(';') and '{' not in line):
            continue
        m = fndef.match(line)
        if not m:
            continue
        # the parameter list may run over several lines
        params = m.group(2)
        j = i
        while ')' not in params and j + 1 < len(lines):
            j += 1
            params += ' ' + lines[j]
        # a parameter whose whole type is "char *" or "const char *" (not
        # "unsigned char *", which is bytes, and not "char **", an argv)
        if any(re.match(r'^(?:const\s+)?char\s*\*\s*(?:const\s+)?\w+$', p.strip())
               for p in params.split(')')[0].split(',')) and m.group(1) not in CSTR_OK:
            print('check_dsc: %s:%d: %s() takes a C string, or characters to write to without their length - '
                  'take a descriptor, or list it in standards.json (check_dsc, cstr_ok) with the reason' %
                  (os.path.relpath(path, ROOT), i + 1, m.group(1)))
            fails += 1
        # 4. functions of ours taking an address and a length
        fn = m.group(1)
        if ptr_len.search(params) and not (fn in PTRLEN_OK and (fn not in PTRLEN_FILES or name in PTRLEN_FILES[fn])):
            print('check_dsc: %s:%d: %s() takes an address and a length - take a descriptor (64-bit for data '
                  'that can pass 65535 bytes), or list it in standards.json (check_dsc, ptrlen_ok) with the reason' %
                  (os.path.relpath(path, ROOT), i + 1, fn))
            fails += 1

# 5. local control blocks made before their first other use
def functions(text):
    """(name, [parameter names], body start, body end) of the function
    definitions in a comment-free text"""
    out = []
    for m in re.finditer(r'^[A-Za-z_][^\n;{}()]*?\b([A-Za-z_]\w*)\s*\(([^;{}]*?)\)\s*\n?\{', text, re.M):
        if m.group(1) in ('if', 'while', 'for', 'switch', 'return', 'sizeof'):
            continue
        depth, j = 0, m.end() - 1
        while j < len(text):
            if text[j] == '{':
                depth += 1
            elif text[j] == '}':
                depth -= 1
                if depth == 0:
                    break
            j += 1
        params = []
        if m.group(2).strip() not in ('', 'void'):
            # split at the commas outside parentheses (a function pointer's
            # own parameters); the name is the parameter's identifier - the
            # one in "(*name)" for a function pointer, else its last
            depth, cur = 0, ''
            for ch in m.group(2) + ',':
                if ch == ',' and depth == 0:
                    fp = re.search(r'\(\s*\*\s*(\w+)\s*\)', cur)
                    ids = re.findall(r'[A-Za-z_]\w*', re.sub(r'\[[^\]]*\]', '', cur))
                    params.append(fp.group(1) if fp else (ids[-1] if ids else ''))
                    cur = ''
                    continue
                depth += {'(': 1, ')': -1}.get(ch, 0)
                cur += ch
        out.append((m.group(1), params, m.end() - 1, j))
    return out


# the program's sources and its context: the types and the makers of the
# library count, and are used by the program; what is reported is the
# program's
texts = {path: strip_comments(open(path, encoding='utf-8', errors='replace').read()) for path in SOURCES + CONTEXT}
own_texts = {path: texts[path] for path in SOURCES}
blocks = set()
own_blocks = set()
for path, t in texts.items():
    for m in re.finditer(r'\btypedef\s+struct\s*\w*\s*\{\s*blk_head\s+blk\s*;', t):
        depth, j = 0, t.index('{', m.start())
        while j < len(t):
            depth += {'{': 1, '}': -1}.get(t[j], 0)
            if depth == 0:
                break
            j += 1
        tail = re.match(r'\}\s*(\w+)\s*;', t[j:])
        if tail:
            blocks.add(tail.group(1))
            if path in own_texts:
                own_blocks.add(tail.group(1))
    for m in re.finditer(r'^struct\s+(\w+)\s*\{\s*blk_head\s+blk\s*;', t, re.M):
        blocks.add(m.group(1))
        if path in own_texts:
            own_blocks.add(m.group(1))
fns = [(path, f) for path, t in texts.items() for f in functions(t)]

# 6. a structure that holds a descriptor or a control block by value has a head
def struct_bodies(t):
    """(name, offset, body) of the structure types a text defines"""
    out = []
    for m in list(re.finditer(r'\btypedef\s+struct\s*\w*\s*\{', t)) + list(re.finditer(r'^struct\s+\w+\s*\{', t, re.M)):
        depth, j = 0, t.index('{', m.start())
        start = j
        while j < len(t):
            depth += {'{': 1, '}': -1}.get(t[j], 0)
            if depth == 0:
                break
            j += 1
        tail = re.match(r'\}\s*(\w+)\s*;', t[j:])
        named = re.match(r'struct\s+(\w+)', m.group(0))
        name = tail.group(1) if tail else named.group(1) if named else ''
        if name:
            out.append((name, m.start(), t[start + 1:j]))
    return out


for path, t in own_texts.items():
    for sname, at, body in struct_bodies(t):
        if sname in blocks:
            continue
        held = None
        for decl in body.split(';'):
            decl = ' '.join(decl.split())
            dm = re.match(r'(?:const )?struct dsc(?:64)?\$descriptor (\*?)', decl)
            bm = re.match(r'(?:const )?(?:struct )?(\w+) (\*?)', decl)
            if dm and not dm.group(1):
                held = 'a descriptor'
            elif bm and bm.group(1) in blocks and not bm.group(2):
                held = 'a control block (%s)' % bm.group(1)
            if held:
                break
        if held:
            print('check_dsc: %s:%d: %s holds %s and is not a control block - its first member has to be a '
                  'blk_head (dsc.h, "control blocks")' % (os.path.relpath(path, ROOT), t.count('\n', 0, at) + 1,
                                                           sname, held))
            fails += 1

# ... and the README says how many there are: the program's own types (a
# library's are counted by its own run)
if CFG.get('readme'):
    rd = CFG['readme']
    readme = open(os.path.join(ROOT, rd['file']), encoding='utf-8').read()
    said = re.search(rd['says'], readme)
    if not said or int(said.group(1)) != len(own_blocks):
        print('check_dsc: %s says %s types are control blocks - there are %d' %
              (rd['file'], said.group(1) if said else 'nowhere how many', len(own_blocks)))
        fails += 1


def first_use(body, nm):
    """the first place nm is used in body that is not a check of it"""
    for m in re.finditer(r'(?<![\w.>$])' + re.escape(nm) + r'\b', body):
        if re.search(r'\b(BLK_IN|BLK_IN_OPT)\(\s*$', body[max(0, m.start() - 16):m.start()]):
            continue
        return m.start()
    return -1


def enclosing_call(pre):
    """(callee, argument index) of the call whose argument list the end of
    pre stands in, or None: back from the end to the parenthesis that is
    not closed, and the name before it"""
    depth, j, commas = 0, len(pre) - 1, 0
    while j >= 0:
        ch = pre[j]
        if ch == ')':
            depth += 1
        elif ch == '(':
            if depth == 0:
                m = re.search(r'(\w+)\s*$', pre[:j])
                return (m.group(1), commas) if m else None
            depth -= 1
        elif ch == ',' and depth == 0:
            commas += 1
        elif ch in ';{}' and depth == 0:
            return None
        j -= 1
    return None


# makers: (function, parameter index) - its body makes the block the
# parameter points to: its first use of it (after a whole mem_fill) is
# blk_init(&p->blk, ...) or a call of a maker with it, to a fixed point
makers = set()
changed = True
while changed:
    changed = False
    for path, (fname, params, a, b) in fns:
        body = texts[path][a:b + 1]
        for k, p in enumerate(params):
            if not p or (fname, k) in makers:
                continue
            at = first_use(body, p)
            rest = body[at:]
            if at >= 0 and re.match(r'' + re.escape(p) + r'\s*,\s*0\s*,\s*sizeof', rest) and \
                    re.search(r'\bmem_fill\s*\(\s*$', body[max(0, at - 16):at]):
                at2 = first_use(body[at + len(p):], p)
                while at2 >= 0 and re.search(r'sizeof\s*\*?\s*$', body[at + len(p):][max(0, at2 - 10):at2]):
                    nxt = first_use(body[at + len(p) + at2 + len(p):], p)
                    at2 = -1 if nxt < 0 else at2 + len(p) + nxt
                at = -1 if at2 < 0 else at + len(p) + at2
            if at < 0:
                continue
            pre = body[max(0, at - 40):at]
            if re.search(r'\bblk_init\s*\(\s*&\s*\(?\s*$', pre) and \
                    re.match(re.escape(p) + r'\s*\)?\s*->\s*blk', body[at:]):
                makers.add((fname, k))
                changed = True
                continue
            if COPY_OK and re.search(r'\b(' + '|'.join(map(re.escape, sorted(COPY_OK))) + r')\s*\(\s*$', pre) and \
                    re.match(re.escape(p) + r'\s*,\s*sizeof\s*\(?\s*\*\s*' + re.escape(p) + r'\b', body[at:]):
                makers.add((fname, k))         # a whole block copied into it (copy_ok)
                changed = True
                continue
            call = enclosing_call(body[max(0, at - 400):at])
            if call and call in makers:
                makers.add((fname, k))
                changed = True

for path, (fname, params, a, b) in fns:
    if path not in own_texts:
        continue                            # the context is checked by its own run
    t = texts[path]
    body = t[a:b + 1]
    for m in re.finditer(r'^[ \t]+(?:const\s+)?(?:struct\s+)?(\w+)\s+([^;()]+);', body, re.M):
        if m.group(1) not in blocks or re.match(r'\s*static\b', m.group(0)):
            continue
        for decl in m.group(2).split(','):
            dm = re.match(r'\s*(\w+)\s*$', decl)
            if not dm:
                continue                   # a pointer, an array or an initialised one
            nm = dm.group(1)
            rest = body[m.end():]
            at = first_use(rest, nm)
            if at < 0:
                continue
            pre = rest[max(0, at - 40):at]
            after = rest[at:at + 80]
            ok = False
            if re.search(r'\bblk_init\s*\(\s*&\s*$', pre) and re.match(re.escape(nm) + r'\s*\.\s*blk\b', after):
                ok = True
            elif re.search(r'\bmem_fill\s*\(\s*&\s*$', pre) and \
                    re.match(re.escape(nm) + r'\s*,\s*0\s*,\s*sizeof\s+' + re.escape(nm) + r'\s*\)\s*;\s*'
                             r'blk_init\s*\(\s*&\s*' + re.escape(nm) + r'\s*\.\s*blk\b', after):
                ok = True
            elif re.search(r'\bmem_move\s*\(\s*&\s*$', pre):
                ok = True                  # a copy of a whole block
            elif COPY_OK and \
                    re.search(r'\b(' + '|'.join(map(re.escape, sorted(COPY_OK))) + r')\s*\(\s*&\s*$', pre) and \
                    re.match(re.escape(nm) + r'\s*,\s*sizeof\s*\(?\s*' + re.escape(nm) + r'\b', after):
                ok = True                  # the program's checked copy of a whole block
            else:
                call = enclosing_call(rest[max(0, at - 400):at])
                ok = bool(call) and re.search(r'&\s*$', pre) is not None and call in makers
            if not ok:
                line_no = t.count('\n', 0, a + m.end() + at) + 1
                print('check_dsc: %s:%d: %s, a %s, is used before it is made - its first use has to be its _init '
                      'routine (dsc.h, "control blocks")' % (os.path.relpath(path, ROOT), line_no, nm, m.group(1)))
                fails += 1

if fails:
    print('check_dsc: %d place(s) where a string is passed without its descriptor, or a control block is used '
          'before it is made' % fails)
    sys.exit(1)
print('check_dsc: %d sources pass strings and data as descriptors (pointer and length together only into the '
      'system and the string routines)' % checked)
print('check_dsc: %d control block types; every local one is made before its first other use (%d functions '
      'make the block they are given)' % (len(own_blocks), len(makers)))
