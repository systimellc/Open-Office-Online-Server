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
"""webfont_check.py - the WOFF2 files of src/common/webfont.c, read back

    webfont_check.py <webfont_test> <font file or directory> ...
    webfont_check.py <webfont_test> --samples <directory>

With --samples the fonts are made here, into the directory (which is made;
it must not exist): small fonts that say of themselves what the module has
to tell apart - what their makers allow, weight and style, a character map
for symbols alone, outlines as CFF, a collection, a digital signature, names
no page can carry, a name table for the Macintosh only, tables missing -
and each is checked like any font file, and against what it was made to
say (SAMPLES).

For each font file (of a directory: every file in it and below it that is
named .ttf, .otf or .ttc) the harness writes its fonts as WOFF2 files
(webfont_test woff2) and says what it read of them. This program reads each
WOFF2 file with fontTools - another reader of the format, which decodes the
stream with the Brotli library - and the font file itself, and compares:

- the font version and the tables: the same tags without the digital
  signature, and every table the same bytes - but for the head table,
  where bit 11 of the flags is set (WOFF2 demands it) and the checksum of
  the whole font is the reader's own;
- loca stands after glyf in the file's directory;
- the file is a multiple of four bytes long, and as long as its header says;
- what the harness read of the font - family, weight, italic, what its
  maker allows, whether its character map is for text - with what
  fontTools reads of it. The family is compared where the font has an
  English name for Windows; a name the module does not take (other than
  letters, digits, spaces, hyphens, underscores; longer than 31) must be
  one it is right not to take.

Needs the Python modules fontTools and brotli (pip install fonttools
brotli); without them it says so and fails.
"""
import os
import re
import struct
import subprocess
import sys
import tempfile

try:
    from fontTools.ttLib import TTFont, TTCollection
    import brotli  # noqa: F401 - fontTools needs it for WOFF2
except ImportError as e:
    print("webfont_check: the Python modules fontTools and brotli are needed (pip install fonttools brotli): %s" % e)
    sys.exit(2)

FAILED = []
CHECKED = [0, 0]    # files, fonts


def fail(what):
    FAILED.append(what)
    print("FAIL " + what)


def fonts_of(path):
    """the fonts of a file as fontTools reads them, in the file's order"""
    with open(path, "rb") as f:
        magic = f.read(4)
    if magic == b"ttcf":
        return list(TTCollection(path, lazy=True).fonts)
    return [TTFont(path, lazy=True)]


def english(font, name_id):
    """the font's English name for Windows (platform 3, language 0x409), or None"""
    for rec in font["name"].names:
        if rec.nameID == name_id and rec.platformID == 3 and rec.platEncID in (1, 10) and rec.langID == 0x409:
            try:
                return rec.toUnicode()
            except UnicodeDecodeError:
                return None
    return None


def embed_of(fs_type):
    """what a font's maker allows, by the OS/2 table's fsType - as webfont_face has it"""
    if fs_type & 0x0200:
        return "nothing"
    if not fs_type & 0x000E or fs_type & 0x0008:
        return "edit"
    return "view" if fs_type & 0x0004 else "nothing"


def check_face(path, i, font, line, woff2):
    """one font of a file: what the harness said of it (line) and the file it wrote (woff2)"""
    where = "%s #%d" % (path, i)
    reader = font.reader
    tags = [t for t in reader.keys() if t != "DSIG"]
    has = set(tags)
    outlines = ("glyf" in has and "loca" in has) or "CFF " in has or "CFF2" in has
    needed = {"head", "name", "cmap", "OS/2", "maxp"} <= has and outlines
    family = english(font, 1) if needed else None
    if line.endswith("no font"):
        # right where a table is missing, the OS/2 table is an old short one,
        # or the family's name is not one the module takes
        if needed and family and re.fullmatch(r"[A-Za-z0-9 _-]{1,31}", family) and family == family.strip(" ") \
                and len(reader["OS/2"]) >= 64:
            fail("%s: not taken as a font, and nothing is wrong with it (%r)" % (where, family))
    else:
        m = re.fullmatch(r"\d+ weight (\d+)( italic)?( symbol)? embed (\w+)\|([^|]*)\|([^|]*)\|([^|]*)", line)
        if not m:
            fail("%s: a line that is not understood: %r" % (where, line))
            return
        os2, head = font["OS/2"], font["head"]
        weight = os2.usWeightClass if 1 <= os2.usWeightClass <= 1000 else (700 if os2.fsSelection & 0x20 else 400)
        italic = bool(os2.fsSelection & 0x0201 or head.macStyle & 2)
        text = any(t.platformID == 0 or (t.platformID == 3 and t.platEncID in (1, 10)) for t in font["cmap"].tables)
        if int(m.group(1)) != weight or bool(m.group(2)) != italic or bool(m.group(3)) == text or \
                m.group(4) != embed_of(os2.fsType):
            fail("%s: read as %r; fontTools: weight %d, italic %s, text %s, embed %s"
                 % (where, line, weight, italic, text, embed_of(os2.fsType)))
        if family is not None and re.fullmatch(r"[A-Za-z0-9 _-]{1,31}", family) and family != m.group(5):
            fail("%s: family %r, the font's English name for Windows is %r" % (where, m.group(5), family))
        for group, name_id in ((6, 4), (7, 6)):
            name = english(font, name_id)
            if m.group(group) and name is not None and m.group(group) != name:
                fail("%s: name %d read as %r, it is %r" % (where, name_id, m.group(group), name))
    if not os.path.exists(woff2):
        # the writer refuses only what is no font, or tables that lie over one another
        if sum(len(reader[t]) for t in tags) <= os.path.getsize(path):
            fail("%s: no WOFF2 file written" % where)
        return
    with open(woff2, "rb") as f:
        raw = f.read()
    if len(raw) % 4 or struct.unpack(">I", raw[8:12])[0] != len(raw) or raw[:4] != b"wOF2":
        fail("%s: the WOFF2 file is %d bytes, its header says %r" % (where, len(raw), raw[:12]))
    try:
        back = TTFont(woff2, lazy=True)
        back_tags = list(back.reader.keys())
        if back.reader.flavor != "woff2" or back.sfntVersion != font.sfntVersion:
            fail("%s: read back as %r, version %r" % (where, back.reader.flavor, back.sfntVersion))
        if sorted(back_tags) != sorted(tags):
            fail("%s: tables %s, the font has %s" % (where, sorted(back_tags), sorted(tags)))
        if "glyf" in back_tags and back_tags.index("loca") != back_tags.index("glyf") + 1:
            fail("%s: loca does not stand after glyf: %s" % (where, back_tags))
        for tag in tags:
            a, b = bytes(reader[tag]), bytes(back.reader[tag])
            if tag == "head" and len(a) >= 54:
                # bit 11 of the flags is set, and the checksum of the whole font is the reader's
                a = a[:8] + b"\0\0\0\0" + a[12:16] + bytes([a[16] | 0x08]) + a[17:]
                b = b[:8] + b"\0\0\0\0" + b[12:]
            if a != b:
                fail("%s: table %r differs after the WOFF2 file (%d and %d bytes)" % (where, tag, len(a), len(b)))
    except Exception as e:   # whatever fontTools makes of a file it cannot read
        fail("%s: fontTools does not read the WOFF2 file: %s: %s" % (where, type(e).__name__, e))


def check_file(tool, path):
    """every font of one font file"""
    with tempfile.TemporaryDirectory() as out:
        run = subprocess.run([tool, "woff2", path, out], capture_output=True)
        lines = run.stdout.decode("utf-8", "replace").splitlines()
        if run.returncode:
            fail("%s: the harness ended with %d: %s" % (path, run.returncode, run.stderr.decode("utf-8", "replace")[-300:]))
            return
        try:
            fonts = fonts_of(path)
        except Exception as e:
            if lines != ["no font file"] and any(not l.endswith("no font") for l in lines):
                fail("%s: fontTools does not read it (%s) and the module does: %s" % (path, e, lines[:2]))
            return
        CHECKED[0] += 1
        if lines == ["no font file"]:
            fail("%s: not taken as a font file" % path)
            return
        if len(lines) != min(len(fonts), 64):
            fail("%s: %d fonts read, the file has %d" % (path, len(lines), len(fonts)))
            return
        for i, line in enumerate(lines):
            CHECKED[1] += 1
            check_face(path, i, fonts[i], line, os.path.join(out, "%d.woff2" % i))


def sample(family, style="Regular", fs_type=0, weight=400, selection=0x40, mac_style=0, symbol=False, cff=False,
           mac_names=False, drop=(), dsig=False, windows_family=None):
    """A small font that says of itself what it is told to: boxes for a few
    letters; family and style in its name table (with mac_names for the
    Macintosh only, with windows_family another family for Windows, in
    Japanese's place); fs_type, weight, selection and mac_style as its OS/2
    and head tables have them; with symbol a character map for symbols
    alone; with cff outlines as CFF; with dsig a table DSIG; without the
    tables of drop."""
    from fontTools.fontBuilder import FontBuilder
    from fontTools.pens.ttGlyphPen import TTGlyphPen
    from fontTools.pens.t2CharStringPen import T2CharStringPen
    from fontTools.ttLib import newTable
    from fontTools.ttLib.tables._c_m_a_p import CmapSubtable
    import io
    chars = "ABCabc012 "
    names = [".notdef"] + ["g%d" % i for i in range(len(chars))]
    fb = FontBuilder(1000, isTTF=not cff)
    fb.setupGlyphOrder(names)
    fb.setupCharacterMap({ord(c): names[i + 1] for i, c in enumerate(chars)})
    full, ps = family + " " + style, re.sub(r"[^A-Za-z0-9]", "", family) + "-" + style.replace(" ", "")
    drawn = {}
    for n in names:
        pen = T2CharStringPen(600, None) if cff else TTGlyphPen(None)
        pen.moveTo((50, 0))
        pen.lineTo((50, 700))
        pen.lineTo((550, 700))
        pen.lineTo((550, 0))
        pen.closePath()
        drawn[n] = pen.getCharString() if cff else pen.glyph()
    if cff:
        fb.setupCFF(ps, {"FullName": full}, drawn, {})
    else:
        fb.setupGlyf(drawn)
    fb.setupHorizontalMetrics({n: (600, 50) for n in names})
    fb.setupHorizontalHeader(ascent=800, descent=-200)
    fb.setupNameTable({"familyName": family, "styleName": style, "fullName": full, "psName": ps},
                      windows=not mac_names, mac=mac_names)
    if windows_family is not None:
        for name_id, text in ((1, windows_family), (4, windows_family)):
            fb.font["name"].setName(text, name_id, 3, 1, 0x411)
            fb.font["name"].removeNames(nameID=name_id, platformID=3, langID=0x409)
        fb.font["name"].setName(family, 1, 1, 0, 0)
        fb.font["name"].setName(full, 4, 1, 0, 0)
    fb.setupOS2(sTypoAscender=800, sTypoDescender=-200, usWinAscent=800, usWinDescent=200, fsType=fs_type,
                usWeightClass=weight, fsSelection=selection)
    fb.font["head"].macStyle = mac_style
    fb.setupPost()
    if symbol:
        sub = CmapSubtable.newSubtable(4)
        sub.platformID, sub.platEncID, sub.language = 3, 0, 0
        sub.cmap = {0xF000 + ord(c): names[i + 1] for i, c in enumerate(chars)}
        fb.font["cmap"].tables = [sub]
    if dsig:
        table = newTable("DSIG")
        table.ulVersion, table.usFlag, table.usNumSigs, table.signatureRecords = 1, 0, 0, []
        fb.font["DSIG"] = table
    for tag in drop:
        del fb.font[tag]
    out = io.BytesIO()
    fb.save(out)
    return out.getvalue()


# The sample fonts: a file's name, how it is made, and what the harness has
# to say of each font in it (a regular expression for its line). check_file
# compares every one of them with fontTools' reading as well.
SAMPLES = [
    ("installable.ttf", dict(family="Sample Plain"), [r"0 weight 400 embed edit\|Sample Plain\|Sample Plain Regular\|"
                                                      r"SamplePlain-Regular"]),
    ("editable.ttf", dict(family="Sample Editable", fs_type=8), [r"0 weight 400 embed edit\|"]),
    ("preview.ttf", dict(family="Sample Preview", fs_type=4), [r"0 weight 400 embed view\|"]),
    ("restricted.ttf", dict(family="Sample Restricted", fs_type=2), [r"0 weight 400 embed nothing\|"]),
    # an old font that sets two of the bits: the less restrictive one counts
    ("two-bits.ttf", dict(family="Sample Two Bits", fs_type=6), [r"0 weight 400 embed view\|"]),
    ("edit-and-restricted.ttf", dict(family="Sample Three Bits", fs_type=0xA), [r"0 weight 400 embed edit\|"]),
    # "only bitmaps may be embedded" forbids the outlines, whatever else is set
    ("bitmaps-only.ttf", dict(family="Sample Bitmaps", fs_type=0x208), [r"0 weight 400 embed nothing\|"]),
    ("no-subsetting.ttf", dict(family="Sample Whole", fs_type=0x100), [r"0 weight 400 embed edit\|"]),
    ("light.ttf", dict(family="Sample Light", style="Light", weight=250), [r"0 weight 250 embed edit\|"]),
    ("bold.ttf", dict(family="Sample Plain", style="Bold", weight=700, selection=0x20, mac_style=1),
     [r"0 weight 700 embed edit\|Sample Plain\|Sample Plain Bold\|SamplePlain-Bold"]),
    ("italic.ttf", dict(family="Sample Plain", style="Italic", selection=0x01, mac_style=2),
     [r"0 weight 400 italic embed edit\|"]),
    ("oblique.ttf", dict(family="Sample Slanted", style="Oblique", selection=0x200), [r"0 weight 400 italic embed"]),
    ("italic-by-head.ttf", dict(family="Sample Old Italic", style="Italic", mac_style=2), [r"0 weight 400 italic embed"]),
    # a weight that is none: 400 and 700 by the bold bit
    ("weight-0.ttf", dict(family="Sample No Weight", weight=0), [r"0 weight 400 embed"]),
    ("weight-0-bold.ttf", dict(family="Sample No Weight", style="Bold", weight=0, selection=0x20),
     [r"0 weight 700 embed"]),
    ("symbols.ttf", dict(family="Sample Symbols", symbol=True), [r"0 weight 400 symbol embed edit\|Sample Symbols"]),
    ("cff.otf", dict(family="Sample CFF", cff=True), [r"0 weight 400 embed edit\|Sample CFF\|"]),
    ("signed.ttf", dict(family="Sample Signed", dsig=True), [r"0 weight 400 embed edit\|Sample Signed"]),
    ("mac-names.ttf", dict(family="Sample Mac", mac_names=True), [r"0 weight 400 embed edit\|Sample Mac\|"]),
    ("japanese-windows.ttf", dict(family="Sample Nihon", windows_family="\u30b5\u30f3\u30d7\u30eb"),
     [r"0 weight 400 embed edit\|Sample Nihon\|"]),
    # names no page can carry: another character, too long, a space at an end
    ("name-ampersand.ttf", dict(family="Sample & Sons"), [r"0 no font"]),
    ("name-umlaut.ttf", dict(family="Sch\u00f6n"), [r"0 no font"]),
    ("name-32.ttf", dict(family="S" * 32), [r"0 no font"]),
    ("name-31.ttf", dict(family="S" * 31), [r"0 weight 400 embed edit\|S{31}\|"]),
    # tables a font is not one without
    ("no-os2.ttf", dict(family="Sample No OS2", drop=("OS/2",)), [r"0 no font"]),
    ("no-cmap.ttf", dict(family="Sample No Cmap", drop=("cmap",)), [r"0 no font"]),
    ("no-outlines.ttf", dict(family="Sample No Glyf", drop=("glyf", "loca")), [r"0 no font"]),
]


def samples(tool, directory):
    """the sample fonts into directory, each checked, and a collection of three of them"""
    from fontTools.ttLib import TTCollection
    import io
    os.mkdir(directory)
    made = {}
    for name, how, lines in SAMPLES:
        made[name] = sample(**how)
        with open(os.path.join(directory, name), "wb") as f:
            f.write(made[name])
    collection = TTCollection()
    collection.fonts = [TTFont(io.BytesIO(made[n])) for n in ("installable.ttf", "restricted.ttf", "italic.ttf")]
    collection.save(os.path.join(directory, "three.ttc"))
    with open(os.path.join(directory, "cut-short.ttf"), "wb") as f:
        f.write(made["installable.ttf"][:700])
    expect = SAMPLES + [("three.ttc", None, [r"0 weight 400 embed edit\|Sample Plain\|",
                                              r"1 weight 400 embed nothing\|Sample Restricted\|",
                                              r"2 weight 400 italic embed edit\|Sample Plain\|"]),
                        ("cut-short.ttf", None, [r"no font file"])]
    for name, _how, lines in expect:
        path = os.path.join(directory, name)
        said = subprocess.run([tool, "show", path], capture_output=True).stdout.decode("utf-8", "replace").splitlines()
        if len(said) != len(lines) or not all(re.match(want, got) for want, got in zip(lines, said)):
            fail("%s: said %s, made to say %s" % (path, said, lines))
        if name != "cut-short.ttf":
            check_file(tool, path)
    # the digital signature is left out, and the copy says that it is one
    with tempfile.TemporaryDirectory() as out:
        subprocess.run([tool, "woff2", os.path.join(directory, "signed.ttf"), out], capture_output=True)
        try:
            back = TTFont(os.path.join(out, "0.woff2"))
            if "DSIG" in back or not back["head"].flags & 0x0800 or "DSIG" not in TTFont(io.BytesIO(made["signed.ttf"])):
                fail("signed.ttf: the WOFF2 file has the signature, or its head table does not say that it is a copy")
        except Exception as e:
            fail("signed.ttf: %s: %s" % (type(e).__name__, e))


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    if sys.argv[2] == "--samples":
        if len(sys.argv) != 4:
            print(__doc__)
            return 2
        samples(sys.argv[1], sys.argv[3])
        print("webfont_check: %d sample files, %d font files read back, %d fonts; %d failed"
              % (len(SAMPLES) + 2, CHECKED[0], CHECKED[1], len(FAILED)))
        return 1 if FAILED or not CHECKED[1] else 0
    for arg in sys.argv[2:]:
        if os.path.isdir(arg):
            for root, _dirs, files in sorted(os.walk(arg)):
                for name in sorted(files):
                    if name.lower().endswith((".ttf", ".otf", ".ttc")):
                        check_file(sys.argv[1], os.path.join(root, name))
        else:
            check_file(sys.argv[1], arg)
    print("webfont_check: %d font files, %d fonts; %d failed" % (CHECKED[0], CHECKED[1], len(FAILED)))
    return 1 if FAILED or not CHECKED[1] else 0


if __name__ == "__main__":
    sys.exit(main())
