#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# check_crypto_mem.py - the model of the cryptography (src/crypto/cr.h)
# checked on the sources, so that it holds in every change and not only in
# the code that exists today:
#
#   1. No pointer parameter. Every parameter of every function of
#      src/crypto is a descriptor passed by reference (struct
#      dsc$descriptor *, struct dsc64$descriptor *, struct
#      dsc$descriptor_a *) or a plain number by value (unsigned int, int,
#      size_t, uint32_t, uint64_t, and __m128i, a register value in
#      aes_x64.c). Nothing else is passed.
#   2. No structure. No struct, union or typedef of one is defined in
#      src/crypto; a context is a set of arrays with array descriptors.
#      The one typedef allowed is cr_int.h's name for the layout of a
#      two-dimensional array descriptor, which descrip.h defines.
#   3. No array inside a function: every buffer lives in a context of the
#      crypto zone, behind its keyed trailer and guard pages. (Tables of
#      constants at file scope - "static const" - are read-only data and
#      are read through their descriptors like every array.)
#   4. The data pointer of a descriptor (dsc$a_pointer, dsc64$pq_pointer) is
#      named only in cr_int.h - the access primitives, which check every
#      index first - and in cr_ctx.c, which builds the descriptors of a
#      context (and in cr.h's cr_ctx_clear, which sets it to NULL). The base functions that take addresses (mem_move, mem_fill,
#      dsc_copy_out) are called only there too.
#   5. cr_addr and cr_daddr, the two primitives that hand an address on,
#      are called only in aes_x64.c, for the processor's instructions.
#   6. Memory only from the crypto zone, and only through cr_ctx.c: no
#      LIB$GET_VM / LIB$FREE_VM anywhere else, no zalloc, zfree, malloc,
#      calloc, realloc, free or alloca at all.
#   7. Every public _new has its _free, and every _free ends in
#      cr_ctx_free, which wipes the context and empties the owner's
#      descriptor. Constructors of one kind of context share its _free
#      (FREE_OF: rsa_public_new and rsa_private_new, rsa_free).
#
# The entropy daemon keeps its state in the crypto zone too (cr_int.h), so
# its portable sources - all of entropyd/src but the two platform layers,
# plat_posix.c and plat_win.c, which talk to the system in its own
# structures and addresses - are held to the same rules. One parameter is
# the system's, not ours: main's argv, which entropyd.c hands to parse and
# reads only through views (dsc64_from_z).
#
#   python3 -I check_crypto_mem.py         (from test/; exit status 1 on a finding)

import os
import re
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
CRYPTO = os.path.join(ROOT, 'src', 'crypto')
DAEMON = os.path.join(ROOT, 'entropyd', 'src')
DAEMON_SYSTEM = ('plat_posix.c', 'plat_win.c')     # the platform layers: the system's structures
EXEMPT_PARAMS = {('entropyd.c', 'main'): ('int argc', 'char **argv'),
                 ('entropyd.c', 'parse'): ('int argc', 'char **argv')}

DESCRIPTOR_PARAM = re.compile(r'^(?:const\s+)?struct\s+(?:dsc\$descriptor|dsc64\$descriptor|dsc\$descriptor_a)\s*\*\s*\w+$')
SCALAR_PARAM = re.compile(r'^(?:const\s+)?(?:unsigned\s+int|unsigned|int|size_t|uint32_t|uint64_t|__m128i)\s+\w+$')
STRUCT_DEF = re.compile(r'\b(?:struct|union)\s+\w*\s*\{|\btypedef\s+(?:struct|union)\b')
ALLOWED_TYPEDEF = 'typedef DSC$DESCRIPTOR_A_TYPE(2) cr_dsc_a2;'
TYPE = r'(?:unsigned\s+|signed\s+)?(?:char|short|int|long|size_t|u?int\d+_t|\w+_t|__m128i|struct\s+[\w$]+)'
ARRAY_DECL = re.compile(r'^\s*(?:static\s+)?(?:const\s+)?(?:volatile\s+)?' + TYPE + r'\s+[\w\s,*]*?\b\w+\s*\[')
DATA_POINTER = re.compile(r'dsc\$a_pointer|dsc64\$pq_pointer')
RAW_MEMORY = re.compile(r'\b(?:mem_move|mem_fill|dsc_copy_out)\s*\(')
HAND_ADDRESS = re.compile(r'\b(?:cr_addr|cr_daddr)\s*\(')
ZONE_CALL = re.compile(r'\blib\$(?:get|free)_vm(?:_64|_page)?\s*\(')
FORBIDDEN = re.compile(r'\b(?:zalloc|zfree|malloc|calloc|realloc|free|alloca)\s*\(')
FUNC_START = re.compile(r'^(?:CRX\s+)?(?:static\s+)?(?:inline\s+)?[\w\s\*$]+?\b(\w+)\s*\(')



# Constructors that make one kind of context and share its _free (rule 7):
# an RSA key is one context, public or private (rsa.h).
FREE_OF = {'rsa_public': 'rsa', 'rsa_private': 'rsa'}

def strip_comments(text):
    """comments and string literals out, line structure kept"""
    text = re.sub(r'/\*.*?\*/', lambda m: re.sub(r'[^\n]', ' ', m.group(0)), text, flags=re.S)
    text = re.sub(r'//[^\n]*', '', text)
    return re.sub(r'"(?:\\.|[^"\\])*"', '""', text)


def functions(text):
    """(name, line, parameter text, body lines) of each function definition"""
    lines = text.split('\n')
    i, out = 0, []
    while i < len(lines):
        m = FUNC_START.match(lines[i])
        if m and not lines[i].startswith((' ', '\t', '#')) and not lines[i].rstrip().endswith(';'):
            j, sig = i, lines[i]
            while j < len(lines) and '{' not in lines[j] and ';' not in lines[j]:
                j += 1
                sig += ' ' + lines[j] if j < len(lines) else ''
            if j < len(lines) and '{' in lines[j] and ';' not in sig.split('{')[0]:
                params = sig.split('(', 1)[1].rsplit(')', 1)[0]
                depth, k, body = 0, j, []
                while k < len(lines):
                    depth += lines[k].count('{') - lines[k].count('}')
                    body.append((k + 1, lines[k]))
                    if depth == 0 and '}' in lines[k]:
                        break
                    k += 1
                out.append((m.group(1), i + 1, params, body))
                i = k
        i += 1
    return out


def main():
    findings = []
    files = [(CRYPTO, 'src/crypto/', f) for f in sorted(os.listdir(CRYPTO)) if f.endswith(('.c', '.h'))]
    files += [(DAEMON, 'entropyd/src/', f) for f in sorted(os.listdir(DAEMON))
              if f.endswith(('.c', '.h')) and f not in DAEMON_SYSTEM]
    news, frees = set(), {}
    nfunc, ndaemon = 0, 0
    for where, prefix, name in files:
        path = os.path.join(where, name)
        raw = open(path, encoding='utf-8').read()
        text = strip_comments(raw)
        rel = prefix + name
        ndaemon += where == DAEMON
        for fn, ln, params, body in functions(text):
            nfunc += 1
            for p in [x.strip() for x in params.split(',') if x.strip() and x.strip() != 'void']:
                p = re.sub(r'\s+', ' ', p)
                if where == DAEMON and p in EXEMPT_PARAMS.get((name, fn), ()):
                    continue
                if not (DESCRIPTOR_PARAM.match(p) or SCALAR_PARAM.match(p)):
                    findings.append('%s:%d: %s: parameter "%s" is neither a descriptor by reference nor a number (rule 1)'
                                    % (rel, ln, fn, p))
            for bl, line in body[1:]:
                if ARRAY_DECL.match(line) and not line.strip().startswith('static const'):
                    findings.append('%s:%d: %s: an array inside a function (rule 3)' % (rel, bl, fn))
            if fn.endswith('_new') and not fn.startswith(('cr_', 'kdf_')):
                news.add(fn[:-4])
            if fn.endswith('_free') and not fn.startswith(('cr_', 'kdf_')):
                joined = '\n'.join(l for _, l in body)
                frees[fn[:-5]] = (rel, re.search(r'cr_ctx_free\s*\([^;]*;\s*\}\s*$', joined.strip() + '\n') is not None)
        for ln, line in enumerate(text.split('\n'), 1):
            if STRUCT_DEF.search(line) or (re.search(r'\btypedef\b', line) and line.strip() != ALLOWED_TYPEDEF):
                findings.append('%s:%d: a structure or a typedef defined (rule 2)' % (rel, ln))
            if DATA_POINTER.search(line) and name not in ('cr_int.h', 'cr_ctx.c') and \
                    not (name == 'cr.h' and 'dsc$a_pointer = NULL' in line):
                findings.append('%s:%d: the data pointer of a descriptor outside the primitives (rule 4)' % (rel, ln))
            if RAW_MEMORY.search(line) and name not in ('cr_int.h', 'cr_ctx.c'):
                findings.append('%s:%d: a base function that takes an address, outside the primitives (rule 4)' % (rel, ln))
            if HAND_ADDRESS.search(line) and name not in ('aes_x64.c', 'cr_int.h'):
                findings.append('%s:%d: an address handed out outside aes_x64.c (rule 5)' % (rel, ln))
            if ZONE_CALL.search(line) and name != 'cr_ctx.c':
                findings.append('%s:%d: zone memory outside cr_ctx.c (rule 6)' % (rel, ln))
            if FORBIDDEN.search(line):
                findings.append('%s:%d: memory that is not the crypto zone\'s (rule 6)' % (rel, ln))
    for made in sorted(news):
        base = FREE_OF.get(made, made)
        if base not in frees:
            findings.append('src/crypto: %s_new has no %s_free (rule 7)' % (made, base))
        elif not frees[base][1]:
            findings.append('%s: %s_free does not end in cr_ctx_free (rule 7)' % (frees[base][0], base))
    for f in findings:
        print('check_crypto_mem: ' + f)
    if findings:
        return 1
    print('check_crypto_mem: %d functions in %d sources of src/crypto and %d of entropyd/src: every parameter a '
          'descriptor by reference or a number, no structure, no array on the stack, data pointers only in the '
          'primitives, addresses only to the AES instructions, memory only from the crypto zone, %d contexts each with '
          'a _free that ends in cr_ctx_free' % (nfunc, len(files) - ndaemon, ndaemon, len(news)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
