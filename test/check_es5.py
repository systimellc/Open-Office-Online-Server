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
"""check_es5.py - web/slides.js and web/onenote.js are ECMAScript 5, and ask
for nothing Internet Explorer 11 does not have

onenote.js says of itself that it is one like the other. slides.js is the
script of a presentation's page, and in a meeting of
Skype for Business that page is shown by the browser built into the Skype
for Business client: Internet Explorer's engine (README, "Presentations").
A let, an arrow function or a fetch would be a page that shows nothing
there - and no browser of the tests is that browser. So:

  - the script is parsed as ECMAScript 5, with acorn (the parser of
    eslint and webpack, a package of Node.js): anything younger is a
    syntax error there;
  - its names are looked at, as acorn reads them (so comments and strings
    do not count): a global or a method Internet Explorer 11 lacks is
    reported where it is used - unless the script asks whether it is
    there first, which the list below names (sendBeacon, the Fullscreen
    API).

Where Node.js or acorn is not installed the check says so and passes: it
is a check of the source, which another machine with them makes.

    python3 -I check_es5.py [file ...]      default: ../web/slides.js,
                                               ../web/onenote.js
"""
import json
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))

# what Internet Explorer 11 does not have, as a global name ...
GLOBALS = {"fetch", "Promise", "Map", "Set", "WeakMap", "WeakSet", "Symbol", "Proxy", "Reflect", "ImageData",
           "URLSearchParams", "TextDecoder", "TextEncoder", "requestIdleCallback", "AbortController",
           "IntersectionObserver", "ResizeObserver", "structuredClone", "globalThis"}
# ... and as a method or property (after a dot). Names an object of the
# script's own may well have (after, before: when a tile may be asked for
# again) are not among them - the list is of the ones that are only ever
# the browser's.
MEMBERS = {"fill", "closest", "includes", "startsWith", "endsWith", "find", "findIndex", "from", "assign",
           "entries", "padStart", "padEnd", "repeat", "trimStart", "trimEnd", "flat", "flatMap",
           "append", "prepend", "replaceWith", "toggleAttribute", "replaceAll",
           "dataset", "isInteger", "isNaN", "copyWithin"}

# acorn, where Node.js packages are found on the machines this is run on
ACORN = [os.environ.get("WOPI_ACORN", ""), "/opt/node-tools/node_modules/acorn", "/opt/npm-tools/node_modules/acorn",
         "/usr/lib/node_modules/acorn", "/usr/local/lib/node_modules/acorn"]

SCRIPT = r"""
var acorn = require(process.argv[1]), fs = require('fs');
var src = fs.readFileSync(process.argv[2], 'utf8'), out = {error: null, uses: []};
try {
  acorn.parse(src, {ecmaVersion: 5, sourceType: 'script', locations: true});
  var prev = null;
  for (var t of acorn.tokenizer(src, {ecmaVersion: 5, locations: true})) {
    if (t.type.label === 'name') out.uses.push([t.value, prev === '.', t.loc.start.line]);
    prev = t.type.label;
  }
} catch (e) {
  out.error = e.message;
}
process.stdout.write(JSON.stringify(out));
"""


def main(argv):
    files = argv[1:] or [os.path.join(HERE, "..", "web", n) for n in ("slides.js", "onenote.js")]
    node = shutil.which("node") or ("/opt/node22/bin/node" if os.path.exists("/opt/node22/bin/node") else None)
    acorn = next((a for a in ACORN if a and os.path.isdir(a)), None)
    if not node or not acorn:
        print("check_es5: Node.js or acorn not found - not checked")
        return 0
    bad = 0
    for f in files:
        r = subprocess.run([node, "-e", SCRIPT, acorn, f], capture_output=True, text=True)
        if r.returncode != 0:
            print("check_es5: %s: node failed: %s" % (f, r.stderr.strip()[:300]))
            bad += 1
            continue
        res = json.loads(r.stdout)
        if res["error"]:
            print("check_es5: %s is not ECMAScript 5: %s" % (f, res["error"]))
            bad += 1
            continue
        for name, member, line in res["uses"]:
            if (member and name in MEMBERS) or (not member and name in GLOBALS):
                print("check_es5: %s:%d: %s%s - Internet Explorer 11 has none" % (f, line, "." if member else "", name))
                bad += 1
        if not bad:
            print("check_es5: %s: ECMAScript 5, nothing Internet Explorer 11 lacks" % os.path.relpath(f))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
