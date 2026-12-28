#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: GPL-3.0-only
#
# fnheader.py - the function headers of coding standard 3 and the descriptor
# checks of coding standard 15 (README, "Coding standards")
#
#   python3 -I tools/fnheader.py --check            (make check)
#   python3 -I tools/fnheader.py --write [--descriptions FILE.json]
#   python3 -I base/tools/fnheader.py --config standards.json --check
#                                                   (a program that uses the
#                                                   base library, from its root)
#
# The script belongs to the base library and is used by every program built
# on it. Which directories it looks at, which functions are the fault report,
# and what is the program's and what the library's, is in the program's
# standards.json (tools/standards.py; the "fnheader" section):
#
#   product        the program's own directories: every function there gets
#                  its header and its checks
#   product_files  single files of the program besides those directories
#   vmsrt          the directories of vmsrt: their functions get headers,
#                  but no descriptor checks (vmsrt has rules of its own)
#   context        directories that are read, never written: the library a
#                  program builds on (the base, for the WOPI server). They
#                  are part of the analysis - the side effects of a library
#                  function, the signatures of its prototypes, its control
#                  block types -, and the library's own run keeps their
#                  headers. A program's call that hands NULL to a library
#                  parameter the library checks strictly fails --check here
#                  (it cannot be written: the check is the library's).
#   skip           headers that are data or another program's interface
#   no_check       the fault report: functions given no checks, with why
#   no_check_files files whose functions get no checks (a prefix)
#   callers_outside  true for a library: its callers are in the programs,
#                  outside its tree, so a check already written as _OPT is
#                  the interface's statement that NULL is allowed (below)
#   copy_ok        functions besides mem_move that copy a whole block into
#                  the place their first argument points to (the WOPI
#                  server's arr_get: an element copied out of its table),
#                  with why: a function whose first use of a block
#                  parameter hands it to one of them, with the block's
#                  whole size (sizeof *p), makes the block - as
#                  check_dsc.py's setting of the same name says for a
#                  local
#   writes_through functions that write the memory their first argument
#                  describes although they take it as a pointer to const
#                  (the WOPI server's wr_le32, arr_set_ptr, ...: the
#                  descriptor is only read, what it describes is written),
#                  with why: a function that hands &g of a file-scope g to
#                  one of them changes g
#
# Every function of the product and of vmsrt carries
# a header in one form: Function, Description, Parameters, Side effects,
# Change history, Copyright. Of these, only the Description and the Change
# history are written by hand. The rest is a statement about the code, and a
# statement about code that is written by hand is wrong the first time the
# code changes and the comment does not. So this script derives it:
#
#   Parameters    name, type, const/volatile from the declaration; IN, OUT or
#                 IN/OUT from what the body does with the parameter first
#                 (see "Direction" below)
#   Side effects  what the function changes beyond its parameters and its
#                 return value, from its body and, through the functions it
#                 calls, from theirs (see "Side effects" below)
#   checks        DSC_IN / DSC64_IN at the head of every product function for
#                 each descriptor it reads (IN or IN/OUT); an OUT descriptor -
#                 one the function makes, into an uninitialised variable of
#                 the caller - is not checked: it has nothing to be valid yet.
#                 BLK_IN / BLK_IN_OPT for each control block it is given
#                 (dsc.h, "control blocks": a structure whose first member is
#                 a blk_head), except where the function makes the block:
#                 its first use of the parameter - after a mem_fill of the
#                 whole block, if there is one - is blk_init(&p->blk, ...),
#                 or passes it to a function that makes it (to a fixed
#                 point). In parameter order, descriptors and blocks alike
#
# --write regenerates the derived parts and keeps what was written by hand;
# --check fails (exit 1) if --write would change a file, and so finds a
# header or a check that no longer matches its function.
#
# Optional. A check is the _OPT form - NULL passes - where NULL is a value
# the function is given: it tests the parameter for NULL itself, or a caller
# hands it NULL, or a caller hands on a parameter of its own that may be
# NULL where that call is made (to a fixed point). "Where that call is
# made" is the point: a caller that has left on NULL before the call, has
# replaced the NULL, or makes the call only in a branch that needs the
# parameter, does not hand on a NULL (guarded() names the forms). Up to
# 0.53.1090 any nullable parameter of a caller made the callee's optional,
# and 77 of 127 optional checks stood in functions that never ask - 31 of
# them read the parameter straight away. Two things keep that from coming
# back: the forms above, and --check, which fails on an optional parameter
# that its function reads without a test ("may be NULL ... and is read
# without a test") - that is a NULL dereference waiting for its caller.
#
# Direction. A parameter passed by value, or a pointer to const, is IN. A
# pointer to something writable is OUT when the first thing the body does
# with it (a test for NULL aside) writes it: a store through it, or passing
# it where a function OUT-parameter is (dsc_view, mem_fill, ...: found by the
# same rule, to a fixed point); otherwise IN/OUT. A descriptor that is IN or
# IN/OUT is checked; the caller must hand over a valid one.
#
# Side effects. Listed are: stores into file-scope variables (by name), the
# memory of a parameter given back, files, pipes and sockets written,
# processes started or ended, the registry, services, certificates and the
# HTTP.sys configuration changed, the Event Log written, LibreOfficeKit
# called, callbacks called, the process stopped on an invalid descriptor -
# directly, and "through" the program's functions it calls. Not listed: what
# the function writes into its own parameters (the Parameters table says
# which), and memory taken from and given back to a vmsrt zone - that is the
# library's state, the same for every caller. vmsrt's own functions are
# described the same way, within vmsrt.
import argparse, datetime, json, os, re, sys

# standards.py beside this file: -I keeps the script's own directory off the
# module path, so it is named here
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import standards  # noqa: E402

# the tree being looked at, and what is in it: from the program's
# standards.json (main)
ROOT = None
# The change history has four columns: the date, the designer - who
# designed the change -, the coder - who wrote the code -, and what was
# changed:
#
#   *   Date        Designer    Coder        What was changed
#   *   2026-12-05  Bruli       Claude       Header added
#
# The first line of the history of a header this script adds says who
# added the function and when. --designer and --coder set the two names
# (the defaults: the project's designer and the one who codes it); the date
# is the day the header is written. A header that exists keeps its history:
# --check never depends on the date, but it does check that every line of a
# history has the four columns (HIST_LINE). (Up to 2026-12-08 the two
# columns were called Author and Implementor; their widths are those of
# then, so no line of a history had to move.)
DESIGNER = 'Bruli'
CODER = 'Claude'
DESIGNER_W = 10          # the width of the designer's column
CODER_W = 11             # ... of the coder's (the heading "Coder" keeps it)
TODAY = datetime.date.today().isoformat()
HIST_HEAD = '*   Date        Designer    Coder        What was changed'
HIST_LINE = re.compile(r'^\d{4}-\d{2}-\d{2}  \S.{%d}  \S.{%d}  \S' % (DESIGNER_W - 1, CODER_W - 1))


BAD_HIST = []           # history lines that are not in the four columns


def hist_line(date, designer, coder, what):
    """one line of a change history, its columns aligned with HIST_HEAD"""
    return '%s  %s  %s  %s' % (date, designer.ljust(DESIGNER_W), coder.ljust(CODER_W), what)

# set by settings() from the "fnheader" section of standards.json (the head
# of this file says what each is)
PRODUCT_DIRS = []
PRODUCT_EXTRA = []
VMSRT_DIRS = []
CONTEXT_DIRS = []
SKIP = set()
NO_CHECK = set()
NO_CHECK_FILES = []
CALLERS_OUTSIDE = False
COPY_OK = set()
WRITES_THROUGH = set()


def settings(path):
    """the tree and its settings, from the program's standards.json"""
    global ROOT, PRODUCT_DIRS, PRODUCT_EXTRA, VMSRT_DIRS, CONTEXT_DIRS, SKIP, NO_CHECK, NO_CHECK_FILES, \
        CALLERS_OUTSIDE, COPY_OK, WRITES_THROUGH
    root, s = standards.load(path, 'fnheader')
    ROOT = root
    PRODUCT_DIRS = list(s.get('product', []))
    PRODUCT_EXTRA = list(s.get('product_files', []))
    VMSRT_DIRS = list(s.get('vmsrt', []))
    CONTEXT_DIRS = list(s.get('context', []))
    SKIP = set(standards.reasons(s, 'skip', 'fnheader'))
    NO_CHECK = set(standards.reasons(s, 'no_check', 'fnheader'))
    NO_CHECK_FILES = list(s.get('no_check_files', []))
    CALLERS_OUTSIDE = bool(s.get('callers_outside', False))
    COPY_OK = set(standards.reasons(s, 'copy_ok', 'fnheader'))
    WRITES_THROUGH = set(standards.reasons(s, 'writes_through', 'fnheader'))
    for d in PRODUCT_DIRS + VMSRT_DIRS + CONTEXT_DIRS:
        if not os.path.isdir(os.path.join(ROOT, d)):
            sys.exit('fnheader: %s names %s, which is no directory under %s' % (path, d, ROOT))


def under(rel, dirs):
    """is the file rel in one of the directories dirs?"""
    return any(rel.startswith(d.rstrip('/') + '/') for d in dirs)


def own(rel):
    """a file of the tree being looked at - not one of its context, which is
    read but never written"""
    return not under(rel, CONTEXT_DIRS)

KEYW = {'if', 'while', 'for', 'switch', 'return', 'sizeof', 'do', 'else', 'case', 'defined', '_Static_assert',
        '__attribute__', '__declspec', 'offsetof', '_Alignof', 'alignof'}


# ---------------------------------------------------------------- scanning --

def mask(text):
    """comments and the insides of string and character literals blanked,
    preprocessor lines blanked; offsets and line structure kept"""
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            for k in range(i, j):
                if out[k] != '\n':
                    out[k] = ' '
            i = j
        elif text.startswith('//', i):
            j = text.find('\n', i)
            j = n if j < 0 else j
            for k in range(i, j):
                out[k] = ' '
            i = j
        elif c in '"\'':
            j = i + 1
            while j < n and text[j] != c and text[j] != '\n':
                j += 2 if text[j] == '\\' else 1
            for k in range(i + 1, min(j, n)):
                if out[k] != '\n':
                    out[k] = ' '
            i = j + 1
        else:
            i += 1
    s = ''.join(out)
    lines = s.split('\n')
    cont = False
    for k, l in enumerate(lines):
        if cont or l.lstrip().startswith('#'):
            cont = l.rstrip().endswith('\\')
            lines[k] = ' ' * len(l)
        else:
            cont = False
    return '\n'.join(lines)


def split_top(p, sep=','):
    out, depth, cur = [], 0, ''
    for c in p:
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
        if c == sep and depth == 0:
            out.append(cur.strip())
            cur = ''
        else:
            cur += c
    if cur.strip():
        out.append(cur.strip())
    return out


class Fn:
    pass


def parse_file(rel):
    path = os.path.join(ROOT, rel)
    text = open(path, encoding='utf-8', errors='replace').read()
    m = mask(text)
    fns, stmts = [], []
    depth = 0
    i, n = 0, len(m)
    stmt_start = 0
    # A typedef with a body in braces - "typedef struct { ... } name;" - is
    # one statement up to its semicolon: the name behind the brace is a
    # type's, not a variable's. Taken for a statement of its own it was read
    # as the declaration of a file-scope variable, and of one called "line"
    # for the type vrt$$line - which made every function that stores into a
    # local of that name a function that "changes line".
    in_typedef = False
    while i < n:
        c = m[i]
        if c == '{':
            if depth == 0:
                head = m[stmt_start:i]
                hs = head.strip()
                in_typedef = hs.startswith('typedef')
                mm = re.search(r'([A-Za-z_][\w$]*)\s*\(((?:[^()]|\((?:[^()]|\([^()]*\))*\))*)\)\s*$', hs, re.S)
                pre = hs[:mm.start()] if mm else ''
                if (mm and mm.group(1) not in KEYW and '=' not in pre and pre.strip()
                        and not re.search(r'\b(struct|union|enum)\s*$', pre)):
                    d, j = 0, i
                    while j < n:
                        if m[j] == '{':
                            d += 1
                        elif m[j] == '}':
                            d -= 1
                            if d == 0:
                                break
                        j += 1
                    f = Fn()
                    f.file = rel
                    f.name = mm.group(1)
                    f.ret = ' '.join(pre.split())
                    f.static = bool(re.search(r'\bstatic\b', f.ret))
                    f.params = [] if mm.group(2).strip() in ('', 'void') else split_top(' '.join(mm.group(2).split()))
                    f.head_off = stmt_start + (len(head) - len(head.lstrip()))
                    f.body_open, f.body_close = i, j
                    f.body = m[i:j + 1]
                    f.body_raw = text[i:j + 1]
                    fns.append(f)
                    i = j + 1
                    stmt_start = i
                    continue
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0 and not in_typedef:
                stmt_start = i + 1
        elif c == ';' and depth == 0:
            stmts.append(m[stmt_start:i].strip())
            stmt_start = i + 1
        i += 1
    return text, m, fns, stmts


def file_scope_vars(stmts):
    """names of variables declared at file scope, and which of them are locks"""
    names, locks = set(), set()
    for st in stmts:
        if not st or st.startswith('typedef'):
            continue
        fp = re.findall(r'\(\s*\*\s*(\w+)\s*\)\s*\(', st)
        if fp and '=' not in st.split('(')[0]:
            names.update(fp)
            continue
        before_eq = st.split('=')[0]
        if '(' in before_eq:
            continue            # a prototype, or a macro such as $DESCRIPTOR
        for decl in split_top(st):
            d = decl.split('=')[0]
            d = re.sub(r'\[[^\]]*\]', '', d)
            ids = re.findall(r'[A-Za-z_]\w*', d)
            if ids:
                nm = ids[-1]
                if nm not in ('const', 'static', 'volatile', 'extern', 'int', 'char', 'void', 'unsigned'):
                    names.add(nm)
                    if re.search(r'\b(SRWLOCK|CRITICAL_SECTION|pthread_mutex_t|CONDITION_VARIABLE|INIT_ONCE|'
                                 r'pthread_once_t|pthread_cond_t)\b', st):
                        locks.add(nm)
    return names, locks


# ------------------------------------------------------------- parameters --

def param_info(p):
    """(name, type text, qualifiers) of one parameter declaration"""
    if p == '...':
        return '...', '...', '-'
    fp = re.match(r'^(.*)\(\s*\*\s*(\w+)\s*\)\s*(\(.*\))\s*$', p)
    if fp:
        typ = (fp.group(1).strip() + ' (*)' + fp.group(3)).replace('struct ', '')
        return fp.group(2), ' '.join(typ.split()), '-'
    arr = re.match(r'^(.*?)(\w+)\s*(\[[^\]]*\])$', p)
    if arr:
        base, name, dim = arr.group(1).strip(), arr.group(2), arr.group(3)
    else:
        mm = re.match(r'^(.*?)(\w+)$', p)
        if not mm:
            return p, p, '-'
        base, name, dim = mm.group(1).strip(), mm.group(2), ''
    quals = []
    if re.search(r'\bconst\b', base):
        quals.append('const')
    if re.search(r'\bvolatile\b', base):
        quals.append('volatile')
    t = base
    t = re.sub(r'^(const|volatile)\s+', '', t)
    t = re.sub(r'^(const|volatile)\s+', '', t)
    t = re.sub(r'\b(struct|union|enum)\s+', '', t)
    t = ' '.join(t.split())
    t = re.sub(r'\s*\*', ' *', t).replace('* *', '**').strip()
    if dim:
        t = t + dim
    return name, t, ' '.join(quals) or '-'


def is_pointer(p):
    return '*' in p or '[' in p


def pointee_const(p):
    """is what the parameter points to const? For "const T *p" yes; for
    "const T **p" no - p points to a pointer, and that pointer is writable;
    for "T *const *p" yes"""
    base = re.sub(r'\w+\s*(\[[^\]]*\])?$', '', p)
    if '[' in p and '*' not in base:
        return bool(re.search(r'\bconst\b', base))
    parts = base.split('*')
    seg = parts[-2] if len(parts) >= 3 else parts[0]
    return bool(re.search(r'\bconst\b', seg))


def control_blocks():
    """the names of the types that are control blocks: a typedef'd structure
    whose first member is "blk_head blk;" (dsc.h, "control blocks"),
    anywhere in the product's sources"""
    out = set()
    for d in PRODUCT_DIRS + [c for c in CONTEXT_DIRS if c not in VMSRT_DIRS]:
        for name in sorted(os.listdir(os.path.join(ROOT, d))):
            if not name.endswith(('.c', '.h')):
                continue
            text = mask(open(os.path.join(ROOT, d, name), encoding='utf-8', errors='replace').read())
            for mm in re.finditer(r'\btypedef\s+struct\s*[\w$]*\s*\{\s*blk_head\s+blk\s*;', text):
                depth, j = 0, text.index('{', mm.start())
                while j < len(text):
                    if text[j] == '{':
                        depth += 1
                    elif text[j] == '}':
                        depth -= 1
                        if depth == 0:
                            break
                    j += 1
                tail = re.match(r'\}\s*([A-Za-z_]\w*)\s*;', text[j:])
                if tail:
                    out.add(tail.group(1))
    return out


CONTROL_BLOCKS = set()          # filled by main(), from control_blocks()


def blk_kind(p):
    """the type of a parameter that is one control block by reference, or
    None"""
    t = ' '.join(p.split())
    if '**' in t or '[' in t:
        return None
    mm = re.search(r'(?:^|\s)(?:const\s+)?(?:struct\s+)?([A-Za-z_]\w*)\s*\*\s*(?:const\s+)?\w+$', t)
    return mm.group(1) if mm and mm.group(1) in CONTROL_BLOCKS else None


CHECK_MACROS = r'(?:DSC64_IN_OPT|DSC64_IN|DSC_IN_OPT|DSC_IN|BLK_IN_OPT|BLK_IN)'


def dsc_kind(p):
    """32 or 64 for a parameter that is one descriptor by reference"""
    t = ' '.join(p.split())
    if re.search(r'struct dsc64\$descriptor\s*\*\s*\w+$', t) and '**' not in t:
        return 64
    if re.search(r'struct dsc\$descriptor\s*\*\s*\w+$', t) and '**' not in t and '* const *' not in t:
        return 32
    return 0


# ------------------------------------------------------------------- uses ---

def calls_in(body):
    """(callee, [argument texts], offset) of the calls in a masked body"""
    out = []
    for mm in re.finditer(r'(?<![\w.>$])([A-Za-z_][\w$]*)\s*\(', body):
        name = mm.group(1)
        if name in KEYW:
            continue
        start = mm.end() - 1
        d, j = 0, start
        while j < len(body):
            if body[j] == '(':
                d += 1
            elif body[j] == ')':
                d -= 1
                if d == 0:
                    break
            j += 1
        out.append((name, split_top(body[start + 1:j]), mm.start()))
    return out


def declared_opt(body, n):
    """the body checks parameter n with an _OPT macro: NULL is part of the
    interface (see nullable in the analysis)"""
    return bool(re.search(r'\b(?:DSC64_IN_OPT|DSC_IN_OPT)\(\s*' + n + r'\s*\)|\bBLK_IN_OPT\(\s*' + n + r'\s*,', body))


def null_tested(body, name):
    """does the body test the parameter for NULL? "!p", "p == NULL", "p ?",
    "p &&", "(p) &&", "if (p)", "&& p)". A parenthesis that closes the
    arguments of a call is not such a test: "f(p) || g(p)" asks f and g,
    not whether p is there - taken for one, it made p optional in every
    function p was then handed to."""
    n = re.escape(name)
    return bool(re.search(r'!\s*' + n + r'\b(?!\s*(->|\.|\[))|\b' + n + r'\s*(==|!=)\s*(NULL|0)\b|'
                          r'\b' + n + r'\s*(\?|&&|\|\|)|(?<![\w$])\(\s*' + n + r'\s*\)\s*(\?|&&|\|\|)|'
                          r'if\s*\(\s*' + n + r'\s*\)|&&\s*' + n + r'\s*\)', body))


def cond_end(body, open_at):
    """offset of the parenthesis that closes the one at open_at"""
    d, j = 0, open_at
    while j < len(body):
        if body[j] == '(':
            d += 1
        elif body[j] == ')':
            d -= 1
            if d == 0:
                break
        j += 1
    return j


def block_end(body, open_at):
    """offset of the brace that closes the one at open_at"""
    d, j = 0, open_at
    while j < len(body):
        if body[j] == '{':
            d += 1
        elif body[j] == '}':
            d -= 1
            if d == 0:
                break
        j += 1
    return j


def split_ops(cond, op):
    """the operands of the || (or &&) operators of a condition that are not
    inside parentheses"""
    out, depth, cur, i = [], 0, '', 0
    while i < len(cond):
        c = cond[i]
        if c in '([':
            depth += 1
        elif c in ')]':
            depth -= 1
        if depth == 0 and cond.startswith(op, i):
            out.append(cur.strip())
            cur = ''
            i += 2
        else:
            cur += c
            i += 1
    out.append(cur.strip())
    return out


def guarded(body, name, off):
    """Is the parameter known not to be NULL where the body reaches offset
    off - the place of a call it is handed on in? Four forms say so, each
    the plain form of a thing the code does:

      1. it left on NULL before: a statement of the function's own level,
         before off,
             if (!p || ...) return ...;         if (p == NULL || ...) goto out;
             if (!p || ...) { ...; return ...; }
         - the test an operand of the condition's || operators, the
         statement one that always leaves;
      2. it replaced a NULL before, at the function's own level:
             if (!p) p = &mine;                 if (!p) { ...; p = &opened; }
      3. the call stands in a branch taken only with a p:
             if (p) { ... f(p) ... }            if (p && ...) { ... f(p) ... }
      4. the call stands behind a test in its own statement:
             p && f(p)        if (... && p && ...) f(p)        p ? f(p) : ...
         (the first half of a "? :" only: the second runs without a p).

    Whoever comes to the call so has a p. Without this, every function
    below one that says "no" to a missing argument was given the weaker
    check, although it reads the argument without a test of its own.

    Deliberately narrow, so that it errs towards "may be NULL": forms 1 and
    2 count only at the function's own level (a statement inside a branch
    or a loop need not have run) and not after a goto (a jump could pass
    it); form 4 looks no further back than the statement's start."""
    n = re.escape(name)
    is_null = re.compile(r'^(?:!\s*\(?\s*' + n + r'\s*\)?|\(?\s*' + n + r'\s*\)?\s*==\s*(?:NULL|0))$')
    not_null = re.compile(r'^\(?\s*' + n + r'\s*\)?(?:\s*!=\s*(?:NULL|0))?$')
    leaves = r'(?:return\b[^;{}]*|goto\s+\w+\s*);'
    assigns = n + r'\s*=\s*&\s*[\w$][\w$.>\[\]-]*\s*;'
    # 1, 2: at the function's own level, before the call
    for mm in re.finditer(r'\bif\s*\(', body[:off]):
        at = mm.start()
        if body.count('{', 0, at) - body.count('}', 0, at) != 1 or re.search(r'\bgoto\b', body[:at]):
            continue
        j = cond_end(body, mm.end() - 1)
        ors = split_ops(body[mm.end():j], '||')
        if not any(is_null.match(part) for part in ors):
            continue
        rest = body[j + 1:]
        lead = len(rest) - len(rest.lstrip())
        rest = rest.lstrip()
        if rest.startswith('{'):
            k = block_end(rest, 0)
            inner = rest[1:k]
            end = j + 1 + lead + k
            ok = re.search(r'(?:^|[;{}])\s*' + leaves + r'\s*$', inner) or \
                (len(ors) == 1 and re.search(r'(?:^|[;{}])\s*' + assigns + r'\s*$', inner))
        else:
            m2 = re.match(leaves, rest) or (len(ors) == 1 and re.match(assigns, rest))
            ok = m2
            end = j + 1 + lead + (m2.end() if m2 else 0)
        if ok and end < off:
            return True
    # 3: a branch around the call whose condition needs p
    opens = []
    for i, c in enumerate(body[:off]):
        if c == '{':
            opens.append(i)
        elif c == '}' and opens:
            opens.pop()
    for o in opens[1:]:
        head = body[:o].rstrip()
        if not head.endswith(')'):
            continue
        d, j = 0, len(head) - 1
        while j >= 0:
            if head[j] == ')':
                d += 1
            elif head[j] == '(':
                d -= 1
                if d == 0:
                    break
            j -= 1
        if j > 0 and re.search(r'\bif\s*$', head[:j]) and \
                any(not_null.match(part) for part in split_ops(head[j + 1:-1], '&&')):
            return True
    # 4: behind a test in the statement the call stands in
    start = max(body.rfind(';', 0, off), body.rfind('{', 0, off), body.rfind('}', 0, off)) + 1
    before = body[start:off]
    if re.search(r'(?<![\w$.>!])' + n + r'\s*&&', before) or \
            re.search(r'&&\s*' + n + r'\s*\)', before) or re.search(r'\bif\s*\(\s*' + n + r'\s*\)', before):
        return True
    # "p ? f(p) : ..." - but not the other half, "p ? ... : f(p)", which is
    # the one that runs without a p
    m = re.search(r'(?<![\w$.>!])' + n + r'\s*\?', before)
    return bool(m and ':' not in before[m.end():])


def first_use(body, name):
    """offset of the first use of name in the body that is not a test for
    NULL ("!p", "p == NULL", "p && ...", "if (p)")"""
    n = re.escape(name)
    for mm in re.finditer(r'(?<![\w.>$])' + n + r'\b', body):
        a, b = mm.start(), mm.end()
        pre = body[max(0, a - 12):a]
        post = body[b:b + 12]
        if re.match(r'\s*(==|!=)\s*(NULL|0)\b', post):
            continue
        if re.search(r'!\s*$', pre) and not re.search(r'!=\s*$', pre) and not re.match(r'\s*(->|\.|\[)', post):
            continue
        if re.match(r'\s*(\?|&&|\|\|)', post) and not re.search(r'[*&]\s*$', pre):
            continue
        if re.search(r'(&&|\|\|)\s*$', pre) and re.match(r'\s*(\)|&&|\|\||\?)', post):
            continue
        if re.search(r'\b(if|while)\s*\(\s*$', pre) and re.match(r'\s*\)', post):
            continue
        return a
    return -1


def stmt_runs(body, at):
    """does the expression at offset at always run when its statement runs?
    A use in the condition of an if, a while or a switch does (unless it
    stands behind &&, || or ?); one in a branch or a loop body does not"""
    k = max(body.rfind(';', 0, at), body.rfind('{', 0, at), body.rfind('}', 0, at))
    st0 = k + 1
    m = re.match(r'\s*(if|while|switch)\s*\(', body[st0:])
    if m:
        op = st0 + m.end() - 1
        d, j = 0, op
        while j < len(body):
            if body[j] == '(':
                d += 1
            elif body[j] == ')':
                d -= 1
                if d == 0:
                    break
            j += 1
        if op < at < j:
            return not re.search(r'&&|\|\||\?', body[op + 1:at])
        return False
    return not re.match(r'\s*(else|for|case|do|default)\b', body[st0:at])


def depth_at(body, at):
    return body[:at].count('{') - body[:at].count('}')


def unconditional(body, at):
    """does the use at offset at run whenever the function runs?"""
    return depth_at(body, at) == 1 and stmt_runs(body, at)


def cond_of(body, at):
    """(open, close, end) when offset at is in the condition of an if or a
    while: the condition's parentheses and the end of what it governs"""
    k = max(body.rfind(';', 0, at), body.rfind('{', 0, at), body.rfind('}', 0, at))
    st0 = k + 1
    m = re.match(r'\s*(if|while)\s*\(', body[st0:])
    if not m:
        return None
    op = st0 + m.end() - 1
    d, j = 0, op
    while j < len(body):
        if body[j] == '(':
            d += 1
        elif body[j] == ')':
            d -= 1
            if d == 0:
                break
        j += 1
    if not (op < at < j):
        return None
    t = j + 1
    while t < len(body) and body[t] in ' \t\n':
        t += 1
    if t < len(body) and body[t] == '{':
        d, e = 0, t
        while e < len(body):
            if body[e] == '{':
                d += 1
            elif body[e] == '}':
                d -= 1
                if d == 0:
                    break
            e += 1
    else:
        e = body.find(';', t)
    return op, j, e


def dominates(body, i, u):
    """does the use at i always run before the use at u - i earlier, in a
    statement that always runs in its block, and u inside that block? A use
    in a condition joined only by && also runs before everything the
    condition governs: when that runs, every part of the condition was true"""
    if i >= u:
        return False
    c = cond_of(body, i)
    if c and c[1] < u <= c[2] and not re.search(r'\|\||\?', body[c[0] + 1:i]):
        return True
    if not stmt_runs(body, i):
        return False
    d = depth_at(body, i)
    cur = d
    for ch in body[i:u]:
        if ch == '{':
            cur += 1
        elif ch == '}':
            cur -= 1
            if cur < d:
                return False
    return True


def written_first(body, name, at):
    """does the use of name at offset at store through it?"""
    n = re.escape(name)
    seg = body[at:at + 200]
    if re.match(n + r'\s*(->|\.)\s*[\w$]+(\s*\[[^\]]*\])*\s*([+\-*/%&|^]|<<|>>)?=(?!=)', seg):
        return True
    if re.match(n + r'\s*\[[^\]]*\]\s*(\.\w+\s*)?([+\-*/%&|^]|<<|>>)?=(?!=)', seg):
        return True
    pre = body[max(0, at - 3):at]
    if pre.endswith('*') and re.match(n + r'\s*([+\-*/%&|^]|<<|>>)?=(?!=)', seg):
        return True
    return False


# --------------------------------------------------------- effect sources ---

# Windows and POSIX interfaces by what calling them changes
OS_EFFECTS = [
    ('writes files, pipes or devices', r'WriteFile|write|WriteConsoleW|FlushFileBuffers|SetEndOfFile|'
                                       r'SetFilePointerEx'),
    ('creates, moves or deletes files and directories', r'DeleteFileW|MoveFileExW|MoveFileW|CopyFileW|'
                                                         r'CreateDirectoryW|RemoveDirectoryW|SetFileAttributesW|'
                                                         r'unlink|rename|mkdir|rmdir|SetFileInformationByHandle|'
                                                         r'ReplaceFileW|CreateHardLinkW|DeviceIoControl'),
    ('opens or creates files', r'CreateFileW|open'),
    ('changes the registry', r'RegSetValueExW|RegDeleteValueW|RegDeleteKeyW|RegDeleteKeyExW|RegDeleteTreeW|'
                             r'RegCreateKeyExW|RegSetKeySecurity'),
    ('starts, ends or controls processes and jobs', r'CreateProcessW|CreateProcessAsUserW|TerminateProcess|'
                                                    r'ExitProcess|_exit|exit|fork|execv|execve|execvp|kill|'
                                                    r'TerminateJobObject|AssignProcessToJobObject|ResumeThread|'
                                                    r'CreateJobObjectW|SetInformationJobObject|waitpid'),
    ('starts threads', r'CreateThread|_beginthreadex|pthread_create'),
    ('changes services or the service status', r'CreateServiceW|ChangeServiceConfigW|ChangeServiceConfig2W|'
                                               r'DeleteService|StartServiceW|ControlService|SetServiceStatus|'
                                               r'StartServiceCtrlDispatcherW|RegisterServiceCtrlHandlerExW'),
    ('changes the HTTP.sys configuration', r'HttpSetServiceConfiguration|HttpDeleteServiceConfiguration|'
                                           r'HttpAddUrlToUrlGroup|HttpRemoveUrlFromUrlGroup|HttpSetUrlGroupProperty|'
                                           r'HttpCreateUrlGroup|HttpCloseUrlGroup|HttpCreateServerSession|'
                                           r'HttpCloseServerSession|HttpCreateRequestQueue|HttpCloseRequestQueue|'
                                           r'HttpSetRequestQueueProperty|HttpShutdownRequestQueue|HttpInitialize|'
                                           r'HttpTerminate'),
    ('sends on the network', r'HttpSendHttpResponse|HttpSendResponseEntityBody|WinHttpSendRequest|'
                             r'WinHttpWriteData|send|sendto|connect|WinHttpReceiveResponse'),
    ('changes certificate stores or keys', r'CertAddCertificateContextToStore|CertDeleteCertificateFromStore|'
                                           r'CertSetCertificateContextProperty|NCryptFinalizeKey|NCryptDeleteKey|'
                                           r'NCryptCreatePersistedKey|NCryptSetProperty|PFXImportCertStore|'
                                           r'CertAddEncodedCertificateToStore'),
    ('changes security settings of objects', r'SetSecurityInfo|SetNamedSecurityInfoW|SetFileSecurityW|'
                                             r'SetKernelObjectSecurity|CreateAppContainerProfile|'
                                             r'DeleteAppContainerProfile|AddAccessAllowedAceEx|SetTokenInformation'),
    ('writes the Event Log', r'ReportEventW|RegisterEventSourceW|DeregisterEventSource'),
    ('changes the console, the desktop or windows', r'CreateDesktopW|SetThreadDesktop|CloseDesktop|'
                                                    r'CreateWindowExW|DestroyWindow|ShowWindow|SetWindowTextW|'
                                                    r'EnableWindow|SendMessageW|PostMessageW|PostQuitMessage|'
                                                    r'SetConsoleCtrlHandler|InvalidateRect|SetFocus'),
    ('changes fonts of the system', r'AddFontResourceExW|RemoveFontResourceExW'),
    ('changes the environment or the current directory', r'SetEnvironmentVariableW|SetCurrentDirectoryW|'
                                                         r'setenv|chdir'),
    ('signals events or other threads', r'SetEvent|ResetEvent|ReleaseSemaphore|WakeAllConditionVariable|'
                                        r'WakeConditionVariable|PostQueuedCompletionStatus|QueueUserAPC|'
                                        r'pthread_cond_signal|pthread_cond_broadcast'),
    ('changes the firewall', r'INetFwRules_Add|INetFwRules_Remove'),
    ('loads libraries into the process', r'LoadLibraryExW|LoadLibraryW|dlopen'),
]
OS_RE = [(cat, re.compile(r'^(' + names + r')$')) for cat, names in OS_EFFECTS]
# routines and macros that write what they are given at these argument
# positions before reading it (dsc.c, onestore.h)
INIT_CALLS = {'mem_fill': {0}, 'mem_move': {0}, 'dsc64_get': {0}, 'dsc_copy_out': {0}, 'ONE_WHY': {0}}
# routines that give back the memory of the argument at this position
FREE_ARG = {'str$free1_dx': 0, 'dsc64_free1': 0, 'buf_free': 0, 'dsc_wipe': 0, 'zfree': 1, 'lib$free_vm': 1,
            'lib$free_vm_64': 1}
# macros that only read what they are given (winutil.h, dsc.h, stsdef.h)
READ_MACROS = {'sizeof', 'W', 'WZ', 'DSC_IN', 'DSC_IN_OPT', 'DSC64_IN', 'DSC64_IN_OPT', 'BLK_IN', 'BLK_IN_OPT',
               '$VMS_STATUS_SUCCESS', 'ARRAY_SIZE', 'offsetof'}
STOP_PROCESS = re.compile(r'^(TerminateProcess|ExitProcess|_exit|exit|RaiseFailFastException|abort)$')

# vmsrt routines whose pointer parameters are written (the others are read),
# for the question whether "&global" passed to them changes the global
VMSRT_WRITES = None


def vmsrt_signatures():
    """name -> list of (pointer?, const?) of the vmsrt and product prototypes"""
    sig = {}
    # vmsrt's include directory first: its prototypes are the interface; the
    # headers of the product and of its context after it
    dirs = [d for d in VMSRT_DIRS if d.endswith('include')] + PRODUCT_DIRS + \
        [c for c in CONTEXT_DIRS if c not in VMSRT_DIRS]
    for d in dirs:
        for fn in sorted(os.listdir(os.path.join(ROOT, d))):
            if not fn.endswith('.h'):
                continue
            t = mask(open(os.path.join(ROOT, d, fn), encoding='utf-8', errors='replace').read())
            for mm in re.finditer(r'([A-Za-z_][\w$]*)\s*\(([^()]*(?:\([^()]*\)[^()]*)*)\)\s*;', t):
                ps = split_top(' '.join(mm.group(2).split()))
                if ps == ['void']:
                    ps = []
                sig.setdefault(mm.group(1), [(is_pointer(p), pointee_const(p)) for p in ps])
    return sig


# ---------------------------------------------------------------- analysis --

class Project:
    def __init__(self, files):
        self.files = files
        self.text, self.masked, self.fns, self.vars, self.locks = {}, {}, {}, {}, {}
        for f in files:
            t, m, fs, st = parse_file(f)
            self.text[f], self.masked[f], self.fns[f] = t, m, fs
            self.vars[f], self.locks[f] = file_scope_vars(st)
        self.all = [fn for f in files for fn in self.fns[f]]
        self.by_name = {}
        for fn in self.all:
            self.by_name.setdefault(fn.name, []).append(fn)
        # globals visible everywhere: the file-scope names that are not static
        self.extern_names = set()
        for f in files:
            t = self.masked[f]
            for nm in self.vars[f]:
                if not re.search(r'\bstatic\b[^;]*\b' + re.escape(nm) + r'\b', t):
                    self.extern_names.add(nm)
        self.sig = vmsrt_signatures()

    def library(self, fn):
        return 'vmsrt' if under(fn.file, VMSRT_DIRS) else 'product'

    def resolve(self, caller, name):
        cands = self.by_name.get(name, [])
        same = [c for c in cands if c.file == caller.file]
        if same:
            return same
        # a static function of a header (crypto/cr_int.h's static inline
        # primitives) belongs to every file that includes it, so a call to it
        # resolves like a call within the file
        return [c for c in cands if (not c.static or c.file.endswith('.h')) and self.library(c) == self.library(caller)]

    def analyse(self):
        for fn in self.all:
            fn.pinfo = [param_info(p) for p in fn.params]
            fn.names = [pi[0] for pi in fn.pinfo]
            fn.calls = calls_in(fn.body)
        # Accessors: functions that hand out a writable pointer into a
        # table of the file, found by its array descriptor g (a function
        # returning a pointer, not to const, from arr_ref(&g, ...)). A
        # caller that writes through what one returns - a store into it,
        # or handing it to a parameter that is not const - changes g, as if
        # it had written g itself (direct_effects).
        # A table declared with its descriptor - $ARRAY(g, g_) or
        # $BYTES64(g, g_) at file scope - is the variable g_ that g
        # describes: a write through g is a write of g_.
        self.alias = {}
        for f in self.files:
            self.alias[f] = {d: s for d, s in re.findall(r'^\s*static\s+(?:const\s+)?\$(?:ARRAY|BYTES64)\s*\(\s*'
                                                         r'(\w+)\s*,\s*(\w+)\s*\)', self.masked[f], re.M)}
        self.access = {}
        for fn in self.all:
            if '*' in fn.ret and not re.search(r'\bconst\b', fn.ret):
                tables = set(self.alias[fn.file].get(t, t)
                             for t in re.findall(r'\barr_ref\s*\(\s*&\s*(\w+)\b', fn.body))
                if tables:
                    self.access[fn.name] = tables
        # Direction, to a fixed point: OUT parameters of functions are found
        # from the OUT parameters of the functions they hand them to. A
        # pointer parameter is OUT if every use of it initialises it, or if
        # an initialising use always runs and every use before it
        # initialises too (a branch that fails early may make the result
        # empty first, as take() in wframe.c does)
        out_of = {fn: set() for fn in self.all}
        changed = True
        while changed:
            changed = False
            for fn in self.all:
                for k, p in enumerate(fn.params):
                    if k in out_of[fn] or not is_pointer(p) or pointee_const(p) or '(*' in p:
                        continue
                    if self.is_out(fn, fn.names[k], out_of):
                        out_of[fn].add(k)
                        changed = True
        for fn in self.all:
            fn.direction = []
            for k, p in enumerate(fn.params):
                if not is_pointer(p) or pointee_const(p) or '(*' in p or p == '...':
                    fn.direction.append('IN')
                elif k in out_of[fn]:
                    fn.direction.append('OUT')
                else:
                    fn.direction.append('IN/OUT')
        # Parameters that may be NULL: tested for NULL in the body, or given
        # NULL by a caller - directly, or a parameter of the caller that may
        # be NULL itself where the caller hands it on (to a fixed point)
        # In the base library a third source counts: a parameter whose check
        # is already written as DSC_IN_OPT / DSC64_IN_OPT / BLK_IN_OPT. The
        # callers that pass NULL are in the programs that use the library
        # (the WOPI server, the mail client), not in this tree, so the scan
        # of the callers below cannot find them; the _OPT check is how the
        # library's interface says that NULL is allowed, and --write must not
        # tighten it into a check that would stop those programs.
        # (A program's own functions do not count it: all their callers are
        # in view, and a check written as _OPT that no caller needs is made
        # strict. The functions of its context - the library - do: their
        # interface is the library's.)
        nullable = {fn: set(k for k, nm in enumerate(fn.names)
                            if null_tested(fn.body, nm) or
                            ((CALLERS_OUTSIDE or not own(fn.file)) and declared_opt(fn.body, nm)))
                    for fn in self.all}
        changed = True
        while changed:
            changed = False
            for fn in self.all:
                for callee, args, off in fn.calls:
                    for j, a in enumerate(args):
                        a2 = a.strip()
                        isnull = bool(re.match(r'^(NULL|0|\(\s*(const\s+)?struct\s+dsc(64)?\$descriptor\s*\*\s*\)\s*0)$',
                                               a2))
                        if not isnull and a2 in fn.names:
                            # ... unless fn has left on a NULL before it
                            # comes to this call (guarded)
                            isnull = fn.names.index(a2) in nullable[fn] and not guarded(fn.body, a2, off)
                        if not isnull:
                            continue
                        for c in self.resolve(fn, callee):
                            if j < len(c.params) and j not in nullable[c]:
                                nullable[c].add(j)
                                changed = True
        # the control blocks each function makes (to a fixed point): those
        # are not checked by it - they are not blocks yet when it is called
        makes = {fn: set() for fn in self.all}
        changed = True
        while changed:
            changed = False
            for fn in self.all:
                for k, p in enumerate(fn.params):
                    if k not in makes[fn] and blk_kind(p) and self.makes_block(fn, fn.names[k], makes):
                        makes[fn].add(k)
                        changed = True
        # control block parameters that are arrays of blocks: indexed or
        # stepped through in the body, or handed on to a function that takes
        # them as an array (to a fixed point). Each element is made and
        # checked where it is used; a check of the first one would check one
        # the function may be about to make
        arrays = {fn: set() for fn in self.all}
        for fn in self.all:
            for k, p in enumerate(fn.params):
                nm = fn.names[k]
                if blk_kind(p) and (re.search(r'\b' + re.escape(nm) + r'\s*\[', fn.body) or
                                    re.search(r'\b' + re.escape(nm) + r'\s*\+', fn.body)):
                    arrays[fn].add(k)
        changed = True
        while changed:
            changed = False
            for fn in self.all:
                for k, p in enumerate(fn.params):
                    if k in arrays[fn] or not blk_kind(p):
                        continue
                    nm = fn.names[k]
                    for callee, args, off in fn.calls:
                        hit = [j for j, a in enumerate(args) if re.match(r'^\(?\s*' + re.escape(nm) + r'\s*\)?$',
                                                                        a.strip())]
                        if any(j in arrays.get(c, ()) for c in self.resolve(fn, callee) for j in hit):
                            arrays[fn].add(k)
                            changed = True
                            break
        # the checks this function must have: descriptors and control blocks,
        # in the order of the parameters
        for fn in self.all:
            fn.checks, fn.bchecks, fn.check_lines = [], [], []
            if self.library(fn) == 'vmsrt' or fn.name in NO_CHECK or \
                    any(fn.file.startswith(p) for p in NO_CHECK_FILES):
                continue
            for k, p in enumerate(fn.params):
                nm = fn.names[k]
                btype = blk_kind(p)
                if btype:
                    if k in arrays[fn]:
                        continue    # an array of blocks (above)
                    if k not in makes[fn]:
                        macro = 'BLK_IN' + ('_OPT' if k in nullable[fn] else '')
                        fn.bchecks.append((macro, nm, btype))
                        fn.check_lines.append('%s(%s, %s);' % (macro, nm, btype))
                    continue
                kind = dsc_kind(p)
                if not kind or fn.direction[k] == 'OUT':
                    continue
                if re.search(r'\b' + re.escape(nm) + r'\s*\[', fn.body) or re.search(r'\b' + re.escape(nm) + r'\s*\+',
                                                                                     fn.body):
                    continue        # an array of descriptors, not one
                opt = k in nullable[fn]
                macro = ('DSC64_IN' if kind == 64 else 'DSC_IN') + ('_OPT' if opt else '')
                fn.checks.append((macro, nm))
                fn.check_lines.append('%s(%s);' % (macro, nm))
        # An optional parameter - one the check lets through as NULL - that
        # the function reads without ever asking whether it is there: a
        # caller hands it a NULL somewhere, and here it is dereferenced. Not
        # a header to write but a fault to mend, in the caller (leave on
        # NULL before the call) or here (ask); --check fails on it.
        self.unasked = []
        for fn in [f for f in self.all if own(f.file)]:
            for macro, nm in [(c[0], c[1]) for c in fn.checks] + [(c[0], c[1]) for c in fn.bchecks]:
                if not macro.endswith('_OPT') or null_tested(fn.body, nm):
                    continue
                n = re.escape(nm)
                if re.search(r'(?<![\w.>$])' + n + r'\s*(?:->|\[)|\*\s*' + n + r'\b(?!\s*[\w(])', fn.body):
                    self.unasked.append('%s: %s' % (fn.file, fn.name) + '(' + nm + ')')
        # A parameter of the context - the library - that a program's call
        # hands NULL, where the library checks it strictly: the check is the
        # library's and cannot be written from here, and as it stands the
        # call ends the process (%DSC-F-BADDSC). Not the library's fault to
        # mend but the caller's (leave on NULL before the call), or the
        # library's interface to change, in the library.
        self.refused = []
        for fn in [f for f in self.all if not own(f.file)]:
            for macro, nm in [(c[0], c[1]) for c in fn.checks] + [(c[0], c[1]) for c in fn.bchecks]:
                if macro.endswith('_OPT') and not declared_opt(fn.body, nm) and \
                        re.search(r'\b(?:DSC64_IN|DSC_IN|BLK_IN)\(\s*' + re.escape(nm) + r'\s*[,)]', fn.body):
                    self.refused.append('%s: %s(%s)' % (fn.file, fn.name, nm))
        self.effects()

    def makes_block(self, fn, nm, makes):
        """does fn make the control block nm points to? Its first use of nm
        - not a NULL test, not a check, not a mem_fill of the whole block -
        is blk_init(&nm->blk, ...), a copy of a whole block into it (a
        copy_ok function given nm and sizeof *nm), or hands nm to a function
        that makes it"""
        body = fn.body
        for at in self.uses(fn, nm):
            pre = body[max(0, at - 24):at]
            post = body[at:at + 48]
            if re.search(CHECK_MACROS + r'\(\s*$', pre):
                continue
            if re.search(r'\bmem_fill\s*\(\s*$', pre) or re.search(r'\bsizeof\s*\(?\s*\*?\s*$', pre):
                continue
            if re.search(r'\bblk_init\s*\(\s*&\s*\(?\s*$', pre) and \
                    re.match(re.escape(nm) + r'\s*\)?\s*->\s*blk\b', post):
                return True
            if COPY_OK and re.search(r'\b(?:' + '|'.join(map(re.escape, sorted(COPY_OK))) + r')\s*\(\s*$', pre) and \
                    re.match(re.escape(nm) + r'\s*,\s*sizeof\s*\(?\s*\*\s*' + re.escape(nm) + r'\b', post):
                return True
            for callee, args, off in fn.calls:
                if not (off <= at < off + len(callee) + 2 + sum(len(x) + 2 for x in args)):
                    continue
                for j, a in enumerate(args):
                    if re.match(r'^\(?\s*' + re.escape(nm) + r'\s*\)?$', a.strip()):
                        if any(j in makes.get(c, ()) for c in self.resolve(fn, callee)):
                            return True
            return False
        return False

    def uses(self, fn, nm):
        """offsets of the uses of nm that are not NULL tests"""
        out = []
        n = re.escape(nm)
        body = fn.body
        for mm in re.finditer(r'(?<![\w.>$])' + n + r'\b', body):
            if first_use(body[mm.start():], nm) == 0:
                # the same tests as first_use, applied at this place
                pre = body[max(0, mm.start() - 12):mm.start()]
                post = body[mm.end():mm.end() + 12]
                if re.match(r'\s*(==|!=)\s*(NULL|0)\b', post):
                    continue
                if re.search(r'!\s*$', pre) and not re.search(r'!=\s*$', pre) and \
                        not re.match(r'\s*(->|\.|\[)', post):
                    continue
                if re.match(r'\s*(\?|&&|\|\|)', post) and not re.search(r'[*&]\s*$', pre):
                    continue
                if re.search(r'(&&|\|\|)\s*$', pre) and re.match(r'\s*(\)|&&|\|\||\?)', post):
                    continue
                if re.search(r'\b(if|while)\s*\(\s*$', pre) and re.match(r'\s*\)', post):
                    continue
                out.append(mm.start())
        return out

    def init_use(self, fn, nm, at, out_of):
        """does the use of nm at offset at write it before reading it?"""
        if written_first(fn.body, nm, at):
            return True
        for callee, args, off in fn.calls:
            if not (off <= at < off + len(callee) + 2 + sum(len(x) + 2 for x in args)):
                continue
            for j, a in enumerate(args):
                if not re.match(r'^\(?\s*(\([^()]*\)\s*)?(&\s*)?' + re.escape(nm) + r'(\s*->\s*[\w$]+)?\s*\)?$',
                                a.strip()):
                    continue
                if callee in INIT_CALLS and j in INIT_CALLS[callee]:
                    return True
                for c in self.resolve(fn, callee):
                    if j in out_of.get(c, ()):
                        return True
        return False

    def is_out(self, fn, nm, out_of):
        """OUT: every use either initialises the parameter or comes after an
        initialising use that always runs before it (dominates)"""
        uses = self.uses(fn, nm)
        if not uses:
            return False
        inits = [u for u in uses if self.init_use(fn, nm, u, out_of)]
        if not inits:
            return False
        for u in uses:
            if u in inits:
                continue
            if not any(dominates(fn.body, i, u) for i in inits):
                return False
        return True

    def direct_effects(self, fn):
        e = {'globals': set(), 'os': set(), 'os_api': {}, 'stop': False, 'lo': set(), 'cb': set(), 'free': set()}
        file_vars = self.vars[fn.file] | self.extern_names
        locks = set().union(*self.locks.values())
        body = fn.body
        local_decl = set(re.findall(r'(?:[\w\$]\s+|\*\s*)(\w+)\s*(?:=|;|\[|,)', body))
        params = set(fn.names)
        for g in file_vars:
            if g in params or g in locks or g in local_decl:
                continue
            # g by its own name, or by the descriptor that describes it
            # ($ARRAY, analyse)
            gg = '(?:' + '|'.join(map(re.escape, [g] + sorted(d for d, s in self.alias[fn.file].items()
                                                                if s == g))) + ')'
            # the accessors of g (analyse): what one returns is g's memory
            accs = [a for a, tables in self.access.items() if g in tables and a != fn.name]
            acc = '(?:' + '|'.join(map(re.escape, accs)) + ')' if accs else None
            if not re.search(r'\b' + gg + r'\b', body) and not (acc and re.search(r'\b' + acc + r'\s*\(', body)):
                continue
            w = re.search(r'(?<![\w.>$])' + gg + r'\s*(\[[^\]]*\]\s*|\.\s*\w+\s*|->\s*[\w$]+\s*)*'
                                                 r'([+\-*/%&|^]|<<|>>)?=(?!=)', body) or \
                re.search(r'(\+\+|--)\s*' + gg + r'\b', body) or \
                re.search(r'(?<![\w.>$])' + gg + r'\s*(\[[^\]]*\]|\.\w+)*\s*(\+\+|--)', body)
            # a store through what an accessor returns, or (below) what it
            # returns handed on to be written
            if not w and acc:
                w = re.search(r'\*\s*' + acc + r'\s*\([^;]*?\)\s*=(?!=)', body) or \
                    re.search(r'\b' + acc + r'\s*\([^;]*?\)\s*->\s*[\w$]+\s*(\[[^\]]*\]\s*|\.\s*\w+\s*)*'
                              r'([+\-*/%&|^]|<<|>>)?=(?!=)', body)
            if not w:
                for callee, args, off in fn.calls:
                    for j, a in enumerate(args):
                        if re.match(r'^\(?\s*(\([^()]*\)\s*)?&\s*' + gg + r'\b', a.strip()) or \
                                (acc and re.match(r'^\(?\s*(\([^()]*\)\s*)?&?\s*' + acc + r'\s*\(', a.strip())):
                            if callee.startswith('__atomic_load') or callee in READ_MACROS:
                                continue
                            sig = None
                            cs = self.resolve(fn, callee)
                            if cs:
                                sig = [(is_pointer(p), pointee_const(p)) for p in cs[0].params]
                            elif callee in self.sig:
                                sig = self.sig[callee]
                            # a const descriptor whose memory is written
                            # (writes_through) is no hand-over to be read
                            if sig is not None and j < len(sig) and sig[j][1] and \
                                    not (j == 0 and callee in WRITES_THROUGH):
                                continue        # handed over to be read
                            w = True
            if w:
                e['globals'].add(g)
        for callee, args, off in fn.calls:
            for cat, rx in OS_RE:
                if rx.match(callee) and not self.by_name.get(callee):
                    e['os'].add(cat)
                    e['os_api'].setdefault(cat, set()).add(callee)
            if STOP_PROCESS.match(callee) and not self.by_name.get(callee):
                e['stop'] = True
            if callee in params:
                e['cb'].add(callee)
            if callee in FREE_ARG and FREE_ARG[callee] < len(args):
                a = args[FREE_ARG[callee]].strip().lstrip('&').strip()
                if a in params:
                    e['free'].add(a)
        for mm in re.finditer(r'(?:->|\.)\s*pClass\s*->\s*(\w+)\s*\(|\bpClass\s*->\s*(\w+)\s*\(', body):
            e['lo'].add(mm.group(1) or mm.group(2))
        for mm in re.finditer(r'(?<![\w$])(\w+)\s*->\s*(\w+)\s*\(', body):
            if mm.group(1) in params and mm.group(2) != 'pClass':
                e['cb'].add(mm.group(1) + '->' + mm.group(2))
        return e

    def effects(self):
        direct = {fn: self.direct_effects(fn) for fn in self.all}
        callees = {}
        for fn in self.all:
            cs = []
            for callee, args, off in fn.calls:
                for c in self.resolve(fn, callee):
                    if c is not fn and c not in cs:
                        cs.append(c)
            callees[fn] = cs
        # what each function changes, all the way down (fixed point): the
        # globals, the categories, and whether LibreOffice is called
        tot = {fn: (set(direct[fn]['globals']), set(direct[fn]['os']), bool(direct[fn]['lo']),
                    bool(direct[fn]['stop'])) for fn in self.all}
        changed = True
        while changed:
            changed = False
            for fn in self.all:
                g, o, lo, stop = tot[fn]
                g2, o2, lo2, stop2 = set(g), set(o), lo, stop
                for c in callees[fn]:
                    cg, co, clo, cstop = tot[c]
                    g2 |= cg
                    o2 |= co
                    lo2 = lo2 or clo
                    stop2 = stop2 or cstop
                if (g2, o2, lo2, stop2) != (g, o, lo, stop):
                    tot[fn] = (g2, o2, lo2, stop2)
                    changed = True
        for fn in self.all:
            d = direct[fn]
            fn.effect_lines = []
            if fn.checks:
                nms = [nm for _, nm in fn.checks]
                fn.effect_lines.append('Stops the process with a stack dump (dsc_fatal) if ' + join_or(nms) +
                                       (' is' if len(nms) == 1 else ' are') + ' not a valid descriptor.')
            if fn.bchecks:
                what = ['%s is not a valid %s' % (nm, t) for _, nm, t in fn.bchecks]
                fn.effect_lines.append('Stops the process with a stack dump (blk_fatal) if ' + join_or(what) + '.')
            if d['stop']:
                fn.effect_lines.append('Ends the process.')
            if d['globals']:
                fn.effect_lines.append('Changes ' + join_and(sorted(d['globals'])) + '.')
            freed = sorted(x for x in d['free'] if fn.direction[fn.names.index(x)] != 'OUT')
            if freed:
                fn.effect_lines.append('Can give the memory of ' + join_and(freed) + ' back (' +
                                       ('it is' if len(freed) == 1 else 'they are') + ' empty then).')
            for cat, _ in OS_EFFECTS:
                if cat in d['os']:
                    fn.effect_lines.append(cat[0].upper() + cat[1:] + ' (' + ', '.join(sorted(d['os_api'][cat])) + ').')
            if d['lo']:
                fn.effect_lines.append('Calls LibreOfficeKit (' + ', '.join(sorted(d['lo'])) + '), which changes '
                                       'the document or LibreOffice\'s state.')
            if d['cb']:
                fn.effect_lines.append('Calls ' + join_and(sorted(d['cb'])) + ', which the caller passed: what ' +
                                       ('that does' if len(d['cb']) == 1 else 'they do') + ' is the caller\'s.')
            # through the functions it calls
            ig, io, ilo, istop = set(), set(), False, False
            via = []
            for c in callees[fn]:
                cg, co, clo, cstop = tot[c]
                if cg or co or clo or cstop:
                    via.append(c.name)
                ig |= cg
                io |= co
                ilo = ilo or clo
                istop = istop or cstop
            ig -= d['globals']
            io -= d['os']
            ilo = ilo and not d['lo']
            istop = istop and not d['stop']
            parts = []
            if ig:
                gl = sorted(ig)
                parts.append('changes ' + (join_and(gl) if len(gl) <= 8 else
                                           ', '.join(gl[:8]) + ' and ' + str(len(gl) - 8) + ' more'))
            for cat, _ in OS_EFFECTS:
                if cat in io:
                    parts.append(cat)
            if ilo:
                parts.append('calls LibreOfficeKit')
            if istop:
                parts.append('may end the process')
            if parts:
                vs = sorted(set(via))
                vtxt = ', '.join(vs) if len(vs) <= 6 else ', '.join(vs[:6]) + ' and ' + str(len(vs) - 6) + ' more'
                fn.effect_lines.append('Through ' + vtxt + ': ' + '; '.join(parts) + '.')
            if not fn.effect_lines:
                fn.effect_lines.append('None.')


def join_and(xs):
    xs = list(xs)
    return xs[0] if len(xs) == 1 else ', '.join(xs[:-1]) + ' and ' + xs[-1]


def join_or(xs):
    xs = list(xs)
    return xs[0] if len(xs) == 1 else ', '.join(xs[:-1]) + ' or ' + xs[-1]


# ------------------------------------------------------------- the header ---

HDR_START = re.compile(r'^/\*\n\* Function: ')


def comment_above(text, off):
    """(start offset, comment text) of a comment that ends on the line just
    above off and starts a line of its own, or None"""
    before = text[:off].rstrip(' \t')
    if not before.endswith('\n'):
        return None
    b2 = before[:-1].rstrip(' \t')
    if not b2.endswith('*/'):
        return None
    k = b2.rfind('/*')
    ls = b2.rfind('\n', 0, k) + 1
    if b2[ls:k].strip() != '':
        return None
    return ls, b2[ls:]


def is_separator(com):
    """a comment that heads a group of functions ("/* ---- pages ---- */",
    a block of "=" lines): it describes none of them, so it is never taken
    as the description of the function below it"""
    first = com.split('\n')[0].strip()
    if not re.match(r'^/\*\s*(-{3,}|={3,})', first):
        return False
    if not first.endswith('*/'):
        return True
    return bool(re.search(r'(-{3,}|={3,})\s*\*/$', first))


def comment_body(com):
    """the text of a C comment, prefixes removed, as lines"""
    lines = com.split('\n')
    out = []
    for k, l in enumerate(lines):
        if k == 0:
            l = l.strip()[2:].strip()
        s = l.strip()
        if k == len(lines) - 1:
            s = s[:-2].rstrip() if s.endswith('*/') else s
            l = l.rstrip()
            l = l[:-2] if l.endswith('*/') else l
        if k > 0:
            l = re.sub(r'^\s*\*(?!/) ?', '', l)
        out.append(l.rstrip())
    while out and not out[0].strip():
        out.pop(0)
    while out and not out[-1].strip():
        out.pop()
    # a common indentation is removed
    ind = min((len(l) - len(l.lstrip()) for l in out if l.strip()), default=0)
    return [l[ind:] for l in out]


def wrap(words_line, width):
    out, cur = [], ''
    for w in words_line.split():
        if cur and len(cur) + 1 + len(w) > width:
            out.append(cur)
            cur = w
        else:
            cur = (cur + ' ' + w) if cur else w
    if cur:
        out.append(cur)
    return out


def flow(lines, width):
    """paragraphs re-wrapped, indented lines (lists, tables, code) kept"""
    out, para = [], []

    def flush():
        if para:
            out.extend(wrap(' '.join(para), width))
            para.clear()
    for l in lines:
        if not l.strip():
            flush()
            out.append('')
        elif l.startswith(' ') or l.startswith('-') or re.match(r'^(\d+\.|[a-z]\))\s', l) or \
                re.match(r'^\S+\s{2,}\S', l):
            flush()
            out.append(l)
        else:
            para.append(l.strip())
    flush()
    return out


def parse_header(com):
    """description lines and history entries of a header made by this script"""
    lines = com.split('\n')
    desc, hist, sect = [], [], None
    for l in lines[1:]:
        if l.startswith('*/'):
            break
        t = l[1:] if l.startswith('*') else l
        m = re.match(r'^ (Function|Description|Parameters|Side effects|Change history|Copyright):\s?(.*)$', t)
        if m:
            sect = m.group(1)
            if sect == 'Description' and m.group(2).strip():
                desc.append(m.group(2).rstrip())
            continue
        if sect == 'Description':
            desc.append(t[14:].rstrip() if t.startswith(' ' * 14) else t.strip())
        elif sect == 'Change history':
            mm = re.match(r'^\s+(\d{4}-\d{2}-\d{2})\s+(.*)$', t)
            if mm:
                hist.append(t.strip())
    while desc and not desc[-1].strip():
        desc.pop()
    return desc, hist


def render(fn, desc_lines, history, copyright_line):
    W = 79
    out = ['/*', '* Function: ' + fn.name, '*']
    pre = '* Description: '
    body = flow(desc_lines, W - len(pre))
    for k, l in enumerate(body):
        out.append((pre if k == 0 else ('*' + ' ' * (len(pre) - 1) if l else '*')) + l if l or k == 0 else '*')
    out[-1] = out[-1].rstrip()
    out += ['*', '* Parameters:', '*']
    if not fn.params:
        out.append('*       None')
    else:
        rows = [(fn.pinfo[k][0], fn.pinfo[k][1], fn.pinfo[k][2], fn.direction[k]) for k in range(len(fn.params))]
        w0 = max(9, max(len(r[0]) for r in rows)) + 2
        w1 = max(8, max(len(r[1]) for r in rows)) + 2
        w2 = 16
        out.append(('*       ' + 'Parameter'.ljust(w0) + 'Datatype'.ljust(w1) + 'const/volatile'.ljust(w2) +
                    'Input/Output/Both').rstrip())
        for r in rows:
            out.append(('*       ' + r[0].ljust(w0) + r[1].ljust(w1) + r[2].ljust(w2) + r[3]).rstrip())
    out.append('*')
    pre = '* Side effects: '
    eff = []
    for e in fn.effect_lines:
        eff.extend(wrap(e, W - len(pre)))
    for k, l in enumerate(eff):
        out.append((pre if k == 0 else '*' + ' ' * (len(pre) - 1)) + l)
    out += ['*', '* Change history:', '*', HIST_HEAD]
    for h in history:
        out.append('*   ' + h)
    out += ['*', '* Copyright: ' + copyright_line, '*', '*/']
    return '\n'.join(out) + '\n'


def file_copyright(text):
    m = re.search(r'Copyright \(C\) ([^\n*]+)', text[:2000])
    return ('(C) ' + m.group(1).strip()) if m else '(C) Bruli, 2026'


def prototype_comments(project):
    """name -> comment lines, from the prototypes of the headers (the public
    interface is described where it is declared)"""
    res = {}
    for f in project.files:
        if not f.endswith('.h'):
            continue
        text = project.text[f]
        m = project.masked[f]
        lines = text.split('\n')
        mlines = m.split('\n')
        pending = None          # the comment above the current group
        k = 0
        while k < len(lines):
            l, ml = lines[k], mlines[k]
            if l.strip().startswith('/*') and not ml.strip():
                j = k
                while '*/' not in lines[j]:
                    j += 1
                pending = '\n'.join(lines[k:j + 1])
                if lines[k].strip().startswith('/* ----') or lines[k].strip().startswith('/* ===='):
                    pending = None
                k = j + 1
                continue
            if not l.strip():
                pending = None
                k += 1
                continue
            mm = re.match(r'^[A-Za-z_][\w\s\*\$]*?(?<![\w$])([A-Za-z_][\w$]*)\s*\(', ml)
            if mm and mm.group(1) not in KEYW:
                j = k
                while ';' not in mlines[j] and '{' not in mlines[j] and j + 1 < len(lines):
                    j += 1
                trail = re.search(r'/\*(.*?)\*/\s*$', lines[j])
                if trail and len(trail.group(1).strip()) > 3:
                    res.setdefault(mm.group(1), ['/*' + trail.group(1) + '*/'])
                elif pending and k > 0 and lines[k - 1].rstrip().endswith('*/'):
                    # only the prototype right under the comment: in a list
                    # of prototypes the comment is about the first of them
                    res.setdefault(mm.group(1), [pending])
                pending = None
                k = j + 1
                continue
            k += 1
    return {n: comment_body(c[0]) for n, c in res.items()}


# ---------------------------------------------------------------- driving ---

def rel_files():
    """the files of the analysis: the program's, vmsrt's and the context's,
    each once"""
    out = []
    for d in PRODUCT_DIRS + VMSRT_DIRS + CONTEXT_DIRS:
        for fn in sorted(os.listdir(os.path.join(ROOT, d))):
            if fn.endswith(('.c', '.h')):
                r = d + '/' + fn
                if r not in SKIP and r not in out:
                    out.append(r)
    return out + PRODUCT_EXTRA


def generate(project, descriptions, protos, missing):
    new_text = {}
    # the context is read, not written: its own run keeps its headers
    for f in [f for f in project.files if own(f)]:
        text = project.text[f]
        cr = file_copyright(text)
        edits = []          # (start, end, replacement)
        seen = {}
        for fn in project.fns[f]:
            seen[fn.name] = seen.get(fn.name, 0) + 1
            key = f + '::' + fn.name + ('' if seen[fn.name] == 1 else '#' + str(seen[fn.name]))
            ca = comment_above(text, fn.head_off)
            start = fn.head_off
            desc, hist = None, None
            if ca and HDR_START.match(ca[1]):
                desc, hist = parse_header(ca[1])
                start = ca[0]
            elif ca and not is_separator(ca[1]):
                desc = comment_body(ca[1])
                start = ca[0]
            # a placeholder written by an earlier run is no description
            if desc and ' '.join(desc).strip() == '(no description)':
                desc = None
            if not desc and key in descriptions:
                desc = descriptions[key].split('\n')
            if not desc and fn.name in protos and not fn.static:
                desc = protos[fn.name]
            if not desc:
                missing.append((key, fn))
                desc = ['(no description)']
            if hist is None:
                what = 'Header added' + ('; descriptor parameters checked' if fn.check_lines else '')
                hist = [hist_line(TODAY, DESIGNER, CODER, what)]
            else:
                # A control block check this script adds to a function that
                # has a header is a change of the function like any other
                # (coding standard 3): its history says so, once - the next
                # run finds the check there and adds nothing
                body_now = text[fn.body_open:fn.body_close + 1]
                have_b = set(re.findall(r'^[ \t]*(BLK_IN(?:_OPT)?\(\w+, \w+\));', body_now, re.M))
                want_b = set(c.rstrip(';') for c in fn.check_lines if c.startswith('BLK_IN'))
                if want_b - have_b:
                    hist.append(hist_line(TODAY, DESIGNER, CODER, 'Its control block parameters checked (BLK_IN)'))
            for h in hist:
                if not HIST_LINE.match(h):
                    BAD_HIST.append('%s: %s' % (key, h))
            hdr = render(fn, desc, hist, cr)
            edits.append((start, fn.head_off, hdr))
            # the checks at the head of the body
            body_text = text[fn.body_open:fn.body_close + 1]
            want = fn.check_lines
            # existing checks: the run of check lines right after the brace
            m2 = re.match(r'\{\n((?:[ \t]*(?:DSC(?:64)?_IN(?:_OPT)?\(\w+\)|BLK_IN(?:_OPT)?\(\w+, \w+\));[ \t]*\n)*)',
                          body_text)
            run = m2.group(1) if m2 else ''
            ind = '    '
            new_run = ''.join(ind + w + '\n' for w in want)
            if run != new_run:
                if body_text.startswith('{\n'):
                    a = fn.body_open + 2
                    edits.append((a, a + len(run), new_run))
                elif new_run:
                    # a body on one line: the checks open it on lines of their own
                    a = fn.body_open + 1
                    edits.append((a, a, '\n' + new_run + ind))
        edits.sort(key=lambda e: e[0], reverse=True)
        t = text
        for a, b, rep in edits:
            t = t[:a] + rep + t[b:]
        new_text[f] = t
    return new_text


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--config', default='',
                    help="the program's standards.json (default: the base library's own)")
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--write', action='store_true')
    ap.add_argument('--descriptions')
    ap.add_argument('--missing', help='write the functions without a description to this JSON file')
    ap.add_argument('--report', action='store_true')
    ap.add_argument('--designer', default=DESIGNER,
                    help='who designed it: the designer in the history line of a new header')
    ap.add_argument('--coder', default=CODER,
                    help='who wrote the code: the coder in the history line of a new header')
    a = ap.parse_args()
    if len(a.designer) > DESIGNER_W or not a.designer.strip() or a.designer[0] == ' ':
        sys.exit('fnheader: --designer: 1 to %d characters (the column of the change history)' % DESIGNER_W)
    if len(a.coder) > CODER_W or not a.coder.strip() or a.coder[0] == ' ':
        sys.exit('fnheader: --coder: 1 to %d characters (the column of the change history)' % CODER_W)
    globals()['DESIGNER'] = a.designer
    globals()['CODER'] = a.coder
    settings(a.config)
    CONTROL_BLOCKS.update(control_blocks())
    project = Project(rel_files())
    project.analyse()
    descriptions = json.load(open(a.descriptions)) if a.descriptions else {}
    protos = prototype_comments(project)
    missing = []
    new = generate(project, descriptions, protos, missing)
    if a.missing:
        json.dump({k: '' for k, _ in missing}, open(a.missing, 'w'), indent=1)
    mine = [fn for fn in project.all if own(fn.file)]
    if a.report:
        n = len(mine)
        ch = sum(len(fn.check_lines) for fn in mine)
        print('fnheader: %d functions, %d descriptor checks, %d without a description' % (n, ch, len(missing)))
    changed = [f for f in new if new[f] != project.text[f]]
    # how to run it again, as it was run
    again = 'python3 -I %s%s --write' % (os.path.relpath(os.path.abspath(sys.argv[0])),
                                        (' --config ' + a.config) if a.config else '')
    if a.write:
        for f in changed:
            with open(os.path.join(ROOT, f), 'w', encoding='utf-8', newline='') as h:
                h.write(new[f])
        print('fnheader: %d files written' % len(changed))
    if a.check:
        if missing:
            for k, _ in missing[:20]:
                print('fnheader: %s has no description' % k)
        for f in changed:
            print('fnheader: %s: a header or a descriptor check does not match its function '
                  '(%s)' % (f, again))
        for b in BAD_HIST[:20]:
            print('fnheader: %s: a change history line without date, designer, coder and text in '
                  'their columns' % b)
        for u in project.unasked[:20]:
            print('fnheader: %s may be NULL - a caller hands it one, or one it did not test - and is read '
                  'without a test' % u)
        for u in project.refused[:20]:
            print('fnheader: %s is handed NULL by a call of this program, and the library checks it strictly '
                  '- leave on NULL before the call' % u)
        if changed or missing or BAD_HIST or project.unasked or project.refused:
            sys.exit(1)
        print('fnheader: %d functions carry a header that matches them' % len(mine))


if __name__ == '__main__':
    main()
