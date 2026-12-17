#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# Checks what a program can check of the rule on jumps (README, "Coding
# standards", rule 17):
#
#   the normal course of a function has no jumps. It ends at its end, with
#   the one return that is its last statement; a loop ends by its condition.
#   What leaves early is only the path that is not part of that course - a
#   failure, a refusal, the order to stop - by a return with the failure, or
#   by a goto that leads FORWARD, to the place where the function gives back
#   what it holds.
#
# A source check, because the compiler cannot make it: every one of these
# jumps is valid C. Two parts.
#
# In every source, the gotos:
#
#   1. a goto whose label stands above it in the function - the jump back
#      ("goto again"), the form a second try took before the review of
#      0.53.0. A second try is a second call, or a loop that says how often;
#   2. a label no goto of its function leads to - left over when the jumps
#      to it were turned into branches, and a place a reader looks for a
#      jump that is not there.
#
# In the sources that have been brought to the whole of the rule ("strict"
# in the program's standards.json - the list grows module by module until it
# is all of them):
#
#   3. no continue: what does not apply to a turn of a loop is the other
#      branch of an if;
#   4. no break that leaves a loop (the break of a switch is the switch's
#      own way to end a case, and no jump): what ends a loop is in its
#      condition;
#   5. the returns that leave a function early are counted, and the count is
#      in the list. Whether an early return leaves on a failure, a program
#      cannot tell - that is looked at by a reviewer, once, and the number
#      says how many have been looked at. A new one changes the number: if
#      it leaves on a failure, it is counted in; if not, it is a branch.
#
# What it cannot see: whether a goto that leads forward, or a counted
# return, leaves the normal course for a failure. That is what review is
# for; this keeps the plain forms from coming back.
#
# Looked at: the directories the program's standards.json names - the base
# library's sources and vmsrt for the base, the server's own for the WOPI
# server. The WOPI server's setup wizard (installer/wrapper) keeps to rules
# 1 to 3 only, and the tests are plain C harnesses.
#
#   check_jumps.py [--config FILE]                  the check
#   check_jumps.py [--config FILE] --list FILE...   every early return, loop
#                                   break and continue of the files, with its
#                                   line - what is left to do in a file that
#                                   is not held to the whole rule yet

import argparse
import glob
import os
import re
import sys

# standards.py, in the base library's tools/: -I keeps the module path to
# the standard library, so the directory is named here
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import standards  # noqa: E402

# Where it looks and which sources are held to the whole rule are the
# program's: the "check_jumps" section of its standards.json
# (tools/standards.py):
#
#   sources  the directories whose C sources are looked at
#   strict   the sources held to the whole rule, each with the number of
#            returns that leave one of its functions early ("returns") and
#            why they do ("why"). Every one of them has been looked at: it
#            leaves on a failure - a parameter that cannot be used, no
#            memory, an error of the system, input that cannot be
#            converted.
#   readme   where the program's README names the sources held to the whole
#            rule: its file and a pattern whose group is the passage (the
#            sources are the names in backquotes there); absent: no README
#            to compare with
ROOT = None
SOURCES = []
STRICT = {}
README = None


def settings(path):
    global ROOT, SOURCES, STRICT, README
    ROOT, cfg = standards.load(path, 'check_jumps')
    for d in cfg.get('sources', []):
        if not os.path.isdir(os.path.join(ROOT, d)):
            sys.exit('check_jumps: %s names %s, which is no directory under %s' % (path or 'standards.json', d, ROOT))
        SOURCES += sorted(glob.glob(os.path.join(ROOT, d, '*.c')))
    for name, val in standards.reasons(cfg, 'strict', 'check_jumps').items():
        if not isinstance(val, dict) or not isinstance(val.get('returns'), int):
            sys.exit('check_jumps: "strict": %s must give its number of early returns ("returns")' % name)
        STRICT[name] = val['returns']
    README = cfg.get('readme')


GOTO = re.compile(r'\bgoto\s+([A-Za-z_]\w*)\s*;')
# a label stands at the start of a line, its colon right behind the name:
# "out:". "default:" is the switch's, and "case X:" does not begin with the
# name; the two halves of a "? :" written over several lines begin with the
# operator or have a blank before the colon.
LABEL = re.compile(r'^[ \t]*([A-Za-z_]\w*):(?!:)', re.M)
# what the statements are made of: a word, one of the characters that give a
# statement its shape, or anything else in one piece
TOKEN = re.compile(r'[A-Za-z_$][A-Za-z0-9_$]*|[(){};:?]|[^\sA-Za-z_$(){};:?]+')


def blank(text, a, b):
    return ''.join(ch if ch == '\n' else ' ' for ch in text[a:b])


def code_only(text):
    """The source with every comment, string, character constant and
    preprocessor line replaced by blanks - the line breaks kept, so that
    offsets still give the lines. A brace, a colon or the word goto inside
    one of them is not code. (Both branches of an #if stay: each is a run of
    whole statements, here.)"""
    out = []
    i, n = 0, len(text)
    line_start = True
    while i < n:
        c = text[i]
        two = text[i:i + 2]
        if line_start and c in ' \t':
            out.append(c)
            i += 1
        elif line_start and c == '#':
            # A directive: to the end of its line, and of every line it is
            # continued on. A comment that begins on it ends where the
            # comment ends, which can be lines further down - what stands
            # there is comment, not code, whatever braces and apostrophes
            # it has.
            j = i
            while j < n and text[j] != '\n':
                if text.startswith('/*', j):
                    e = text.find('*/', j + 2)
                    j = n if e < 0 else e + 2
                elif text.startswith('//', j):
                    e = text.find('\n', j)
                    j = n if e < 0 else e
                elif text[j] in '"\'':
                    # a string or character constant ends on its line
                    q = text[j]
                    j += 1
                    while j < n and text[j] not in (q, '\n'):
                        j += 2 if text[j] == '\\' and text[j + 1:j + 2] != '\n' else 1
                    j += 1 if j < n and text[j] == q else 0
                elif text[j] == '\\' and text[j + 1:j + 2] == '\n':
                    j += 2
                elif text[j] == '\\' and text[j + 1:j + 3] == '\r\n':
                    j += 3
                else:
                    j += 1
            out.append(blank(text, i, j))
            i = j
        elif two == '/*':
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append(blank(text, i, j))
            i = j
        elif two == '//':
            j = text.find('\n', i)
            j = n if j < 0 else j
            out.append(' ' * (j - i))
            i = j
        elif c in '"\'':
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == '\\' else 1
            j = min(j + 1, n)
            out.append(blank(text, i, j))
            i = j
            line_start = False
        else:
            out.append(c)
            line_start = c == '\n'
            i += 1
    return ''.join(out)


def bodies(code):
    """(start, end, is_function) of every outermost { } block. A function's
    body follows the ")" of its parameters; the other blocks are tables and
    declarations, which hold neither a statement nor a label."""
    depth, start = 0, 0
    for i, c in enumerate(code):
        if c == '{':
            if depth == 0:
                start = i
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0:
                yield start, i + 1, code[:start].rstrip().endswith(')')


def line_of(code, offset):
    return code.count('\n', 0, offset) + 1


class NotUnderstood(Exception):
    pass


def jumps(body, base):
    """The jump statements of a function's body (its text from "{" to "}",
    which begins at offset base of the file): the offsets of the returns
    that are not its last statement, of the breaks that leave a loop, and
    of the continues.

    A small parser of statements - of their shape only: where one ends and
    which loop or switch it stands in. Expressions and declarations are
    passed over up to their semicolon."""
    tok = [(m.group(0), base + m.start()) for m in TOKEN.finditer(body)]
    early, breaks, continues = [], [], []
    returns = []

    def word(i):
        if i >= len(tok):
            raise NotUnderstood('the function ends in the middle of a statement')
        return tok[i][0]

    def group(i, opening, closing):
        """past the bracketed group that begins at i"""
        if word(i) != opening:
            raise NotUnderstood('"%s" expected, "%s" found (line %%d)' % (opening, word(i)), tok[i][1])
        depth = 0
        while True:
            w = word(i)
            depth += (w == opening) - (w == closing)
            i += 1
            if depth == 0:
                return i

    def to_semicolon(i):
        """past the end of an expression or declaration: its semicolon,
        outside every bracket and brace (an initialiser has braces)"""
        round_, curly = 0, 0
        while True:
            w = word(i)
            round_ += (w == '(') - (w == ')')
            curly += (w == '{') - (w == '}')
            i += 1
            if w == ';' and round_ == 0 and curly == 0:
                return i

    def statement(i, inside):
        """past the statement that begins at i; inside: 'loop' or 'switch',
        whichever of the two a break here would end - or None"""
        w = word(i)
        if w == '{':
            i += 1
            while word(i) != '}':
                i = statement(i, inside)
            return i + 1
        if w == 'if':
            i = statement(group(i + 1, '(', ')'), inside)
            if i < len(tok) and tok[i][0] == 'else':
                i = statement(i + 1, inside)
            return i
        if w in ('for', 'while'):
            return statement(group(i + 1, '(', ')'), 'loop')
        if w == 'do':
            i = statement(i + 1, 'loop')
            if word(i) != 'while':
                raise NotUnderstood('a do without its while (line %d)', tok[i][1])
            return to_semicolon(group(i + 1, '(', ')'))
        if w == 'switch':
            return statement(group(i + 1, '(', ')'), 'switch')
        if w == 'break':
            if inside == 'loop':
                breaks.append(tok[i][1])
            return to_semicolon(i)
        if w == 'continue':
            continues.append(tok[i][1])
            return to_semicolon(i)
        if w == 'return':
            returns.append(tok[i][1])
            return to_semicolon(i)
        if w == 'case':
            # to the colon that ends the label; a "? :" in it has its own
            i += 1
            open_questions = 0
            while not (word(i) == ':' and open_questions == 0):
                open_questions += (word(i) == '?') - (word(i) == ':')
                i += 1
            return i + 1
        if word(i + 1) == ':' and re.match(r'[A-Za-z_]', w):
            return i + 2                    # a label, or default
        return to_semicolon(i)

    # the body itself: its statements one by one, to know the last of them
    i, last = 1, None
    if not tok or tok[0][0] != '{':
        raise NotUnderstood('no body')
    while word(i) != '}':
        last = i
        i = statement(i, None)
    final = tok[last][1] if last is not None and tok[last][0] == 'return' else None
    early = [r for r in returns if r != final]
    return early, breaks, continues


def check(path):
    """(findings, gotos, early returns, loop breaks, continues) of a source;
    the last three as offsets, with the masked text to give their lines"""
    found = []
    name = os.path.relpath(path, ROOT).replace(os.sep, '/')
    with open(path, encoding='utf-8', newline='') as f:
        code = code_only(f.read())
    gotos = 0
    early, breaks, continues = [], [], []
    for a, b, is_function in bodies(code):
        body = code[a:b]
        labels = {}
        for m in LABEL.finditer(body):
            if m.group(1) != 'default':
                labels[m.group(1)] = a + m.start(1)
        used = set()
        for m in GOTO.finditer(body):
            target, at = m.group(1), a + m.start()
            gotos += 1
            used.add(target)
            if target not in labels:
                # the compiler refuses that; here it means this check has
                # not understood the function, and must say so
                found.append('%s:%d: goto %s: no such label found in the function'
                             % (name, line_of(code, at), target))
            elif labels[target] < at:
                found.append('%s:%d: goto %s leads back (the label is in line %d): a second try is a '
                             'second call or a loop, not a jump back'
                             % (name, line_of(code, at), target, line_of(code, labels[target])))
        for label, at in sorted(labels.items(), key=lambda x: x[1]):
            if label not in used:
                found.append('%s:%d: label %s: no goto leads to it' % (name, line_of(code, at), label))
        if is_function:
            try:
                e, br, co = jumps(body, a)
            except NotUnderstood as x:
                # not understood is not the same as nothing found
                text = x.args[0] % line_of(code, x.args[1]) if len(x.args) > 1 else x.args[0]
                found.append('%s:%d: the statements of this function are not understood: %s'
                             % (name, line_of(code, a), text))
                continue
            early += e
            breaks += br
            continues += co
    if name in STRICT:
        for at in continues:
            found.append('%s:%d: continue: what does not apply to this turn of the loop is the other branch '
                         'of an if' % (name, line_of(code, at)))
        for at in breaks:
            found.append('%s:%d: break leaves a loop: what ends a loop is in its condition'
                         % (name, line_of(code, at)))
        if len(early) != STRICT[name]:
            found.append('%s: %d returns leave a function early, the list (strict, standards.json) has %d looked at: an early '
                         'return leaves on a failure and is counted there - or it is a branch. They are in '
                         'the lines %s'
                         % (name, len(early), STRICT[name], ', '.join(str(line_of(code, at)) for at in early)))
    return found, gotos, code, early, breaks, continues


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--config', default='', help="the program's standards.json (default: the base library's own)")
    ap.add_argument('--list', nargs='+', metavar='FILE',
                    help='every early return, loop break and continue of the files, with its line')
    a = ap.parse_args()
    settings(a.config)
    if a.list:
        for path in a.list:
            found, gotos, code, early, breaks, continues = check(os.path.abspath(path))
            with open(path, encoding='utf-8', newline='') as f:
                lines = f.read().split('\n')
            for kind, where in (('return', early), ('break', breaks), ('continue', continues)):
                for at in where:
                    n = line_of(code, at)
                    print('%s:%d: %-8s %s' % (path, n, kind, lines[n - 1].strip()))
            print('%s: %d early returns, %d loop breaks, %d continues'
                  % (path, len(early), len(breaks), len(continues)))
        return 0
    found = []
    gotos = strict_early = 0
    for path in SOURCES:
        f, g, code, early, breaks, continues = check(path)
        found += f
        gotos += g
        if os.path.relpath(path, ROOT).replace(os.sep, '/') in STRICT:
            strict_early += len(early)
    missing = [n for n in STRICT if not os.path.exists(os.path.join(ROOT, n))]
    found += ['%s is in the list (strict, standards.json) and not in the tree' % n for n in missing]
    # the README says which sources the whole rule holds in (the WOPI
    # server's: "How far the code is", coding standard 17): a sentence about
    # the code that nothing checks is wrong the first time the list grows
    if README:
        readme = open(os.path.join(ROOT, README['file']), encoding='utf-8').read()
        m = re.search(README['passage'], readme, re.S)
        said = set(re.findall(r'`(\w+\.c)`', m.group(1))) if m else set()
        have = set(os.path.basename(n) for n in STRICT)
        if said != have:
            found.append('%s names %s as held to the whole rule - the list (strict) has %s'
                         % (README['file'], ', '.join(sorted(said)) or 'no source', ', '.join(sorted(have))))
    for line in found:
        print(line)
    if found:
        print('check_jumps: %d finding(s)' % len(found))
        return 1
    print('check_jumps: %d sources, %d gotos, each leads forward to a label of its function' % (len(SOURCES), gotos))
    print('check_jumps: %d of the sources are held to the whole rule: no continue, no break out of a loop, '
          '%d early returns, each looked at' % (len(STRICT), strict_early))
    return 0


if __name__ == '__main__':
    sys.exit(main())
