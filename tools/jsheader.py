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
"""jsheader.py - the function headers of the scripts in web/

README, "Coding standards", rule 3: every function carries a header that
says what it does, what it is given, what it changes besides, and who
changed it when. base/tools/fnheader.py keeps that rule for the C
sources. This is the same rule for the scripts a browser runs
(web/*.js), and the same division of labour: what a person knows is
written by hand, what is a statement about the code is derived from the
code, so that it cannot go stale.

    /*
    * Function: touched
    *
    * Description: Notes that the outline box holds something the section
    *              does not, and ...
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       box        Element   IN
    *
    * Side effects: Changes dirty and timer.
    *               Starts the timer that sends the outline (flush).
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function touched(box) {

Written by hand: the Description (what it does, what it gives back, and
why where that is not plain), each parameter's Datatype (a script has no
declared types: Element, string, number, Array of ..., Event), what the
Side effects say after their first sentence (requests sent, timers
started, what is shown, the selection, the browser's storage), and the
Change history, a line for every change.

Derived from the code, with acorn (the parser check_es5.py uses):

  - which functions there are. A function has a name, and so a header,
    when it is declared (function f), assigned to a name (var f =
    function, x.f = function, {f: function}) or names itself (an
    expression "function f"). A function without a name - a listener
    (also one assigned to a handler of the browser's: x.onload =
    function), a callback, a function called where it stands - has none:
    it is part of the function it stands in, and its effects are counted
    there;
  - the parameters, in their order, and each one's direction: IN/OUT
    where the function changes the object the parameter refers to, or
    one reached from it (p.style, p.firstChild) - sets a property of it,
    deletes one, calls one of the methods that change their object
    (CHANGING below), puts it into the document or takes it out, or
    hands it to a function of the script that does one of these - and IN
    where it only reads it. A script cannot write its caller's variable,
    so there is no OUT;
  - the first sentence of the Side effects, "Changes a, b and c.": the
    variables outside the function whose value or object it changes -
    the script's own state and what an enclosing function holds for it,
    in the order of their names - in the same ways, or by giving them
    another value. A sentence of the header that begins with "Changes "
    is therefore the tool's.

A variable of the function that was given an object reached from a
parameter or from a variable outside (var d = img.data) is another name
for it: a change through it is a change of that.

What is derived is what can be seen in the function itself and, for
what it hands on, through the script's functions it calls by name. What
a function does to an object that a call gave it (the element a query
finds, the context of a canvas) is neither a parameter's direction nor a
variable's change: that is the Description's to say - and so is every
effect that is not a change of a variable: a request sent, a timer
started, the selection, the browser's storage.

    python3 -I tools/jsheader.py --write   adds a header to a function
                                           that has none (its description
                                           the comment above it, which
                                           becomes the header - unless it
                                           heads a part of the script,
                                           "---- ... ----" -, its
                                           datatypes "?") and writes the
                                           derived parts of all anew
    python3 -I tools/jsheader.py --check   what "make check" runs: exit
                                           status 1 where a function has
                                           no header, a header does not
                                           match its function, a part
                                           written by hand is missing, or
                                           a variable of the script's
                                           state has no comment

The script's state is checked with the headers, because the headers send
the reader there: "Changes dirty and timer." says something only to
somebody who can look up what dirty and timer hold. So every variable
that belongs to the script itself (to no function with a name) and that
a function changes is declared with a comment - behind it on its line, or
standing above its declaration. The heading of a part of the script
("---- requests ----") is no such comment.

Where Node.js or acorn is not installed the check says so and passes, as
check_es5.py does: another machine with them makes it.
"""
import datetime
import json
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
WEB = os.path.join(HERE, "..", "web")
SCRIPTS = ("slides.js", "editor.js", "onenote.js")
ACORN = [os.environ.get("WOPI_ACORN", ""), "/opt/node-tools/node_modules/acorn", "/opt/npm-tools/node_modules/acorn",
         "/usr/lib/node_modules/acorn", "/usr/local/lib/node_modules/acorn"]
WIDTH = 80                # a header's text is wrapped at this, before the function's indent
LINE = 120                # a line of change history stays within this, as in the headers of the C
                          # sources: it is 41 characters, its text, and the function's indent, which
                          # is 8 at most where a function stands in another
DESIGNER, CODER = "Bruli", "Claude"
COPYRIGHT = "(C) Bruli, 2026"
UNKNOWN = "?"             # a datatype nobody has written yet: --check fails on it
TODO = "TODO"             # a description nobody has written yet: the same

# The methods that change the object they are called on, as far as the
# scripts use them: of an array, of an element and its style and class
# list, of an event, of a range and a selection, of the browser's storage,
# of a 2D drawing context. A call of one of them on
# a parameter (or on something reached from it: p.style.setProperty)
# makes the parameter IN/OUT; on a variable outside the function it is
# a change of that variable.
CHANGING = sorted("""
push pop shift unshift splice sort reverse fill copyWithin
setAttribute removeAttribute toggleAttribute appendChild insertBefore removeChild replaceChild
insertAdjacentHTML insertAdjacentElement insertAdjacentText normalize remove append prepend
replaceChildren focus blur select click scrollIntoView scrollTo scrollBy setPointerCapture
releasePointerCapture requestFullscreen addEventListener removeEventListener setProperty removeProperty
add toggle preventDefault stopPropagation stopImmediatePropagation
setStart setEnd setStartBefore setStartAfter setEndBefore setEndAfter collapse selectNode
selectNodeContents deleteContents insertNode surroundContents removeAllRanges addRange collapseToEnd
collapseToStart setItem removeItem clear set delete
clearRect fillRect strokeRect drawImage putImageData beginPath moveTo lineTo stroke closePath
setData insertRow deleteRow insertCell deleteCell play pause
""".split())
# ... and those that change what they are given: the node put into the
# document or taken out of it
MOVING = ["appendChild", "insertBefore", "removeChild", "replaceChild"]

# What Node.js does: parses the script, finds its functions and what each
# changes, and prints that as JSON. Comments below say how each part is
# found; the reasons are in the text above.
ANALYSE = r"""
var acorn = require(process.argv[1]), fs = require('fs');
var src = fs.readFileSync(process.argv[2], 'utf8');
var CHANGING = JSON.parse(process.argv[3]), MOVING = JSON.parse(process.argv[4]);
var out = { error: null, functions: [], state: [], code: '' }, ast = null, standing = {}, begun = {};
try {
  ast = acorn.parse(src, { ecmaVersion: 2022, locations: true, sourceType: 'script',
    /* the comments that stand on lines of their own, by the line they
     * end on: the one that ends on the line above a function is the
     * function's. One that begins behind code on its line (var n = 0;
     * followed by a comment) or has code behind it belongs to that line. */
    onComment: function (block, text, start, end, from, to) {
      var before = src.slice(src.lastIndexOf('\n', start - 1) + 1, start);
      var eol = src.indexOf('\n', end), after = src.slice(end, eol < 0 ? src.length : eol);
      if (block && !/\S/.test(before) && !/\S/.test(after)) standing[to.line] = from.line;
      /* a comment that is not the heading of a part of the script
       * ("---- requests ----") says something about the line it begins
       * on, or - standing - about the line below it */
      if (!/^[\s*]*----/.test(text)) {
        begun[from.line] = true;
        if (!/\S/.test(before) && !/\S/.test(after)) begun[to.line + 1] = true;
      }
    } });
  /* the script without its comments and its layout: every token's text,
   * hashed - two texts with the same hash are the same program */
  var hash = require('crypto').createHash('sha256'), tk = acorn.tokenizer(src, { ecmaVersion: 2022 }), t;
  for (t = tk.getToken(); t.type !== acorn.tokTypes.eof; t = tk.getToken())
    hash.update(src.slice(t.start, t.end) + '\n');
  out.code = hash.digest('hex');
} catch (e) { out.error = String(e.message || e); }

function isFn(n) {
  return n.type === 'FunctionDeclaration' || n.type === 'FunctionExpression' || n.type === 'ArrowFunctionExpression';
}
/* the names a pattern declares: a parameter, a variable */
function names(p, into) {
  if (!p) return;
  if (p.type === 'Identifier') into.push(p.name);
  else if (p.type === 'AssignmentPattern') names(p.left, into);
  else if (p.type === 'RestElement') names(p.argument, into);
  else if (p.type === 'ArrayPattern') p.elements.forEach(function (e) { names(e, into); });
  else if (p.type === 'ObjectPattern') p.properties.forEach(function (e) { names(e.value || e.argument, into); });
}
/* every child node of n, whatever its place */
function kids(n) {
  var list = [], k, v, i;
  for (k in n) {
    if (k === 'loc' || k === 'start' || k === 'end' || k === 'type' || k === 'parent' || k === 'scope') continue;
    v = n[k];
    if (v && typeof v.type === 'string') list.push(v);
    else if (Array.isArray(v))
      for (i = 0; i < v.length; i++) if (v[i] && typeof v[i].type === 'string') list.push(v[i]);
  }
  return list;
}
/* the name of a function, and the node its header stands above: null for
 * a function without a name */
function naming(f, parent) {
  if (f.type === 'FunctionDeclaration') return { name: f.id.name, at: f };
  if (parent && parent.type === 'VariableDeclarator' && parent.init === f && parent.id.type === 'Identifier')
    return { name: parent.id.name, at: parent.parent.declarations[0] === parent ? parent.parent : parent };
  if (parent && parent.type === 'AssignmentExpression' && parent.right === f) {
    var l = parent.left;
    if (l.type === 'Identifier') return { name: l.name, at: parent };
    /* x.onload = function: a listener, as one handed to addEventListener -
     * the browser's handler properties are "on" and small letters only */
    if (l.type === 'MemberExpression' && !l.computed && l.property.type === 'Identifier' &&
        !/^on[a-z]+$/.test(l.property.name))
      return { name: l.property.name, at: parent };
    return null;
  }
  if (parent && parent.type === 'Property' && parent.value === f && !parent.computed &&
      (parent.key.type === 'Identifier' || parent.key.type === 'Literal'))
    return { name: String(parent.key.name || parent.key.value), at: parent };
  if (f.id) return { name: f.id.name, at: f };
  return null;
}
/* the variable a property chain begins with: a.b[c].d -> a; null where it
 * begins with something else (a call, this) */
function root(n) {
  while (n && n.type === 'MemberExpression') n = n.object;
  return n && n.type === 'Identifier' ? n.name : null;
}
/* the variables whose objects an expression may give: a, a.b.c, a || b,
 * c ? a : b - and none for anything made anew (a call, a literal) */
function roots(n, into) {
  if (!n) return into;
  if (n.type === 'Identifier' || n.type === 'MemberExpression') { if (root(n)) into.push(root(n)); }
  else if (n.type === 'LogicalExpression') { roots(n.left, into); roots(n.right, into); }
  else if (n.type === 'ConditionalExpression') { roots(n.consequent, into); roots(n.alternate, into); }
  return into;
}
/* "local = something reached from another variable": local is another
 * name for (a part of) that variable's object from then on */
function alias(scope, local, from) {
  roots(from, []).forEach(function (r) {
    if (r === local) return;
    scope.alias[local] = scope.alias[local] || [];
    if (scope.alias[local].indexOf(r) < 0) scope.alias[local].push(r);
  });
}

var fns = [];            /* every function, in the order of the text */
var events = [];         /* { fn, name, how } - a write through a variable */
var calls = [];          /* { fn, callee, args: [name or null] } */

/* pass one: parents, scopes and what each function declares */
function scopes(n, parent, fn) {
  var k, list, own = fn;
  n.parent = parent;
  if (isFn(n)) {
    own = { node: n, up: fn, declared: {}, where: {}, alias: {}, named: naming(n, parent), params: [] };
    n.scope = own;
    list = [];
    n.params.forEach(function (p) { names(p, list); });
    own.params = list.slice();
    list.forEach(function (x) { own.declared[x] = true; });
    if (n.type === 'FunctionExpression' && n.id) own.declared[n.id.name] = true;
    if (n.type === 'FunctionDeclaration' && fn) fn.declared[n.id.name] = true;
    fns.push(own);
  } else if (n.type === 'VariableDeclaration' && fn) {
    list = [];
    n.declarations.forEach(function (d) {
      names(d.id, list);
      if (d.id.type === 'Identifier') alias(fn, d.id.name, d.init);
    });
    list.forEach(function (x) { fn.declared[x] = true; fn.where[x] = n; });
  } else if (n.type === 'CatchClause' && fn && n.param) {
    list = [];
    names(n.param, list);
    list.forEach(function (x) { fn.declared[x] = true; });
  } else if (n.type === 'ClassDeclaration' && fn && n.id) {
    fn.declared[n.id.name] = true;
  }
  list = kids(n);
  for (k = 0; k < list.length; k++) scopes(list[k], n, own);
}
/* pass two: what is written, and which functions are called with what */
function effects(n, fn) {
  var k, list, own = isFn(n) ? n.scope : fn, r, m;
  if (n.type === 'AssignmentExpression' || n.type === 'UpdateExpression' ||
      (n.type === 'UnaryExpression' && n.operator === 'delete')) {
    m = n.type === 'AssignmentExpression' ? n.left : n.argument;
    r = root(m);
    if (r) events.push({ fn: own, name: r, how: m.type === 'MemberExpression' ? 'part' : 'whole' });
    if (n.type === 'AssignmentExpression' && n.operator === '=' && m.type === 'Identifier') {
      k = declaredIn(own, m.name);
      if (k) alias(k, m.name, n.right);
    }
  } else if (n.type === 'CallExpression') {
    if (n.callee.type === 'MemberExpression' && !n.callee.computed && n.callee.property.type === 'Identifier') {
      m = n.callee.property.name;
      r = root(n.callee.object);
      if (r && CHANGING.indexOf(m) >= 0) events.push({ fn: own, name: r, how: 'part' });
      if (MOVING.indexOf(m) >= 0)
        n.arguments.forEach(function (a) {
          roots(a, []).forEach(function (x) { events.push({ fn: own, name: x, how: 'part' }); });
        });
    } else if (n.callee.type === 'Identifier') {
      calls.push({ fn: own, callee: n.callee.name,
                   args: n.arguments.map(function (a) { return roots(a, []); }) });
    }
  }
  list = kids(n);
  for (k = 0; k < list.length; k++) effects(list[k], own);
}
/* the function a name is declared in, seen from fn; null: nowhere in the
 * script (a name of the browser's: document, location) */
function declaredIn(fn, name) {
  var s = fn;
  while (s && !s.declared[name]) s = s.up;
  return s;
}
/* the named function a place belongs to: itself, or the nearest one
 * around it; null for the script's own top level */
function owner(fn) {
  var s = fn;
  while (s && !s.named) s = s.up;
  return s;
}
/* true if scope s is o or inside it */
function within(s, o) {
  while (s && s !== o) s = s.up;
  return s === o;
}

if (ast) {
  var top = { node: ast, up: null, declared: {}, where: {}, alias: {}, named: null, params: [] };
  scopes(ast, null, top);
  effects(ast, top);
  var named = fns.filter(function (f) { return f.named; });
  named.forEach(function (f) { f.changes = {}; f.inout = {}; });
  /* A change of (a part of) the object the name holds, seen in scope,
   * counts for the named function o it stands in: a change of a
   * parameter's object where the name is o's parameter, a change of a
   * variable where the name is declared outside o (or nowhere: the
   * browser's) - and, where it is a variable of o's own that is another
   * name for such an object (alias), a change of that. True if it told
   * o something new. */
  function changed(o, scope, name, seen) {
    var d = declaredIn(scope, name), added = false, key;
    if (d === o && o.params.indexOf(name) >= 0) {
      added = !o.inout[name];
      o.inout[name] = true;
    } else if (!d || !within(d, o)) {
      added = !o.changes[name];
      o.changes[name] = true;
    }
    if (d && within(d, o) && d.alias[name]) {
      key = fns.indexOf(d) + ' ' + name;
      if (!seen[key]) {
        seen[key] = true;
        d.alias[name].forEach(function (r) { if (changed(o, d, r, seen)) added = true; });
      }
    }
    return added;
  }
  events.forEach(function (e) {
    var o = owner(e.fn), d = declaredIn(e.fn, e.name);
    if (!o) return;
    if (e.how === 'part') changed(o, e.fn, e.name, {});
    /* the variable itself given another value: a change only of one
     * that is not the function's own */
    else if (!d || !within(d, o)) o.changes[e.name] = true;
  });
  /* what is handed to a function of the script that changes what it is
   * given there is changed by the caller too. Repeated until nothing is
   * added; a name several functions have counts for each of them. */
  var byName = {}, again = true;
  named.forEach(function (f) { (byName[f.named.name] = byName[f.named.name] || []).push(f); });
  while (again) {
    again = false;
    calls.forEach(function (c) {
      var o = owner(c.fn), targets = byName[c.callee] || [];
      if (!o) return;
      c.args.forEach(function (list, i) {
        targets.forEach(function (t) {
          if (t.params[i] === undefined || !t.inout[t.params[i]]) return;
          list.forEach(function (a) { if (changed(o, c.fn, a, {})) again = true; });
        });
      });
    });
  }
  /* The script's state: the variables that belong to no named function
   * - the script's own - and that a named function changes. Each is to
   * be declared with a comment (on a line of the declaration, or
   * standing above it) that says what it holds: a function's header
   * names it ("Changes dirty and timer."), and the reader has to find
   * out there what that means. */
  var stateSeen = {};
  named.forEach(function (f) {
    Object.keys(f.changes).forEach(function (name) {
      var d = declaredIn(f.up, name), decl, l, said = false;
      if (!d || owner(d) || !d.where[name] || stateSeen[fns.indexOf(d) + ' ' + name]) return;
      stateSeen[fns.indexOf(d) + ' ' + name] = true;
      decl = d.where[name];
      for (l = decl.loc.start.line; l <= decl.loc.end.line; l++) if (begun[l]) said = true;
      out.state.push({ name: name, line: decl.loc.start.line, said: said });
    });
  });
  out.state.sort(function (a, b) { return a.line - b.line; });
  named.forEach(function (f) {
    out.functions.push({
      name: f.named.name, line: f.named.at.loc.start.line, above: standing[f.named.at.loc.start.line - 1] || 0,
      params: f.params, inout: f.params.filter(function (p) { return f.inout[p]; }),
      changes: Object.keys(f.changes).sort()
    });
  });
}
process.stdout.write(JSON.stringify(out));
"""


def tools():
    """Node.js and acorn, or (None, None)"""
    node = shutil.which("node") or ("/opt/node22/bin/node" if os.path.exists("/opt/node22/bin/node") else None)
    acorn = next((a for a in ACORN if a and os.path.isdir(a)), None)
    return node, acorn


def analyse(path, node, acorn):
    """what ANALYSE says of the script at path: its named functions, each
    {name, line, above, params, inout, changes} - above is the line the
    comment begins on that ends on the line above the function, 0 where
    there is none -, the hash of its code (the script without comments
    and layout), and its state, each variable {name, line, said} - said
    is whether its declaration has a comment; raises SystemExit where
    the script cannot be parsed"""
    r = subprocess.run([node, "-e", ANALYSE, acorn, path, json.dumps(CHANGING), json.dumps(MOVING)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit("jsheader: %s: node failed: %s" % (path, r.stderr.strip()[:400]))
    res = json.loads(r.stdout)
    if res["error"]:
        raise SystemExit("jsheader: %s cannot be parsed: %s" % (path, res["error"]))
    return res["functions"], res["code"], res["state"]


def listed(names):
    """a, b and c"""
    return names[0] if len(names) == 1 else ", ".join(names[:-1]) + " and " + names[-1]


def wrap(text, first, rest):
    """text as lines no longer than WIDTH: the first after the prefix
    first, the others after rest; an empty line of text stays a break"""
    out = []
    for n, para in enumerate(text.split("\n")):
        line = first if not out else rest
        words = para.split()
        if not words:
            out.append(rest.rstrip())
            continue
        start = True
        for w in words:
            if not start and len(line) + 1 + len(w) > WIDTH:
                out.append(line)
                line = rest + w
            else:
                line += ("" if start else " ") + w
            start = False
        out.append(line)
    return out


class Header:
    """a function's header as its parts: name, description (text, its
    paragraphs divided by a line feed), types {parameter: datatype}, side
    (what the Side effects say after the tool's sentence), history (of
    each line its four columns - or the line as it stands, a string,
    where it has not got them)"""

    def __init__(self, name):
        self.name, self.description, self.types, self.side, self.history = name, "", {}, "", []


def parse(block):
    """the Header of a comment block (its lines), or None where the block
    is no header - an ordinary comment"""
    body = [re.sub(r"^\s*/?\*+/?\s?", "", l).rstrip() for l in block]
    m = next((re.match(r"Function:\s*(\S+)", l) for l in body if l.strip()), None)
    if not m:
        return None
    h, part = Header(m.group(1)), None
    buf = {"Description": [], "Parameters": [], "Side effects": [], "Change history": []}
    for l in body:
        k = re.match(r"(Function|Description|Parameters|Side effects|Change history|Copyright):\s?(.*)$", l)
        if k:
            part = k.group(1)
            if part in buf and k.group(2).strip():
                buf[part].append(k.group(2).strip())
        elif part in buf:
            buf[part].append(l.strip())
    # a description's paragraphs: divided by an empty line
    paras, cur = [], []
    for l in buf["Description"]:
        if l:
            cur.append(l)
        elif cur:
            paras.append(" ".join(cur))
            cur = []
    if cur:
        paras.append(" ".join(cur))
    h.description = "\n\n".join(paras)
    for l in buf["Parameters"]:
        f = l.split()
        if len(f) >= 3 and f[0] != "Parameter" and f[-1] in ("IN", "IN/OUT", "OUT"):
            h.types[f[0]] = " ".join(f[1:-1])
    side = " ".join(l for l in buf["Side effects"] if l)
    # the tool's own sentence goes: "Changes" and a list of names. A
    # sentence somebody wrote that begins with the same word ("Changes the
    # selection.") is no such list and stays - for --check to refuse it,
    # not for --write to take it away without a word
    side = re.sub(r"^Changes [A-Za-z_$][\w$]*(?:, [A-Za-z_$][\w$]*)*(?: and [A-Za-z_$][\w$]*)?\.\s*", "", side)
    h.side = "" if side.strip() in ("None.", "None") else side.strip()
    for l in buf["Change history"]:
        f = l.split(None, 3)
        if len(f) == 4 and re.match(r"^\d{4}-\d\d-\d\d$", f[0]):
            h.history.append(f)
        elif l and f[:2] != ["Date", "Designer"]:
            # a line that is not date, designer, coder and text: kept as it
            # stands, for --check to refuse - never dropped by --write
            h.history.append(l)
    return h


def marks(h):
    """true if a text of h written by hand holds the beginning or the end
    of a comment: the end would end the header where it stands, and the
    script would no longer be the same program"""
    texts = [h.description, h.side] + list(h.types.values()) + [x if isinstance(x, str) else x[3] for x in h.history]
    return any("*/" in t or "/*" in t for t in texts)


def build(h, fn, indent):
    """the lines of the header h for the function fn (ANALYSE's), each
    after indent"""
    out = ["/*", "* Function: " + h.name, "*"]
    out += wrap(h.description or TODO, "* Description: ", "*              ")
    out += ["*", "* Parameters:", "*"]
    if fn["params"]:
        rows = [("Parameter", "Datatype", "Input/Output/Both")]
        rows += [(p, h.types.get(p, UNKNOWN), "IN/OUT" if p in fn["inout"] else "IN") for p in fn["params"]]
        w0, w1 = max(len(r[0]) for r in rows), max(len(r[1]) for r in rows)
        out += [("*       %-*s  %-*s  %s" % (w0, r[0], w1, r[1], r[2])).rstrip() for r in rows]
    else:
        out.append("*       None")
    # "None." written by hand beside a change the tool found would be a
    # contradiction in the header: the tool's sentence stands alone then
    hand = "" if h.side.strip() in ("None.", "None") else h.side.strip()
    side = ("Changes %s." % listed(fn["changes"]) if fn["changes"] else "")
    side = (side + "\n" + hand) if side and hand else side or hand or "None."
    out += ["*"] + wrap(side, "* Side effects: ", "*               ")
    out += ["*", "* Change history:", "*", "*   Date        Designer    Coder        What was changed"]
    out += ["*   " + x if isinstance(x, str) else "*   %s  %-10s  %-11s  %s" % tuple(x) for x in h.history]
    out += ["*", "* Copyright: " + COPYRIGHT, "*", "*/"]
    return [(indent + l).rstrip() for l in out]


def banner(block):
    """true for a comment that heads a part of the script ("---- the
    runs ----"): it stays where it is, above the header of the first
    function of the part, and is nobody's description"""
    return comment_text(block).startswith("----")


def comment_text(block):
    """an ordinary comment's text, for a new header's description"""
    body = [re.sub(r"^\s*/?\*+/?\s?", "", l) for l in block]
    body[-1] = re.sub(r"\s*\*/\s*$", "", body[-1])
    return " ".join(" ".join(body).split())


def problems(h, fn):
    """what is wrong with the hand-written parts of h for fn: a list of
    words, empty where nothing is"""
    bad = []
    if not h.description or h.description == TODO:
        bad.append("no description")
    if marks(h):
        bad.append("its text has the marks of a comment in it (/* or */)")
    for p in fn["params"]:
        if h.types.get(p, UNKNOWN) == UNKNOWN:
            bad.append("no datatype for %s" % p)
    if h.side.startswith("Changes "):
        bad.append('the side effects written by hand begin with "Changes ", which is the tool\'s sentence')
    if not [x for x in h.history if not isinstance(x, str)]:
        bad.append("no line of change history (date, designer, coder, what was changed)")
    for x in h.history:
        if isinstance(x, str):
            bad.append('the line of change history "%s" has not its four columns: date, designer, coder, what '
                       'was changed' % x[:40])
        elif len(x[3]) > LINE - 41 - 8:
            bad.append('the line of change history "%s ..." is too long: say it in %d characters' %
                       (x[3][:30], LINE - 41 - 8))
    return bad


def work(path, write, node, acorn, today):
    """one script: with write its headers written anew, else compared;
    returns (functions, complaints)"""
    with open(path, encoding="utf-8", newline="") as f:
        text = f.read()
    lines = text.split("\n")
    (fns, code, state), complaints = analyse(path, node, acorn), []
    rel = os.path.relpath(path)
    # from the last function to the first, so that a line number found
    # for one stays right while those after it are rewritten
    for fn in sorted(fns, key=lambda x: -x["line"]):
        # the header stands above the function's line, at that line's
        # indent - also where the function begins later on the line
        # (x.f = function)
        first = lines[fn["line"] - 1]
        indent = first[:len(first) - len(first.lstrip())]
        blk = (fn["above"] - 1, fn["line"] - 1) if fn["above"] else None
        if blk and banner(lines[blk[0]:blk[1]]):
            blk = None
        h = parse(lines[blk[0]:blk[1]]) if blk else None
        if h and h.name != fn["name"]:
            h = None if not write else h
            if not write:
                complaints.append("%s:%d: %s: the header above it is %s's" %
                                  (rel, fn["line"], fn["name"], parse(lines[blk[0]:blk[1]]).name))
                continue
        if h is None:
            if not write:
                complaints.append("%s:%d: %s: no header" % (rel, fn["line"], fn["name"]))
                continue
            h = Header(fn["name"])
            if blk:
                h.description = comment_text(lines[blk[0]:blk[1]])
            h.history = [[today, DESIGNER, CODER, "Header added"]]
        h.name = fn["name"]
        new = build(h, fn, indent)
        old = lines[blk[0]:blk[1]] if blk else []
        if write:
            if blk:
                lines[blk[0]:blk[1]] = new
            else:
                lines[fn["line"] - 1:fn["line"] - 1] = new
        else:
            for word in problems(h, fn):
                complaints.append("%s:%d: %s: %s" % (rel, fn["line"], fn["name"], word))
            if [l.rstrip() for l in old] != new:
                complaints.append("%s:%d: %s: its header does not say what the function does now (parameters, "
                                  "directions, what it changes): run tools/jsheader.py --write" %
                                  (rel, fn["line"], fn["name"]))
    if not write:
        complaints += ["%s:%d: %s: functions change this variable (their headers name it), and it is declared "
                       "without a comment that says what it holds" % (rel, v["line"], v["name"])
                       for v in state if not v["said"]]
    if write:
        new_text = "\n".join(lines)
        if new_text != text:
            # The tool writes comments and nothing else. That is not taken
            # on trust: the new text is parsed, and it replaces the script
            # only if it is the same program - the same tokens - with the
            # same functions. (A comment taken for a function's that began
            # on a line of code once cut that line in two.)
            tmp = path + ".jsheader"
            with open(tmp, "w", encoding="utf-8", newline="") as f:
                f.write(new_text)
            try:
                fns2, code2, _ = analyse(tmp, node, acorn)
                same = code2 == code and [(x["name"], x["params"]) for x in fns2] == [(x["name"], x["params"])
                                                                                  for x in fns]
            except SystemExit:
                same = False
            if not same:
                os.remove(tmp)
                raise SystemExit("jsheader: %s: the headers written would change the script's code - nothing "
                                 "written (a fault of this tool)" % rel)
            os.replace(tmp, path)
    return len(fns), complaints


def main(argv):
    flags = [a for a in argv if a.startswith("--")]
    files = [a for a in argv if not a.startswith("--")] or [os.path.join(WEB, n) for n in SCRIPTS]
    if len(flags) != 1 or flags[0] not in ("--write", "--check"):
        sys.stderr.write("usage: jsheader.py --write | --check [script ...]\n")
        return 2
    node, acorn = tools()
    if not node or not acorn:
        print("jsheader: Node.js or acorn not found - not checked")
        return 0
    total, complaints = 0, []
    for f in files:
        n, c = work(f, flags[0] == "--write", node, acorn, datetime.date.today().isoformat())
        total += n
        complaints += c
    if flags[0] == "--write":
        print("jsheader: the headers of %d functions written" % total)
        return 0
    for c in complaints:
        print("jsheader: " + c)
    if not complaints:
        print("jsheader: %d functions of the scripts carry a header that matches them" % total)
    return 1 if complaints else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
