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
"""mk_selftest_docs.py - makes src/common/selftest_docs.h

The self-test of the server (app_selftest in src/common/app.c) converts
four documents it carries with it. Two are plain text in the source. The
other two have to be an Excel workbook and a PowerPoint presentation,
because those are what the first Windows server could not convert while
it converted every text - and an .xlsx or .pptx is a ZIP archive of XML
parts, which does not fit into a string constant. This script writes the
parts into archives and the archives into a header, as arrays of bytes.

Both documents are small, but have what a document from Office has and a
hand-made one usually lacks, because the point of the test is to take
LibreOffice along the path of a real file:

  the workbook: one sheet with two texts, two numbers and a formula; a
  theme, a style sheet that refers to it, shared strings, properties;
  the presentation: one slide with two lines of text, on a layout, on a
  master, with a theme.

The archives are written here, byte by byte, and their parts are stored,
not compressed: the header then depends on this file alone - not on the
zlib that a Python happens to be built with - and "make check" can ask
whether the header in the repository is the one this script makes:

    python3 tools/mk_selftest_docs.py            writes the header
    python3 tools/mk_selftest_docs.py --check    exit status 1 if it differs
    python3 tools/mk_selftest_docs.py --xlsx F   writes the workbook to F
    python3 tools/mk_selftest_docs.py --pptx F   writes the presentation to F
"""
import os
import struct
import sys
import zlib

HEADER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "common", "selftest_docs.h")

XML = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
NS_MAIN = "http://schemas.openxmlformats.org/spreadsheetml/2006/main"
NS_REL = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
NS_PKG_REL = "http://schemas.openxmlformats.org/package/2006/relationships"
CT = "application/vnd.openxmlformats-officedocument.spreadsheetml."

# three of each, as the schema of a theme asks for
FILL3 = '<a:solidFill><a:schemeClr val="phClr"/></a:solidFill>' * 3
LINE3 = '<a:ln w="6350"><a:solidFill><a:schemeClr val="phClr"/></a:solidFill></a:ln>' * 3
EFFECT3 = "<a:effectStyle><a:effectLst/></a:effectStyle>" * 3

# A theme: colours, two fonts, and the three fills, lines and effects the
# schema wants. Both documents have this one.
THEME = (
    XML + '<a:theme xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" name="Self-test">'
    "<a:themeElements>"
    '<a:clrScheme name="Self-test">'
    '<a:dk1><a:sysClr val="windowText" lastClr="000000"/></a:dk1>'
    '<a:lt1><a:sysClr val="window" lastClr="FFFFFF"/></a:lt1>'
    '<a:dk2><a:srgbClr val="1F3B4D"/></a:dk2>'
    '<a:lt2><a:srgbClr val="EEEEEE"/></a:lt2>'
    '<a:accent1><a:srgbClr val="008C95"/></a:accent1>'
    '<a:accent2><a:srgbClr val="ED7D31"/></a:accent2>'
    '<a:accent3><a:srgbClr val="A5A5A5"/></a:accent3>'
    '<a:accent4><a:srgbClr val="FFC000"/></a:accent4>'
    '<a:accent5><a:srgbClr val="5B9BD5"/></a:accent5>'
    '<a:accent6><a:srgbClr val="70AD47"/></a:accent6>'
    '<a:hlink><a:srgbClr val="0563C1"/></a:hlink>'
    '<a:folHlink><a:srgbClr val="954F72"/></a:folHlink>'
    "</a:clrScheme>"
    '<a:fontScheme name="Self-test">'
    '<a:majorFont><a:latin typeface="Calibri Light"/><a:ea typeface=""/><a:cs typeface=""/></a:majorFont>'
    '<a:minorFont><a:latin typeface="Calibri"/><a:ea typeface=""/><a:cs typeface=""/></a:minorFont>'
    "</a:fontScheme>"
    '<a:fmtScheme name="Self-test">'
    "<a:fillStyleLst>" + FILL3 + "</a:fillStyleLst>"
    "<a:lnStyleLst>" + LINE3 + "</a:lnStyleLst>"
    "<a:effectStyleLst>" + EFFECT3 + "</a:effectStyleLst>"
    "<a:bgFillStyleLst>" + FILL3 + "</a:bgFillStyleLst>"
    "</a:fmtScheme>"
    "</a:themeElements>"
    "</a:theme>")

# The parts of the workbook, in the order they are stored.
# [Content_Types].xml comes first, as in a workbook that Excel has written.
XLSX = [
    ("[Content_Types].xml",
     XML + '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
     '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
     '<Default Extension="xml" ContentType="application/xml"/>'
     '<Override PartName="/xl/workbook.xml" ContentType="' + CT + 'sheet.main+xml"/>'
     '<Override PartName="/xl/worksheets/sheet1.xml" ContentType="' + CT + 'worksheet+xml"/>'
     '<Override PartName="/xl/theme/theme1.xml" ContentType="application/vnd.openxmlformats-officedocument.theme+xml"/>'
     '<Override PartName="/xl/styles.xml" ContentType="' + CT + 'styles+xml"/>'
     '<Override PartName="/xl/sharedStrings.xml" ContentType="' + CT + 'sharedStrings+xml"/>'
     '<Override PartName="/docProps/core.xml" ContentType="application/vnd.openxmlformats-package.core-properties+xml"/>'
     '<Override PartName="/docProps/app.xml" '
     'ContentType="application/vnd.openxmlformats-officedocument.extended-properties+xml"/>'
     "</Types>"),
    ("_rels/.rels",
     XML + '<Relationships xmlns="' + NS_PKG_REL + '">'
     '<Relationship Id="rId1" Type="' + NS_REL + '/officeDocument" Target="xl/workbook.xml"/>'
     '<Relationship Id="rId2" '
     'Type="http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties" '
     'Target="docProps/core.xml"/>'
     '<Relationship Id="rId3" Type="' + NS_REL + '/extended-properties" Target="docProps/app.xml"/>'
     "</Relationships>"),
    ("xl/workbook.xml",
     XML + '<workbook xmlns="' + NS_MAIN + '" xmlns:r="' + NS_REL + '">'
     "<workbookPr/>"
     '<bookViews><workbookView xWindow="0" yWindow="0" windowWidth="16000" windowHeight="9000"/></bookViews>'
     '<sheets><sheet name="Self-test" sheetId="1" r:id="rId1"/></sheets>'
     '<calcPr calcId="0"/>'
     "</workbook>"),
    ("xl/_rels/workbook.xml.rels",
     XML + '<Relationships xmlns="' + NS_PKG_REL + '">'
     '<Relationship Id="rId1" Type="' + NS_REL + '/worksheet" Target="worksheets/sheet1.xml"/>'
     '<Relationship Id="rId2" Type="' + NS_REL + '/theme" Target="theme/theme1.xml"/>'
     '<Relationship Id="rId3" Type="' + NS_REL + '/styles" Target="styles.xml"/>'
     '<Relationship Id="rId4" Type="' + NS_REL + '/sharedStrings" Target="sharedStrings.xml"/>'
     "</Relationships>"),
    ("xl/worksheets/sheet1.xml",
     XML + '<worksheet xmlns="' + NS_MAIN + '" xmlns:r="' + NS_REL + '">'
     '<dimension ref="A1:C3"/>'
     '<sheetViews><sheetView tabSelected="1" workbookViewId="0"/></sheetViews>'
     '<sheetFormatPr defaultRowHeight="15"/>'
     '<cols><col min="1" max="1" width="32" customWidth="1"/></cols>'
     "<sheetData>"
     '<row r="1"><c r="A1" s="1" t="s"><v>0</v></c></row>'
     '<row r="2"><c r="A2" t="s"><v>1</v></c></row>'
     '<row r="3"><c r="A3"><v>40</v></c><c r="B3"><v>2</v></c><c r="C3"><f>A3+B3</f><v>42</v></c></row>'
     "</sheetData>"
     '<pageMargins left="0.7" right="0.7" top="0.75" bottom="0.75" header="0.3" footer="0.3"/>'
     "</worksheet>"),
    ("xl/theme/theme1.xml", THEME),
    ("xl/styles.xml",
     XML + '<styleSheet xmlns="' + NS_MAIN + '">'
     '<fonts count="2">'
     '<font><sz val="11"/><color theme="1"/><name val="Calibri"/><family val="2"/><scheme val="minor"/></font>'
     '<font><b/><sz val="14"/><color theme="4"/><name val="Calibri"/><family val="2"/><scheme val="minor"/></font>'
     "</fonts>"
     '<fills count="2"><fill><patternFill patternType="none"/></fill>'
     '<fill><patternFill patternType="gray125"/></fill></fills>'
     '<borders count="1"><border><left/><right/><top/><bottom/><diagonal/></border></borders>'
     '<cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs>'
     '<cellXfs count="2"><xf numFmtId="0" fontId="0" fillId="0" borderId="0" xfId="0"/>'
     '<xf numFmtId="0" fontId="1" fillId="0" borderId="0" xfId="0" applyFont="1"/></cellXfs>'
     '<cellStyles count="1"><cellStyle name="Normal" xfId="0" builtinId="0"/></cellStyles>'
     '<dxfs count="0"/>'
     '<tableStyles count="0" defaultTableStyle="TableStyleMedium2" defaultPivotStyle="PivotStyleLight16"/>'
     "</styleSheet>"),
    ("xl/sharedStrings.xml",
     XML + '<sst xmlns="' + NS_MAIN + '" count="2" uniqueCount="2">'
     "<si><t>Open Office Online Server</t></si>"
     "<si><t>Self-test workbook</t></si>"
     "</sst>"),
    ("docProps/core.xml",
     XML + '<cp:coreProperties '
     'xmlns:cp="http://schemas.openxmlformats.org/package/2006/metadata/core-properties" '
     'xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:dcterms="http://purl.org/dc/terms/" '
     'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">'
     "<dc:title>Self-test workbook</dc:title>"
     "<dc:creator>Open Office Online Server</dc:creator>"
     '<dcterms:created xsi:type="dcterms:W3CDTF">2026-01-01T00:00:00Z</dcterms:created>'
     "</cp:coreProperties>"),
    ("docProps/app.xml",
     XML + '<Properties xmlns="http://schemas.openxmlformats.org/officeDocument/2006/extended-properties">'
     "<Application>Open Office Online Server</Application>"
     "</Properties>"),
]

# ---- the presentation ------------------------------------------------------
NS_A = "http://schemas.openxmlformats.org/drawingml/2006/main"
NS_P = "http://schemas.openxmlformats.org/presentationml/2006/main"
PCT = "application/vnd.openxmlformats-officedocument.presentationml."
P_NS = ' xmlns:a="' + NS_A + '" xmlns:r="' + NS_REL + '" xmlns:p="' + NS_P + '"'
# what every tree of shapes begins with: the group that holds them
P_TREE = ('<p:nvGrpSpPr><p:cNvPr id="1" name=""/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr>'
          '<p:grpSpPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="0" cy="0"/>'
          '<a:chOff x="0" y="0"/><a:chExt cx="0" cy="0"/></a:xfrm></p:grpSpPr>')
# the three levels of text a master defines; one paragraph level each
P_LEVEL = ('<a:lvl1pPr><a:defRPr sz="%d"><a:solidFill><a:schemeClr val="tx1"/></a:solidFill>'
           '<a:latin typeface="+mn-lt"/></a:defRPr></a:lvl1pPr>')


def p_text(shape_id, name, y, height, size, bold, text):
    """a text box of the slide"""
    return ('<p:sp><p:nvSpPr><p:cNvPr id="%d" name="%s"/><p:cNvSpPr txBox="1"/><p:nvPr/></p:nvSpPr>'
            '<p:spPr><a:xfrm><a:off x="838200" y="%d"/><a:ext cx="10515600" cy="%d"/></a:xfrm>'
            '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom></p:spPr>'
            '<p:txBody><a:bodyPr wrap="square"/><a:lstStyle/>'
            '<a:p><a:r><a:rPr lang="en-US" sz="%d"%s/><a:t>%s</a:t></a:r></a:p></p:txBody></p:sp>'
            % (shape_id, name, y, height, size, ' b="1"' if bold else "", text))


PPTX = [
    ("[Content_Types].xml",
     XML + '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
     '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
     '<Default Extension="xml" ContentType="application/xml"/>'
     '<Override PartName="/ppt/presentation.xml" ContentType="' + PCT + 'presentation.main+xml"/>'
     '<Override PartName="/ppt/slideMasters/slideMaster1.xml" ContentType="' + PCT + 'slideMaster+xml"/>'
     '<Override PartName="/ppt/slideLayouts/slideLayout1.xml" ContentType="' + PCT + 'slideLayout+xml"/>'
     '<Override PartName="/ppt/slides/slide1.xml" ContentType="' + PCT + 'slide+xml"/>'
     '<Override PartName="/ppt/theme/theme1.xml" ContentType="application/vnd.openxmlformats-officedocument.theme+xml"/>'
     '<Override PartName="/docProps/core.xml" ContentType="application/vnd.openxmlformats-package.core-properties+xml"/>'
     '<Override PartName="/docProps/app.xml" '
     'ContentType="application/vnd.openxmlformats-officedocument.extended-properties+xml"/>'
     "</Types>"),
    ("_rels/.rels",
     XML + '<Relationships xmlns="' + NS_PKG_REL + '">'
     '<Relationship Id="rId1" Type="' + NS_REL + '/officeDocument" Target="ppt/presentation.xml"/>'
     '<Relationship Id="rId2" '
     'Type="http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties" '
     'Target="docProps/core.xml"/>'
     '<Relationship Id="rId3" Type="' + NS_REL + '/extended-properties" Target="docProps/app.xml"/>'
     "</Relationships>"),
    ("ppt/presentation.xml",
     XML + "<p:presentation" + P_NS + ">"
     '<p:sldMasterIdLst><p:sldMasterId id="2147483648" r:id="rId1"/></p:sldMasterIdLst>'
     '<p:sldIdLst><p:sldId id="256" r:id="rId2"/></p:sldIdLst>'
     '<p:sldSz cx="12192000" cy="6858000"/>'
     '<p:notesSz cx="6858000" cy="9144000"/>'
     "</p:presentation>"),
    ("ppt/_rels/presentation.xml.rels",
     XML + '<Relationships xmlns="' + NS_PKG_REL + '">'
     '<Relationship Id="rId1" Type="' + NS_REL + '/slideMaster" Target="slideMasters/slideMaster1.xml"/>'
     '<Relationship Id="rId2" Type="' + NS_REL + '/slide" Target="slides/slide1.xml"/>'
     '<Relationship Id="rId3" Type="' + NS_REL + '/theme" Target="theme/theme1.xml"/>'
     "</Relationships>"),
    ("ppt/slideMasters/slideMaster1.xml",
     XML + "<p:sldMaster" + P_NS + ">"
     '<p:cSld><p:bg><p:bgRef idx="1001"><a:schemeClr val="bg1"/></p:bgRef></p:bg>'
     "<p:spTree>" + P_TREE + "</p:spTree></p:cSld>"
     '<p:clrMap bg1="lt1" tx1="dk1" bg2="lt2" tx2="dk2" accent1="accent1" accent2="accent2" accent3="accent3" '
     'accent4="accent4" accent5="accent5" accent6="accent6" hlink="hlink" folHlink="folHlink"/>'
     '<p:sldLayoutIdLst><p:sldLayoutId id="2147483649" r:id="rId1"/></p:sldLayoutIdLst>'
     "<p:txStyles>"
     "<p:titleStyle>" + P_LEVEL % 4400 + "</p:titleStyle>"
     "<p:bodyStyle>" + P_LEVEL % 2800 + "</p:bodyStyle>"
     "<p:otherStyle>" + P_LEVEL % 1800 + "</p:otherStyle>"
     "</p:txStyles>"
     "</p:sldMaster>"),
    ("ppt/slideMasters/_rels/slideMaster1.xml.rels",
     XML + '<Relationships xmlns="' + NS_PKG_REL + '">'
     '<Relationship Id="rId1" Type="' + NS_REL + '/slideLayout" Target="../slideLayouts/slideLayout1.xml"/>'
     '<Relationship Id="rId2" Type="' + NS_REL + '/theme" Target="../theme/theme1.xml"/>'
     "</Relationships>"),
    ("ppt/slideLayouts/slideLayout1.xml",
     XML + "<p:sldLayout" + P_NS + ' type="blank" preserve="1">'
     '<p:cSld name="Blank"><p:spTree>' + P_TREE + "</p:spTree></p:cSld>"
     "<p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr>"
     "</p:sldLayout>"),
    ("ppt/slideLayouts/_rels/slideLayout1.xml.rels",
     XML + '<Relationships xmlns="' + NS_PKG_REL + '">'
     '<Relationship Id="rId1" Type="' + NS_REL + '/slideMaster" Target="../slideMasters/slideMaster1.xml"/>'
     "</Relationships>"),
    ("ppt/slides/slide1.xml",
     XML + "<p:sld" + P_NS + ">"
     "<p:cSld><p:spTree>" + P_TREE
     + p_text(2, "Title", 1122363, 1470025, 4000, True, "Open Office Online Server")
     + p_text(3, "Text", 2743200, 914400, 2400, False, "Self-test presentation")
     + "</p:spTree></p:cSld>"
     "<p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr>"
     "</p:sld>"),
    ("ppt/slides/_rels/slide1.xml.rels",
     XML + '<Relationships xmlns="' + NS_PKG_REL + '">'
     '<Relationship Id="rId1" Type="' + NS_REL + '/slideLayout" Target="../slideLayouts/slideLayout1.xml"/>'
     "</Relationships>"),
    ("ppt/theme/theme1.xml", THEME),
    ("docProps/core.xml",
     XML + '<cp:coreProperties '
     'xmlns:cp="http://schemas.openxmlformats.org/package/2006/metadata/core-properties" '
     'xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:dcterms="http://purl.org/dc/terms/" '
     'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">'
     "<dc:title>Self-test presentation</dc:title>"
     "<dc:creator>Open Office Online Server</dc:creator>"
     '<dcterms:created xsi:type="dcterms:W3CDTF">2026-01-01T00:00:00Z</dcterms:created>'
     "</cp:coreProperties>"),
    ("docProps/app.xml",
     XML + '<Properties xmlns="http://schemas.openxmlformats.org/officeDocument/2006/extended-properties">'
     "<Application>Open Office Online Server</Application>"
     "</Properties>"),
]

# the documents: the name of the array, what the header calls it, its parts
DOCS = [
    ("selftest_xlsx", "the Excel workbook", XLSX),
    ("selftest_pptx", "the PowerPoint presentation", PPTX),
]

# 1980-01-01 00:00:00, the first date the format can hold: no build date in
# the archive, the same bytes every time
DOS_TIME, DOS_DATE = 0, (0 << 9) | (1 << 5) | 1


def archive(parts):
    """a document: a ZIP archive whose entries are stored"""
    out = bytearray()
    central = bytearray()
    for name, text in parts:
        data = text.encode("ascii")
        raw = name.encode("ascii")
        crc = zlib.crc32(data) & 0xFFFFFFFF
        offset = len(out)
        # local file header: signature, version needed (2.0), flags, method
        # (0: stored), time, date, CRC-32, sizes, lengths of name and extra
        out += struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, 0, 0, DOS_TIME, DOS_DATE, crc, len(data), len(data),
                           len(raw), 0)
        out += raw + data
        # its entry in the central directory: the same again, and where the
        # local header is
        central += struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 20, 20, 0, 0, DOS_TIME, DOS_DATE, crc, len(data),
                               len(data), len(raw), 0, 0, 0, 0, 0, offset)
        central += raw
    start = len(out)
    out += central
    # end of central directory
    out += struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, len(parts), len(parts), len(central), start, 0)
    return bytes(out)


def header():
    """the header file with the archives in it"""
    lines = [
        "/*",
        " * Copyright (C) Bruli, 2026",
        " * SPDX-License-Identifier: LGPL-2.1-or-later",
        " *",
        " * selftest_docs.h - the two documents of the self-test (app_selftest in",
        " * app.c) that are not plain text: an Excel workbook - one sheet with two",
        " * texts, two numbers and a formula, and the parts a workbook from Excel",
        " * has: theme, styles, shared strings, properties - and a PowerPoint",
        " * presentation - one slide with two lines of text, on a layout, on a",
        " * master, with a theme. Made by tools/mk_selftest_docs.py, which has the",
        " * XML and says why it is what it is; do not edit by hand - \"make check\"",
        " * compares. Each is a ZIP archive whose entries are stored, and each",
        " * must stay below 65535 bytes: it is written through one class S",
        " * descriptor.",
        " */",
        "#ifndef WOPI_SELFTEST_DOCS_H",
        "#define WOPI_SELFTEST_DOCS_H",
    ]
    for array, what, parts in DOCS:
        data = archive(parts)
        lines += ["", "/* %s, %d bytes:" % (what, len(data)), " *"]
        for name, text in parts:
            lines.append(" *   %5d bytes  %s" % (len(text.encode("ascii")), name))
        lines += [" */", "static const unsigned char %s[] = {" % array]
        for i in range(0, len(data), 16):
            lines.append("    " + ",".join("0x%02x" % b for b in data[i:i + 16]) + ",")
        lines.append("};")
    lines += ["", "#endif", ""]
    return "\n".join(lines)


def main(argv):
    for array, what, parts in DOCS:
        if len(archive(parts)) >= 65535:
            print("mk_selftest_docs: %s has %d bytes, a descriptor holds 65535" % (what, len(archive(parts))))
            return 2
    if len(argv) == 3 and argv[1] in ("--xlsx", "--pptx"):
        with open(argv[2], "wb") as f:
            f.write(archive(XLSX if argv[1] == "--xlsx" else PPTX))
        return 0
    text = header()
    if len(argv) == 2 and argv[1] == "--check":
        try:
            with open(HEADER, encoding="ascii", newline="") as f:
                have = f.read().replace("\r\n", "\n")
        except OSError:
            have = None
        if have != text:
            print("mk_selftest_docs: src/common/selftest_docs.h is not what tools/mk_selftest_docs.py makes - "
                  "run the script, or undo the change to the header")
            return 1
        print("selftest_docs.h: is what tools/mk_selftest_docs.py makes (%s)"
              % ", ".join("%s: %d bytes in %d parts" % (what, len(archive(parts)), len(parts))
                          for array, what, parts in DOCS))
        return 0
    if len(argv) != 1:
        print(__doc__)
        return 2
    with open(HEADER, "w", encoding="ascii", newline="\n") as f:
        f.write(text)
    print("mk_selftest_docs: wrote %s" % os.path.normpath(HEADER))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
