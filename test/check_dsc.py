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
#   3. a function of ours that takes "const char *" - except the ones listed
#      with the reason: they stand where text arrives from LibreOffice or
#      the system and give it its descriptor;
#   4. a function of ours that takes an address and, right after it, a
#      length ("const unsigned char *p, size_t n") - except the ones listed
#      with the reason: the routines that MAKE descriptors and copy bytes
#      (dsc.c), and the few doors where memory enters from outside.
#      Everything else takes a descriptor: 32-bit for a string, 64-bit for
#      data that can pass 65535 bytes.
#
# What it cannot see: a pointer copied into a local variable first and
# passed on later. That is what review is for; this keeps the plain forms
# from coming back.
#
# The setup wizard (installer/wrapper) is outside the rule on purpose and
# is not looked at; neither is vmsrt, nor the tests.

import glob
import os
import re
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')

SOURCES = []
for d in ('src/common', 'src/worker', 'src/win', 'src/one'):
    SOURCES += sorted(glob.glob(os.path.join(ROOT, d, '*.c')))
    SOURCES += sorted(glob.glob(os.path.join(ROOT, d, '*.h')))

# 1. callees that may be given a descriptor's pointer and length together
#    (32-bit: dsc$a_pointer with dsc$w_length; 64-bit: dsc64$pq_pointer with
#    dsc64$q_length)
PAIR_OK = {
    # the system and LibreOfficeKit: take the length, read no further
    'WriteFile', 'ReadFile', 'write', 'read', 'MultiByteToWideChar', 'WideCharToMultiByte', 'RegSetValueExW',
    'BCryptGenRandom', 'BCryptCreateHash', 'BCryptHashData', 'WinHttpReadData', 'paste',
    # the routines that implement strings and buffers - the one place each
    # takes a descriptor apart
    'valid_run',            # text.c, inside utf8_valid_dx / utf8_valid_dx64
    'dsc_view',             # dsc.c, inside dsc64_text: a piece of 64-bit data as a string
    'mem_fill', 'mem_move', 'mem_eq_ct',   # dsc.c, inside the dsc_ / dsc64_ routines
}
# ... and only in these files (a name alone would allow the same call anywhere)
PAIR_FILES = {
    'valid_run': {'text.c'}, 'dsc_view': {'dsc.c'}, 'WinHttpReadData': {'httpclient.c'},
    'mem_fill': {'dsc.c'}, 'mem_move': {'dsc.c', 'buf.c'}, 'mem_eq_ct': {'dsc.c'},
    'BCryptGenRandom': {'winplat.c'}, 'BCryptCreateHash': {'winplat.c'},
    'BCryptHashData': {'winplat.c', 'proofkeys.c'},
    'paste': {'lokworker.c'},
    'read': {'lokworker.c'}, 'ReadFile': {'lokworker.c', 'winplat.c', 'httpclient.c', 'editworker.c'},
}

# 3. functions of ours that take a C string, and why
CSTR_OK = {
    # dsc.c: the length of a NUL-terminated string an API handed over, and
    # the 64-bit view made of one (the place such text gets its descriptor)
    'z_len', 'dsc64_from_z',
    # text.c: flushes a local character buffer of url_enc_append
    'flush',
    # buf.c: the one place bytes enter a buffer, behind buf_append[64]
    'add',
    # lokworker.c: the two callbacks LibreOfficeKit calls with its payload
    # (the signature is LibreOffice's; each makes a descriptor of it at once)
    # and the detail of an error text as dlerror / getError return it
    'edit_cb', 'fonts_cb', 'diag_z',
}

# 4. functions of ours that take an address with a length, and why
PTRLEN_OK = {
    # dsc.c: the routines that MAKE a descriptor of an address and a length
    # - where memory enters the program, each with its checks
    'dsc_view', 'dsc64_view', 'set64',
    # dsc.c: bytes out of a descriptor into a fixed-size field (the bound
    # is the field's size), and the byte copies everything else is built on
    'dsc_copy_out', 'dsc64_get', 'mem_move', 'mem_fill', 'mem_eq', 'mem_eq_ct',
    # buf.c: the one place bytes enter a buffer, behind buf_append[64]
    'add',
    # text.c: UTF-8 sequence by sequence, behind utf8_valid_dx[64]
    'utf8_seq', 'valid_run',
    # onerev.c: a field built in a local array (a number, a GUID, a log
    # entry) gets its descriptor here, before it is stored or summed;
    # onepkg.c's writer does the same with a header, a compact number or
    # a GUID before it is appended
    'put', 'crc_bytes', 'w_bytes',
    # Windows: UTF-16 text an API wrote into a local array, with the count
    # the API returned - converted to a string here
    'dsc_from_w', 'add_w',
    # lokworker.c (pe_names.h): reads n bytes of this process' own image
    # at an address - the callback pe_names.h asks its includer for
    'peek',
}
PTRLEN_FILES = {
    'set64': {'dsc.c'}, 'add': {'buf.c'}, 'utf8_seq': {'text.c'}, 'valid_run': {'text.c'},
    'put': {'onerev.c'}, 'crc_bytes': {'onerev.c'}, 'w_bytes': {'onepkg.c'}, 'add_w': {'lokworker.c'}, 'peek': {'lokworker.c'},
    'dsc_from_w': {'winplat.c', 'winutil.h'},
}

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
    if name == 'lok_abi.h':
        continue                        # LibreOfficeKit's own interface, as LibreOffice declares it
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
        if re.search(r'\bconst\s+char\s*\*\s*\w', params) and m.group(1) not in CSTR_OK:
            print('check_dsc: %s:%d: %s() takes a C string - take a descriptor, or list it in '
                  'check_dsc.py with the reason' % (os.path.relpath(path, ROOT), i + 1, m.group(1)))
            fails += 1
        # 4. functions of ours taking an address and a length
        fn = m.group(1)
        if ptr_len.search(params) and not (fn in PTRLEN_OK and (fn not in PTRLEN_FILES or name in PTRLEN_FILES[fn])):
            print('check_dsc: %s:%d: %s() takes an address and a length - take a descriptor (64-bit for data '
                  'that can pass 65535 bytes), or list it in check_dsc.py with the reason' %
                  (os.path.relpath(path, ROOT), i + 1, fn))
            fails += 1

if fails:
    print('check_dsc: %d place(s) where a string is passed without its descriptor' % fails)
    sys.exit(1)
print('check_dsc: %d sources pass strings and data as descriptors (pointer and length together only into the '
      'system and the string routines)' % checked)
