#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# This program is free software: you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the Free
# Software Foundation, version 3.
#
# This program is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
# or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
# for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: GPL-3.0-only
"""mk_license.py - makes installer/license.rtf, the licence page of the package

The package's dialogs show a licence and ask for its acceptance
(installer/wix/Product.wxs, WixUILicenseRtf), and the page of WiX that
does so takes Rich Text and nothing else. The text a person accepts
there has to be the text the sources carry, so the page is not written
by hand: it is COPYING, line for line, behind a few lines of this
script's own.

Why the page has lines of its own. The programs are under one licence
and a part of them under another: the VMSRT run-time (base/vmsrt), which
the programs are linked with, stays under the GNU Lesser General Public
License. Somebody who reads only the page would otherwise take the whole
package for one licence. The lines say which text is which and under
what names the package installs both (Product.wxs: COPYING.txt and
COPYING.LESSER.txt); test/check_projects.py holds the page against those
names.

Why each line of COPYING becomes a paragraph. The licence is laid out
with spaces - its headings are centred with them, its lists indented -
and a paragraph for each line keeps that layout; Rich Text that lets the
text flow would run a heading into the paragraph under it. The three
characters Rich Text reads as its own (the backslash and the braces) are
escaped, and a character that is not ASCII ends the script: the page
names code page 1252, and what a byte above 127 means there is not what
it means in COPYING.

"make check" asks whether the page in the repository is the one this
script makes:

    python3 tools/mk_license.py            writes the page
    python3 tools/mk_license.py --check    exit status 1 if it differs
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LICENCE = os.path.join(HERE, "..", "COPYING")
PAGE = os.path.join(HERE, "..", "installer", "license.rtf")

# The page's own font and size, as the page had them before this script
# made it (Segoe UI, 9 pt: \fs counts half points). A Rich Text page is
# drawn with the fonts it names; the text styles of the dialogs
# (Options.wxs) are not applied to it.
HEAD = "{\\rtf1\\ansi\\ansicpg1252\\deff0{\\fonttbl{\\f0\\fnil\\fcharset0 Segoe UI;}}\n\\fs18\n"

# The lines in front of the licence. The names of the two files are the
# names Product.wxs installs them under.
PREFACE = """\
Open Office Online Server
Copyright (C) Bruli, 2026

The programs of this package are free software under the GNU General
Public License, version 3, which follows; it is installed with them as
COPYING.txt.

The VMSRT run-time library, which the programs are linked with, is free
software under the GNU Lesser General Public License, version 2.1 or (at
your option) any later version; that licence is installed as
COPYING.LESSER.txt.

------------------------------------------------------------------------
"""


def paragraph(text):
    """a line as a paragraph of Rich Text, its own three characters escaped"""
    return text.replace("\\", "\\\\").replace("{", "\\{").replace("}", "\\}") + "\\par\n"


def page():
    """the page: the head, this script's lines, an empty line, the licence"""
    with open(LICENCE, encoding="ascii", newline="") as f:
        licence = f.read().replace("\r\n", "\n")
    lines = PREFACE.split("\n") + licence.rstrip("\n").split("\n")
    return HEAD + "".join(paragraph(one) for one in lines) + "\n}\n"


def main(argv):
    text = page()
    text.encode("ascii")
    if "--check" in argv:
        have = open(PAGE, encoding="ascii", newline="").read().replace("\r\n", "\n") if os.path.exists(PAGE) else ""
        if have != text:
            print("mk_license: installer/license.rtf is not what tools/mk_license.py makes of COPYING: run it")
            return 1
        print("license.rtf: is what tools/mk_license.py makes of COPYING (%d paragraphs)" % text.count("\\par\n"))
        return 0
    with open(PAGE, "w", encoding="ascii", newline="\n") as f:
        f.write(text)
    print("mk_license: wrote %s (%d bytes)" % (os.path.normpath(PAGE), len(text)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
