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

# End-to-end test of the portable WOPI core (Linux test build):
# build/testsrv + build/lokworker + the real LibreOffice, against a mock
# WOPI host that verifies the proof signature of every request.
#
#   python3 -I e2e.py          (run from the test directory, after make)

import base64, hashlib, http.server, io, json, os, re, shutil, socket, string, subprocess
import struct, sys, tempfile, threading, time, urllib.parse, urllib.request, urllib.error, zipfile
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa

HERE = os.path.dirname(os.path.abspath(__file__))
# one_pack (beside this file) writes OneNote's server packaging and plays the
# cobalt host for the mock: its answers and its Put Changes
sys.path.insert(0, HERE)
import one_pack  # noqa: E402
# the programs under test: the Makefile's build directory, or another one
# of the same tree - "make check-tsan" builds everything a second time with
# ThreadSanitizer and points this at it
BUILD = os.environ.get("WOPI_TEST_BUILD") or os.path.join(HERE, "build")
MOCK_PORT, SRV_PORT, OFF_PORT, EDIT_PORT, EDIT2_PORT, REAL_PORT = 18090, 18085, 18086, 18087, 18088, 18089
DEAF_PORT = 18084        # the real worker, as on Windows: no area is said to have changed
SWITCH_PORT = 18091     # short-lived servers of switch_checks()
SOAK_PORT = 18092       # the server of soak_checks()
READ_PORT = 18093       # the reading view, with LibreOffice (reading_checks)
BLANK_PORT = 18094      # short-lived servers of blank_checks()
WARM_PORT = 18083       # short-lived servers of warm_checks()
# WOPI_E2E_ONLY=soak runs the long editing session alone, WOPI_E2E_ONLY=fonts
# the two sections about fonts, WOPI_E2E_ONLY=browser the pages in Chromium,
# WOPI_E2E_ONLY=edit what there is about editing, WOPI_E2E_ONLY=onenote
# OneNote in discovery, WOPI_E2E_ONLY=deck the editing of presentations,
# WOPI_E2E_ONLY=diag what a WOPI call carries and what the log says,
# WOPI_E2E_ONLY=random where the server's random bytes come from
# (for work on them)
ONLY = os.environ.get("WOPI_E2E_ONLY", "")
# WOPI_E2E_SHOTS=<directory>: the browser section saves pictures of the
# pages it opens there - to look at them after a change to the style sheet
SHOTS = os.environ.get("WOPI_E2E_SHOTS", "")
TOKEN = "tok-" + base64.urlsafe_b64encode(os.urandom(18)).decode()
# the token a host gives each section of a notebook in EnumerateChildren -
# another than the notebook's, as SharePoint's are
CHILD_TOKEN = "child-" + base64.urlsafe_b64encode(os.urandom(12)).decode()
# tokens of other users of the mock host (who is editing, coauth_checks):
# token -> (UserId, UserFriendlyName); a file's own token stays "u", "Test User"
USER_TOKENS = {}

checks = fails = 0
def check(cond, msg):
    global checks, fails
    checks += 1
    print(("  ok   " if cond else "  FAIL ") + msg)
    if not cond:
        fails += 1
    return bool(cond)

# ---------------------------------------------------------------- servers
# Every test server is started and stopped here, so that none escapes the
# examination at the end (server_verdicts): how it exited, what the
# sanitizers and the runtime's heap check wrote into its log, and what it
# had not given back when it stopped.
#
# What a sanitizer or the runtime writes when it has found something:
#   AddressSanitizer / LeakSanitizer    "ERROR: ...Sanitizer: ..."
#   ThreadSanitizer                     "WARNING: ThreadSanitizer: ..."
#   UndefinedBehaviorSanitizer          "file:line:col: runtime error: ..."
#   vmsrt, a damaged block of a zone    "%VRT-F-BADTAGVAL, ..."
#   the server's fault report (dsc.c)   "%DSC-F-ACCVIO, ...", "%DSC-F-BADDSC, ..."
#   a program error vmsrt found         "%STR-F-ILLSTRCLA, ...", "%LIB-F-...", ...
# - the last three in OpenVMS's form of a fatal condition, which the code
# writes for nothing else (fatal.c, fl_condition; dsc.c, vrt_fatal and
# the fault report). The second and those matter most here: the product's
# memory comes from zones, which AddressSanitizer does not watch (tdsc.h,
# tzones_in_use), and a server that ended with a fault report would
# otherwise show only as an exit status (SIGILL, dsc.c stop_process).
FOUND_RE = re.compile(r"(?:ERROR|WARNING|FATAL): \w*Sanitizer|Sanitizer:DEADLYSIGNAL|runtime error:|"
                      r"%[A-Z]+-F-[A-Z]+,")
ZONES_CLEAN = "zones at exit: nothing in use"
STOP_LIMIT_S = 60       # a stop waits for the requests in progress; none of
                        # the suite's lasts that long
SERVERS = []            # [name, process, log path, exit status, killed on purpose]

def server_start(name, env, logfile, logpath):
    p = subprocess.Popen([os.path.join(BUILD, "testsrv")], env=env, stderr=logfile)
    SERVERS.append([name, p, logpath, None, False])
    return p

def server_kill(p):
    """SIGKILL: a server that fails, for the tests of what the next one
    finds. It cannot stop in order, so the verdicts do not ask it to - its
    log is still read for reports."""
    for srv in SERVERS:
        if srv[1] is p:
            p.kill()
            p.wait()
            srv[3], srv[4] = 0, True
            return
    raise AssertionError("server_kill: not started by server_start")

def server_stop(p):
    """SIGTERM, as a stop control is to the service: the server answers the
    requests in progress, stops the application, reports what the zones
    still hold and exits. One that does not is killed, and counts."""
    for srv in SERVERS:
        if srv[1] is p:
            p.terminate()
            try:
                srv[3] = p.wait(timeout=STOP_LIMIT_S)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
                srv[3] = "still running %d s after SIGTERM" % STOP_LIMIT_S
            return
    raise AssertionError("server_stop: not started by server_start")

def server_verdicts():
    """Five checks over all servers of the run. Call when every server
    has been stopped and before the logs are deleted."""
    bad_exit = ["%s (%s)" % (s[0], s[3]) for s in SERVERS if s[3] != 0]
    check(not bad_exit, "all %d servers stop on SIGTERM and exit with 0%s"
          % (len(SERVERS), bad_exit and ": NOT " + ", ".join(bad_exit) or ""))
    # No answer is kept by a browser, whatever was asked and whatever came
    # back - a page, a font, an error -, except the two the server knows
    # better about: a static file under the address of its build, and the
    # discovery document, which is asked about every time.
    # (an error at one of those two addresses is not kept either)
    also = {"static": ("no-cache", "public, max-age=31536000, immutable"), "discovery": ("no-cache",)}
    wrong = sorted("%s: %s" % (how, where) for (kind, how), where in KEPT.items()
                   if how != "no-store" and how not in also.get(kind, ()))
    check(not wrong and any(kind == "other" for kind, how in KEPT),
          "every answer of the run says whether a browser may keep it, and none may but a static file of the "
          "build and the discovery document, which is asked about every time (%d kinds of answer%s)"
          % (len(KEPT), wrong and "; NOT: " + "; ".join(wrong[:6]) or ""))
    found, unclean, refused = [], [], []
    for path in sorted(set(s[2] for s in SERVERS)):
        with open(path, errors="replace") as f:
            text = f.read()
        # the one command not carried out is the mock's (edit_checks:
        # Strikeout in Edit.docx); one of the real LibreOffice would be the
        # view switch before each command (lokworker.c, LO_UNO) failing
        refused += [l[:200] for l in text.splitlines()
                    if "did not carry out an editor's command" in l and ": Edit.docx (" not in l]
        hits = [l for l in text.splitlines() if FOUND_RE.search(l)]
        if hits:
            found.append("%s: %s" % (os.path.basename(path), hits[0][:160]))
        # servers that share a log each write their own line
        want = sum(1 for s in SERVERS if s[2] == path and not s[4])
        if text.count(ZONES_CLEAN) != want:
            left = [l for l in text.splitlines() if l.startswith("zones at exit:") and l != ZONES_CLEAN]
            unclean.append("%s: %d of %d clean%s" % (os.path.basename(path), text.count(ZONES_CLEAN), want,
                                                     left and " - " + left[0] or ""))
    check(not found, "no report of a sanitizer or of the runtime's heap check in any server log%s"
          % (found and ": " + "; ".join(found) or ""))
    check(not unclean, "every server had given back all memory of its zones when it stopped%s"
          % (unclean and ": " + "; ".join(unclean) or ""))
    check(not refused, "LibreOffice carried out every command the editors gave it - no server log says otherwise%s"
          % (refused and ": " + "; ".join(refused[:2]) or ""))

# ---------------------------------------------------------------- fixtures
def docx(body_xml, rels_extra="", ct_extra="", parts=None):
    b = io.BytesIO()
    with zipfile.ZipFile(b, "w", zipfile.ZIP_DEFLATED) as z:
        for name, content in (parts or {}).items():
            z.writestr(name, content)
        z.writestr("[Content_Types].xml",
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
            '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
            '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
            '<Default Extension="xml" ContentType="application/xml"/>' + ct_extra +
            '<Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>'
            '</Types>')
        z.writestr("_rels/.rels",
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
            '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
            '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/>'
            '</Relationships>')
        z.writestr("word/_rels/document.xml.rels",
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
            '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">' + rels_extra +
            '</Relationships>')
        z.writestr("word/document.xml",
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
            '<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" '
            'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships" '
            'xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing" '
            'xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" '
            'xmlns:pic="http://schemas.openxmlformats.org/drawingml/2006/picture">'
            '<w:body>' + body_xml + '</w:body></w:document>')
    return b.getvalue()

def para(t):
    return '<w:p><w:r><w:t xml:space="preserve">%s</w:t></w:r></w:p>' % t

def font_para(font, t):
    return ('<w:p><w:r><w:rPr><w:rFonts w:ascii="%s" w:hAnsi="%s" w:cs="%s"/></w:rPr>'
            '<w:t xml:space="preserve">%s</w:t></w:r></w:p>' % (font, font, font, t))

def docx_embedding(body_xml, name, font):
    """a Word document that carries a font file and calls it name - as Word
    writes one with "Embed fonts in the file": the font table names the
    font and points at the file, whose first 32 bytes are XORed with the
    GUID beside it (ECMA-376 part 4, 2.8.1: "obfuscated")"""
    guid = "1B2C3D4E-5F60-4718-8293-A4B5C6D7E8F9"
    key = bytes.fromhex(guid.replace("-", ""))[::-1]
    data = bytearray(font)
    for i in range(32):
        data[i] ^= key[i % 16]
    return docx(body_xml,
        rels_extra='<Relationship Id="rId20" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/'
                   'fontTable" Target="fontTable.xml"/>',
        ct_extra='<Default Extension="odttf" ContentType="application/vnd.openxmlformats-officedocument.obfuscatedFont"/>'
                 '<Override PartName="/word/fontTable.xml" ContentType="application/vnd.openxmlformats-officedocument.'
                 'wordprocessingml.fontTable+xml"/>',
        parts={"word/fontTable.xml":
                   '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
                   '<w:fonts xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" '
                   'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">'
                   '<w:font w:name="%s"><w:charset w:val="00"/><w:family w:val="swiss"/><w:pitch w:val="variable"/>'
                   '<w:embedRegular r:id="rId1" w:fontKey="{%s}"/></w:font></w:fonts>' % (name, guid),
               "word/_rels/fontTable.xml.rels":
                   '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
                   '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
                   '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/'
                   'font" Target="fonts/font1.odttf"/></Relationships>',
               "word/fonts/font1.odttf": bytes(data)})

HELLO = docx(para("Hello WOPI end-to-end") + para("Zweite Zeile mit Umlauten: äöü"))

def cfb(name, data):
    """A compound file - the container a macro project is kept in - with
    one stream of at least 4096 bytes: the header, one sector of the
    allocation table, one of the directory, and the stream's sectors. All a
    reader needs, and no mini stream."""
    FREE, END, FATSECT, NOSTREAM = 0xFFFFFFFF, 0xFFFFFFFE, 0xFFFFFFFD, 0xFFFFFFFF
    assert len(data) >= 4096
    n = (len(data) + 511) // 512
    fat = [FATSECT, END] + [i + 3 for i in range(n - 1)] + [END]
    assert len(fat) <= 128
    fat += [FREE] * (128 - len(fat))
    hdr = bytearray(512)
    hdr[0:8] = bytes.fromhex("D0CF11E0A1B11AE1")
    struct.pack_into("<HHHHH", hdr, 24, 0x3E, 3, 0xFFFE, 9, 6)
    struct.pack_into("<IIIIIIII", hdr, 44, 1, 1, 0, 4096, END, 0, END, 0)
    hdr[76:512] = struct.pack("<I", 0) + b"\xff" * 432

    def entry(nm, typ, child, start, size):
        e = bytearray(128)
        u = nm.encode("utf-16-le")
        e[0:len(u)] = u
        struct.pack_into("<HBBIII", e, 64, len(u) + 2 if nm else 0, typ, 1, NOSTREAM, NOSTREAM, child)
        struct.pack_into("<IQ", e, 116, start, size)
        return bytes(e)
    directory = (entry("Root Entry", 5, 1, END, 0) + entry(name, 2, NOSTREAM, 2, len(data)) +
                 entry("", 0, NOSTREAM, 0, 0) * 2)
    return bytes(hdr) + struct.pack("<128I", *fat) + directory + data + b"\0" * (n * 512 - len(data))

def cfb_streams(data):
    """The streams of a compound file, by name - also those LibreOffice
    writes, which may keep small ones in the mini stream."""
    ssz = 1 << struct.unpack_from("<H", data, 30)[0]
    mssz = 1 << struct.unpack_from("<H", data, 32)[0]
    nfat, dir1, _, cutoff, mfat1, nmfat, _, _ = struct.unpack_from("<IIIIIIII", data, 44)
    difat = struct.unpack_from("<109I", data, 76)
    sec = lambda k: data[512 + k * ssz:512 + (k + 1) * ssz]
    fat = []
    for k in difat[:nfat]:
        fat += struct.unpack("<%dI" % (ssz // 4), sec(k))

    def chain(k):
        out = b""
        while k < 0xFFFFFFFA:
            out += sec(k)
            k = fat[k]
        return out
    d = chain(dir1)
    ents = [d[i:i + 128] for i in range(0, len(d), 128)]
    mini = chain(struct.unpack_from("<I", ents[0], 116)[0])
    mf = chain(mfat1) if nmfat else b""
    mfat = list(struct.unpack("<%dI" % (len(mf) // 4), mf))
    res = {}
    for e in ents:
        nl = struct.unpack_from("<H", e, 64)[0]
        start, size = struct.unpack_from("<II", e, 116)
        if e[66] != 2:
            continue
        if size >= cutoff:
            res[e[:max(nl - 2, 0)].decode("utf-16-le")] = chain(start)[:size]
        else:
            out, k = b"", start
            while k < 0xFFFFFFFA:
                out += mini[k * mssz:(k + 1) * mssz]
                k = mfat[k]
            res[e[:max(nl - 2, 0)].decode("utf-16-le")] = out[:size]
    return res

def docm(body_xml, vba):
    """A macro-enabled Word document: a docx whose main part says so, with a
    macro project (vba, a compound file) related to it"""
    d = docx(body_xml,
             rels_extra='<Relationship Id="rIdVba" Type="http://schemas.microsoft.com/office/2006/relationships/vbaProject" '
                        'Target="vbaProject.bin"/>',
             ct_extra='<Default Extension="bin" ContentType="application/vnd.ms-office.vbaProject"/>',
             parts={"word/vbaProject.bin": vba})
    src, out = zipfile.ZipFile(io.BytesIO(d)), io.BytesIO()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for n in src.namelist():
            c = src.read(n)
            if n == "[Content_Types].xml":
                c = c.replace(b"wordprocessingml.document.main+xml", b"ms-word.document.macroEnabled.main+xml")
            z.writestr(n, c)
    return out.getvalue()

VBA_PROJECT = cfb("Module1", bytes((i * 7 + 3) & 0xFF for i in range(5000)))
MACRO_HELLO = docm(para("Hello macros"), VBA_PROJECT)

def xlsx_book(sheets):
    """A workbook as Excel writes the least of one: sheets is a list of
    (name, rows) - or (name, rows, "hidden") -, a row a list of values:
    numbers, text, or "=formula"."""
    def col(i):
        s = ""
        i += 1
        while i:
            i, r = divmod(i - 1, 26)
            s = chr(65 + r) + s
        return s
    b = io.BytesIO()
    with zipfile.ZipFile(b, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("[Content_Types].xml",
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
            '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
            '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
            '<Default Extension="xml" ContentType="application/xml"/>'
            '<Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/>'
            + "".join('<Override PartName="/xl/worksheets/sheet%d.xml" ContentType="application/vnd.openxmlformats-'
                      'officedocument.spreadsheetml.worksheet+xml"/>' % (i + 1) for i in range(len(sheets))) + '</Types>')
        z.writestr("_rels/.rels",
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
            '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
            '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" '
            'Target="xl/workbook.xml"/></Relationships>')
        z.writestr("xl/workbook.xml",
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
            '<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" '
            'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><sheets>'
            + "".join('<sheet name="%s" sheetId="%d" r:id="rId%d"%s/>' % (s[0], i + 1, i + 1, ' state="%s"' % s[2] if len(s) > 2 else "")
                      for i, s in enumerate(sheets))
            + '</sheets></workbook>')
        z.writestr("xl/_rels/workbook.xml.rels",
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
            '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
            + "".join('<Relationship Id="rId%d" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/'
                      'worksheet" Target="worksheets/sheet%d.xml"/>' % (i + 1, i + 1) for i in range(len(sheets)))
            + '</Relationships>')
        for i, s in enumerate(sheets):
            rows = s[1]
            out = []
            for r, row in enumerate(rows):
                cells = []
                for c, v in enumerate(row):
                    ref = "%s%d" % (col(c), r + 1)
                    if isinstance(v, (int, float)):
                        cells.append('<c r="%s"><v>%s</v></c>' % (ref, v))
                    elif v.startswith("="):
                        cells.append('<c r="%s"><f>%s</f></c>' % (ref, v[1:]))
                    else:
                        cells.append('<c r="%s" t="inlineStr"><is><t>%s</t></is></c>' % (ref, v))
                out.append('<row r="%d">%s</row>' % (r + 1, "".join(cells)))
            z.writestr("xl/worksheets/sheet%d.xml" % (i + 1),
                '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
                '<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><sheetData>'
                + "".join(out) + '</sheetData></worksheet>')
    return b.getvalue()

def xlsx_sheets(data):
    """The sheets of a saved workbook, in their order: [(name, state,
    cells)], state "visible" or what the workbook says, cells as
    xlsx_cells has them."""
    z = zipfile.ZipFile(io.BytesIO(data))
    wb, rels = z.read("xl/workbook.xml"), z.read("xl/_rels/workbook.xml.rels")
    target = {}
    for r in re.findall(rb"<Relationship [^>]*>", rels):
        i, t = re.search(rb'\bId="([^"]+)"', r), re.search(rb'\bTarget="([^"]+)"', r)
        if i and t:
            target[i.group(1)] = t.group(1)
    out = []
    for attrs in re.findall(rb"<sheet ([^>]*)/>", wb):
        name = re.search(rb'name="([^"]*)"', attrs).group(1).decode("utf-8")
        state = re.search(rb'state="([^"]*)"', attrs)
        rid = re.search(rb'r:id="([^"]*)"', attrs).group(1)
        path = "xl/" + target.get(rid, b"").decode().lstrip("/").replace("xl/", "", 1)
        out.append((name, state.group(1).decode() if state else "visible", xlsx_cells(data, path)))
    return out

def xlsx_cells(data, path="xl/worksheets/sheet1.xml"):
    """The cells of a sheet of a saved workbook - the first, unless path
    names another: {"B2": ("10", None), "D2": ("20", "B2*2"), ...} - the
    value as written, shared strings resolved, and the formula if there is
    one."""
    z = zipfile.ZipFile(io.BytesIO(data))
    shared = []
    if "xl/sharedStrings.xml" in z.namelist():
        for si in re.findall(rb"<si>(.*?)</si>", z.read("xl/sharedStrings.xml"), re.S):
            shared.append(b"".join(re.findall(rb"<t[^>]*>(.*?)</t>", si, re.S)).decode("utf-8"))
    cells = {}
    for attrs, inner in re.findall(rb"<c ([^>]*?)(?:/>|>(.*?)</c>)", z.read(path), re.S):
        ref = re.search(rb'r="([A-Z]+[0-9]+)"', attrs).group(1).decode()
        v = re.search(rb"<v>(.*?)</v>", inner or b"", re.S)
        f = re.search(rb"<f[^>]*>(.*?)</f>", inner or b"", re.S)
        val = v.group(1).decode("utf-8") if v else None
        if val is not None and b't="s"' in attrs:
            val = shared[int(val)]
        t = re.search(rb"<t[^>]*>(.*?)</t>", inner or b"", re.S)
        if val is None and t:
            val = t.group(1).decode("utf-8")
        cells[ref] = (val, f.group(1).decode("utf-8") if f else None)
    return cells

BUDGET = xlsx_book([("Budget", [["Item", "Amount"], ["Alpha", 10], ["Beta", 32], ["Total", "=SUM(B2:B3)"]])])
RTF_HELLO = b"{\\rtf1\\ansi Hello from RTF}"
# three pages, a break between each two: for the reading view's "Page n of 3"
PAGE_BREAK = '<w:p><w:r><w:br w:type="page"/></w:r></w:p>'
THREE_PAGES = docx(PAGE_BREAK.join(para("Page %d text" % (i + 1)) for i in range(3)))
def pptx_deck(slides):
    """A presentation (0.30.640): a slide for each (text, colour) - the
    text on a background of that colour, so that a test sees which slide
    was painted - or (text, colour, "hidden"): a slide hidden from the
    slide show (0.53.0). Built from the parts of the self-test's
    presentation (tools/mk_selftest_docs.py: master, layout, theme), which
    has one."""
    import importlib.util
    spec = importlib.util.spec_from_file_location("mk_selftest_docs",
                                                  os.path.join(HERE, "..", "tools", "mk_selftest_docs.py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    own = dict(m.PPTX)
    n = len(slides)
    rel = lambda i, kind, target: '<Relationship Id="rId%d" Type="%s/%s" Target="%s"/>' % (i, m.NS_REL, kind, target)
    parts = [("[Content_Types].xml", own["[Content_Types].xml"].replace(
                 '<Override PartName="/ppt/slides/slide1.xml" ContentType="' + m.PCT + 'slide+xml"/>',
                 "".join('<Override PartName="/ppt/slides/slide%d.xml" ContentType="%sslide+xml"/>' % (i + 1, m.PCT)
                         for i in range(n)))),
             ("_rels/.rels", own["_rels/.rels"]),
             ("ppt/presentation.xml",
              m.XML + "<p:presentation" + m.P_NS + ">"
              '<p:sldMasterIdLst><p:sldMasterId id="2147483648" r:id="rId1"/></p:sldMasterIdLst>'
              "<p:sldIdLst>" + "".join('<p:sldId id="%d" r:id="rId%d"/>' % (256 + i, 2 + i) for i in range(n)) +
              "</p:sldIdLst>"
              '<p:sldSz cx="12192000" cy="6858000"/><p:notesSz cx="6858000" cy="9144000"/>'
              "</p:presentation>"),
             ("ppt/_rels/presentation.xml.rels",
              m.XML + '<Relationships xmlns="' + m.NS_PKG_REL + '">' + rel(1, "slideMaster", "slideMasters/slideMaster1.xml") +
              "".join(rel(2 + i, "slide", "slides/slide%d.xml" % (i + 1)) for i in range(n)) +
              rel(2 + n, "theme", "theme/theme1.xml") + "</Relationships>")]
    for name in ("ppt/slideMasters/slideMaster1.xml", "ppt/slideMasters/_rels/slideMaster1.xml.rels",
                 "ppt/slideLayouts/slideLayout1.xml", "ppt/slideLayouts/_rels/slideLayout1.xml.rels",
                 "ppt/theme/theme1.xml", "docProps/core.xml", "docProps/app.xml"):
        parts.append((name, own[name]))
    for i, slide in enumerate(slides):
        text, colour = slide[0], slide[1]
        parts.append(("ppt/slides/slide%d.xml" % (i + 1),
                      m.XML + "<p:sld" + m.P_NS + (' show="0"' if slide[2:] == ("hidden",) else "") + ">"
                      '<p:cSld><p:bg><p:bgPr><a:solidFill><a:srgbClr val="%s"/></a:solidFill><a:effectLst/></p:bgPr>'
                      "</p:bg><p:spTree>" % colour + m.P_TREE +
                      m.p_text(2, "Title", 1122363, 1470025, 4000, True, text) +
                      "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sld>"))
        parts.append(("ppt/slides/_rels/slide%d.xml.rels" % (i + 1),
                      m.XML + '<Relationships xmlns="' + m.NS_PKG_REL + '">' +
                      rel(1, "slideLayout", "../slideLayouts/slideLayout1.xml") + "</Relationships>"))
    return m.archive(parts)

# three slides, each on a colour of its own (red, green, blue in turn: what
# a pixel in the middle of a painted slide is)
DECK_COLOURS = ((0xC0, 0x30, 0x30), (0x30, 0xA0, 0x40), (0x30, 0x50, 0xC0))
DECK = pptx_deck([("Slide %d of the deck" % (i + 1), "%02X%02X%02X" % c) for i, c in enumerate(DECK_COLOURS)])
# a linked (not embedded) picture: LibreOffice must not fetch it
EXTIMG = docx(para("external image below") +
    '<w:p><w:r><w:drawing><wp:inline><wp:extent cx="952500" cy="952500"/><wp:docPr id="1" name="p"/>'
    '<a:graphic><a:graphicData uri="http://schemas.openxmlformats.org/drawingml/2006/picture">'
    '<pic:pic><pic:nvPicPr><pic:cNvPr id="1" name="p"/><pic:cNvPicPr/></pic:nvPicPr>'
    '<pic:blipFill><a:blip r:link="rId9"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>'
    '<pic:spPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="952500" cy="952500"/></a:xfrm>'
    '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom></pic:spPr></pic:pic></a:graphicData></a:graphic>'
    '</wp:inline></w:drawing></w:r></w:p>',
    rels_extra='<Relationship Id="rId9" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/image" '
               'Target="http://127.0.0.1:%d/probe/ooxml-image.png" TargetMode="External"/>' % MOCK_PORT)
HTML_AS_DOCX = ('<html><body><p>hi</p><img src="http://127.0.0.1:%d/probe/html-image.png"></body></html>' % MOCK_PORT).encode()
ZIP_GARBAGE = (lambda: (lambda b: (zipfile.ZipFile(b, "w").writestr("x", os.urandom(3000)), b.getvalue())[1])(io.BytesIO()))()

# ---------------------------------------------------------------- mock host
keys = {}
probe_hits, proof_fail, getfile_calls = [], [], {}
# every WOPI request the mock host received: (method, file id, headers)
wopi_seen = []
# the cobalt requests the mock was sent: (file id, body, X-WOPI-Size), and
# what became of each Put Changes it applied: (file id, one_pack.cobalt_apply's
# word)
cobalt_seen = []
cobalt_applied = []
# ExecuteCellStorageRelativeRequest to a folder: (folder id, the target's
# name as decoded from UTF-7, the binary request, the XML's fields, how the
# host took it)
folder_cobalt = []
# the request the server sends to read a whole section through cobalt
# (wopi.c, k_cobalt_query): the example request of [MS-FSSHTTP] 4.3.1 with
# this server's User Agent GUID and version and without the data constraint
COBALT_QUERY = bytes.fromhex(
    "0c000b009ccf29f33994069b" "06020000" "ee020000" "aa022000" "b4e7c7f6265b1b4e9c643a0d8f2e91a5"
    "7a020800" "01000000" "7701" "16020600" "030500" "8a020200" "00" "da020600" "030000" "8400" "41" "0b01"
    "ac0200" "55" "0301")
# every path the mock host was asked for at all
mock_paths = []
# names of /pub/ files and ids of WOPI files whose content takes a while
SLOW = {}
# edit (write protocol): the host's lock per file id, and the last PutFile body
LOCKS, puts = {}, {}
FILES = {}
# folders (OneNote notebooks): id -> {"name": ..., "children": [(name, file id or full Url)],
# and "paths": {"Group/Subgroup": folder id} - the folders below it that
# EnumerateChildren lists when asked for by X-WOPI-RelativeTarget}
FOLDERS = {}
# the X-WOPI-RelativeTarget of each EnumerateChildren, decoded (None without one)
relative_targets = []
# (file id, token) of every GetFile/CheckFileInfo: which token a section was asked with
file_tokens = []
# Online Viewers: documents on a plain web server, fetched anonymously
PUB = {}
pub_requests = []

def verify(pub, sig_b64, data):
    try:
        pub.verify(base64.b64decode(sig_b64), data, padding.PKCS1v15(), hashes.SHA256())
        return True
    except Exception:
        return False

class Mock(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a):
        pass
    def send(self, code, body=b"", ctype="application/octet-stream"):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)
    def own_address(self):
        # the address this request came to, as a cobalt request's Url must
        # name it (wopi_cobalt_body): scheme, host and path, no query - a
        # host that resolves Url refuses a name that is not its own
        return "http://%s%s" % (self.headers.get("Host", ""), urllib.parse.urlsplit(self.path).path)
    def do_GET(self):
        u = urllib.parse.urlsplit(self.path)
        mock_paths.append(u.path)
        if u.path.startswith("/probe/"):
            probe_hits.append(u.path)
            return self.send(404)
        if u.path == "/host.html":
            return self.send(200, HOST_PAGE.encode(), "text/html")
        if u.path == "/embed.html":
            return self.send(200, EMBED_PAGE.encode(), "text/html")
        if u.path == "/edithost.html":
            return self.send(200, EDIT_HOST_PAGE.encode(), "text/html")
        if u.path.startswith("/pub/"):
            pub_requests.append((self.path, dict(self.headers)))
            name = urllib.parse.unquote(u.path[5:])
            if name == "moved.docx":
                self.send_response(302)
                self.send_header("Location", "http://127.0.0.1:%d/pub/Report.docx" % MOCK_PORT)
                self.send_header("Content-Length", "0")
                self.send_header("Connection", "close")
                self.end_headers()
                return
            if name == "private.docx":
                return self.send(401)
            if name in PUB:
                time.sleep(SLOW.get(name, 0))
                return self.send(200, PUB[name])
            return self.send(404)
        m = re.fullmatch(r"/wopi/folders/([^/]+)(/children)?", u.path)
        if m:
            # CheckFolderInfo and EnumerateChildren (MS-WOPI 3.3.5.2, 3.3.5.4)
            ok, tok = self.proof_ok()
            if not ok:
                proof_fail.append(self.path)
                return self.send(500)
            # the notebook's own token, or - a section group the listing
            # names as a folder - the one EnumerateChildren gave for it
            if tok != TOKEN and tok != CHILD_TOKEN:
                return self.send(401)
            fo = FOLDERS.get(m.group(1))
            if not fo:
                return self.send(404)
            wopi_seen.append(("FOLDER", m.group(1), dict(self.headers)))
            rel = self.headers.get("X-WOPI-RelativeTarget")
            if m.group(2) and rel is not None:
                # MS-WOPI: a folder below this one, by its path, in UTF-7
                try:
                    path = rel.encode("ascii").decode("utf-7")
                except (UnicodeError, ValueError):
                    path = None
                relative_targets.append(path)
                if fo.get("ignore_relative"):
                    pass                         # a host that does not know the header
                elif path is None or path not in fo.get("paths", {}):
                    return self.send(404)
                else:
                    fo = FOLDERS[fo["paths"][path]]
            if m.group(2):
                kids = [{"Name": n, "Version": "1",
                         "Url": t if t.startswith("http") else
                         wopisrc(t) + "?access_token=" + urllib.parse.quote(CHILD_TOKEN, safe="")}
                        for n, t in fo["children"]]
                return self.send(200, json.dumps({"Children": kids}).encode(), "application/json")
            return self.send(200, json.dumps({"FolderName": fo["name"], "OwnerId": "o", "UserId": "u"}).encode(),
                             "application/json")
        m = re.fullmatch(r"/wopi/files/([^/]+)(/contents)?", u.path)
        if not m:
            return self.send(404)
        # the proof: token, upper-cased full URL, timestamp
        url = "http://127.0.0.1:%d%s" % (MOCK_PORT, self.path)
        tok = urllib.parse.parse_qs(u.query).get("access_token", [""])[0]
        ts = int(self.headers.get("X-WOPI-TimeStamp", "0"))
        data = (len(tok.encode()).to_bytes(4, "big") + tok.encode() +
                len(url.upper()).to_bytes(4, "big") + url.upper().encode() +
                (8).to_bytes(4, "big") + ts.to_bytes(8, "big"))
        now_ticks = 621355968000000000 + int(time.time() * 10**7)
        ok = (verify(keys["A"], self.headers.get("X-WOPI-Proof", ""), data) and
              verify(keys["B"], self.headers.get("X-WOPI-ProofOld", ""), data) and
              abs(now_ticks - ts) < 20 * 60 * 10**7)
        if not ok:
            proof_fail.append(self.path)
            return self.send(500)
        fid = m.group(1)
        file_tokens.append((fid, tok))
        if tok != TOKEN and tok not in USER_TOKENS and not (tok == CHILD_TOKEN and FILES.get(fid, {}).get("child")):
            return self.send(401)
        wopi_seen.append(("GET", fid, dict(self.headers)))
        f = FILES.get(fid)
        if not f:
            return self.send(404)
        if "fail" in f:
            # a host that fails and says why, as MS-WOPI asks it to
            code, hdrs = f["fail"]
            self.send_response(code)
            for k, v in hdrs.items():
                self.send_header(k, v)
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            return
        if m.group(2):
            getfile_calls[fid] = getfile_calls.get(fid, 0) + 1
            time.sleep(SLOW.get(fid, 0))
            return self.send(200, f["content"])
        if "raw" in f:
            return self.send(200, f["raw"].encode(), "application/json")
        info = {"BaseFileName": f["name"], "Size": len(f["content"]), "Version": str(f.get("version", 1)),
                "OwnerId": "o", "UserId": "u", "UserFriendlyName": "Test User",
                "BreadcrumbBrandName": "Mock <Host>",
                "CloseUrl": "http://127.0.0.1:%d/library" % MOCK_PORT}
        info.update(f.get("extra", {}))
        if tok in USER_TOKENS:
            info["UserId"], info["UserFriendlyName"] = USER_TOKENS[tok]
        return self.send(200, json.dumps(info).encode(), "application/json")

    def proof_ok(self):
        # same proof as do_GET: token, upper-cased full URL, timestamp
        u = urllib.parse.urlsplit(self.path)
        url = "http://127.0.0.1:%d%s" % (MOCK_PORT, self.path)
        tok = urllib.parse.parse_qs(u.query).get("access_token", [""])[0]
        ts = int(self.headers.get("X-WOPI-TimeStamp", "0"))
        data = (len(tok.encode()).to_bytes(4, "big") + tok.encode() +
                len(url.upper()).to_bytes(4, "big") + url.upper().encode() +
                (8).to_bytes(4, "big") + ts.to_bytes(8, "big"))
        now = 621355968000000000 + int(time.time() * 10**7)
        ok = (verify(keys["A"], self.headers.get("X-WOPI-Proof", ""), data) and
              verify(keys["B"], self.headers.get("X-WOPI-ProofOld", ""), data) and
              abs(now - ts) < 20 * 60 * 10**7)
        return ok, tok

    def send_lock(self, code, lock):
        # a lock response carries the host's current lock in X-WOPI-Lock
        self.send_response(code)
        self.send_header("X-WOPI-Lock", lock)
        self.send_header("Content-Length", "0")
        self.send_header("Connection", "close")
        self.end_headers()

    # the write protocol: Lock / Unlock / RefreshLock / UnlockAndRelock /
    # GetLock (POST WOPISrc) and PutFile (POST WOPISrc/contents), each
    # proof-signed, with the standard MS-WOPI lock semantics.
    def folder_post(self, fid):
        """ExecuteCellStorageRelativeRequest (MS-WOPI 3.3.5.1.6) to a folder:
        X-WOPI-Override COBALT, the new file's name as X-WOPI-RelativeTarget
        in UTF-7 ("a child of a folder"), the body MS-FSSHTTP's XML around a
        Put Changes (one_pack.fsshttp_request). Applied as a host applies it
        (one_pack.cobalt_apply): to the file of that name if the folder has
        one - which a request that may make a file only where none is answers
        with coherency failure - or to nothing, which makes the file; it then
        is one of the folder's children, with cobalt of its own. The folder
        can refuse: "cobalt_status" (a status, 501 for a host without
        cobalt) or "cobalt_xml_error" (an ErrorCode in the XML)."""
        ok, tok = self.proof_ok()
        if not ok:
            proof_fail.append(self.path)
            return self.send(500)
        if tok != TOKEN:
            return self.send(401)
        fo = FOLDERS.get(fid)
        if not fo:
            return self.send(404)
        clen = int(self.headers.get("Content-Length", "0") or "0")
        body = self.rfile.read(clen) if clen else b""
        wopi_seen.append(("FOLDERPOST", fid, dict(self.headers)))
        if self.headers.get("X-WOPI-Override") != "COBALT":
            return self.send(501)
        try:
            name = self.headers.get("X-WOPI-RelativeTarget", "").encode("ascii").decode("utf-7")
        except (UnicodeError, ValueError):
            name = None
        binary, fields = one_pack.fsshttp_request(body)
        if "cobalt_status" in fo:
            folder_cobalt.append((fid, name, binary, fields, fo["cobalt_status"]))
            return self.send(fo["cobalt_status"])
        if (not name or "/" in name or not name.lower().endswith(".one") or binary is None or
                fields["url"] != self.own_address() or
                self.headers.get("X-WOPI-Size") != str(len(body)) or binary[:50] != COBALT_QUERY[:50]):
            folder_cobalt.append((fid, name, binary, fields, "bad"))
            return self.send(400)

        form = fo.get("cobalt_form", "body")

        def answer(b, error=None):
            return self.send(200, one_pack.fsshttp_answer(b, form, error, url=self.path),
                             "text/html" if form.startswith("message") else "application/octet-stream")
        if fo.get("cobalt_xml_error"):
            folder_cobalt.append((fid, name, binary, fields, "xml error"))
            return answer(b"", fo["cobalt_xml_error"])
        there = [t for n, t in fo["children"] if n.lower() == name.lower() and t in FILES]
        how, new = one_pack.cobalt_apply(FILES[there[0]]["content"] if there else None, binary)
        folder_cobalt.append((fid, name, binary, fields, how))
        if how == "coherency":
            return answer(one_pack.cobalt_put_answer(sub_error=("cell", 12)))
        if how != "applied":
            return answer(one_pack.cobalt_put_answer(sub_error=("cell", 16 if how == "expected" else 5)))
        nid = "made%d" % len(FILES)
        FILES[nid] = {"name": name, "child": True, "content": new, "cobalt": one_pack.cobalt_answer(new),
                      "extra": {"SupportsCobalt": True, "UserCanWrite": True}}
        fo["children"].append((name, nid))
        if "cobalt_raw" in fo:
            # made, and then an answer of the folder's own: bytes as they
            # are, for an answer the server cannot read although the host
            # did what was asked
            return self.send(200, fo["cobalt_raw"])
        return answer(one_pack.cobalt_put_answer())

    def do_POST(self):
        u = urllib.parse.urlsplit(self.path)
        if re.fullmatch(r"/wopi/folders/([^/]+)", u.path):
            return self.folder_post(re.fullmatch(r"/wopi/folders/([^/]+)", u.path).group(1))
        m = re.fullmatch(r"/wopi/files/([^/]+)(/contents)?", u.path)
        if not m:
            return self.send(404)
        ok, tok = self.proof_ok()
        if not ok:
            proof_fail.append(self.path)
            return self.send(500)
        fid = m.group(1)
        # the token of the frame, or - a section of a notebook, which the
        # OneNote view saves - the one EnumerateChildren gave for it
        if tok != TOKEN and tok not in USER_TOKENS and not (tok == CHILD_TOKEN and FILES.get(fid, {}).get("child")):
            return self.send(401)
        wopi_seen.append(("POST", fid, dict(self.headers)))
        f = FILES.get(fid)
        if not f:
            return self.send(404)
        override = self.headers.get("X-WOPI-Override", "")
        lock = self.headers.get("X-WOPI-Lock", "")
        oldlock = self.headers.get("X-WOPI-OldLock")
        cur = LOCKS.get(fid, "")
        clen = int(self.headers.get("Content-Length", "0") or "0")
        body = self.rfile.read(clen) if clen else b""
        if m.group(2):                       # PutFile
            if override != "PUT":
                return self.send(404)
            if cur == "" and len(f["content"]) != 0:
                return self.send_lock(409, "")      # locked-for-edit required
            if cur != "" and lock != cur:
                return self.send_lock(409, cur)
            f["content"] = body
            f["version"] = f.get("version", 1) + 1   # a new version with every change, as WOPI asks
            puts[fid] = body
            return self.send(200)
        if override == "GET_LOCK":
            return self.send_lock(200, cur)
        if override == "LOCK":
            if oldlock is not None:          # UnlockAndRelock
                if cur == oldlock:
                    LOCKS[fid] = lock
                    return self.send(200)
                return self.send_lock(409, cur)
            if cur == "":
                LOCKS[fid] = lock
                return self.send(200)
            if cur == lock:
                return self.send(200)        # a repeated LOCK refreshes
            return self.send_lock(409, cur)
        if override == "REFRESH_LOCK":
            if cur and cur == lock:
                return self.send(200)
            return self.send_lock(409, cur)
        if override == "UNLOCK":
            time.sleep(SLOW_UNLOCK.get(fid, 0))
            if cur and cur == lock:
                LOCKS[fid] = ""
                return self.send(200)
            return self.send_lock(409, cur)
        if override == "COBALT":
            # ExecuteCellStorageRequest: only for a file whose CheckFileInfo
            # says SupportsCobalt. The body is MS-FSSHTTP's Body element
            # (MS-WOPI), read by one_pack.fsshttp_request - a body that is not
            # what wopi.c writes is a 400 - and the binary in it is one of
            # the two requests the server makes: the Query Changes of the
            # whole storage (wopi.c) - its bytes checked as they are -
            # answered with the file's "cobalt" (made by
            # one_pack.cobalt_answer) or a status of its own; and a Put Changes
            # (onepkg.c, w_emit_put), which begins as the query does (the same
            # client) and is applied to the section as a host applies it
            # (one_pack.cobalt_apply), unless the file asks for a failure:
            # "cobalt_coherency" (that many answered Cell Error 12, nothing
            # applied) or "cobalt_put_error" (a kind and a code). The answer
            # goes back in the XML (one_pack.fsshttp_answer) in the file's
            # "cobalt_form" - "body" if it has none, "envelope", "xop",
            # "message" or "message2" -
            # or, with "cobalt_xml_error" (or "cobalt_put_xml_error" for a
            # Put Changes), as a refusal in the XML itself: a sub-response's
            # ErrorCode, or with the form "fault" a SOAP fault
            binary, fields = one_pack.fsshttp_request(body)
            cobalt_seen.append((fid, binary, self.headers.get("X-WOPI-Size"), fields, len(body)))
            if not f.get("extra", {}).get("SupportsCobalt"):
                return self.send(501)
            if self.headers.get("X-WOPI-Size") != str(len(body)) or binary is None or \
                    fields["url"] != self.own_address():
                return self.send(400)
            form = f.get("cobalt_form", "body")

            def answer(b, error=None):
                # a whole MIME message goes as SharePoint Server 2019 sends
                # it: its HTTP Content-Type says text/html
                return self.send(200, one_pack.fsshttp_answer(b, form, error, url=wopisrc(fid)),
                                 "text/html" if form.startswith("message") else "application/octet-stream")
            if binary == COBALT_QUERY:
                if "cobalt_status" in f:
                    return self.send(f["cobalt_status"])
                if f.get("cobalt_xml_error"):
                    return answer(b"", f["cobalt_xml_error"])
                return answer(f["cobalt"])
            if binary[:50] != COBALT_QUERY[:50]:
                return self.send(400)
            if "cobalt_put_status" in f:
                return self.send(f["cobalt_put_status"])
            if f.get("cobalt_put_xml_error"):
                return answer(b"", f["cobalt_put_xml_error"])
            if f.get("cobalt_put_error"):
                return answer(one_pack.cobalt_put_answer(sub_error=f["cobalt_put_error"]))
            if f.get("cobalt_coherency", 0) > 0:
                f["cobalt_coherency"] -= 1
                return answer(one_pack.cobalt_put_answer(sub_error=("cell", 12)))
            how, new = one_pack.cobalt_apply(f["content"], binary)
            cobalt_applied.append((fid, how))
            if how == "applied":
                f["content"] = new
                f["cobalt"] = one_pack.cobalt_answer(new)
                return answer(one_pack.cobalt_put_answer())
            if how == "coherency":
                return answer(one_pack.cobalt_put_answer(sub_error=("cell", 12)))
            if how == "expected":
                return answer(one_pack.cobalt_put_answer(sub_error=("cell", 16)))
            return self.send(400)
        return self.send(404)

# the version of the build under test: part of the address of every script,
# style sheet and image (ASSET in app.c)
with open(os.path.join(HERE, "..", "src", "common", "version.h")) as _f:
    _VERSION_H = _f.read()
VER = re.search(r'#define\s+WOPI_VERSION_STR\s+"([^"]+)"', _VERSION_H).group(1)
# the label of the release the build belongs to (a candidate's "-rc1";
# nothing for the release itself): beside the number wherever a person
# reads the version, and in no address
LABEL = re.search(r'#define\s+WOPI_VERSION_LABEL\s+"([^"]*)"', _VERSION_H).group(1)

HOST_PAGE = """<!DOCTYPE html><html><body>
<form id="f" target="frame" method="post" action="http://127.0.0.1:%d/oo/view?WOPISrc=%s">
<input type="hidden" name="access_token" value="%s"><input type="hidden" name="access_token_ttl" value="0"></form>
<iframe name="frame" id="frame" style="width:900px;height:700px"></iframe>
<script>document.getElementById('f').submit();</script></body></html>"""

EMBED_PAGE = ""
EDIT_HOST_PAGE = ""
SLOW_UNLOCK = {}        # file id -> seconds the mock host takes to answer an Unlock
INPUT_LOG = os.path.join(tempfile.gettempdir(), "wopi-e2e-input-%d.log" % os.getpid())

def input_seen(start=0):
    """what the mock worker was passed since line number start: (lines, next start)"""
    try:
        with open(INPUT_LOG) as f:
            lines = f.read().splitlines()
    except OSError:
        lines = []
    return lines[start:], len(lines)

# ---------------------------------------------------------------- helpers
# What the answers of the run's servers said about being kept by a browser:
# (the kind of address, the Cache-Control) -> the first address answered so.
# server_verdicts() judges it when the run is over.
KEPT = {}

def kept_kind(path):
    """The three kinds of address a browser may be told different things
    about: the static files of a build, the discovery document, and
    everything else."""
    if path.startswith("/oo/static/") or path == "/favicon.ico":
        return "static"
    if path.startswith("/hosting/discovery"):
        return "discovery"
    return "other"

def req(method, path, body=None, headers=None, port=None):
    rq = urllib.request.Request("http://127.0.0.1:%d%s" % (port or SRV_PORT, path), data=body,
                                method=method, headers=headers or {})
    try:
        with urllib.request.urlopen(rq, timeout=180) as r:
            answer = r.status, dict(r.headers), r.read()
    except urllib.error.HTTPError as e:
        answer = e.code, dict(e.headers), e.read()
    if (port or SRV_PORT) != MOCK_PORT:
        KEPT.setdefault((kept_kind(path), answer[1].get("Cache-Control")), "%s %s (%d)" % (method, path[:70], answer[0]))
    return answer

def wopisrc(fid):
    return "http://127.0.0.1:%d/wopi/files/%s" % (MOCK_PORT, fid)

def open_frame(fid, token=TOKEN, ttl="0", src=None, ctype="application/x-www-form-urlencoded", extra_q=""):
    q = "WOPISrc=" + urllib.parse.quote(src or wopisrc(fid), safe="") + extra_q
    form = urllib.parse.urlencode({"access_token": token, "access_token_ttl": ttl}).encode()
    return req("POST", "/oo/view?" + q, form, {"Content-Type": ctype})

def doc_path(html):
    m = re.search(rb'<iframe src="(/oo/s/[A-Za-z0-9_-]{43}/view\.pdf)"', html)
    return m.group(1).decode() if m else None

def pub(name):
    return "http://127.0.0.1:%d/pub/%s" % (MOCK_PORT, urllib.parse.quote(name))

def q(s):
    # what the server's url_enc_add produces: all but A-Z a-z 0-9 - . _ ~
    return urllib.parse.quote(s, safe="-._~")

def viewer(src, embed=False):
    return req("GET", "/op/%s.aspx?src=%s" % ("embed" if embed else "view", q(src)))

def html_unescape(s):
    return s.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", '"').replace("&#39;", "'").replace("&amp;", "&")

def pdf_text(pdf):
    p = subprocess.run(["pdftotext", "-", "-"], input=pdf, capture_output=True)
    return p.stdout.decode("utf-8", "replace")

# ---------------------------------------------------------------- run
KDIR = None   # the proof-key directory, for the twrite subprocess
BASE_ENV = None   # environment of the main test server, for servers started by checks

def serving_workers(data):
    """The pids of the workers of the server whose data directory is data
    (bytes) that serve a document: started for it ("lokworker <lo> <profile>
    edit <input>"), or started warm and named their document since
    ("... warm -", app.c "warm workers") - one that still waits serves
    none. Which of the two a warm worker is, its note says (lokworker.c,
    prog_write: <profile>.err): the steps it has done are in it once they
    are done, and "its document named" (s_wait_done) is the step after the
    wait - before it, a warm worker is starting LibreOffice or waiting.
    The suite runs with warm workers too (WOPI_WARM, WOPI_WARM_PCT), and
    what it counts are the workers of documents either way."""
    found = []
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            with open("/proc/%s/cmdline" % pid, "rb") as f:
                a = f.read().split(b"\0")
        except OSError:
            continue
        if len(a) < 5 or data not in a[2]:
            continue
        serving = a[3] == b"edit"
        if a[3] == b"warm":
            try:
                with open(a[2] + b".err", "rb") as f:
                    serving = b"its document named" in f.read()
            except OSError:
                serving = False
        if serving:
            found.append(int(pid))
    return found

def main():
    global KDIR, BASE_ENV
    tmp = tempfile.mkdtemp(prefix="wopi-e2e-")
    kdir = os.path.join(tmp, "keys")
    KDIR = kdir
    os.makedirs(kdir)
    for k in ("A", "B"):
        priv = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        with open(os.path.join(kdir, k + ".pem"), "wb") as f:
            f.write(priv.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.TraditionalOpenSSL,
                                       serialization.NoEncryption()))
        with open(os.path.join(kdir, k + ".mod"), "w") as f:
            f.write("%x" % priv.public_key().public_numbers().n)
        keys[k] = priv.public_key()

    # an xlsx and a real PDF, made by LibreOffice itself
    csv = os.path.join(tmp, "t.csv")
    with open(csv, "w") as f:
        f.write("Item,Amount\nAlpha,10\nBeta,32\n")
    subprocess.run(["soffice", "--headless", "-env:UserInstallation=file://" + tmp + "/soprof",
                    "--convert-to", "xlsx", "--outdir", tmp, csv], capture_output=True, timeout=120)
    with open(os.path.join(tmp, "t.xlsx"), "rb") as f:
        xlsx = f.read()
    subprocess.run(["soffice", "--headless", "-env:UserInstallation=file://" + tmp + "/soprof",
                    "--convert-to", "pdf", "--outdir", tmp, os.path.join(tmp, "t.xlsx")], capture_output=True, timeout=120)
    with open(os.path.join(tmp, "t.pdf"), "rb") as f:
        realpdf = f.read()

    FILES.update({
        "hello": {"name": "Hello Wörld \"q\".docx", "content": HELLO},
        "sheet": {"name": "Budget.xlsx", "content": xlsx},
        "pdf": {"name": "Scan.pdf", "content": realpdf},
        "notpdf": {"name": "Fake.pdf", "content": b"this is text"},
        "extimg": {"name": "Linked.docx", "content": EXTIMG},
        "html": {"name": "Report.docx", "content": HTML_AS_DOCX},
        "random": {"name": "Random.docx", "content": os.urandom(5000)},
        "zipjunk": {"name": "Broken.docx", "content": ZIP_GARBAGE},
        "exe": {"name": "tool.exe", "content": b"MZ"},
        "big": {"name": "Big.docx", "content": HELLO, "extra": {"Size": 3 * 1024 * 1024}},
        "noprint": {"name": "Secret.docx", "content": HELLO, "extra": {"DisablePrint": True}},
        "dup": {"name": "x.docx", "content": HELLO,
                "raw": '{"BaseFileName":"a.docx","Size":1,"BaseFileName":"b.exe"}'},
        "nosize": {"name": "x.docx", "content": HELLO, "raw": '{"BaseFileName":"a.docx"}'},
        "evilclose": {"name": "Close.docx", "content": HELLO, "extra": {"CloseUrl": "javascript:alert(1)"}},
        "conc": {"name": "Concurrent.docx", "content": HELLO},
        "edit": {"name": "Edit.docx", "content": HELLO,
                 "extra": {"UserCanWrite": True, "SupportsUpdate": True,
                           "SupportsLocks": True, "SupportsGetLock": True}},
        "editdoc": {"name": "Edit.docx", "content": HELLO,
                    "extra": {"UserCanWrite": True, "SupportsUpdate": True,
                              "SupportsLocks": True, "SupportsGetLock": True}},
        "coauth": {"name": "Shared.docx", "content": HELLO,
                   "extra": {"UserCanWrite": True, "SupportsUpdate": True,
                             "SupportsLocks": True, "SupportsGetLock": True}},
        "farm": {"name": "Farm.docx", "content": HELLO,
                 "extra": {"UserCanWrite": True, "SupportsUpdate": True,
                           "SupportsLocks": True, "SupportsGetLock": True}},
        # crash recovery and timeouts (recovery_checks): one document per
        # failure mode, plus a bystander that must stay responsive
        **{fid: {"name": fid.capitalize() + ".docx", "content": HELLO,
                 "extra": {"UserCanWrite": True, "SupportsUpdate": True,
                           "SupportsLocks": True, "SupportsGetLock": True}}
           for fid in ("crash", "hang", "idle", "bystander", "planted", "proto", "realnew", "realpage", "realdeaf",
                       "realpagedeaf")},
        # "Edit in browser" in the bar of a view (host_edit_checks): the
        # host's edit page, given in HostEditUrl, and where it is not offered
        **{fid: {"name": name, "content": HELLO,
                 "extra": dict({"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True,
                                "SupportsGetLock": True,
                                "HostEditUrl": "http://127.0.0.1:%d/library/edit?doc=%s&x=1" % (MOCK_PORT, fid)}, **more)}
           for fid, name, more in (("hostedit", "HostEdit.docx", {}),
                                   ("hostedit-ro", "HostEdit.docx", {"UserCanWrite": False}),
                                   ("hostedit-noweb", "HostEdit.docx", {"WebEditingDisabled": True}),
                                   ("hostedit-nolocks", "HostEdit.docx", {"SupportsLocks": False}),
                                   ("hostedit-xlsx", "HostEdit.xlsx", {}),
                                   ("hostedit-pptx", "HostEdit.pptx", {}),
                                   ("hostedit-pptm", "HostEdit.pptm", {}),
                                   ("hostedit-docm", "HostEdit.docm", {}),
                                   ("hostedit-js", "HostEdit.docx", {"HostEditUrl": "javascript:alert(1)"}),
                                   ("hostedit-far", "HostEdit.docx", {"HostEditUrl": "https://elsewhere.example/edit"}),
                                   ("hostedit-none", "HostEdit.docx", {"HostEditUrl": ""}))},
        # a PowerPoint for the Skype for Business broadcast: viewed, not edited,
        # so no write caps; the app routes it to present/attend by its extension
        "talk": {"name": "Talk.pptx", "content": HELLO},
        # edited by the REAL LibreOffice worker (real_edit_checks)
        "realedit": {"name": "RealEdit.docx", "content": HELLO,
                     "extra": {"UserCanWrite": True, "SupportsUpdate": True,
                               "SupportsLocks": True, "SupportsGetLock": True}},
        "realco": {"name": "RealCo.docx", "content": HELLO,
                   "extra": {"UserCanWrite": True, "SupportsUpdate": True,
                             "SupportsLocks": True, "SupportsGetLock": True}},
        "realdocmdeaf": {"name": "Macros.docm", "content": MACRO_HELLO,
                         "extra": {"UserCanWrite": True, "SupportsUpdate": True,
                                   "SupportsLocks": True, "SupportsGetLock": True}},
        "realdocm": {"name": "Macros.docm", "content": MACRO_HELLO,
                     "extra": {"UserCanWrite": True, "SupportsUpdate": True,
                               "SupportsLocks": True, "SupportsGetLock": True}},
        "realkeys": {"name": "RealKeys.docx", "content": HELLO,
                     "extra": {"UserCanWrite": True, "SupportsUpdate": True,
                               "SupportsLocks": True, "SupportsGetLock": True}},
        # workbooks edited by the REAL LibreOffice worker (real_sheet_checks)
        **{fid: {"name": name, "content": content,
                 "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True, "SupportsGetLock": True}}
           for fid, name, content in (
               ("realsheet", "Budget.xlsx", BUDGET),
               ("realsheetpage", "Budget.xlsx", BUDGET),
               ("realsheetnav", "Walk.xlsx", BUDGET),
               ("realsheetdeaf", "Budget.xlsx", BUDGET),
               ("realsheetnone", "Locked.xlsx", xlsx_book([("No new sheets", [["x"]])])),
               ("realsheets257", "Many sheets.xlsx", xlsx_book([("S%d" % i, [["x"]]) for i in range(257)])),
               ("realsheets3", "Plan.xlsx", xlsx_book([("Budget", [["Item", "Amount"], ["Alpha", 10]]),
                                                       ("Hidden one", [["h", 1]], "hidden"), ("Third", [["t", 3]])])),
               ("realsheetsnav", "Walk sheets.xlsx", xlsx_book([("One", [["a"]]), ("Two", [["b"]])])),
               ("realsheetslast", "Last.xlsx", xlsx_book([("Shown", [["a"]]), ("Kept back", [["b"]], "hidden")])),
               ("realsheetkind", "Not a workbook.xlsx", HELLO),
               ("realtextkind", "Text.docx", HELLO))},
        # the reading view (reading_checks): texts that are read, not edited
        "readtext": {"name": "Reading <3>.docx", "content": THREE_PAGES},
        "readpage": {"name": "Reading in a browser.docx", "content": THREE_PAGES},
        "readrtf": {"name": "Note.rtf", "content": RTF_HELLO},
        "readnover": {"name": "x.docx", "content": THREE_PAGES,
                      "raw": '{"BaseFileName":"No version.docx","Size":%d}' % len(THREE_PAGES)},
        "readlimit": {"name": "One too many.docx", "content": HELLO},
        "readkind": {"name": "Not a text.docx", "content": BUDGET},
        "readsecret": {"name": "Secret.docx", "content": HELLO, "extra": {"DisablePrint": True}},
        "readbook": {"name": "Book.xlsx", "content": BUDGET},
        "readedit": {"name": "Editable.docx", "content": HELLO,
                     "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True,
                               "SupportsGetLock": True,
                               "HostEditUrl": "http://127.0.0.1:%d/library/edit?doc=readedit" % MOCK_PORT}},
    })
    mock = http.server.ThreadingHTTPServer(("127.0.0.1", MOCK_PORT), Mock)
    threading.Thread(target=mock.serve_forever, daemon=True).start()

    PUB.update({
        "Report Q3.docx": HELLO, "Report.docx": HELLO, "a+b.docx": HELLO, "Budget.xlsx": xlsx,
        "page.docx": HTML_AS_DOCX,
    })
    # the "file share" of the test build: \\fileserver\public\... -> unc/fileserver/public/...
    share = os.path.join(tmp, "unc", "fileserver", "public")
    os.makedirs(os.path.join(share, "Projects"))
    with open(os.path.join(share, "Projects", "Plan 2026.docx"), "wb") as f:
        f.write(HELLO)
    with open(os.path.join(tmp, "outside.docx"), "wb") as f:
        f.write(HELLO)
    os.symlink(os.path.join(tmp, "outside.docx"), os.path.join(share, "link.docx"))

    # The texts of the other languages: what each language DLL gives the
    # service, made from the catalogs (lang/*.lang) into files the test
    # build reads in its place (posix_plat.c, plat_ui_load). --check: a
    # catalog that breaks a rule fails here too, before a server starts.
    ui_dir = os.path.join(tmp, "lang")
    mk = subprocess.run([sys.executable, "-I", os.path.join(HERE, "..", "tools", "mk_lang.py"), "--check",
                         "--blobs", ui_dir], capture_output=True, text=True)
    check(mk.returncode == 0, "the catalogs keep their rules, and the language files are made %s"
          % (mk.stdout.strip().splitlines() or [""])[-1])

    env = dict(os.environ,
               WOPI_UI_DIR=ui_dir,
               WOPI_LISTEN_PORT=str(SRV_PORT), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SRV_PORT,
               WOPI_ALLOWED_HOSTS="127.0.0.1", WOPI_LO_DIR="/usr/lib/libreoffice/program",
               WOPI_DATA_DIR=os.path.join(tmp, "data"), WOPI_WORKER=os.path.join(BUILD, "lokworker"),
               WOPI_MAX_FILE_MB="2", WOPI_ALLOW_HTTP="1", WOPI_ALLOW_LOOPBACK="1",
               WOPI_VIEWER_HOSTS="127.0.0.1;fileserver", WOPI_TEST_UNC_ROOT=os.path.join(tmp, "unc"),
               WOPI_TEST_KEYS=kdir,
               # the test build's farm: while this file exists, the server
               # is a node without quorum (posix_plat.c, plat_quorum_lost)
               WOPI_TEST_QUORUM_LOST=os.path.join(tmp, "quorum-lost"),
               # the runtime's own heap check, for every server and worker of
               # the run: the whole zone verified at every allocation and
               # release, the process ended at the first damaged block
               # (tdsc.h says why AddressSanitizer does not do this job)
               VRT_VM_CHECK=os.environ.get("VRT_VM_CHECK", "full,abort"))
    os.makedirs(env["WOPI_DATA_DIR"])
    BASE_ENV = env
    # the same server with the Online Viewers off (no OnlineViewerHosts)
    env_off = dict(env, WOPI_LISTEN_PORT=str(OFF_PORT), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % OFF_PORT,
                   WOPI_DATA_DIR=os.path.join(tmp, "data-off"))
    del env_off["WOPI_VIEWER_HOSTS"]
    os.makedirs(env_off["WOPI_DATA_DIR"])
    # a server with editing on, using the LibreOffice-free mock worker so the
    # edit session, lock/PutFile and browser paths can be tested deterministically
    env_edit = dict(env, WOPI_LISTEN_PORT=str(EDIT_PORT), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % EDIT_PORT,
                    WOPI_DATA_DIR=os.path.join(tmp, "data-edit"), WOPI_EDITING="1", WOPI_BROADCAST="1",
                    WOPI_WORKER=os.path.join(BUILD, "mockworker"),
                    # a short worker deadline, so the hang test takes seconds;
                    # the mock answers everything else at once
                    WOPI_EDIT_TIMEOUT_S="2", WOPI_MOCK_PIDFILE=os.path.join(tmp, "mock.pid"),
                    # what the mock worker's "link" mode points its saved
                    # document at: a file the worker has no business with
                    WOPI_MOCK_LINK=os.path.join(tmp, "secret.txt"),
                    # the mock worker writes down the input it is passed, in order
                    WOPI_MOCK_INPUTLOG=INPUT_LOG)
    with open(os.path.join(tmp, "secret.txt"), "w") as f:
        f.write("SECRET: for the service only\n")
    os.makedirs(env_edit["WOPI_DATA_DIR"])
    # a second edit server of the same host, with a data directory - and so
    # a lock id - of its own: two servers of a farm (farm_checks)
    env_edit2 = dict(env_edit, WOPI_LISTEN_PORT=str(EDIT2_PORT),
                     WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % EDIT2_PORT,
                     WOPI_DATA_DIR=os.path.join(tmp, "data-edit2"))
    os.makedirs(env_edit2["WOPI_DATA_DIR"])
    # an edit server driving the REAL lokworker against real LibreOffice:
    # load, tiles, typing, co-authoring and save through the whole stack
    env_real = dict(env_edit, WOPI_LISTEN_PORT=str(REAL_PORT),
                    WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % REAL_PORT,
                    WOPI_DATA_DIR=os.path.join(tmp, "data-real"), WOPI_WORKER=os.path.join(BUILD, "lokworker"),
                    WOPI_EDIT_TIMEOUT_S="60")          # real LibreOffice: the default
    os.makedirs(env_real["WOPI_DATA_DIR"])
    env_deaf = dict(env_real, WOPI_LISTEN_PORT=str(DEAF_PORT), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % DEAF_PORT,
                    WOPI_DATA_DIR=os.path.join(tmp, "data-deaf"), WOPI_WORKER=os.path.join(BUILD, "lokworker-deaf"),
                    WOPI_READING="2")
    os.makedirs(env_deaf["WOPI_DATA_DIR"])
    # the reading view with LibreOffice: texts that are viewed are shown by
    # the real worker, at most three of them at once; editing is on, so
    # that "Edit in browser" can be offered
    env_read = dict(env_real, WOPI_LISTEN_PORT=str(READ_PORT), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % READ_PORT,
                    WOPI_DATA_DIR=os.path.join(tmp, "data-read"), WOPI_READING="3")
    os.makedirs(env_read["WOPI_DATA_DIR"])
    logpath = os.path.join(tmp, "server.log")
    log = open(logpath, "w+")
    main_servers = [server_start(name, e, log, logpath) for name, e in
                    (("view", env), ("viewers off", env_off), ("edit", env_edit), ("edit 2", env_edit2),
                     ("edit with LibreOffice", env_real), ("edit, LibreOffice as on Windows", env_deaf),
                     ("reading view", env_read))]
    for port in (SRV_PORT, OFF_PORT, EDIT_PORT, EDIT2_PORT, REAL_PORT, DEAF_PORT, READ_PORT):
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
    try:
        run_checks(tmp)
    finally:
        for p in main_servers:
            server_stop(p)
        mock.shutdown()
        log.seek(0)
        text = log.read()
        check(TOKEN not in text, "the access token never appears in the server log")
        server_verdicts()
        check(not proof_fail, "every request to the WOPI host carried valid X-WOPI-Proof/ProofOld (%s)" % proof_fail)
        jobs = os.path.join(tmp, "data", "jobs")
        leftover = [p for p in (os.listdir(jobs) if os.path.isdir(jobs) else [])]
        print("       job directories left at shutdown (sessions still alive): %d" % len(leftover))
        shutil.rmtree(tmp, ignore_errors=True)
        try:
            os.remove(INPUT_LOG)
        except OSError:
            pass
    print("\n%d checks, %d failed" % (checks, fails))
    sys.exit(1 if fails else 0)

def run_checks(tmp):
    if ONLY == "soak":
        soak_checks(tmp)
        return
    if ONLY == "diag":
        diag_checks(tmp)
        return
    if ONLY == "random":
        entropyd_checks(tmp)
        return
    if ONLY == "fonts":
        fonts_checks(tmp)
        ownfonts_checks(tmp)
        webfonts_checks(tmp)
        return
    if ONLY == "browser":
        browser_checks()
        return
    if ONLY == "read":
        reading_checks(tmp)
        book_read_checks(tmp)
        slides_checks(tmp)
        slides_browser_checks()
        deaf_read_checks()
        browser_checks()
        return
    if ONLY == "slides":
        slides_checks(tmp)
        slides_browser_checks()
        return
    if ONLY == "book":
        book_read_checks(tmp)
        return
    if ONLY == "deck":
        real_deck_checks(tmp)
        deck_ribbon_checks(tmp)
        deck_browser_checks()
        deck_ribbon_browser_checks()
        return
    if ONLY == "ribbon":
        deck_ribbon_checks(tmp)
        deck_ribbon_browser_checks()
        return
    if ONLY == "blank":
        blank_checks(tmp)
        return
    if ONLY == "warm":
        warm_checks(tmp)
        return
    if ONLY == "onenote":
        onenote_checks(tmp)
        onenote_edit_checks(tmp)
        return
    if ONLY == "edit":
        edit_checks(tmp)
        protocol_checks()
        host_edit_checks(tmp)
        coauth_checks()
        real_edit_checks()
        real_docm_checks()
        deaf_checks(tmp)
        real_docm_checks(DEAF_PORT, "realdocmdeaf", "LibreOffice as on Windows")
        real_sheet_checks(tmp)
        real_deck_checks(tmp)
        deck_ribbon_checks(tmp)
        deck_browser_checks()
        deck_ribbon_browser_checks()
        browser_checks()
        return
    print("== discovery")
    st, h, body = req("GET", "/hosting/discovery")
    check(st == 200 and h.get("Content-Type", "").startswith("text/xml"), "GET /hosting/discovery")
    root = ET.fromstring(body)
    zones = {z.get("name"): z for z in root.findall("net-zone")}
    check(set(zones) == {"internal-http", "external-http"}, "two net zones (http in the test build)")
    acts = zones["internal-http"].findall("app/action")
    names = ("view", "embedview", "interactivepreview", "mobileView")
    check(len(acts) == 4 * 24 and all(a.get("name") in names for a in acts) and
          all(len([a for a in acts if a.get("name") == n]) == 24 for n in names),
          "view, embedview, interactivepreview and mobileView for 24 extensions, nothing else (%d actions)" % len(acts))
    byname = {x.get("name"): x.get("urlsrc") for x in acts if x.get("ext") == "docx"}
    check(byname["interactivepreview"] == byname["embedview"] and byname["mobileView"] == byname["view"] and
          "embed=1" in byname["embedview"] and "embed=1" not in byname["view"],
          "the preview is the embedded view, the mobile view the view")
    check(all(a.get("requires") is None for a in acts), "no view action asks the host for more than it needs")
    with open(os.path.join(HERE, "..", "src", "common", "version.h")) as f:
        ver = re.search(r'#define\s+WOPI_VERSION_STR\s+"([^"]+)"', f.read()).group(1)
    icons = {ap.get("favIconUrl") for ap in root.findall("net-zone/app")}
    icon = "http://127.0.0.1:%d/oo/static/%s/favicon.ico" % (SRV_PORT, ver)
    st, h, ico = req("GET", icon[len("http://127.0.0.1:%d" % SRV_PORT):])
    check(icons == {icon} and st == 200 and ico[:4] == b"\x00\x00\x01\x00",
          "every app names the product icon, under an address this server answers")
    a = [x for x in acts if x.get("ext") == "docx" and x.get("name") == "view"][0]
    check(a.get("urlsrc") == "http://127.0.0.1:%d/oo/view?<ui=UI_LLCC&><rs=DC_LLCC&>" % SRV_PORT and a.get("default") == "true",
          "urlsrc with OOS-style placeholders")
    check({x.get("name") for x in root.findall("net-zone/app")} == {"Word", "Excel", "PowerPoint", "WordPdf"}, "app names as in OOS")
    pk = root.find("proof-key")
    for attr, k in (("value", "A"), ("oldvalue", "B")):
        blob = base64.b64decode(pk.get(attr))
        n = keys[k].public_numbers().n
        ok = (blob[:12] == bytes.fromhex("0602000000a4000052534131") and
              int.from_bytes(blob[12:16], "little") == 2048 and int.from_bytes(blob[16:20], "little") == 65537 and
              int.from_bytes(blob[20:], "little") == n)
        check(ok, "proof-key %s: CSP PUBLICKEYBLOB of key %s" % (attr, k))
    check(int.from_bytes(base64.b64decode(pk.get("modulus")), "big") == keys["A"].public_numbers().n and
          int.from_bytes(base64.b64decode(pk.get("exponent")), "big") == 65537 and
          int.from_bytes(base64.b64decode(pk.get("oldmodulus")), "big") == keys["B"].public_numbers().n,
          "modulus/exponent attributes")
    st, h, body = req("GET", "/hosting/health")
    check(st == 200 and body == b"true", "/hosting/health: true while the service answers %r" % body)
    # the second probe: healthy as well - here a server whose self-test was
    # not run, which knows of nothing that is wrong
    st, h, body = req("GET", "/hosting/heartbeats.ashx")
    check(st == 200 and body == b"true" and h.get("Content-Type", "").startswith("text/plain") and
          h.get("Cache-Control") == "no-store",
          "/hosting/heartbeats.ashx: the word true and nothing else, as plain text, not to be cached %r" % body)
    st2, _, body2 = req("GET", "/Hosting/HeartBeats.ASHX")
    st3, h3, body3 = req("HEAD", "/hosting/heartbeats.ashx")
    check(st2 == 200 and body2 == b"true" and st3 == 200 and body3 == b"" and h3.get("Content-Length") == "4",
          "in any spelling of upper and lower case, and for HEAD")
    log = server_log(tmp)
    check("heartbeats.ashx" not in log.lower() and "/hosting/health" not in log,
          "probes that are told true leave no line in the log: a monitor asks every few seconds")
    # The server's node of the farm loses quorum and gets it back, while
    # the server runs: false for as long, with 200 as true has it - a
    # health check reads the word, not the status.
    lost = BASE_ENV["WOPI_TEST_QUORUM_LOST"]
    with open(lost, "w"):
        pass
    st, h, body = req("GET", "/hosting/heartbeats.ashx")
    st2, _, body2 = req("GET", "/Hosting/HeartBeats.ASHX")
    st3, h3, body3 = req("HEAD", "/hosting/heartbeats.ashx")
    alive = req("GET", "/hosting/health")
    os.remove(lost)
    back = req("GET", "/hosting/heartbeats.ashx")
    check(st == 200 and body == b"false" and h.get("Content-Type", "").startswith("text/plain") and
          h.get("Cache-Control") == "no-store" and (st2, body2) == (200, b"false") and
          st3 == 200 and body3 == b"" and h3.get("Content-Length") == "5",
          "a node of the farm without quorum: /hosting/heartbeats.ashx says false, with 200 like true - the "
          "word and nothing else %r" % ((st, body, st2, body2, st3),))
    check(alive[0] == 200 and alive[2] == b"true" and back[0] == 200 and back[2] == b"true",
          "/hosting/health says true meanwhile, and with the quorum back the heartbeat says true again %r"
          % ((alive[2], back[2]),))
    logged = [l for l in server_log(tmp).splitlines() if "heartbeats" in l.lower() or "/hosting/health" in l]
    check(len(logged) == 3 and
          re.fullmatch(r"\[INFO\] 127\.0\.0\.1 GET /hosting/heartbeats\.ashx 200 \d+ ms", logged[0]) is not None and
          re.fullmatch(r"\[INFO\] 127\.0\.0\.1 GET /Hosting/HeartBeats\.ASHX 200 \d+ ms", logged[1]) is not None and
          re.fullmatch(r"\[INFO\] 127\.0\.0\.1 HEAD /hosting/heartbeats\.ashx 200 \d+ ms", logged[2]) is not None,
          "the three probes that were told false are in the log, the two that were told true are not %s" % logged)

    print("== view a Word document")
    st, h, html = open_frame("hello")
    check(st == 200 and h.get("Content-Type", "").startswith("text/html"), "frame page")
    csp = h.get("Content-Security-Policy", "")
    check("default-src 'none'" in csp and "frame-ancestors 'self' https://127.0.0.1" in csp and "script-src" not in csp,
          "CSP: no script, frame-ancestors restricted")
    check(h.get("X-Content-Type-Options") == "nosniff" and h.get("Referrer-Policy") == "no-referrer" and
          h.get("Cache-Control") == "no-store", "security headers")
    check(b"Hello W\xc3\xb6rld &quot;q&quot;.docx" in html and b"Mock &lt;Host&gt;" in html, "file and brand name escaped")
    with open(os.path.join(HERE, "..", "src", "common", "version.h")) as f:
        ver = re.search(r'#define\s+WOPI_VERSION_STR\s+"([^"]+)"', f.read()).group(1)
    logo = ('<header><img class="logo" src="/oo/static/%s/systime-logo.png" width="101" height="96" alt="Systime" '
            'title="Open Office Online Server"><span class="doc">' % ver).encode()
    st2, h2, png = req("GET", "/oo/static/%s/systime-logo.png" % ver)
    check(logo in html and st2 == 200 and png[:8] == b"\x89PNG\r\n\x1a\n" and h2.get("Content-Type") == "image/png",
          "the bar above the document begins with the product's logo, a picture this server delivers")
    st2, _, css = req("GET", "/oo/static/%s/viewer.css" % ver)
    bar = re.search(rb"(?m)^header\{([^}]*)\}", css)
    check(st2 == 200 and bar is not None and b"background:#fff" in bar.group(1) and
          b"border-bottom:3px solid #008c95" in bar.group(1) and b"#2b579a" not in bar.group(1),
          "and is white with a line in the brand's colour under it (Pantone 321 C, #008c95) %s"
          % (bar and bar.group(1)[-80:]))
    check(TOKEN.encode() not in html, "the token does not appear in the page")
    check(b'href="http://127.0.0.1:%d/library"' % MOCK_PORT in html, "CloseUrl of an allowed host becomes the Close link")
    path = doc_path(html)
    check(path is not None, "iframe points at /oo/s/<43-char id>/view.pdf")
    t0 = time.time()
    st, h, pdf = req("GET", path)
    dt = time.time() - t0
    check(st == 200 and h.get("Content-Type") == "application/pdf" and pdf.startswith(b"%PDF-"),
          "the PDF (%.1f s incl. LibreOffice)" % dt)
    txt = pdf_text(pdf)
    check("Hello WOPI end-to-end" in txt and "Umlauten: äöü" in txt, "PDF contains the document text")
    check(h.get("Content-Security-Policy", "").startswith("frame-ancestors 'self' ") and "default-src" not in h.get("Content-Security-Policy", ""),
          "PDF response: only frame-ancestors")
    cd = h.get("Content-Disposition", "")
    check(cd == "inline; filename=\"Hello W__rld _q_.pdf\"; filename*=UTF-8''Hello%20W%C3%B6rld%20%22q%22.pdf",
          "Content-Disposition: ASCII fallback + exact UTF-8 name (%s)" % cd)
    st2, _, pdf2 = req("GET", path)
    check(st2 == 200 and pdf2 == pdf and getfile_calls.get("hello") == 1, "second request served without a new GetFile")
    st, _, body = req("HEAD", path)
    check(st == 200 and body == b"", "HEAD")

    print("== other formats")
    st, h, html = open_frame("sheet")
    st, h, pdf = req("GET", doc_path(html))
    check(st == 200 and pdf.startswith(b"%PDF-") and "Alpha" in pdf_text(pdf) and "32" in pdf_text(pdf), "xlsx rendered")
    st, h, html = open_frame("pdf")
    st, h, pdf = req("GET", doc_path(html))
    check(st == 200 and pdf == FILES["pdf"]["content"], "PDF passed through unchanged")
    st, h, html = open_frame("notpdf")
    st, h, body = req("GET", doc_path(html))
    check(st == 200 and h.get("Content-Type", "").startswith("text/html") and b"not a PDF" in body, "fake PDF refused")

    print("== hostile documents")
    for fid, what in (("html", "HTML named .docx"), ("random", "random bytes named .docx")):
        st, h, html = open_frame(fid)
        st, h, body = req("GET", doc_path(html))
        check(h.get("Content-Type", "").startswith("text/html") and b"does not match its type" in body,
              "%s refused before LibreOffice" % what)
    st, h, html = open_frame("zipjunk")
    st, h, body = req("GET", doc_path(html))
    check(h.get("Content-Type", "").startswith("text/html") and b"could not be displayed" in body, "broken ZIP: conversion error page")
    st, h, html = open_frame("extimg")
    st, h, pdf = req("GET", doc_path(html))
    check(st == 200 and pdf.startswith(b"%PDF-") and "external image below" in pdf_text(pdf), "docx with a linked image rendered")
    time.sleep(1)
    check(probe_hits == [], "LibreOffice fetched no external resource (probe hits: %s)" % probe_hits)

    print("== refused requests")
    st, h, _ = req("GET", "/oo/view?WOPISrc=" + urllib.parse.quote(wopisrc("hello"), safe=""))
    check(st == 405 and h.get("Allow") == "POST", "GET on the frame URL: 405")
    st, _, _ = open_frame("hello", token="")
    check(st == 400, "no access token: 400")
    st, _, _ = open_frame("hello", ctype="application/json")
    check(st == 415, "not a form post: 415")
    st, _, _ = open_frame("hello", token="wrong")
    check(st == 403, "host refuses the token (401): 403")
    st, _, _ = open_frame("hello", src="http://evil.example.com/wopi/files/hello")
    check(st == 403, "WOPISrc host not allowed: 403")
    st, _, _ = open_frame("hello", src="http://2130706433:%d/wopi/files/hello" % MOCK_PORT)
    check(st == 400, "decimal-IP WOPISrc: 400")
    st, _, _ = open_frame("hello", extra_q="&wopisrc=" + urllib.parse.quote("http://127.0.0.1:1/x", safe=""))
    check(st == 400, "two different WOPISrc values: 400")
    st, _, _ = open_frame("hello", ttl=str(int(time.time() * 1000) - 1000))
    check(st == 401, "expired access_token_ttl: 401")
    st, _, _ = open_frame("exe")
    check(st == 415, "unsupported extension: 415")
    st, _, _ = open_frame("big")
    check(st == 413, "Size above MaxFileSizeMB: 413")
    st, _, _ = open_frame("noprint")
    check(st == 403, "DisablePrint document refused: 403")
    st, _, _ = open_frame("dup")
    check(st == 502, "CheckFileInfo with duplicate members refused")
    st, _, _ = open_frame("nosize")
    check(st == 502, "CheckFileInfo without Size refused")
    st, h, html = open_frame("evilclose")
    check(st == 200 and b"javascript:" not in html and b'class="close"' not in html, "javascript: CloseUrl dropped")
    st, _, body = req("GET", "/oo/s/" + "A" * 43 + "/view.pdf")
    check(st == 404 and b"expired" in body, "unknown session: 404")
    st, _, _ = req("GET", "/oo/s/short/view.pdf")
    check(st == 404, "malformed session path: 404")
    st, _, _ = req("POST", "/oo/view?WOPISrc=x", b"a" * 70000, {"Content-Type": "application/x-www-form-urlencoded"})
    check(st == 413, "oversized form body: 413")
    st, _, _ = req("DELETE", "/hosting/discovery")
    check(st == 405, "other methods: 405")

    viewer_checks()

    print("== concurrency")
    st, h, html = open_frame("conc")
    p = doc_path(html)
    with ThreadPoolExecutor(6) as ex:
        res = list(ex.map(lambda _: req("GET", p), range(6)))
    check(all(r[0] == 200 and r[2].startswith(b"%PDF-") for r in res) and len({r[2] for r in res}) == 1,
          "6 parallel requests for one document get the same PDF")
    check(getfile_calls.get("conc") == 1, "... from a single GetFile/conversion (%s)" % getfile_calls.get("conc"))
    with ThreadPoolExecutor(8) as ex:
        res = list(ex.map(lambda _: open_frame("hello")[0], range(16)))
    check(all(s == 200 for s in res), "16 frame requests on 8 threads")

    print("== start-up warnings for the switches that weaken the server")
    switch_checks(tmp)

    print("== random numbers: the entropy daemon, and the operating system's generator behind it")
    entropyd_checks(tmp)

    print("== OneNote in discovery (EnableOneNote)")
    onenote_checks(tmp)
    print("== OneNote edited (EnableOneNoteEditing)")
    onenote_edit_checks(tmp)

    diag_checks(tmp)

    policy_checks(tmp)

    gate_checks(tmp)
    timeout_checks(tmp)
    fonts_checks(tmp)
    ownfonts_checks(tmp)
    webfonts_checks(tmp)

    print("== edit: WOPI write protocol (lock + PutFile)")
    write_checks(tmp)

    print("== edit: in-browser editing (edit session, mock worker)")
    edit_checks(tmp)
    print("== the editor's protocol: state of the view, values, text, tiles in bands")
    protocol_checks()
    print("== a view offers the host's edit page where the document can be edited")
    host_edit_checks(tmp)

    print("== edit: co-authoring (two editors, one document)")
    coauth_checks()

    print("== edit: two servers of a farm, one document (the host's lock decides)")
    farm_checks()

    print("== edit: the id of the host lock")
    lockid_checks(tmp)

    print("== languages: the browser's, from the language DLLs")
    lang_checks(tmp)

    print("== edit: keeping the host lock, saving unasked")
    keepalive_checks(tmp)
    leave_checks()

    print("== edit: one document does not hold up another")
    stall_checks()

    print("== edit: crash recovery, worker deadlines, input allowlist (mock failure modes)")
    recovery_checks(tmp)

    print("== present: Skype for Business broadcast (presenter drives, attendee follows)")
    bcast_checks()

    print("== edit: REAL LibreOffice worker (tiles, typing, co-authoring, save)")
    real_edit_checks()
    real_docm_checks()
    print("== edit: REAL LibreOffice worker that reports no changed areas (as on Windows)")
    deaf_checks(tmp)
    deaf_read_checks()
    real_docm_checks(DEAF_PORT, "realdocmdeaf", "LibreOffice as on Windows")
    print("== edit: a workbook, with the REAL LibreOffice worker")
    real_sheet_checks(tmp)
    real_deck_checks(tmp)
    deck_ribbon_checks(tmp)
    deck_browser_checks()
    deck_ribbon_browser_checks()

    print("== the reading view of a text, with LibreOffice")
    reading_checks(tmp)
    book_read_checks(tmp)
    slides_checks(tmp)
    slides_browser_checks()

    print("== workbooks where LibreOffice draws none (LibreOffice 25.8+ on Windows)")
    blank_checks(tmp)

    print("== warm workers: LibreOffice started before a document needs it")
    warm_checks(tmp)

    soak_checks(tmp)

    print("== browser (Chromium)")
    browser_checks()

UUID4 = r"[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}"

def warm_checks(tmp):
    """Warm workers (app.c, "warm workers"): LibreOffices started before a
    document needs them, each with a job directory and a profile of its own,
    waiting for the frame that names their document (wframe.h, WF_OPEN). A
    document takes one and loads at once, and another is started in its
    place. Measured against a server without them: the time from the
    editor's load request to the loaded document."""
    caps = {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True, "SupportsGetLock": True}
    for i in range(16):
        FILES["warm%d" % i] = {"name": "Warm %d.docx" % i, "content": HELLO, "extra": dict(caps)}
        LOCKS["warm%d" % i] = ""
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}

    def start(name, **over):
        data = os.path.join(tmp, "data-" + name)
        env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(WARM_PORT), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % WARM_PORT,
                   WOPI_DATA_DIR=data, WOPI_EDITING="1", WOPI_TICK_MS="500")
        env.update(over)
        os.makedirs(data, exist_ok=True)
        path = os.path.join(tmp, "%s.log" % name)
        lf = open(path, "w")
        p = server_start(name, env, lf, path)
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", WARM_PORT), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        return p, lf, path, data

    def notes(data):
        # the progress note of each worker of the server (lokworker.c,
        # prog_write): <job>/profile.err, what it is doing now and how long
        # what it did before took
        jobs = os.path.join(data, "jobs")
        out = {}
        for j in (os.listdir(jobs) if os.path.isdir(jobs) else []):
            try:
                with open(os.path.join(jobs, j, "profile.err"), encoding="utf-8", errors="replace") as f:
                    out[j] = f.read()
            except OSError:
                out[j] = ""
        return out

    def waiting(data):
        return [j for j, t in notes(data).items() if t.startswith("waiting for its document")]

    def wait_for(pred, secs):
        t0 = time.time()
        while not pred() and time.time() - t0 < secs:
            time.sleep(0.2)
        return pred()

    def logged(path, what):
        # the lines of a server's log that have `what` in them
        with open(path, encoding="utf-8", errors="replace") as f:
            return [l.rstrip("\n") for l in f if what in l]

    def warm_pids(data):
        # the processes in warm mode whose profile is in this server's data
        found = []
        for pid in os.listdir("/proc"):
            if not pid.isdigit():
                continue
            try:
                with open("/proc/%s/cmdline" % pid, "rb") as f:
                    a = f.read().split(b"\0")
            except OSError:
                continue
            if len(a) >= 5 and a[0].endswith(b"lokworker") and a[3] == b"warm" and a[2].startswith(data.encode()):
                found.append(int(pid))
        return found

    def open_edit(fid):
        st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe=""), form, hdr,
                          port=WARM_PORT)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        b = "/oo/s/" + m.group(1).decode() if m else "/oo/s/none"
        t0 = time.time()
        st, _, body = req("POST", b + "/load", b"", hdr, port=WARM_PORT)
        took = time.time() - t0
        try:
            j = json.loads(body)
        except ValueError:
            j = {}
        return b, j, took

    def started_ms(text):
        m = re.search(r"LibreOffice started in (\d+) ms", text)
        return int(m.group(1)) if m else None

    # The worker's own check of the frame that names its document
    # (lokworker.c, warm_open): a file of its job directory, nothing else -
    # whoever sends the frame. A warm worker is started here by hand, as the
    # service starts one (posix_plat.c, plat_edit_start), and sent frames.
    def wf_open(path_bytes):
        payload = struct.pack(">I", len(path_bytes)) + path_bytes
        return struct.pack(">I", 1 + len(payload)) + b"O" + payload

    def warm_by_hand(frame, load=False):
        job = tempfile.mkdtemp(prefix="warmjob-", dir=tmp)
        prof = os.path.join(job, "profile")
        doc = os.path.join(job, "in.docx")
        with open(doc, "wb") as f:
            f.write(HELLO)
        w = subprocess.Popen([os.path.join(BUILD, "lokworker"), "/usr/lib/libreoffice/program", prof, "warm", "-"],
                             stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        note = os.path.join(job, "profile.err")

        def note_text():
            try:
                with open(note, encoding="utf-8", errors="replace") as f:
                    return f.read()
            except OSError:
                return ""
        wait_for(lambda: note_text().startswith("waiting for its document"), 30)
        waited = note_text().startswith("waiting for its document")
        w.stdin.write(frame(job, doc))
        w.stdin.flush()
        if load:
            # the right file: the worker loads it once asked (WF_LOAD)
            w.stdin.write(struct.pack(">I", 1) + b"L")
            w.stdin.flush()
            hdr4 = w.stdout.read(4)
            n = struct.unpack(">I", hdr4)[0] if len(hdr4) == 4 else 0
            reply = w.stdout.read(n)[:1] if n else b""
            w.stdin.close()
            rc = w.wait(30)
            return waited, rc, reply, note_text()
        try:
            rc = w.wait(30)
        except subprocess.TimeoutExpired:
            w.kill()
            rc = w.wait()
        return waited, rc, b"", note_text()

    good = warm_by_hand(lambda job, doc: wf_open(doc.encode()), load=True)
    check(good[0] and good[2] == b"l",
          "a warm worker started by hand waits, and loads the file of its job directory it is named (%s)" % good[2])
    refused = []
    for what, fr in (("a file of another directory", lambda job, doc: wf_open(b"/etc/passwd")),
                     ("the job directory itself", lambda job, doc: wf_open((job + "/").encode())),
                     ("a way out of it", lambda job, doc: wf_open((job + "/../x.docx").encode())),
                     ("a name in a subdirectory", lambda job, doc: wf_open((job + "/user/x.docx").encode())),
                     ("..", lambda job, doc: wf_open((job + "/..").encode())),
                     (".", lambda job, doc: wf_open((job + "/.").encode())),
                     ("a directory that only begins like it", lambda job, doc: wf_open((job + "x/in.docx").encode())),
                     ("a file of another job directory, of a name as long",
                      lambda job, doc: wf_open((job[:-1] + ("b" if job[-1] == "a" else "a") + "/in.docx").encode())),
                     ("a longer path than a frame may carry",
                      lambda job, doc: wf_open((job + "/" + "a" * 4100).encode())),
                     ("another frame first", lambda job, doc: struct.pack(">I", 1) + b"L"),
                     ("another frame with the path of the document", lambda job, doc: b"L".join(
                         [wf_open(doc.encode())[:4], wf_open(doc.encode())[5:]])),
                     ("a path followed by more",
                      lambda job, doc: struct.pack(">I", 1 + 4 + len(doc) + 1) + b"O" + struct.pack(">I", len(doc)) +
                      doc.encode() + b"!")):
        waited, rc, _, note_text = warm_by_hand(fr)
        if not (waited and rc == 10 and "loading the document" not in note_text):
            refused.append("%s: rc %s, %s" % (what, rc, note_text[:80]))
    check(not refused, "it opens nothing else: another directory, the job directory itself, a way out of it, a "
          "subdirectory, '.', '..', a directory that only begins like it, another job directory, a path too long, "
          "another frame first - with the path or without -, a frame with more than the path - each ends the worker "
          "with WX_ARGS before LibreOffice is given a file %s"
          % refused)

    # a server without warm workers: the time a document takes to open
    p, lf, path, data = start("warm-cold", WOPI_WARM="0", WOPI_WARM_PCT="0")
    time.sleep(1.0)
    check(not warm_pids(data) and not notes(data), "WarmWorkers 0 and WarmWorkersPercent 0: no LibreOffice is started "
          "before a document needs it")
    b, j, cold = open_edit("warm0")
    cold_note = list(notes(data).values())
    check(j.get("ok"), "without warm workers the document opens, in %.2f s - %s" % (cold, (cold_note or [""])[0][:160]))
    # how a document was opened is a line of the log (from 1.0.2030):
    # here by a worker started for it, and why, with the times
    said = logged(path, "document opened for")
    check(len(said) == 1 and said[0].startswith("[INFO] ") and re.search(
              r"document opened for editing: docx, by a worker started for it: no warm workers are kept; download "
              r"\d+ ms, worker started in \d+ ms, next warm worker started in \d+ ms, document loaded \d+ ms after "
              r"its worker's start began", said[0]) is not None,
          "the log says how it was opened: by a worker started for it, that no warm workers are kept, and what "
          "the open spent its time on %s" % said)
    req("POST", b + "/close", b"", port=WARM_PORT)
    server_stop(p)
    lf.close()

    # the same with warm workers: three started with the server
    p, lf, path, data = start("warm-pool", WOPI_WARM="3", WOPI_WARM_PCT="10")
    check(wait_for(lambda: len(warm_pids(data)) == 3, 10) and len(notes(data)) == 3,
          "WarmWorkers 3: three workers are started with the server, each with a job directory of its own %s"
          % sorted(notes(data)))
    ready = wait_for(lambda: len(waiting(data)) == 3, 60)
    starts = [started_ms(t) for t in notes(data).values()]

    def rss_mb(pid):
        # what a waiting LibreOffice holds in memory: LibreOfficeKit runs in
        # the worker's process, so the worker's resident set is LibreOffice's
        try:
            with open("/proc/%d/status" % pid) as f:
                for line in f:
                    if line.startswith("VmRSS:"):
                        return int(line.split()[1]) // 1024
        except OSError:
            pass
        return None
    check(ready, "each starts LibreOffice and then waits for its document (LibreOffice started in %s ms; each "
          "holds %s MB)" % (starts, [rss_mb(x) for x in warm_pids(data)]))
    before = set(warm_pids(data))
    waited = set(waiting(data))
    b1, j1, warm = open_edit("warm1")
    check(j1.get("ok") and warm < cold,
          "a document takes a warm worker and opens in %.2f s, against %.2f s without (LibreOffice started in %s ms "
          "beforehand)" % (warm, cold, starts))
    serving = [jb for jb, t in notes(data).items() if t.startswith("serving its edit session")]
    check(len(serving) == 1 and serving[0] in waited and set(warm_pids(data)) >= before and
          "its document named" in notes(data)[serving[0]],
          "the document's worker is one of the warm ones - its job directory is one that waited, its process one "
          "that was started warm, and its note says it waited for the document")
    said = logged(path, "document opened for")
    check(len(said) == 1 and re.search(
              r"document opened for editing: docx, by a warm worker that had waited \d+ s, 2 more waiting \[the "
              r"worker: waiting for its document \(a warm worker\), begun \d+ ms after its start; before that: "
              r"library loaded in \d+ ms, LibreOffice started in \d+ ms\]; download \d+ ms, next warm worker "
              r"started in \d+ ms, document loaded \d+ ms after it was named", said[0]) is not None,
          "the log says so: by a warm worker, how long it had waited, how many wait still, what the worker's own "
          "note says of LibreOffice's start, and the times of the open %s" % said)
    check(wait_for(lambda: len(waiting(data)) == 3, 60),
          "another is started in its place: three wait again (%d waiting, %d serving)"
          % (len(waiting(data)), len(serving)))
    # typing and saving through a worker that began warm
    for ch in "WARM":
        req("POST", b1 + "/input", ("t=k&a=0&b=%d&c=0" % ord(ch)).encode(), hdr, port=WARM_PORT)
        req("POST", b1 + "/input", ("t=k&a=1&b=%d&c=0" % ord(ch)).encode(), hdr, port=WARM_PORT)
    st, _, body = req("POST", b1 + "/save", b"", port=WARM_PORT)
    saved = puts.get("warm1", b"")
    check(st == 200 and saved[:2] == b"PK" and "WARM" in docx_text_bytes(saved),
          "what is typed is saved, as with a worker started for the document")
    # a warm worker that has died while it waited is passed by
    victim = None
    for jb in waiting(data):
        for pid in warm_pids(data):
            with open("/proc/%d/cmdline" % pid, "rb") as f:
                if jb.encode() in f.read():
                    victim = pid
    if victim:
        os.kill(victim, 9)                       # SIGKILL
    b2, j2, t2 = open_edit("warm2")
    check(victim and j2.get("ok"), "a warm worker that died while it waited is passed by: the next document still "
          "opens (%.2f s)" % t2)
    req("POST", b1 + "/close", b"", port=WARM_PORT)
    req("POST", b2 + "/close", b"", port=WARM_PORT)
    check(wait_for(lambda: len(waiting(data)) == 3 and len(notes(data)) == 3, 60),
          "with the documents closed and once a minute's housekeeping has run: three wait, nothing else is left "
          "(%d job directories)" % len(notes(data)))
    server_stop(p)
    lf.close()
    # ... and is in the log, with what it left as its note: up to 1.0.2020
    # it was put away without a word, and a server on which no warm worker
    # lives to be taken could not be told from one they do not help
    died = logged(path, "a warm worker ended while it waited")
    said = logged(path, "document opened for")
    check(len(died) == 1 and died[0].startswith("[WARN] ") and re.search(
              r"a warm worker ended while it waited, found \d+ s after its start; the worker says: waiting for its "
              r"document \(a warm worker\), begun \d+ ms after its start", died[0]) is not None,
          "the log has the warm worker that died, as a warning, with how long it had lived and its last note %s"
          % died)
    check(len(said) == 2 and "by a warm worker that had waited" in said[1],
          "and the document opened after it has its line as well: by one of the warm workers that lived %s"
          % said[1:])
    check(not warm_pids(data) and not notes(data),
          "the service stops: its warm workers end, and their job directories are gone")

    # the share of the documents: one, and half of the documents open
    p, lf, path, data = start("warm-share", WOPI_WARM="1", WOPI_WARM_PCT="50")
    check(wait_for(lambda: len(waiting(data)) == 1, 60), "WarmWorkers 1: one waits")
    opened = [open_edit("warm%d" % i)[0] for i in (3, 4, 5)]
    check(wait_for(lambda: len(waiting(data)) == 2, 60),
          "three documents open and WarmWorkersPercent 50: two wait (half of three, rounded up)")
    for b in opened:
        req("POST", b + "/close", b"", port=WARM_PORT)
    check(wait_for(lambda: len(waiting(data)) == 1 and len(warm_pids(data)) == 1, 60),
          "the documents closed: the housekeeping ends the one beyond the number - one waits")
    server_stop(p)
    lf.close()

    # Many at once: six users open and close documents at the same time
    # while the pool is taken from, refilled, and trimmed by a tick every
    # 200 ms - warm_take, warm_fill and warm_trim under g_warm_mtx, against
    # the document table's locks and against each other.
    p, lf, path, data = start("warm-busy", WOPI_WARM="2", WOPI_WARM_PCT="25", WOPI_TICK_MS="200")
    wait_for(lambda: len(waiting(data)) == 2, 60)

    def user(i):
        opened = []
        for _ in range(4):
            b, j, _ = open_edit("warm%d" % (8 + i))
            opened.append(bool(j.get("ok")))
            req("POST", b + "/close", b"", port=WARM_PORT)
        return opened
    with ThreadPoolExecutor(6) as ex:
        results = list(ex.map(user, range(6)))
    check(all(all(r) for r in results) and p.poll() is None,
          "six users open and close a document four times each, at once, while the pool is refilled and trimmed: "
          "every open works and the server stays up %s" % results)
    check(wait_for(lambda: len(waiting(data)) == 2 and len(warm_pids(data)) == 2 and len(notes(data)) == 2, 60),
          "afterwards two wait, and nothing else is left - no worker, no job directory (%d, %d)"
          % (len(warm_pids(data)), len(notes(data))))
    server_stop(p)
    lf.close()

    # the reading view takes warm workers too
    p, lf, path, data = start("warm-read", WOPI_WARM="2", WOPI_WARM_PCT="0", WOPI_READING="2", WOPI_EDITING="0")
    check(wait_for(lambda: len(waiting(data)) == 2, 60), "a server with the reading view and without editing has its "
          "warm workers")
    st, h, html = req("POST", "/oo/view?WOPISrc=%s" % urllib.parse.quote(wopisrc("warm6"), safe=""), form, hdr,
                      port=WARM_PORT)
    m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
    b = "/oo/s/" + m.group(1).decode() if m else "/oo/s/none"
    st, _, body = req("POST", b + "/load", b"", hdr, port=WARM_PORT)
    check(st == 200 and json.loads(body).get("ok") and wait_for(lambda: len(waiting(data)) == 2, 60) and
          len([t for t in notes(data).values() if t.startswith("serving")]) == 1,
          "a text in the reading view is opened by a warm worker, and another takes its place")
    server_stop(p)
    lf.close()

def server_log(tmp):
    with open(os.path.join(tmp, "server.log"), "rb") as f:
        return f.read().decode("utf-8", "replace")

def page_ref(html):
    m = re.search(rb'<p class="ref">Reference for the administrator: <code>(' + UUID4.encode() + rb')</code></p>', html)
    return m.group(1).decode() if m else None

def diag_checks(tmp):
    with open(os.path.join(HERE, "..", "src", "common", "version.h")) as f:
        ver = re.search(r'#define\s+WOPI_VERSION_STR\s+"([^"]+)"', f.read()).group(1)

    print("== what a WOPI call carries")
    FILES["hdrs"] = {"name": "Headers.docx", "content": HELLO}
    del wopi_seen[:]
    st, _, html = open_frame("hdrs")
    st2, _, pdf = req("GET", doc_path(html))
    seen = [h for m, fid, h in wopi_seen if fid == "hdrs"]
    check(st == 200 and st2 == 200 and len(seen) == 2, "CheckFileInfo and GetFile reached the host (%d requests)" % len(seen))
    check(all(h.get("Authorization") == "Bearer " + TOKEN for h in seen),
          "Authorization: Bearer <token> on both, beside the token in the URL (MS-WOPI 2.2.1)")
    # The token goes into that header as it is: one with a CR LF in it would
    # end it and begin a header of the sender's choosing, signed with this
    # server's proof key (security review 2026-12-20, finding 1). A Bearer
    # token has letters, digits, - . _ ~ + / and a closing "=" (RFC 6750);
    # anything else is refused before the host is asked - and a token of
    # every character it may have is taken.
    bad_tokens = [("abc\r\nX-Injected: LOCK", "byte 4 of 21 is 0x0d"),
                  ("abc\nX-Injected: 1", "byte 4 of 17 is 0x0a"),
                  ("abc def", "byte 4 of 7 is 0x20"),
                  ("ab\u00fcc", "byte 3 of 5 is 0xc3"),
                  ("ab%cd", "byte 3 of 5 is 0x25"),
                  ("ab=cd", "byte 3 of 5 is 0x3d"),
                  ("===", "nothing before its closing \"=\"")]
    del wopi_seen[:]
    got = [open_frame("hdrs", token=t)[0] for t, _ in bad_tokens]
    log_tok = server_log(tmp)
    missing = [w for _, w in bad_tokens if "access token refused: not a Bearer token (RFC 6750): " + w not in log_tok]
    check(got == [400] * len(bad_tokens) and not wopi_seen and not missing,
          "a token with a CR or LF, a space, a byte beyond ASCII, a %%, an \"=\" before its end, or nothing but \"=\" "
          "is refused with 400 and a line in the log, before the host is asked %s %s %d" % (got, missing, len(wopi_seen)))
    odd = "eyJhbGciOi.J9-_~+/AZaz09=="
    USER_TOKENS[odd] = ("u9", "Test User")
    st_odd = open_frame("hdrs", token=odd)[0]
    seen_odd = [h for m, fid, h in wopi_seen if fid == "hdrs"]
    check(st_odd == 200 and seen_odd and seen_odd[0].get("Authorization") == "Bearer " + odd and
          not any("X-Injected" in h for _, _, h in wopi_seen),
          "a token of every character a Bearer token may have reaches the host as it is (%s)" % st_odd)
    check(all(h.get("X-WOPI-ClientVersion") == ver for h in seen), "X-WOPI-ClientVersion names the build (%s)" % ver)
    corr = [h.get("X-WOPI-CorrelationId", "") for h in seen]
    check(all(re.fullmatch(UUID4, c) for c in corr) and corr[0] != corr[1],
          "X-WOPI-CorrelationId: a random UUID, one per request of the browser")
    log = server_log(tmp)
    check(re.search(r"\[INFO\] document ready: docx, %d bytes, download \d+ ms, conversion \d+ ms \[ref %s\]"
                    % (len(HELLO), re.escape(corr[1])), log) is not None,
          "the log says how long download and conversion took, under the id the host saw")
    check(re.search(r"\[INFO\] 127\.0\.0\.1 POST /oo/view 200 \d+ ms \[ref %s\]" % re.escape(corr[0]), log) is not None,
          "the request line carries the duration and the same reference")

    print("== a document that names fonts the server does not have")
    # two names no machine has a font for. LibreOffice draws the text with
    # another font and says nothing - the log line is where it shows
    FILES["nofont"] = {"name": "Fonts.docx",
                       "content": docx(font_para("WOPI Nonexistent Sans", "set in a font that is not there") +
                                       font_para("Noch Eine Schrift 55 Roman", "and in a second one"))}
    del wopi_seen[:]
    st, _, html = open_frame("nofont")
    st2, _, pdf = req("GET", doc_path(html))
    corr = [h.get("X-WOPI-CorrelationId", "") for m, fid, h in wopi_seen if fid == "nofont"]
    check(st == 200 and st2 == 200 and pdf.startswith(b"%PDF-") and "set in a font that is not there" in pdf_text(pdf),
          "the document is shown all the same")
    line = [l for l in server_log(tmp).splitlines() if len(corr) == 2 and corr[1] in l and "document ready" in l]
    m = line and re.fullmatch(r"\[INFO\] document ready: docx, \d+ bytes, download \d+ ms, conversion \d+ ms; "
                              r"fonts LibreOffice did not find: (.*) \[ref %s\]" % re.escape(corr[1]), line[0])
    check(len(line) == 1 and m is not None and
          sorted(m.group(1).split(", ")) == ['"Noch Eine Schrift 55 Roman"', '"WOPI Nonexistent Sans"'],
          "its log line names the fonts LibreOffice did not find - and the one before it, for a document that "
          "names none, has no such part %s" % line)
    check(not any(f.endswith((".fonts", ".err")) for _, _, fs in os.walk(os.path.join(tmp, "data")) for f in fs),
          "what the worker wrote for that is gone from the job directory")

    print("== a host that fails says why, and the page says where to look")
    FILES["boom"] = {"name": "Boom.docx", "content": HELLO,
                     "fail": (500, {"X-WOPI-ServerError": "disk on fire \x1b[31mred\x1b[0m\tend",
                                    "X-WOPI-MachineName": "MOCK-WFE-2",
                                    "SPRequestGuid": "0f3e2ba1-4c55-4e8b-9b1d-2a6c00d1e7f4"})}
    del wopi_seen[:]
    st, h, html = open_frame("boom")
    ref = page_ref(html)
    check(st == 502 and b"<h1>Document library error</h1>" in html and
          b"The document library answered with an error (HTTP 500)." in html,
          "an error status of the host is not shown as \"unavailable\": the page names the status")
    check(ref is not None and b"disk on fire" not in html and b"MOCK-WFE-2" not in html,
          "the page carries a reference, and nothing of what the host said")
    check(len(wopi_seen) == 1 and wopi_seen[0][2].get("X-WOPI-CorrelationId") == ref,
          "that reference is the X-WOPI-CorrelationId the host received")
    log = server_log(tmp)
    line = [l for l in log.splitlines() if ref and ref in l and "CheckFileInfo failed" in l]
    check(len(line) == 1 and line[0] == "[WARN] CheckFileInfo failed: unexpected status (HTTP 500 from http://127.0.0.1:%d); "
          "host says: disk on fire ?[31mred?[0m?end; answered by MOCK-WFE-2; SharePoint correlation "
          "0f3e2ba1-4c55-4e8b-9b1d-2a6c00d1e7f4 [ref %s]" % (MOCK_PORT, ref),
          "one log line under that reference: status, host, the host's own words (made harmless), its server, "
          "and the correlation id SharePoint's log is searched by %s" % line)
    # a host that says the signature did not verify (SharePoint's words when
    # it holds an older proof key, or sees another URL than was signed):
    # the line says what was signed and what to do - and not the token
    FILES["badproof"] = {"name": "Proof.docx", "content": HELLO,
                         "fail": (500, {"X-WOPI-ServerError": "Verifying signature failed"})}
    st, _, html = open_frame("badproof")
    ref = page_ref(html)
    line = [l for l in server_log(tmp).splitlines() if ref and ref in l and "CheckFileInfo failed" in l]
    want = (r"\[WARN\] CheckFileInfo failed: unexpected status \(HTTP 500 from http://127\.0\.0\.1:%d\); "
            r"host says: Verifying signature failed; the host checks this server's signature with the public key "
            r"it read from discovery when it was connected - no longer the right one after this server was "
            r"installed anew or its proof keys were rotated twice\. On a SharePoint server: Update-SPWOPIProofKey\. "
            r"If that does not help, compare with the host's log what was signed: the URL "
            r"'HTTP://127\.0\.0\.1:%d/WOPI/FILES/BADPROOF\?ACCESS_TOKEN=' followed by the token \(%d bytes\), "
            r"and the time stamp \d{18} \[ref %s\]" % (MOCK_PORT, MOCK_PORT, len(TOKEN), re.escape(ref or "")))
    check(st == 502 and len(line) == 1 and re.fullmatch(want, line[0]) is not None,
          "a host that rejects the signature: the log says what was signed and what to do on the host %s" % line)
    check(b"Update-SPWOPIProofKey" not in html and b"signature" not in html.lower(),
          "and the page says none of it")
    # the other three ways CheckFileInfo fails, each told apart
    st, _, html = open_frame("nosize")
    check(st == 502 and b"<h1>Document library error</h1>" in html and b"an answer that this server cannot use" in html and
          page_ref(html), "an answer that is not CheckFileInfo: its own message")
    st, _, html = open_frame("x", src="http://127.0.0.1:1/wopi/files/x")
    check(st == 502 and b"<h1>Document library unavailable</h1>" in html and b"could not be reached" in html and
          page_ref(html), "no connection: \"unavailable\", as before")
    ref = page_ref(html)
    log = server_log(tmp)
    check(any(ref in l and "WOPI host not reachable" in l and "(no answer from http://127.0.0.1:1)" in l
              for l in log.splitlines()), "... and the log line says that no answer came, and from where")

    print("== a failed conversion can be traced")
    st, _, html = open_frame("zipjunk")
    st, _, body = req("GET", doc_path(html))
    ref = page_ref(body)
    check(b"could not be displayed" in body and ref is not None, "the failure page carries a reference")
    st, _, again = req("GET", doc_path(html))
    check(page_ref(again) == ref, "... the same one when the page is asked for again")
    log = server_log(tmp)
    line = [l for l in log.splitlines() if ref and ref in l and "conversion failed" in l]
    check(len(line) == 1 and "worker exit code 14: LibreOffice could not load the document; the worker says: "
          "document not loaded: " in line[0] and '"ProductName": "LibreOffice"' in line[0] and
          re.search(r" after \d+ ms \[ref ", line[0]) is not None,
          "the log line under it: the exit code in words, LibreOffice's own reason and version, the time it took")
    check(not any(f.endswith(".err") for _, _, fs in os.walk(os.path.join(tmp, "data")) for f in fs),
          "the worker's note is gone from the job directory")

    print("== text from outside cannot add lines to the log")
    FILES["forge"] = {"name": "x\n[ERROR] forged: all is lost\r\n.docx", "content": HTML_AS_DOCX}
    st, _, html = open_frame("forge")
    st, _, body = req("GET", doc_path(html))
    log = server_log(tmp)
    check(b"does not match its type" in body and "?[ERROR] forged: all is lost??.docx" in log and
          not any(l.startswith("[ERROR] forged") for l in log.splitlines()),
          "a file name with line breaks stays on the line that reports it")

    print("== behind a reverse proxy: the log says who asked, and through whom")
    def who(path, fwd=None):
        req("GET", path, headers={"X-Forwarded-For": fwd} if fwd is not None else None)
        return [l for l in server_log(tmp).splitlines() if (" GET " + path + " ") in l]
    lines = who("/proxied-1", "203.0.113.7")
    check(len(lines) == 1 and lines[0].startswith("[INFO] 203.0.113.7 via 127.0.0.1 GET /proxied-1 404 "),
          "X-Forwarded-For is shown as the source, followed by 'via' and the address the request came from %s" % lines)
    lines = who("/proxied-2", "2001:DB8::7,  [2001:db8::8]:443 ,198.51.100.2:4711")
    check(len(lines) == 1 and
          lines[0].startswith("[INFO] 2001:db8::7, 2001:db8::8, 198.51.100.2 via 127.0.0.1 GET /proxied-2 404 "),
          "a chain of proxies: every address, without ports and brackets %s" % lines)
    lines = who("/proxied-3", "10.0.0.1, 10.0.0.2, 10.0.0.3, 10.0.0.4, 10.0.0.5")
    check(len(lines) == 1 and
          lines[0].startswith("[INFO] ..., 10.0.0.2, 10.0.0.3, 10.0.0.4, 10.0.0.5 via 127.0.0.1 GET /proxied-3 404 "),
          "of a long chain the last four, which the nearest proxies wrote %s" % lines)
    lines = who("/proxied-4", "nobody [ERROR] forged: all is lost")
    check(len(lines) == 1 and lines[0].startswith("[INFO] ? via 127.0.0.1 GET /proxied-4 404 ") and
          "forged" not in lines[0],
          "a header that is not a list of addresses is not shown: '?' stands for it %s" % lines)
    # two lines of the name, as a proxy sends that adds its own line to the
    # one it found: one list, in the order of the lines
    with socket.create_connection(("127.0.0.1", SRV_PORT), timeout=10) as sk:
        sk.sendall(b"GET /proxied-6 HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Forwarded-For: 203.0.113.7\r\n"
                   b"Accept: */*\r\nx-forwarded-for: 198.51.100.2\r\nConnection: close\r\n\r\n")
        while sk.recv(4096):
            pass
    lines = [l for l in server_log(tmp).splitlines() if " GET /proxied-6 " in l]
    check(len(lines) == 1 and lines[0].startswith("[INFO] 203.0.113.7, 198.51.100.2 via 127.0.0.1 GET /proxied-6 404 "),
          "two X-Forwarded-For lines are one list: the proxy's own line is not left out %s" % lines)
    lines = who("/proxied-5")
    check(len(lines) == 1 and lines[0].startswith("[INFO] 127.0.0.1 GET /proxied-5 404 "),
          "without the header the line is what it always was %s" % lines)

    print("== a flood of Online Viewer requests leaves the hosts' users alone")
    src = q(pub("Report.docx"))
    with ThreadPoolExecutor(16) as ex:
        codes = list(ex.map(lambda i: req("GET", "/op/view.aspx?src=" + src)[0], range(600)))
    check(codes.count(200) == 600, "600 viewer requests: every one answered, none refused (%d x 200)" % codes.count(200))
    st, _, html = open_frame("hello")
    check(st == 200 and doc_path(html) is not None, "a user of a WOPI host still gets a session (the table holds 500)")
    st, _, html = viewer(pub("Report.docx"))
    st2, _, pdf = req("GET", doc_path(html))
    check(st == 200 and st2 == 200 and pdf.startswith(b"%PDF-"), "and the viewer itself still works")

    print("== self-test at start")
    beats = {}                              # name -> what /hosting/heartbeats.ashx said, and the log then
    def start(name, **over):
        env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_SELFTEST="1",
                   WOPI_DATA_DIR=os.path.join(tmp, "data-selftest-" + name))
        env.update(over)
        os.makedirs(env["WOPI_DATA_DIR"], exist_ok=True)
        path = os.path.join(tmp, "selftest-%s.log" % name)
        with open(path, "w") as lf:
            p = server_start("self-test " + name, env, lf, path)
            for _ in range(600):
                try:
                    socket.create_connection(("127.0.0.1", SWITCH_PORT), timeout=0.2).close()
                    break
                except OSError:
                    time.sleep(0.1)
            # the test server runs its self-test before it listens: the
            # verdict is in when the port opens
            try:
                st, _, body = req("GET", "/hosting/heartbeats.ashx", port=SWITCH_PORT)
                alive = req("GET", "/hosting/health", port=SWITCH_PORT)[2]
            except OSError:
                st, body, alive = 0, b"", b""
            server_stop(p)
        with open(path) as lf:
            log = lf.read()
        beats[name] = (st, body, alive, [l for l in log.splitlines() if "heartbeats.ashx" in l])
        return [l for l in log.splitlines() if "self-test" in l], env["WOPI_DATA_DIR"]
    # with every restriction on, the self-test also tries the two process
    # mitigations not yet in use (security review 2026-12-20, finding 3)
    TRIAL = (r" Tried as well: the two process mitigations not yet in use \(dynamic code prohibited, strict handle "
             r"checks\) - ")
    lines, data = start("ok")
    check(len(lines) == 1 and re.fullmatch(r"\[INFO\] self-test passed: inside the sandbox LibreOffice converted "
                                           r"the test document in \d+ ms, the test spreadsheet in \d+ ms, the test Excel "
                                           r"workbook in \d+ ms and the test PowerPoint presentation in \d+ ms\." + TRIAL +
                                           r"LibreOffice converted the test document under them too\.",
                                           lines[0]) is not None,
          "a working server says so in one line: a text, a spreadsheet, an Excel workbook and a PowerPoint "
          "presentation, through the real LibreOffice - and whether the two mitigations not yet in use could "
          "join the others %s" % lines)
    check(os.listdir(os.path.join(data, "jobs")) == [], "and leaves nothing behind in the job directory")
    lines, data = start("nolo", WOPI_LO_DIR="/nonexistent/program")
    check(len(lines) == 1 and lines[0].startswith("[ERROR] self-test FAILED: LibreOffice did not convert the test "
          "document: worker exit code 11: LibreOffice could not be loaded from LibreOfficeProgramDir; the worker "
          "says: LibreOffice library not loaded: /nonexistent/program/") and
          lines[0].endswith(". Tried once more, alone and with the same restrictions: it fails the same way. It "
                            "fails with the sandbox restrictions switched off as well, so they are not the cause."),
          "without LibreOffice: an error that names the cause, tried once more, and the sandbox ruled out %s"
          % [l[:90] for l in lines])
    check(os.listdir(os.path.join(data, "jobs")) == [], "nothing left behind there either")
    check(beats["ok"][:3] == (200, b"true", b"true") and beats["ok"][3] == [],
          "after a test that passed /hosting/heartbeats.ashx says true %s" % (beats["ok"],))
    st, body, alive, logged = beats["nolo"]
    check(st == 200 and body == b"false" and alive == b"true",
          "after one that failed it answers false, with 200 as true has it - while /hosting/health, which only "
          "asks whether the service is there, still says true %r" % ((st, body),))
    check(len(logged) == 1 and re.fullmatch(r"\[INFO\] 127\.0\.0\.1 GET /hosting/heartbeats\.ashx 200 \d+ ms",
                                            logged[0]) is not None,
          "and that probe is in the log, like every request that is not told true %s" % logged)
    lines, data = start("nolo-nosb", WOPI_LO_DIR="/nonexistent/program", WOPI_SANDBOX_SIDS="0",
                        WOPI_SANDBOX_MITIGATIONS="0", WOPI_SANDBOX_LOWIL="0")
    check(len(lines) == 1 and lines[0].endswith(". No sandbox restriction is switched on, so none is the cause."),
          "with every restriction off already, the sandbox is not asked %s" % [l[-70:] for l in lines])

    print("== self-test: which restriction is it?")
    # a worker that only "converts": the diagnosis runs it up to six times,
    # and what is tested is which restrictions it is tried under
    # (WOPI_TEST_SANDBOX_BLOCK in posix_plat.c stands for the Windows sandbox)
    fake = os.path.join(tmp, "pdfworker.sh")
    with open(fake, "w") as f:
        f.write("#!/bin/sh\nprintf '%%PDF-1.4\\n' > \"$4\"\n")
    os.chmod(fake, 0o755)
    S, M, L = "SandboxRestrictedSids", "SandboxMitigations", "SandboxLowIntegrity"
    DLL = ("worker exit code 0xc0000142: a DLL failed to initialise - often the process may not use the window "
           "station or desktop")
    HEAD = "[ERROR] self-test FAILED: LibreOffice did not convert the test document: " + DLL
    # the diagnosis begins with the same restrictions once more (1.0.1430)
    AGAIN = ". Tried once more, alone and with the same restrictions: it fails the same way"
    BASE = AGAIN + ". It does convert it with all Sandbox... values set to 0. One restriction at a time: "
    def diagnosis(name, block, expect, what, **over):
        lines, data = start(name, WOPI_WORKER=fake, WOPI_TEST_SANDBOX_BLOCK=block, **over)
        check(lines == [HEAD + expect], "%s %s" % (what, [l[len(HEAD):] for l in lines]))
        check(os.listdir(os.path.join(data, "jobs")) == [], "and every try has cleaned up after itself")
    lines, data = start("off", WOPI_WORKER=fake, WOPI_SANDBOX_SIDS="0", WOPI_SANDBOX_LOWIL="0")
    check(len(lines) == 1 and re.fullmatch(r"\[INFO\] self-test passed: inside the sandbox LibreOffice converted "
                                           r"the test document in \d+ ms, the test spreadsheet in \d+ ms, the test Excel "
                                           r"workbook in \d+ ms and the test PowerPoint presentation in \d+ ms\. "
                                           r"Not tested, because set to 0: " + S + r" \+ " + L + r"\.",
                                           lines[0]) is not None,
          "a test that passes with restrictions switched off says which it did not test %s" % lines)
    lines, data = start("trial", WOPI_WORKER=fake, WOPI_TEST_SANDBOX_BLOCK="trial")
    check(len(lines) == 1 and re.fullmatch(r"\[INFO\] self-test passed: .* presentation in \d+ ms\." + TRIAL +
                                           r"LibreOffice does not convert the test document under them: " +
                                           re.escape(DLL) + r"\.", lines[0]) is not None and
          beats["trial"][:3] == (200, b"true", b"true") and os.listdir(os.path.join(data, "jobs")) == [],
          "a LibreOffice that does not run under the two mitigations not yet in use: the test still passes, and "
          "says why they cannot be switched on %s" % [l[-150:] for l in lines])
    diagnosis("one", "sids",
              BASE + S + " - fails the same way; " + M + " - converts; " + L + " - converts. Two at a time: " +
              M + " + " + L + " - converts. So it runs with " + M + " + " + L + " left on and " + S + " set to 0.",
              "one restriction in the way: named, and the other two are shown to work together")
    diagnosis("two", "sids,mitigations",
              BASE + S + " - fails the same way; " + M + " - fails: worker exit code 0xc0000022: access was denied "
              "while it started; " + L + " - converts. So it runs with " + L + " left on and " + S + " + " + M +
              " set to 0.",
              "two in the way, each for a reason of its own: both named with their reasons")
    diagnosis("all", "sids,mitigations,lowil",
              BASE + S + " - fails the same way; " + M + " - fails: worker exit code 0xc0000022: access was denied "
              "while it started; " + L + " - fails: worker exit code 0xc0000135: a DLL it needs was not found. So it "
              "runs only with all of them set to 0.",
              "all three in the way: nothing can stay on, and the report says so")
    diagnosis("pair", "mitigations+lowil",
              BASE + S + " - converts; " + M + " - converts; " + L + " - converts. Two at a time: " + S + " + " + M +
              " - converts; " + S + " + " + L + " - converts; " + M + " + " + L + " - fails the same way. So it runs "
              "with " + S + " + " + M + " left on and " + L + " set to 0.",
              "two that only fail together: found by trying the pairs")
    diagnosis("triple", "sids+mitigations+lowil",
              BASE + S + " - converts; " + M + " - converts; " + L + " - converts. Two at a time: " + S + " + " + M +
              " - converts; " + S + " + " + L + " - converts; " + M + " + " + L + " - converts. So it runs with any "
              "two of them left on and the third set to 0: it fails only with all three.",
              "only all three together fail, again when tried once more: every pair works, and none is offered "
              "over the others")
    diagnosis("of-two", "sids+mitigations",
              BASE + S + " - converts; " + M + " - converts. So it runs with " + S + " left on and " + M +
              " set to 0.",
              "two configured, which fail together: no pair to try, one of them can stay", WOPI_SANDBOX_LOWIL="0")
    diagnosis("of-two-one", "mitigations",
              BASE + M + " - fails the same way; " + L + " - converts. So it runs with " + L + " left on and " + M +
              " set to 0.",
              "two configured, one in the way", WOPI_SANDBOX_SIDS="0")
    diagnosis("of-one", "lowil",
              AGAIN + ". It does convert it with " + L + " set to 0, so that restriction is what LibreOffice does "
              "not run under on this server.",
              "one configured, and it is the one", WOPI_SANDBOX_SIDS="0", WOPI_SANDBOX_MITIGATIONS="0")

    print("== self-test: the text converts, a spreadsheet does not come back")
    # What happened on the first server: Writer ran, every .xlsx hung, and
    # the test - a text only - passed. A worker that converts everything
    # but one kind of document: for that it writes down where it is, as
    # lokworker does while it runs, and stays.
    def hangs_on(pattern, more=""):
        path = os.path.join(tmp, "hang-%s.sh" % pattern.strip("*."))
        with open(path, "w") as f:
            f.write("#!/bin/sh\ncase \"$3\" in\n%s)\n"
                    "  printf 'loading the document, begun 7 ms after its start; before that: library loaded in 3 ms, "
                    "LibreOffice started in 4 ms%s' > \"$2.err\"\n  sleep 30\n  ;;\nesac\n"
                    "printf '%%%%PDF-1.4\\n' > \"$4\"\n" % (pattern, more))
        os.chmod(path, 0o755)
        return path
    WHERE = ("LibreOffice did not finish in time; the worker says: loading the document, begun 7 ms after its start; "
             "before that: library loaded in 3 ms, LibreOffice started in 4 ms")
    t0 = time.time()
    # five seconds: the shortest time limit a configuration may have
    lines, data = start("sheet", WOPI_WORKER=hangs_on("*.slk"), WOPI_TIMEOUT_S="5")
    check(len(lines) == 1 and re.fullmatch(
              r"\[ERROR\] self-test FAILED: LibreOffice converted the test document in \d+ ms, but not the test "
              r"spreadsheet: " + re.escape(WHERE) + r"\. Tried once more, alone and with the same restrictions: it "
              r"fails the same way\. It fails with the sandbox restrictions switched off as well, so they are not "
              r"the cause\.", lines[0]) is not None,
          "the report says which document, that the one before it converted, where the worker was when its "
          "time was up, and that it hangs again %s" % lines)
    check(time.time() - t0 < 30 and os.listdir(os.path.join(data, "jobs")) == [],
          "three tries, each ended at the time limit and not when the worker gives up; nothing left behind "
          "(%.1f s)" % (time.time() - t0))
    check(beats["sheet"][0] == 200 and beats["sheet"][1] == b"false",
          "and the heartbeat says false %s" % (beats["sheet"][:2],))
    # What happened on Windows Server 2025 (1.0.1430): the spreadsheet hung
    # once, right after the start, and converted when tried again with the
    # same restrictions. A worker that hangs on the first spreadsheet only.
    once = os.path.join(tmp, "hang-once.sh")
    flag = os.path.join(tmp, "hang-once.flag")
    if os.path.exists(flag):
        os.remove(flag)
    with open(once, "w") as f:
        f.write("#!/bin/sh\ncase \"$3\" in\n*.slk)\n  if [ ! -e '%s' ]; then\n    : > '%s'\n"
                "    printf 'loading the document, begun 7 ms after its start; before that: library loaded in 3 ms, "
                "LibreOffice started in 4 ms' > \"$2.err\"\n    sleep 30\n  fi\n  ;;\nesac\n"
                "printf '%%%%PDF-1.4\\n' > \"$4\"\n" % (flag, flag))
    os.chmod(once, 0o755)
    lines, data = start("sheet-once", WOPI_WORKER=once, WOPI_TIMEOUT_S="5")
    check(len(lines) == 1 and re.fullmatch(
              r"\[ERROR\] self-test FAILED: LibreOffice converted the test document in \d+ ms, but not the test "
              r"spreadsheet: " + re.escape(WHERE) + r"\. Tried once more, alone and with the same restrictions, it "
              r"converted: the failure did not repeat, so it says nothing about the restrictions, and none is to be "
              r"switched off for it\.", lines[0]) is not None and os.listdir(os.path.join(data, "jobs")) == [],
          "a spreadsheet that hangs once and converts when tried again: the report says that the failure did not "
          "repeat, and names no restriction to switch off %s" % [l[-260:] for l in lines])
    # the server that was: text and plain spreadsheet convert, the Excel
    # workbook hangs. With the sandbox off, so that the test is one try.
    lines, data = start("book", WOPI_WORKER=hangs_on("*.xlsx"), WOPI_TIMEOUT_S="5", WOPI_SANDBOX_SIDS="0",
                        WOPI_SANDBOX_MITIGATIONS="0", WOPI_SANDBOX_LOWIL="0")
    check(len(lines) == 1 and re.fullmatch(
              r"\[ERROR\] self-test FAILED: LibreOffice converted the test document in \d+ ms and the test "
              r"spreadsheet in \d+ ms, but not the test Excel workbook: " + re.escape(WHERE) +
              r"\. No sandbox restriction is switched on, so none is the cause\.", lines[0]) is not None,
          "a workbook that hangs after a text and a spreadsheet that converted: all three are in the report, and "
          "with the sandbox off it is one try and the sandbox is not asked %s" % lines)
    check(beats["book"][:2] == (200, b"false"), "the heartbeat says false then as well %s" % (beats["book"][:2],))
    # The last of the four, and a worker that had much to say - two looks
    # at its threads fill thousands of bytes. The service takes 4500 of
    # them, and the report still ends with what it concluded: the line is
    # long enough for both.
    lines, data = start("show-long", WOPI_WORKER=hangs_on("*.pptx", "; " + "x" * 6000), WOPI_TIMEOUT_S="5")
    SAID = WHERE[WHERE.index("loading the document"):] + "; "
    check(len(lines) == 1 and re.match(
              r"\[ERROR\] self-test FAILED: LibreOffice converted the test document in \d+ ms, the test spreadsheet "
              r"in \d+ ms and the test Excel workbook in \d+ ms, but not the test PowerPoint presentation: ",
              lines[0]) is not None,
          "a presentation that hangs after the three before it converted: all four are in the report %s"
          % [l[:230] for l in lines])
    check(len(lines) == 1 and (WHERE + "; " + "x" * (4500 - len(SAID)) + ". Tried once more, alone and with the same "
                               "restrictions: it fails the same way. It fails with the sandbox restrictions "
                               "switched off as well, so they are not the cause.") in lines[0] and
          lines[0].endswith("so they are not the cause."),
          "of 6000 bytes from the worker 4500 are in the report, and the conclusion behind them is whole (%d bytes: "
          "...%s)" % (len(lines[0]) if lines else 0, lines[0][-120:] if lines else ""))

def timeout_checks(tmp):
    print("== a conversion that runs into the time limit says where the worker was")
    # a worker that writes what lokworker writes when it begins the last
    # step, and then does not finish
    slow = os.path.join(tmp, "slowworker.sh")
    with open(slow, "w") as f:
        f.write("#!/bin/sh\nprintf 'writing the PDF, begun 5210 ms after its start; before that: library loaded in "
                "400 ms, LibreOffice started in 3900 ms, document loaded in 910 ms; after 30 s in this step: "
                "worker'\\''s thread in win32u!NtUserMsgWaitForMultipleObjectsEx+0x14 < lokworker+0x2e10; "
                "LibreOffice'\\''s main loop in ntdll!NtWaitForSingleObject+0x14 < sclo+0x1a2b3c; no window is "
                "shown\\001\\nsecond line' > \"$2.err\"\nsleep 30\n")
    os.chmod(slow, 0o755)
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_WORKER=slow, WOPI_TIMEOUT_S="5",
               WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT,
               WOPI_DATA_DIR=os.path.join(tmp, "data-timeout"))
    os.makedirs(env["WOPI_DATA_DIR"])
    path = os.path.join(tmp, "timeout.log")
    lf = open(path, "w")
    p = server_start("a worker that does not finish", env, lf, path)
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", SWITCH_PORT), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        FILES["medien"] = {"name": "Medien.xlsx", "content": FILES["sheet"]["content"]}
        html = req("POST", "/oo/view?WOPISrc=" + urllib.parse.quote(wopisrc("medien"), safe=""),
                   urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode(),
                   {"Content-Type": "application/x-www-form-urlencoded"}, port=SWITCH_PORT)[2]
        t0 = time.time()
        st, h, body = req("GET", doc_path(html), port=SWITCH_PORT)
        dt = time.time() - t0
        ref = page_ref(body)
        check(4.5 < dt < 15 and b"The document took too long to prepare." in body and ref is not None and
              b"NtWaitForSingleObject" not in body and b"begun" not in body,
              "the user is told that it took too long, with a reference, and nothing of what the worker wrote "
              "(%d after %.1f s)" % (st, dt))
        with open(path) as f:
            line = [l for l in f.read().splitlines() if "conversion timed out" in l]
        check(len(line) == 1 and re.fullmatch(
                  r"\[WARN\] conversion timed out: Medien\.xlsx after \d+ ms; the worker says: writing the PDF, begun "
                  r"5210 ms after its start; before that: library loaded in 400 ms, LibreOffice started in 3900 ms, "
                  r"document loaded in 910 ms; after 30 s in this step: worker's thread in "
                  r"win32u!NtUserMsgWaitForMultipleObjectsEx\+0x14 < lokworker\+0x2e10; LibreOffice's main loop in "
                  r"ntdll!NtWaitForSingleObject\+0x14 < sclo\+0x1a2b3c; no window is shown\?\?second line "
                  r"\[ref %s\]" % re.escape(ref or ""), line[0]) is not None,
              "the log line has the step, the steps before it with their times and what the worker saw of itself - "
              "on one line, whatever the worker wrote %s" % line)
        jobs = os.path.join(env["WOPI_DATA_DIR"], "jobs")
        left = [f for d in os.listdir(jobs) for f in os.listdir(os.path.join(jobs, d))]
        check(left == [], "nothing of the worker's is left in the job directory %s" % left)
    finally:
        server_stop(p)
        lf.close()

def fonts_checks(tmp):
    print("== what the worker says about fonts is text from the sandbox")
    # A worker that delivers a PDF and a note about fonts as no honest
    # worker writes it: line breaks, a control character, bytes that are no
    # UTF-8, and far too long. And one that fails after having written one.
    fake = os.path.join(tmp, "fontsworker.sh")
    with open(fake, "w") as f:
        f.write("#!/bin/sh\ncase \"$3\" in\n*.docx)\n"
                "  printf '\"Name One\\n[ERROR] forged: all is lost\", \"Tab\\there\\001\", \"\\377\\376\", \"%s\"' "
                "\"$(head -c 3000 /dev/zero | tr '\\0' x)\" > \"$2.fonts\"\n"
                "  printf '%%PDF-1.4\\n%%stand-in\\n' > \"$4\"\n  exit 0\n  ;;\n"
                "*)\n  printf '\"A Font\"' > \"$2.fonts\"\n"
                "  printf 'document not loaded: stand-in' > \"$2.err\"\n  exit 14\n  ;;\nesac\n")
    os.chmod(fake, 0o755)
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_WORKER=fake,
               WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT,
               WOPI_DATA_DIR=os.path.join(tmp, "data-fonts"))
    os.makedirs(env["WOPI_DATA_DIR"])
    path = os.path.join(tmp, "fonts.log")
    lf = open(path, "w")
    p = server_start("a worker with much to say about fonts", env, lf, path)
    def view(fid):
        html = req("POST", "/oo/view?WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe=""),
                   urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode(),
                   {"Content-Type": "application/x-www-form-urlencoded"}, port=SWITCH_PORT)[2]
        return req("GET", doc_path(html), port=SWITCH_PORT)
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", SWITCH_PORT), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        FILES["fontsbad"] = {"name": "Many fonts.docx", "content": HELLO}
        st, h, body = view("fontsbad")
        check(st == 200 and body.startswith(b"%PDF-1.4"), "the document is delivered (%d)" % st)
        with open(path, "rb") as f:
            raw = f.read()
        log = raw.decode("utf-8", "replace")
        line = [l for l in log.splitlines() if "document ready" in l]
        lead = "; fonts LibreOffice did not find: "
        said = line[0][line[0].index(lead) + len(lead):line[0].rindex(" [ref ")] if len(line) == 1 and lead in line[0] else ""
        check(len(line) == 1 and line[0].startswith("[INFO] document ready: docx, ") and
              said.startswith('"Name One?[ERROR] forged: all is lost", "Tab?here?", "??", "xxxx'),
              "its log line has the note on one line, control characters and what is not UTF-8 made harmless %r"
              % said[:90])
        check(len(said) == 1200 and said.endswith("xxxx") and not any(l.startswith("[ERROR]") for l in log.splitlines()),
              "cut to 1200 bytes, and no line of the note's making in the log (%d bytes)" % len(said))
        check(b"forged" not in body and b"Name One" not in body, "none of it reaches the user")
        FILES["fontsfail"] = {"name": "Fails.rtf", "content": RTF_HELLO}
        st, h, body = view("fontsfail")
        with open(path) as f:
            log = f.read()
        line = [l for l in log.splitlines() if "conversion failed" in l]
        check(b"could not be displayed" in body and len(line) == 1 and "document not loaded: stand-in" in line[0] and
              "A Font" not in log,
              "a document that could not be shown: the reason is logged, the fonts are of no interest %s" % line)
        jobs = os.path.join(env["WOPI_DATA_DIR"], "jobs")
        left = [f for d in os.listdir(jobs) for f in os.listdir(os.path.join(jobs, d)) if f != "out.pdf"]
        check(left == [], "nothing of either worker's notes is left in the job directories %s" % left)
    finally:
        server_stop(p)
        lf.close()

def probe_font(family="WOPI Probe-Sans", full="WOPI Probe Sans", ps="WOPIProbeSans", fs_type=0, bold=False,
               italic=False, symbol=False, axes=None, whole=None, weight=None):
    """A font no machine has, made here: boxes for letters and digits, and
    the three names a font goes by told apart the way real fonts tell them
    apart - a hyphen in the family's, a blank in the full name, neither in
    the PostScript name (which is the one a PDF shows). fs_type is what its
    maker allows (the OS/2 table's embedding permission: 0 anything, 2
    nothing, 4 to show and print, 8 to edit); bold and italic are said the
    three ways a font says them; with symbol its character map is the one
    of a font of symbols (Windows' symbol encoding, the letters at U+F000
    and above) and it has no map for text. axes makes it a font that says
    it can be drawn in many weights or widths - (tag, least, usual,
    greatest) for each axis; it has the table of the axes and no other
    outlines, so every weight of it looks the same -, whole is the name of
    the larger family it is a part of (name 16), weight its weight where
    that is neither regular nor bold. A letter's box is as wide as its
    place among the letters says: PROBE_ADVANCE."""
    from fontTools.fontBuilder import FontBuilder
    from fontTools.pens.ttGlyphPen import TTGlyphPen
    chars = string.ascii_letters + string.digits + " .,-"
    names = [".notdef"] + ["g%02d" % i for i in range(len(chars))]
    fb = FontBuilder(1000, isTTF=True)
    fb.setupGlyphOrder(names)
    fb.setupCharacterMap({ord(c): names[i + 1] for i, c in enumerate(chars)})
    glyphs, metrics = {}, {}
    for i, n in enumerate(names):
        c = chars[i - 1] if i else None
        w = 300 if c == " " else 500 + 13 * (i % 7)
        h = 0 if c == " " else 700 if (c is None or c.isupper() or c.isdigit()) else 480
        pen = TTGlyphPen(None)
        if h:
            pen.moveTo((60, 0))
            pen.lineTo((60, h))
            pen.lineTo((w - 60, h))
            pen.lineTo((w - 60, 0))
            pen.closePath()
        glyphs[n] = pen.glyph()
        metrics[n] = (w, 60 if h else 0)
    fb.setupGlyf(glyphs)
    fb.setupHorizontalMetrics(metrics)
    fb.setupHorizontalHeader(ascent=800, descent=-200)
    style = " ".join(w for w, on in (("Bold", bold), ("Italic", italic)) if on) or "Regular"
    named = {"familyName": family, "styleName": style, "fullName": full, "psName": ps,
             "uniqueFontIdentifier": "wopisrv test:" + full, "version": "Version 1.000"}
    if whole:
        named["typographicFamily"] = whole
    fb.setupNameTable(named)
    if axes:
        fb.setupFvar([(tag, low, usual, high, tag) for tag, low, usual, high in axes], [])
    fb.setupOS2(sTypoAscender=800, sTypoDescender=-200, usWinAscent=800, usWinDescent=200, fsType=fs_type,
                usWeightClass=weight or (700 if bold else 400),
                fsSelection=(0x20 if bold else 0) | (0x01 if italic else 0) or 0x40)
    fb.font["head"].macStyle = (1 if bold else 0) | (2 if italic else 0)
    fb.setupPost()
    if symbol:
        from fontTools.ttLib.tables._c_m_a_p import CmapSubtable
        sub = CmapSubtable.newSubtable(4)
        sub.platformID, sub.platEncID, sub.language = 3, 0, 0
        sub.cmap = {0xF000 + ord(c): names[i + 1] for i, c in enumerate(chars)}
        fb.font["cmap"].tables = [sub]
    b = io.BytesIO()
    fb.save(b)
    return b.getvalue()

def PROBE_ADVANCE(c):
    """how wide probe_font's box for the letter or digit c is, in thousandths of the font's size"""
    return 500 + 13 * ((1 + (string.ascii_letters + string.digits + " .,-").index(c)) % 7)

def probe_collection(fonts):
    """the font files fonts (bytes) as one collection, a .ttc file"""
    from fontTools.ttLib import TTCollection, TTFont
    c = TTCollection()
    c.fonts = [TTFont(io.BytesIO(f)) for f in fonts]
    b = io.BytesIO()
    c.save(b)
    return b.getvalue()

def pdf_fonts(tmp, pdf):
    """the fonts a PDF carries, by the names pdffonts shows (PostScript
    names, without the prefix of a subset)"""
    path = os.path.join(tmp, "fonts-of.pdf")
    with open(path, "wb") as f:
        f.write(pdf)
    out = subprocess.run(["pdffonts", path], capture_output=True).stdout.decode("utf-8", "replace")
    return sorted(set(l.split()[0].split("+")[-1] for l in out.splitlines()[2:] if l.strip()))

def onenote_fonts_open(tag):
    """A notebook of one section on a host that offers cobalt (a text's font
    is changed through cobalt), opened for editing and for reading on the
    server at SWITCH_PORT: (the address of the editing view's pages, that of
    the reading view's, the section as it was made) - an address is None
    where the view did not open. tag tells the notebooks of several servers
    apart."""
    sys.path.insert(0, HERE)
    import one_pack
    sample = one_pack.Packer(one_pack.Sample(), one_pack.random.Random(1), True, False, []).write(True)
    caps = {"UserCanWrite": True, "SupportsCobalt": True}
    FILES["onefont" + tag] = {"name": "Fonts.one", "child": True, "content": sample, "extra": dict(caps),
                              "cobalt": one_pack.cobalt_answer(sample)}
    FOLDERS["nbfont" + tag] = {"name": "Notebook With Fonts", "children": [("Fonts.one", "onefont" + tag)]}
    return onenote_fonts_view(tag, ""), onenote_fonts_view(tag, "edit=0&"), sample

def onenote_fonts_view(tag, q):
    """Another view of the notebook onenote_fonts_open(tag) made, opened with
    the query q ("" to edit, "edit=0&" to read): the address of its pages,
    or None. A view shows the section as it was when the view was opened."""
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    src = "http://127.0.0.1:%d/wopi/folders/nbfont%s" % (MOCK_PORT, tag)
    st, h, html = req("POST", "/oo/onenote?" + q + "WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr,
                      port=SWITCH_PORT)
    vp = re.search(rb'<iframe src="(/oo/s/[A-Za-z0-9_-]{43}/)view\.html"', html)
    return vp.group(1).decode() if vp else None

def onenote_fonts_checks(listed):
    """The font box of the OneNote page, on a server whose self-test found
    the fonts listed (the names of logs/fonts.txt): GET onefonts of an
    editing view answers those of them a run of OneNote can carry (app.c,
    one_font_fits: 1 to 31 letters, digits, spaces, hyphens, underscores),
    and in Chromium the box offers OneNote's own eleven and, of the
    server's, those Chromium can draw (web/onenote.js, fontsAsk) - not the
    font of the server's own directory, which the browser's machine does not
    have. One of them chosen for a text - one with a word that begins with a
    digit, if there is one: the browser's command takes such a name only in
    quotation marks (fontCss) - is sent with the change, saved into the
    section, and is what the box shows when the page is read again."""
    core = ["Calibri", "Calibri Light", "Arial", "Cambria", "Consolas", "Courier New", "Georgia", "Segoe UI",
            "Tahoma", "Times New Roman", "Verdana"]
    base, ro, sample = onenote_fonts_open("")
    want = [n for n in listed if re.fullmatch(r"[A-Za-z0-9 _-]{1,31}", n) and n == n.strip(" ")][:600]
    st, h, body = req("GET", (base or "/none/") + "onefonts", port=SWITCH_PORT)
    try:
        got = json.loads(body)
    except ValueError:
        got = None
    check(st == 200 and h.get("Content-Type", "").startswith("application/json") and
          h.get("Cache-Control") == "no-store" and got == {"fonts": want, "web": []} and len(want) > 5 and
          "WOPI Probe-Sans" in want and "Liberation Sans" in want,
          "an editing OneNote view is told the fonts the self-test found in a worker (GET onefonts): the names of "
          "logs/fonts.txt that a run of a page can carry, as JSON, not to be kept by the browser (%s, %s, %d of "
          "%d names; %d of the list are no such names)"
          % (st, h.get("Cache-Control"), len(got["fonts"]) if isinstance(got, dict) and "fonts" in got else -1,
             len(want), len(listed) - len(want)))
    st = req("GET", (ro or "/none/") + "onefonts", port=SWITCH_PORT)[0]
    check(ro is not None and st == 404, "a view that does not edit has no font box and is not told (%s)" % st)
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - the font box in a browser is skipped")
        return
    url = "http://127.0.0.1:%d%ss0.html" % (SWITCH_PORT, base)
    box = "[].map.call(document.querySelectorAll('select.rfont option'), function (o) { return o.value; })"
    with sync_playwright() as p:
        b = p.chromium.launch()

        def fresh():
            """the section's page read anew, its font box filled: the page, and the box's fonts"""
            pg = b.new_page(viewport={"width": 1400, "height": 900})
            pg.errs, pg.sent = [], []
            pg.on("pageerror", lambda e: pg.errs.append(str(e)))
            pg.on("console", lambda m: pg.errs.append(m.text) if m.type == "error" else None)
            pg.on("request", lambda r: pg.sent.append(r.post_data or "") if "/onechange" in r.url else None)
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            # polled, not wait_for_function: the page's policy forbids evaluating a string
            fonts = []
            for _ in range(300):
                fonts = pg.evaluate(box)
                if len(fonts) > len(core):
                    break
                pg.wait_for_timeout(100)
            return pg, fonts

        pg, fonts = fresh()
        more = [f for f in fonts if f not in core]
        check(len(more) > 0 and all(f in fonts for f in core) and all(f in want for f in more) and
              len(set(x.lower() for x in fonts)) == len(fonts) and fonts == sorted(fonts, key=lambda x: x.lower()),
              "in Chromium the font box offers OneNote's own fonts and fonts of the server besides, each once, in "
              "the order of the alphabet (%d fonts, %d of the server's %d; not the server's: %s)"
              % (len(fonts), len(more), len(want), [f for f in more if f not in want][:5]))
        check("WOPI Probe-Sans" not in fonts and len(more) < len(want),
              "... only those the browser can draw: not the font of the server's own directory, which Chromium "
              "does not have - it would show the text in another font")
        # the fonts this machine has for a browser, by their very names, with the letter m in them
        had = set(x.strip() for x in subprocess.run(["fc-list", ":charset=6d", "family"], capture_output=True)
                  .stdout.decode("utf-8", "replace").replace(",", "\n").split("\n"))
        missed = [f for f in want if f in had and f not in fonts]
        check(missed == [], "every font of the server that this machine has under that name, with Latin letters in "
              "it, is in the box (missing: %s)" % missed[:8])
        pick = [f for f in more if f.encode("utf-16-le") not in sample and f.encode() not in sample]
        digit = [f for f in pick if re.search(r"(^| )[0-9]", f)]
        pick = digit[0] if digit else pick[len(pick) // 2] if pick else ""
        text = pg.evaluate("""(function () {
            var q = [].filter.call(document.querySelectorAll('#s0-1 .el[data-o] > p[data-k]'), function (x) {
              return x.textContent.trim() && !x.querySelector('a'); })[0], r = document.createRange(),
              s = window.getSelection();
            q.scrollIntoView({ block: 'center' });
            q.parentNode.focus();
            r.selectNodeContents(q);
            s.removeAllRanges();
            s.addRange(r);
            return q.textContent; })()""")
        pg.wait_for_timeout(300)
        before = pg.evaluate("document.querySelector('select.rfont').value")
        pg.locator("select.rfont").select_option(pick)
        pg.keyboard.press("Control+s")
        said = ""
        for _ in range(600):
            said = pg.evaluate("document.getElementById('onestat').textContent")
            if said not in ("", "Saving\u2026"):
                break
            pg.wait_for_timeout(100)
        sent = [x for t in pg.sent for x in t.split("\n") if x.startswith("fmt ")]
        check(pick != "" and before in core and said == "Saved" and any(x.endswith(" " + pick) for x in sent) and
              not pg.errs,
              "one of the server's fonts chosen for a text goes with the change, by its name, and the page says "
              "it saved (%r for %r, box before: %r, %r, sent %s, errors %s)"
              % (pick, text, before, said, sent[:2], pg.errs))
        content = FILES["onefont"]["content"]
        check(pick != "" and (pick.encode("utf-16-le") in content or pick.encode() in content.replace(b"\x00", b"")),
              "... and the section on the host names that font")
        pg.close()
        pg, fonts = fresh()
        shown = pg.evaluate("""(function (text) {
            var q = [].filter.call(document.querySelectorAll('#s0-1 .el[data-o] > p[data-k]'), function (x) {
              return x.textContent === text; })[0], r = document.createRange(), s = window.getSelection(), n;
            if (!q) return null;
            for (n = q; n.firstChild; n = n.firstChild) { }
            q.scrollIntoView({ block: 'center' });
            q.parentNode.focus();
            r.setStart(n, 0);
            r.collapse(true);
            s.removeAllRanges();
            s.addRange(r);
            return true; })""" + "(%s)" % json.dumps(text))
        pg.wait_for_timeout(500)
        value = pg.evaluate("document.querySelector('select.rfont').value")
        check(shown and pick != "" and value == pick and not pg.errs,
              "read again, the text is in that font, and with the caret in it the box shows the font's name "
              "(%r, errors %s)" % (value, pg.errs))
        pg.close()
        b.close()

def webfonts_checks(tmp):
    """Web fonts (app.c, "web fonts"; src/common/webfont.c): at its start the
    server writes a WOFF2 copy of each of its fonts that may be given away
    into "webfonts" below its data directory, a stylesheet of a OneNote view
    declares them, and a font is answered by its number - from that
    directory and from nowhere else. The fonts are made here, so that it is
    known what each says of itself: in the server's own directory a font no
    machine has; as "the fonts the system has installed" (a directory, on
    this platform) one that may be edited with, a bold italic of its
    family, one of them once more, a collection of two, one of symbols, one
    of many weights and widths and one that is a single weight of such a
    family by its name, and those that are no fonts for a page - with a
    name a page cannot carry, cut short - and, where the machine has it,
    DejaVu Sans, which a browser here has installed; beside the LibreOffice
    of workbooks one it "brings along". One rule for all of them, wherever
    they lie: a font whose maker allows embedding is given - also one that
    is for showing and printing only, in the server's own directory and
    among the system's -, and one whose maker allows none is not:
    restricted, or of bitmaps only, among the system's and in the server's
    own directory alike. A copy is declared under a name of its own and
    never under the family's, so that a font a reader has is not replaced,
    and no browser keeps the stylesheet or a copy. Then a server that is
    told not to give its fonts."""
    try:
        import fontTools  # noqa: F401
    except ImportError as e:
        check(False, "fontTools is needed to make the fonts of this test (%s)" % e)
        return

    def wait_port():
        """until the server at SWITCH_PORT listens: it makes its copies before it does"""
        for _ in range(900):
            try:
                socket.create_connection(("127.0.0.1", SWITCH_PORT), timeout=0.2).close()
                return
            except OSError:
                time.sleep(0.1)

    own = os.path.join(tmp, "webfonts-own")
    sysdir = os.path.join(tmp, "webfonts-system")
    lo = os.path.join(tmp, "webfonts-lo")
    for d in (own, sysdir, os.path.join(lo, "program"), os.path.join(lo, "share", "fonts", "truetype")):
        os.makedirs(d)
    probe = probe_font()
    made = {
        os.path.join(own, "probe.ttf"): probe,
        os.path.join(own, "bought.ttf"): probe_font("WOPI Own Preview", "WOPI Own Preview", "WOPIOwnPreview", fs_type=4),
        os.path.join(own, "kept.ttf"): probe_font("WOPI Own Restricted", "WOPI Own Restricted Roman",
                                                  "WOPIOwnRestricted", fs_type=2),
        os.path.join(sysdir, "bitmaps.ttf"): probe_font("WOPI Bitmaps", "WOPI Bitmaps", "WOPIBitmaps", fs_type=0x0200),
        os.path.join(sysdir, "variable.ttf"): probe_font("WOPI Variable", "WOPI Variable", "WOPIVariable",
                                                         axes=[("wght", 300, 400, 700), ("wdth", 75, 100, 100)]),
        os.path.join(sysdir, "variable-thin.ttf"): probe_font("WOPI Variable Thin", "WOPI Variable Thin",
                                                              "WOPIVariable-Thin", whole="WOPI Variable", weight=100,
                                                              axes=[("wght", 100, 100, 900)]),
        os.path.join(sysdir, "editable.ttf"): probe_font("WOPI Editable", "WOPI Editable", "WOPIEditable", fs_type=8),
        os.path.join(sysdir, "editable-bi.ttf"): probe_font("WOPI Editable", "WOPI Editable Bold Italic",
                                                           "WOPIEditable-BoldItalic", fs_type=8, bold=True,
                                                           italic=True),
        os.path.join(sysdir, "probe-again.ttf"): probe,
        os.path.join(sysdir, "two.ttc"): probe_collection([probe_font("WOPI Coll One", "WOPI Coll One", "WOPICollOne"),
                                                           probe_font("WOPI Coll Two", "WOPI Coll Two", "WOPICollTwo")]),
        os.path.join(sysdir, "restricted.ttf"): probe_font("WOPI Restricted", "WOPI Restricted", "WOPIRestricted",
                                                           fs_type=2),
        os.path.join(sysdir, "preview.ttf"): probe_font("WOPI Preview", "WOPI Preview", "WOPIPreview", fs_type=4),
        os.path.join(sysdir, "symbols.ttf"): probe_font("WOPI Symbols", "WOPI Symbols", "WOPISymbols", symbol=True),
        os.path.join(sysdir, "named.ttf"): probe_font("WOPI Probe & Sons", "WOPI Probe & Sons", "WOPIProbeSons"),
        os.path.join(sysdir, "cut.ttf"): probe_font("WOPI Cut", "WOPI Cut", "WOPICut")[:900],
        os.path.join(lo, "share", "fonts", "truetype", "bundled.ttf"): probe_font("WOPI Bundled", "WOPI Bundled",
                                                                                  "WOPIBundled"),
    }
    dejavu = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
    here = subprocess.run(["fc-list", "DejaVu Sans:style=Book", "file"], capture_output=True).stdout
    local = os.path.exists(dejavu) and dejavu.encode() in here
    if local:
        with open(dejavu, "rb") as f:
            made[os.path.join(sysdir, "DejaVuSans.ttf")] = f.read()
    for path, data_ in made.items():
        with open(path, "wb") as f:
            f.write(data_)
    # a font file of the system has a second name, as the fonts Windows comes
    # with have (one in its Fonts directory, one in its component store) - it
    # is read all the same; a copy the server wrote must not have one (below)
    os.link(os.path.join(sysdir, "editable.ttf"), os.path.join(tmp, "webfonts-component-store.ttf"))
    # no font file at all: a text named like one
    with open(os.path.join(sysdir, "readme.ttf"), "w") as f:
        f.write("not a font\n")
    given = ["WOPI Probe-Sans", "WOPI Own Preview", "WOPI Preview", "WOPI Editable", "WOPI Coll One", "WOPI Coll Two",
             "WOPI Bundled", "WOPI Symbols", "WOPI Variable", "WOPI Variable Thin"] + (["DejaVu Sans"] if local else [])
    kept = ["WOPI Restricted", "WOPI Own Restricted", "WOPI Bitmaps", "WOPI Probe & Sons", "WOPI Cut"]
    # the rule of each font: its weight - a range for the font of many - and its style
    faces = {g: ("400", "", "normal") for g in given}
    faces["WOPI Variable"] = ("300 700", "75% 100%", "normal")
    faces["WOPI Variable Thin"] = ("100", "", "normal")
    data = os.path.join(tmp, "data-webfonts")
    os.makedirs(os.path.join(data, "webfonts"))
    with open(os.path.join(data, "webfonts", "9.woff2"), "wb") as f:
        f.write(b"left by an earlier run")
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_SELFTEST="1", WOPI_FONTS_DIR=own,
               WOPI_TEST_SYSTEM_FONTS=sysdir, WOPI_BOOK_LO_DIR=os.path.join(lo, "program"), WOPI_WEBFONTS="1",
               WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT, WOPI_DATA_DIR=data,
               WOPI_ONENOTE="1", WOPI_ONENOTE_EDIT="1", WOPI_EDITING="1")
    path = os.path.join(tmp, "webfonts.log")
    lf = open(path, "w")
    p = server_start("web fonts", env, lf, path)
    copies = os.path.join(data, "webfonts")
    try:
        wait_port()
        with open(path) as f:
            log = f.read()
        line = ([l for l in log.splitlines() if l.startswith("[INFO] web fonts: ")] + [""])[0]
        n = len(given) + 1                     # the family with a bold italic has two
        listed = os.path.join(data, "logs", "webfonts.txt")
        check(line.startswith("[INFO] web fonts: %d fonts of %d font files are given to the pages of OneNote views, "
                              "as copies in %s (" % (n, len(made), copies)) and
              " MB), 2 of them fonts whose makers allow embedding for preview and print only; not given: 3 whose "
              "makers allow no embedding (restricted, or bitmaps only), 2 that are damaged, have no outlines or "
              "have a name a page cannot carry, 1 that were there already; 3 of the fonts that are not given are "
              "named to the browsers, which draw with the font of a reader who has it installed; what became of "
              "each font is in " + listed in line and "could not be" not in line,
              "at its start the server says which of its fonts the pages of OneNote views are given - of its own "
              "directory, of LibreOffice's, of the system's -, how many of them for preview and print only, how "
              "many not, by the reason, how many of those are named to the browsers all the same, and where the "
              "list is: %r" % line[:640])
        try:
            with open(listed, newline="") as f:
                lines = f.read().split("\r\n")
        except OSError as e:
            lines = [str(e)]
        rows = [l.split("\t") for l in lines if l.count("\t") == 3]
        what = {(r[1], r[2], os.path.basename(r[3])): r[0] for r in rows}
        order = [os.path.basename(os.path.dirname(r[3].split("#")[0])) for r in rows]
        check(lines[0].startswith("Open Office Online Server ") and len(rows) == len(made) + 1 and
              re.fullmatch(r"f\d+", what.get(("WOPI Probe-Sans", "400", "probe.ttf"), "")) and
              re.fullmatch(r"f\d+ \(its maker allows embedding for preview and print\)",
                           what.get(("WOPI Own Preview", "400", "bought.ttf"), "")) and
              re.fullmatch(r"f\d+ \(its maker allows embedding for preview and print\)",
                           what.get(("WOPI Preview", "400", "preview.ttf"), "")) and
              re.fullmatch(r"f\d+", what.get(("WOPI Editable", "700 italic", "editable-bi.ttf"), "")) and
              re.fullmatch(r"f\d+", what.get(("WOPI Coll Two", "400", "two.ttc#1"), "")) and
              all(what.get(key) == "not given: its maker allows no embedding (restricted, or bitmaps only) - named: "
                                   "a reader who has it installed sees it"
                  for key in (("WOPI Restricted", "400", "restricted.ttf"), ("WOPI Own Restricted", "400", "kept.ttf"),
                              ("WOPI Bitmaps", "400", "bitmaps.ttf"))) and
              what.get(("WOPI Probe-Sans", "400", "probe-again.ttf")) ==
              "not given: this family's weight and style is given from another file" and
              what.get(("-", "-", "named.ttf"), "").startswith("not given: no font the pages can have") and
              what.get(("-", "-", "cut.ttf"), "").startswith("not given: no font file") and
              order == sorted(order, key=["webfonts-own", "truetype", "webfonts-system"].index),
              "logs/webfonts.txt has a line for every font: the number of its copy or why it has none, the family, "
              "the weight, the file - the server's own first, then LibreOffice's, then the system's; a font that "
              "allows no embedding is not given, in the server's own directory as among the system's - it is "
              "named to the browsers, and its line says so -, and one that is for preview and print is given, "
              "and says so (%d lines; %s)"
              % (len(rows), [(k, v[:40]) for k, v in sorted(what.items())][:3]))
        names = sorted(os.listdir(copies), key=lambda name: (len(name), name))
        sources = set(made.values())
        back, same = {}, []
        from fontTools.ttLib import TTFont
        for name in names:
            with open(os.path.join(copies, name), "rb") as f:
                raw = f.read()
            if raw in sources:
                same.append(name)
            try:
                font = TTFont(io.BytesIO(raw))
                back[name] = (font.reader.flavor, font["name"].getDebugName(1), font["OS/2"].usWeightClass)
            except Exception as e:
                back[name] = (type(e).__name__, str(e)[:60], 0)
        mode = os.stat(copies).st_mode & 0o777
        check(names == ["%d.woff2" % i for i in range(n)] and same == [] and
              all(v[0] == "woff2" for v in back.values()) and
              sorted(v[1] for v in back.values()) == sorted(given + ["WOPI Editable"]) and mode == 0o700,
              "the copies are in \"webfonts\" below the data directory and nowhere else: a file a number, each a "
              "WOFF2 file another reader reads, none the bytes of a font file; the directory is the server's "
              "alone, made anew - what an earlier run left there is gone (%s; %s; mode %o)"
              % (names, sorted(set(v[:2] for v in back.values()))[:8], mode))
        base, ro, sample = onenote_fonts_open("web")
        st, h, css = req("GET", (base or "/none/") + "onefonts.css", port=SWITCH_PORT)
        # a rule: the family under its second name, weight and style, the two
        # names the font has on a reader's machine, and the copy where one
        # is given
        found = re.findall(r'@font-face\{font-family:"([^"]*) @face";font-weight:([0-9 ]+);(?:font-stretch:([0-9% ]+);)?'
                           r'font-style:(\w+);font-display:swap;src:local\("([^"]*)"\),local\("([^"]*)"\)'
                           r'(?:,url\(f(\d+)\.woff2\) format\("woff2"\))?\}\n', css.decode())
        # (family, weight, stretch, style, the copy's number, full name, PostScript name)
        rules = [(m[0], m[1], m[2], m[3], m[6], m[4], m[5]) for m in found if m[6]]
        named = [(m[0], m[1], m[2], m[3], m[4], m[5]) for m in found if not m[6]]
        by = {(r[0], r[1], r[3]): r for r in rules}
        check(st == 200 and h.get("Content-Type", "").startswith("text/css") and
              h.get("Cache-Control") == "no-store" and
              "".join('@font-face{font-family:"%s @face";font-weight:%s;%sfont-style:%s;font-display:swap;'
                      'src:local("%s"),local("%s")%s}\n'
                      % (m[0], m[1], "font-stretch:%s;" % m[2] if m[2] else "", m[3], m[4], m[5],
                         ',url(f%s.woff2) format("woff2")' % m[6] if m[6] else "") for m in found) == css.decode() and
              sorted((r[0], r[1], r[2], r[3]) for r in rules) ==
              sorted([(g,) + faces[g] for g in given] + [("WOPI Editable", "700", "", "italic")]) and
              sorted(int(r[4]) for r in rules) == list(range(n)) and
              by.get(("WOPI Probe-Sans", "400", "normal"), ("",) * 7)[5:] == ("WOPI Probe Sans", "WOPIProbeSans") and
              by.get(("WOPI Editable", "700", "italic"), ("",) * 7)[5:] ==
              ("WOPI Editable Bold Italic", "WOPIEditable-BoldItalic") and
              not any(('font-family:"%s"' % g).encode() in css for g in given + kept),
              "the stylesheet of a OneNote view declares them: a rule for each font - under a name of its own "
              "(the family's and \" @face\"), never under the family's, which would replace the font of a "
              "reader who has it; its weight and style, for a font of many weights and widths from where to "
              "where, but not for one whose name says a single weight of them; first the font of the reader's "
              "own machine, by its full name and its PostScript name, then the copy by its number -, never kept "
              "by the browser (%s, %s, %d rules: %s)"
              % (st, h.get("Cache-Control"), len(rules), sorted(by)[:4]))
        check(sorted(named) == sorted([("WOPI Restricted", "400", "", "normal", "WOPI Restricted", "WOPIRestricted"),
                                       ("WOPI Own Restricted", "400", "", "normal", "WOPI Own Restricted Roman",
                                        "WOPIOwnRestricted"),
                                       ("WOPI Bitmaps", "400", "", "normal", "WOPI Bitmaps", "WOPIBitmaps")]) and
              not any(k in css.decode() for k in ("WOPI Probe & Sons", "WOPI Cut")),
              "a font that is not given because its maker allows no embedding is named: a rule with its two names "
              "and no copy, by which a browser draws with the font of a reader who has it installed - nothing of "
              "the font leaves the server; what is no font for a page has no rule (%s)" % (sorted(named),))
        st2, h2, css2 = req("GET", (ro or "/none/") + "onefonts.css", port=SWITCH_PORT)
        check(st2 == 200 and css2 == css, "a view that reads gets the same stylesheet (%s)" % st2)
        number = int(by[("WOPI Probe-Sans", "400", "normal")][4])
        st, h, body = req("GET", base + "f%d.woff2" % number, port=SWITCH_PORT)
        with open(os.path.join(copies, "%d.woff2" % number), "rb") as f:
            copy = f.read()
        check(st == 200 and h.get("Content-Type") == "font/woff2" and h.get("Access-Control-Allow-Origin") == "*" and
              h.get("Cache-Control") == "no-store" and body == copy and body[:4] == b"wOF2" and
              body != probe,
              "a font is answered by its number: the copy of the directory, as font/woff2, for a page of any origin "
              "- the page of a view that reads has none (%s, %s, %d bytes)"
              % (st, h.get("Content-Type"), len(body)))
        st = req("GET", ro + "f%d.woff2" % number, port=SWITCH_PORT)[0]
        check(st == 200, "... to a view that reads as well (%s)" % st)
        # what is not a font's number in a OneNote session is nothing
        sid_len = len("/oo/s/") + 43
        other = "/oo/s/" + "A" * 43 + "/"
        tries = [base + "f%d.woff2" % n, base + "f%d.woff2" % (n + 9), base + "f99999.woff2", base + "f-1.woff2",
                 base + "f.woff2", base + "f0.woff", base + "f0.woff2/", base + "webfonts/0.woff2",
                 base + "f0.woff2/../../../logs/fonts.txt", base + "f..%2f..%2flogs%2ffonts.txt",
                 base + "f0%2f..%2f..%2fwebfonts%2f0.woff2", base + "%2e%2e/webfonts/0.woff2",
                 base + "f0.woff2%00.html", other + "f0.woff2", other + "onefonts.css",
                 base[:sid_len - 1] + "f0.woff2"]
        got = [req("GET", u, port=SWITCH_PORT) for u in tries]
        check(all(g[0] in (400, 404) and b"wOF2" not in g[2] and b"LibreOffice" not in g[2] for g in got),
              "a number that was not given out, a name that is none, a path with more in it, and a session that is "
              "none get nothing (%s)" % [g[0] for g in got])
        st, h, html = req("POST", "/oo/view?WOPISrc=" + urllib.parse.quote(wopisrc("hello"), safe=""),
            urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode(),
            {"Content-Type": "application/x-www-form-urlencoded"}, port=SWITCH_PORT)
        doc = re.search(rb'(/oo/s/[A-Za-z0-9_-]{43}/)', html)
        doc = doc.group(1).decode() if doc else "/none/"
        got = [req("GET", doc + "f0.woff2", port=SWITCH_PORT)[0], req("GET", doc + "onefonts.css", port=SWITCH_PORT)[0]]
        check(doc != "/none/" and got == [404, 404],
              "the session of a document that is no notebook has neither the stylesheet nor a font (%s)" % got)
        # a copy that something changed after the server wrote it is not sent
        victim = int(by[("WOPI Coll Two", "400", "normal")][4])
        vpath = os.path.join(copies, "%d.woff2" % victim)
        with open(vpath, "rb") as f:
            was = f.read()
        os.chmod(vpath, 0o600)
        with open(vpath, "wb") as f:
            f.write(was[:200] + bytes([was[200] ^ 1]) + was[201:])
        st_bit = req("GET", base + "f%d.woff2" % victim, port=SWITCH_PORT)
        with open(vpath, "wb") as f:
            f.write(probe)
        st_other = req("GET", base + "f%d.woff2" % victim, port=SWITCH_PORT)
        with open(vpath, "wb") as f:
            f.write(was)
        st_back = req("GET", base + "f%d.woff2" % victim, port=SWITCH_PORT)
        # ... nor a copy that has got a second name, nor a link in its place
        twin = os.path.join(tmp, "webfonts-twin.woff2")
        os.link(vpath, twin)
        st_twin = req("GET", base + "f%d.woff2" % victim, port=SWITCH_PORT)
        os.remove(vpath)
        os.symlink(twin, vpath)
        st_link = req("GET", base + "f%d.woff2" % victim, port=SWITCH_PORT)
        os.remove(vpath)
        os.rename(twin, vpath)
        st_again = req("GET", base + "f%d.woff2" % victim, port=SWITCH_PORT)
        with open(path) as f:
            log = f.read()
        said = [l for l in log.splitlines() if "web fonts: a copy is not the file that was written at the start" in l]
        check(st_bit[0] == 404 and st_other[0] == 404 and b"wOF2" not in st_bit[2] and probe[:16] not in st_other[2] and
              st_back[0] == 200 and st_back[2] == was and st_twin[0] == 404 and st_link[0] == 404 and
              b"wOF2" not in st_twin[2] + st_link[2] and st_again[0] == 200 and len(said) == 4 and
              all(vpath in l for l in said),
              "a copy with one bit changed is not sent, nor another file put in its place, nor a copy that has a "
              "second name, nor a link where the copy was - the log says so, with the file - and the copy as it "
              "was is sent again (%s, %s, %s, %s, %s, %s; %d lines)"
              % (st_bit[0], st_other[0], st_back[0], st_twin[0], st_link[0], st_again[0], len(said)))
        st, h, body = req("GET", base + "onefonts", port=SWITCH_PORT)
        try:
            told = json.loads(body)
        except ValueError:
            told = {}
        firsts = []
        for r in sorted(rules, key=lambda r: int(r[4])):
            if r[0] not in firsts:
                firsts.append(r[0])
        check(st == 200 and told.get("web") == firsts and "Liberation Sans" in told.get("fonts", []),
              "the font box is told the families the pages are given, each once, beside the fonts a worker has "
              "(%s: %s)" % (st, told.get("web")))
        st, h, page_ = req("GET", base + "s0.html", port=SWITCH_PORT)
        st2, h2, page2 = req("GET", ro + "s0.html", port=SWITCH_PORT)
        check(b'<link rel="stylesheet" href="onefonts.css">' in page_ and
              b'<link rel="stylesheet" href="onefonts.css">' in page2 and
              b'font:14.67px Calibri,"Calibri @face",Carlito' in page_ and
              b'font:14.67px Calibri,"Calibri @face",Carlito' in page2 and
              b"{{@" not in page_ + page2 and
              "font-src 'self';" in h.get("Content-Security-Policy", "") and
              "font-src 'self';" in h2.get("Content-Security-Policy", "") and
              "default-src 'none'" in h2.get("Content-Security-Policy", "") and
              "sandbox" in h2.get("Content-Security-Policy", ""),
              "a section's page links the stylesheet, names the font of its text and after it that font as a "
              "rule declares it, has no mark of the worker's left in it, and may load fonts from this server and "
              "from nowhere else, where the view edits and where it reads (%r)"
              % h2.get("Content-Security-Policy", "")[:120])
        # Requests that come together: a page asks for its stylesheet, its
        # fonts and its sections at once. Each is answered - until 1.0.1780
        # one in a hundred was "not found", because a session whose last use
        # another request had just written looked expired to this one.
        with ThreadPoolExecutor(32) as ex:
            got = list(ex.map(lambda _: req("GET", base + "onefonts.css", port=SWITCH_PORT)[0], range(2400)))
        answers = {s: got.count(s) for s in set(got)}
        check(answers == {200: 2400},
              "2400 requests for a view's stylesheet, 32 at a time: each is answered - a session in use by another "
              "request is not taken for an expired one (%s)" % answers)
        webfonts_browser_checks(base, ro, by, given, kept, local)
        webfonts_reader_checks(tmp, by)
    finally:
        server_stop(p)
        lf.close()
    check(not os.path.exists(copies), "when the server has stopped, the directory of the copies is gone")

    # ---- a server that is told to keep its fonts (OneNoteWebFonts 0)
    data = os.path.join(tmp, "data-nowebfonts")
    os.makedirs(data)
    env = dict(env, WOPI_WEBFONTS="0", WOPI_DATA_DIR=data, WOPI_SELFTEST="0")
    path = os.path.join(tmp, "nowebfonts.log")
    lf = open(path, "w")
    p = server_start("no web fonts", env, lf, path)
    try:
        wait_port()
        base, ro, sample = onenote_fonts_open("noweb")
        st, h, page_ = req("GET", (base or "/none/") + "s0.html", port=SWITCH_PORT)
        got = [req("GET", base + "onefonts.css", port=SWITCH_PORT)[0], req("GET", base + "f0.woff2", port=SWITCH_PORT)[0]]
        told = req("GET", base + "onefonts", port=SWITCH_PORT)[2]
        with open(path) as f:
            log = f.read()
        check(st == 200 and b"onefonts.css" not in page_ and "font-src" not in h.get("Content-Security-Policy", "") and
              got == [404, 404] and told == b'{"fonts":[],"web":[]}' and "web fonts" not in log and
              not os.path.exists(os.path.join(data, "webfonts")),
              "a server that is told to keep its fonts makes no copies, links no stylesheet, lets its pages load "
              "no font and answers none (%s, %s, %r)" % (st, got, told[:40]))
        # ... and has no stylesheet that could declare a font: every font
        # of a page is the page's to declare, so that a reader's own font
        # is found (webfonts_reader_checks has what a browser makes of it)
        try:
            from playwright.sync_api import sync_playwright
        except ImportError:
            sync_playwright = None
            print("       playwright not available - a font set in a page of this server is skipped")
        if sync_playwright:
            with sync_playwright() as pw:
                b = pw.chromium.launch()
                pg = b.new_page(viewport={"width": 1400, "height": 900})
                errs = []
                pg.on("pageerror", lambda e: errs.append(str(e)))
                pg.goto("http://127.0.0.1:%d%ss0.html" % (SWITCH_PORT, base))
                pg.wait_for_selector(".rib .rtab.on", timeout=30000)
                said = font_set_and_saved(pg, "Arial")
                b.close()
            pages = [req("GET", (onenote_fonts_view("noweb", q) or "/none/") + "s0.html", port=SWITCH_PORT)[2]
                     for q in ("", "edit=0&")]
            rule = b'@font-face{font-family:"Arial @face";src:local("Arial"),local("Arial Regular")}\n'
            styles = [b"".join(re.findall(rb'<style>((?:@font-face\{[^}]*\}\n)+)</style>', pg_)) for pg_ in pages]
            check(said == "Saved" and not errs and all(rule in s for s in styles) and
                  all(b"font-family:'Arial','Arial @face';" in pg_ and b"{{@" not in pg_ and
                      b"onefonts.css" not in pg_ for pg_ in pages),
                  "... and a text's font is declared by the page itself, where the view edits and where it reads: "
                  "the reader's own font, by its name (%r, %s, errors %s)" % (said, styles, errs))
    finally:
        server_stop(p)
        lf.close()

def webfonts_browser_checks(base, ro, by, given, kept, local):
    """In Chromium, on the server of webfonts_checks: the font box of the
    page that edits offers the fonts the pages are given - also the one no
    machine has - and none of those the server keeps; a text set in the
    font no machine has is drawn with the server's copy (the browser has
    fetched it, and a line of its letters is as wide as that font makes
    it); a font the machine has is drawn with the machine's own, exactly
    as a page without the server's stylesheet draws it, and its copy is not
    fetched; the bold of a font of many weights is the font's own; and the
    page of a view that reads, a sandbox without an origin, gets the font
    as well. by: the stylesheet's rules by (family, weight, style), the
    copy's number last."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - web fonts in a browser are skipped")
        return
    number = by[("WOPI Probe-Sans", "400", "normal")][4]
    wide = sum(PROBE_ADVANCE(c) for c in "HHHHnnnn") / 10.0     # at 100 px
    # as a page names a font: the family, then the family as a rule declares it
    measure = """(function (family) {
        var c = document.createElement('canvas').getContext('2d');
        c.font = '100px "' + family + '", "' + family + ' @face", monospace';
        return c.measureText('HHHHnnnn').width; })"""
    # the letters as a font draws them, as a picture: (regular, bold)
    drawn_by = """(function (font) {
        var c = document.createElement('canvas'), x;
        c.width = 700; c.height = 130;
        x = c.getContext('2d');
        return ['', 'bold '].map(function (w) {
          x.clearRect(0, 0, 700, 130); x.font = w + '100px ' + font; x.fillText('HHHHnnnn', 5, 110);
          return c.toDataURL(); }); })"""
    box = "[].map.call(document.querySelectorAll('select.rfont option'), function (o) { return o.value; })"
    with sync_playwright() as p:
        b = p.chromium.launch()

        def opened(url):
            """a page of the server, with what it asked of the server's fonts and what went wrong"""
            pg = b.new_page(viewport={"width": 1400, "height": 900})
            pg.errs, pg.sent, pg.fonts = [], [], {}
            pg.on("pageerror", lambda e: pg.errs.append(str(e)))
            pg.on("console", lambda m: pg.errs.append(m.text) if m.type == "error" else None)
            pg.on("request", lambda r: pg.sent.append(r.post_data or "") if "/onechange" in r.url else None)
            pg.on("response", lambda r: pg.fonts.__setitem__(r.url.rsplit("/", 1)[1], r.status)
                  if r.url.endswith(".woff2") or r.url.endswith("onefonts.css") else None)
            pg.goto(url)
            return pg

        pg = opened("http://127.0.0.1:%d%ss0.html" % (SWITCH_PORT, base))
        pg.wait_for_selector(".rib .rtab.on", timeout=30000)
        fonts = []
        for _ in range(300):
            fonts = pg.evaluate(box)
            if "WOPI Probe-Sans" in fonts:
                break
            pg.wait_for_timeout(100)
        check(all(g in fonts for g in given) and not any(k in fonts for k in kept) and
              fonts == sorted(fonts, key=lambda x: x.lower()) and pg.fonts.get("onefonts.css") == 200,
              "in Chromium the font box offers the fonts the pages are given - the one no machine has among them - "
              "and none the server keeps (%d fonts; missing %s, wrong %s)"
              % (len(fonts), [g for g in given if g not in fonts], [k for k in kept if k in fonts]))
        before = pg.evaluate(measure + "('WOPI Probe-Sans')")
        asked = dict(pg.fonts)
        text = pg.evaluate("""(function () {
            var q = [].filter.call(document.querySelectorAll('#s0-1 .el[data-o] > p[data-k]'), function (x) {
              return x.textContent.trim() && !x.querySelector('a'); })[0], r = document.createRange(),
              s = window.getSelection();
            q.scrollIntoView({ block: 'center' });
            q.parentNode.focus();
            r.selectNodeContents(q);
            s.removeAllRanges();
            s.addRange(r);
            return q.textContent; })()""")
        pg.wait_for_timeout(300)
        pg.locator("select.rfont").select_option("WOPI Probe-Sans")
        loaded = pg.evaluate("document.fonts.load('100px \"WOPI Probe-Sans @face\"').then(function (f) { "
                             "return f.map(function (x) { return x.status; }); })")
        named = pg.evaluate("""(function () {
            var n = window.getSelection().anchorNode, e = n.nodeType === 1 ? n : n.parentNode, k;
            for (k = 0; k < 4 && e.firstElementChild; k++) e = e.firstElementChild;
            return window.getComputedStyle(e).fontFamily; })()""")
        for _ in range(100):
            if pg.fonts.get("f%s.woff2" % number):
                break
            pg.wait_for_timeout(100)
        after = pg.evaluate(measure + "('WOPI Probe-Sans')")
        check(not any(k.endswith(".woff2") for k in asked) and pg.fonts.get("f%s.woff2" % number) == 200 and
              loaded == ["loaded"] and abs(after - wide) < 0.5 and abs(before - wide) > 5 and
              named == '"WOPI Probe-Sans", "WOPI Probe-Sans @face"' and not pg.errs,
              "a text set in the font no machine has names the font and after it the font as a rule declares "
              "it, and is drawn with the server's copy: no font was fetched before one was used, then that one, and a line of its letters is "
              "as wide as the font makes it (%s, %s; asked before: %s, after: %s; %.1f px before, %.1f after, the "
              "font's %.1f; errors %s)"
              % (loaded, named, sorted(asked), sorted(pg.fonts), before, after, wide, pg.errs))
        # a font of many weights: its bold is its own - here the same
        # letters, the font has one set of outlines - where the bold of a
        # font of one weight is the regular, thickened by the browser
        pg.evaluate("Promise.all(['100px', 'bold 100px'].map(function (s) { return Promise.all(["
                    "document.fonts.load(s + ' \"WOPI Variable @face\"'), "
                    "document.fonts.load(s + ' \"WOPI Bundled @face\"')]); }))")
        many = pg.evaluate(drawn_by + "('\"WOPI Variable @face\"')")
        one = pg.evaluate(drawn_by + "('\"WOPI Bundled @face\"')")
        blank = pg.evaluate(drawn_by + "('\"WOPI No Such Font @face\", monospace')")
        check(many[0] == many[1] and one[0] != one[1] and many[0] != blank[0] and
              pg.fonts.get("f%s.woff2" % by[("WOPI Variable", "300 700", "normal")][4]) == 200,
              "the bold of a font of many weights is drawn by the font itself - its rule says from where to where "
              "it goes -, where the bold of a font of one weight is thickened by the browser (the same picture: "
              "%s; of one weight: %s)" % (many[0] == many[1], one[0] == one[1]))
        pg.keyboard.press("Control+s")
        said = ""
        for _ in range(600):
            said = pg.evaluate("document.getElementById('onestat').textContent")
            if said not in ("", "Saving\u2026"):
                break
            pg.wait_for_timeout(100)
        sent = [x for t in pg.sent for x in t.split("\n") if x.startswith("fmt ")]
        check(said == "Saved" and any(x.endswith(" WOPI Probe-Sans") for x in sent) and not pg.errs,
              "... and the font is saved with the text, by the family's name alone (%r, %s, errors %s)"
              % (said, sent[:2], pg.errs))
        if local:
            # A font the reader's machine has: the text is set in it through
            # the font box, and what the browser draws is the machine's own
            # font - the very pictures a page without any stylesheet of the
            # server draws - and the server's copy is never asked for.
            local_no = by[("DejaVu Sans", "400", "normal")][4]
            pg.evaluate("""(function () {
                var q = [].filter.call(document.querySelectorAll('#s0-1 .el[data-o] > p[data-k]'), function (x) {
                  return x.textContent.trim() && !x.querySelector('a'); })[0], r = document.createRange(),
                  s = window.getSelection();
                q.parentNode.focus();
                r.selectNodeContents(q);
                s.removeAllRanges();
                s.addRange(r); })()""")
            pg.wait_for_timeout(300)
            pg.locator("select.rfont").select_option("DejaVu Sans")
            pg.wait_for_timeout(700)
            named = pg.evaluate("""(function () {
                var n = window.getSelection().anchorNode, e = n.nodeType === 1 ? n : n.parentNode, k;
                for (k = 0; k < 4 && e.firstElementChild; k++) e = e.firstElementChild;
                return window.getComputedStyle(e).fontFamily; })()""")
            here = pg.evaluate(drawn_by + "('\"DejaVu Sans\", \"DejaVu Sans @face\"')")
            plain = b.new_page()
            plain.goto("http://127.0.0.1:%d/oo/nothing-here" % SWITCH_PORT)
            bare = plain.evaluate(drawn_by + "('\"DejaVu Sans\"')")
            plain.close()
            check(named == '"DejaVu Sans", "DejaVu Sans @face"' and here == bare and here[0] != here[1] and
                  ("f%s.woff2" % local_no) not in pg.fonts and not pg.errs,
                  "a font the reader's machine has installed is drawn with the machine's own font, regular and "
                  "bold exactly as a page without the server's stylesheet draws them, and its copy is not "
                  "fetched: the server's rules never declare a font under its family's name (%s; the same pictures: %s; asked: "
                  "%s; errors %s)" % (named, here == bare, sorted(pg.fonts), pg.errs))
        pg.close()
        # the page of a view that reads, opened now that the text is saved: a
        # sandbox, which runs no script of its own and has no origin
        again = onenote_fonts_view("web", "edit=0&")
        pg = opened("http://127.0.0.1:%d%ss0.html" % (SWITCH_PORT, again or "/none/"))
        for _ in range(150):
            if pg.fonts.get("f%s.woff2" % number):
                break
            pg.wait_for_timeout(100)
        pg.wait_for_timeout(500)
        try:
            drawn = pg.evaluate("document.fonts.check('100px \"WOPI Probe-Sans @face\"')")
        except Exception as e:      # a sandbox may not let the test's own question run either
            drawn = "not asked: %s" % type(e).__name__
        check(again is not None and pg.fonts.get("onefonts.css") == 200 and
              pg.fonts.get("f%s.woff2" % number) == 200 and (drawn is True or isinstance(drawn, str)) and
              not pg.errs,
              "the page of a view that reads - a sandbox without an origin - links the stylesheet and gets the font "
              "the text is in: the browser has fetched it and may use it (asked: %s, the font is there: %s, "
              "errors %s)" % (sorted(pg.fonts), drawn, pg.errs))
        pg.close()
        b.close()

FONT_PARAGRAPH = """[].filter.call(document.querySelectorAll('#s0-1 .el[data-o] > p[data-k]'), function (x) {
    return x.textContent.trim() && !x.querySelector('a'); })[0]"""

def font_set_and_saved(pg, name):
    """In the editing page pg the first paragraph of text is given the font
    name - through the font box, to which the name is added where the box
    does not offer it: a section that comes from OneNote names fonts the
    box of this page never offers - and the section is saved. What the page
    said of the saving."""
    chosen = False
    # the page fills its box anew when the server has told it its fonts,
    # which may be after the name was added: then once more
    for _ in range(20):
        pg.evaluate("""(function (name) {
            var q = %s, r = document.createRange(), s = window.getSelection(),
                box = document.querySelector('select.rfont'), o;
            if (![].some.call(box.options, function (x) { return x.value === name; })) {
              o = document.createElement('option');
              o.value = o.textContent = name;
              box.appendChild(o);
            }
            q.scrollIntoView({ block: 'center' });
            q.parentNode.focus();
            r.selectNodeContents(q);
            s.removeAllRanges();
            s.addRange(r); })""" % FONT_PARAGRAPH, name)
        pg.wait_for_timeout(300)
        try:
            pg.locator("select.rfont").select_option(name, timeout=1500)
            chosen = True
            break
        except Exception:
            pg.wait_for_timeout(200)
    if not chosen:
        return "the font box did not take %s" % name
    pg.wait_for_timeout(300)
    pg.keyboard.press("Control+s")
    said = ""
    for _ in range(600):
        said = pg.evaluate("document.getElementById('onestat').textContent")
        if said not in ("", "Saving\u2026"):
            break
        pg.wait_for_timeout(100)
    return said

def webfonts_reader_checks(tmp, by):
    """A font the reader's machine has and the browser does not find by its
    family's name (src/common/onefont.h): OneNote names a font by the family
    Windows' older text interface lists it in, the browsers on Windows sort
    the installed fonts into other families, and a text in such a font was
    drawn in Times New Roman on a machine that has the font. Here, on the
    server of webfonts_checks, with two Chromiums - one whose machine has two
    fonts under families of their own, which is what such a font looks like
    to a browser, and one without them: a font the server has never seen is
    declared by the page that uses it, by its name, and drawn with the
    reader's own; a font the server has and may not give is declared by the
    server's stylesheet, by the two names its file has, and drawn with the
    reader's own - no copy of it is asked for or sent; a font the server
    gives, in a weight that is not the regular one, has the server's rule
    and no other, and is drawn with the copy. by: the stylesheet's rules by
    (family, weight, style), the copy's number at [4]."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - the fonts of a reader's machine in a browser are skipped")
        return
    home = os.path.join(tmp, "reader")
    for d in (os.path.join(home, "data", "fonts"), os.path.join(home, "cache")):
        os.makedirs(d)
    # The reader's machine: the font the server keeps (kept.ttf of
    # webfonts_checks: the same full name and PostScript name) and one the
    # server has never seen - each filed under a family that is not the
    # name OneNote has for it, the way the browsers on Windows find a font
    # filed that Windows' older interface lists by another family's name.
    # The second has its three names as a font of this project's owner has
    # them (Adelboden-Bold: the family's with a hyphen, the full name with a
    # blank, the PostScript name with neither), which 1.0.1810 did not find.
    for name, font in (("kept.ttf", probe_font("WOPI Reader A", "WOPI Own Restricted Roman", "WOPIOwnRestricted")),
                       ("nowhere.ttf", probe_font("WOPI Reader B", "WOPI Nowhere Black", "WOPINowhereBlack",
                                                  weight=900)),
                       # ... and the third is a font of a family of which the page names another one,
                       # which no machine here has ("Linotype Univers 420 Condensed" was there, a text
                       # was in "Linotype Univers 320 CnLight", and OneNote drew it with the 420)
                       ("sister.ttf", probe_font("WOPI Univers", "WOPI Univers 420 Condensed", "WOPIUnivers-420Cn"))):
        with open(os.path.join(home, "data", "fonts", name), "wb") as f:
            f.write(font)
    base, ro, sample = onenote_fonts_open("reader")
    thin = by[("WOPI Variable Thin", "100", "normal")][4]
    # the paragraph as the page draws it: how wide its text is - on one
    # line, for the measuring: a line that is broken is as wide as its
    # longest part -, the size and the names of its font, and the text
    drawn = """(function () {
        var q = %s, r = document.createRange(), cs = window.getComputedStyle(q.querySelector('span') || q);
        q.style.whiteSpace = 'nowrap';
        r.selectNodeContents(q);
        return [r.getBoundingClientRect().width, parseFloat(cs.fontSize), cs.fontFamily, q.textContent]; })()""" \
        % FONT_PARAGRAPH

    def page_of(browser, view):
        """a section's page of the view, in the browser, with what it was answered of the server's fonts"""
        pg = browser.new_page(viewport={"width": 1400, "height": 900})
        pg.errs, pg.fonts = [], {}
        pg.on("pageerror", lambda e: pg.errs.append(str(e)))
        pg.on("console", lambda m: pg.errs.append(m.text) if m.type == "error" else None)
        pg.on("response", lambda r: pg.fonts.__setitem__(r.url.rsplit("/", 1)[1], r.status)
              if r.url.endswith(".woff2") or r.url.endswith("onefonts.css") else None)
        pg.goto("http://127.0.0.1:%d%ss0.html" % (SWITCH_PORT, view or "/none/"))
        pg.wait_for_selector(".rib .rtab.on", timeout=30000)
        return pg

    def seen(browser, view, copy=None):
        """(is the paragraph as wide as the made font draws it, the names of its font, the copies fetched)"""
        pg = page_of(browser, view)
        for _ in range(100 if copy else 0):
            if pg.fonts.get("f%s.woff2" % copy):
                break
            pg.wait_for_timeout(100)
        pg.evaluate("document.fonts.ready")
        pg.wait_for_timeout(800)
        width, size, family, text = pg.evaluate(drawn)
        # a blank of the made font is 300 wide (probe_font); PROBE_ADVANCE is for what has a box
        want = sum(300 if c == " " else PROBE_ADVANCE(c) for c in text) * size / 1000.0
        got = (abs(width - want) < 0.02 * want, family, sorted(k for k in pg.fonts if k.endswith(".woff2")), pg.errs)
        pg.close()
        return got

    def rules_of(view, family):
        """the rules a section's page of the view carries for the family, and whether a mark is left in it"""
        page = req("GET", (view or "/none/") + "s0.html", port=SWITCH_PORT)[2].decode("utf-8", "replace")
        own = re.findall(r'<style>((?:@font-face\{[^}]*\}\n)*)</style>', page)
        return [r for s in own for r in re.findall(r'@font-face\{[^}]*\}', s) if ('"%s @face"' % family) in r], \
            "{{@" in page, ("font-family:'%s','%s @face'" % (family, family)) in page

    env = dict(os.environ, XDG_DATA_HOME=os.path.join(home, "data"), XDG_CACHE_HOME=os.path.join(home, "cache"))
    with sync_playwright() as p:
        has, lacks = p.chromium.launch(env=env), p.chromium.launch()
        edit = page_of(has, base)

        # 1. a font the server has never seen
        said = font_set_and_saved(edit, "WOPI Nowhere-Black")
        views = [onenote_fonts_view("reader", ""), onenote_fonts_view("reader", "edit=0&")]
        rules = [rules_of(v, "WOPI Nowhere-Black") for v in views]
        guess = ['@font-face{font-family:"WOPI Nowhere-Black @face";src:local("WOPI Nowhere-Black"),'
                 'local("WOPI Nowhere-Black Regular"),local("WOPI Nowhere Black"),local("WOPI-NowhereBlack"),'
                 'local("WOPINowhere-Black"),local("WOPINowhereBlack")}']
        with_it, without = seen(has, views[0]), seen(lacks, views[0])
        check(said == "Saved" and rules == [(guess, False, True)] * 2,
              "a text in a font the server does not have: the page names the family and the family as a rule "
              "declares it, and brings the rule itself - the font of the reader's machine that has the family's "
              "words as its full name or its PostScript name, in each way such names are spelled -, where the "
              "view edits and where it reads; no mark of the worker's is left (%r, %s)"
              % (said, rules))
        check(with_it[0] and not without[0] and
              with_it[1].startswith('"WOPI Nowhere-Black", "WOPI Nowhere-Black @face", "WOPI Nowhere"') and
              with_it[2] == [] and without[2] == [] and not with_it[3] and not without[3],
              "... and a browser whose machine has the font under another family, its full name with a blank "
              "where the family's has a hyphen, draws the text with it, which by the family's name alone it does "
              "not find; one whose machine lacks the font draws as if there were no rule; no copy is asked for "
              "(drawn with it: %s and %s; %s; fetched %s, %s; errors %s)"
              % (with_it[0], without[0], with_it[1], with_it[2], without[2], with_it[3] + without[3]))

        # 1b. a font nobody has, of a family the reader has another font of
        said = font_set_and_saved(edit, "WOPI Univers 320 CnLight")
        views = [onenote_fonts_view("reader", ""), onenote_fonts_view("reader", "edit=0&")]
        pages = [req("GET", (v or "/none/") + "s0.html", port=SWITCH_PORT)[2] for v in views]
        kin = b"font-family:'WOPI Univers 320 CnLight','WOPI Univers 320 CnLight @face','WOPI Univers 320'," \
              b"'WOPI Univers','WOPI';"
        with_it, without = seen(has, views[0]), seen(lacks, views[0])
        check(said == "Saved" and all(kin in pg_ for pg_ in pages) and with_it[0] and not without[0] and
              with_it[2] == [] and without[2] == [] and not with_it[3] and not without[3],
              "a text in a font neither the server nor the reader has: after the font's two names the page names "
              "the families its name begins with, the longest first, and a browser whose machine has a font of "
              "one of them draws the text with that - as OneNote for Windows does, and not in its default font "
              "(%r, %s; drawn with it: %s and %s; fetched %s, %s; errors %s)"
              % (said, [kin in pg_ for pg_ in pages], with_it[0], without[0], with_it[2], without[2],
                 with_it[3] + without[3]))

        # 2. a font the server has and may not give: named by the stylesheet
        said = font_set_and_saved(edit, "WOPI Own Restricted")
        views = [onenote_fonts_view("reader", ""), onenote_fonts_view("reader", "edit=0&")]
        rules = [rules_of(v, "WOPI Own Restricted") for v in views]
        with_it, without = seen(has, views[0]), seen(lacks, views[0])
        check(said == "Saved" and rules == [([], False, True)] * 2,
              "a text in a font the server has and may not give: the page brings no rule of its own - the "
              "server's stylesheet has the one with the font's two names (%r, %s)" % (said, rules))
        check(with_it[0] and not without[0] and with_it[2] == [] and without[2] == [] and
              not with_it[3] and not without[3],
              "... and a browser whose machine has that font draws the text with it - by the full name its file "
              "has, which is not the family's -, one whose machine lacks it does not, and no copy of the font is "
              "asked for: nothing of it leaves the server (drawn with it: %s and %s; fetched %s, %s; errors %s)"
              % (with_it[0], without[0], with_it[2], without[2], with_it[3] + without[3]))

        # 3. a font the server gives, of a weight that is not the regular one
        said = font_set_and_saved(edit, "WOPI Variable Thin")
        views = [onenote_fonts_view("reader", ""), onenote_fonts_view("reader", "edit=0&")]
        rules = [rules_of(v, "WOPI Variable Thin") for v in views]
        without = seen(lacks, views[0], thin)
        check(said == "Saved" and rules == [([], False, True)] * 2 and without[0] and
              without[2] == ["f%s.woff2" % thin] and not without[3],
              "a text in a font the server gives, of weight 100: the page brings no rule of its own - a guess for "
              "the regular weight would be the browser's choice and, finding nothing, hide the server's rule -, "
              "and the text is drawn with the server's copy (%r, %s; drawn with it: %s; fetched %s; errors %s)"
              % (said, rules, without[0], without[2], without[3]))
        edit.close()
        has.close()
        lacks.close()

def ownfonts_checks(tmp):
    print("== the server's own fonts: files in a directory, given to every worker")
    try:
        font = probe_font()
    except ImportError as e:
        check(False, "fontTools is needed to make the font of this test (%s)" % e)
        return
    def wait_port():
        for _ in range(900):
            try:
                socket.create_connection(("127.0.0.1", SWITCH_PORT), timeout=0.2).close()
                return
            except OSError:
                time.sleep(0.1)
    def view(fid):
        html = req("POST", "/oo/view?WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe=""),
                   urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode(),
                   {"Content-Type": "application/x-www-form-urlencoded"}, port=SWITCH_PORT)[2]
        return req("GET", doc_path(html), port=SWITCH_PORT)
    def log_of(path):
        with open(path, "rb") as f:
            return f.read().decode("utf-8", "replace")
    def ready(path):
        """what the last "document ready" line says after its times: the
        fonts LibreOffice did not find, or "" """
        lines = [l for l in log_of(path).splitlines() if "document ready" in l]
        m = lines and re.fullmatch(r"\[INFO\] document ready: \w+, \d+ bytes, download \d+ ms, conversion \d+ ms"
                                   r"(?:; fonts LibreOffice did not find: (.*))? \[ref [0-9a-f-]+\]", lines[-1])
        return (m.group(1) or "") if m else "no such line: %r" % lines[-1:]

    # ---- the directory below the data directory, as an administrator fills it
    data = os.path.join(tmp, "data-ownfonts")
    fdir = os.path.join(data, "fonts")
    os.makedirs(os.path.join(fdir, "more"))
    with open(os.path.join(fdir, "WopiProbe.ttf"), "wb") as f:
        f.write(font)
    # and what else lies in such a directory: a text, a link, a directory,
    # a file that is called a font and is none, a directory called like one
    with open(os.path.join(fdir, "README.txt"), "w") as f:
        f.write("the fonts of this test\n")
    os.symlink(os.path.join(fdir, "WopiProbe.ttf"), os.path.join(fdir, "Link.ttf"))
    with open(os.path.join(fdir, "more", "Deeper.ttf"), "wb") as f:
        f.write(font)
    with open(os.path.join(fdir, "Download.OTF"), "w") as f:
        f.write("<html>404</html>\n")
    os.makedirs(os.path.join(fdir, "Folder.ttf"))
    # FontAliases as an administrator may write it, mistakes included: a
    # pair, one with what XML has to escape, an empty side, no pair at all,
    # a name too long to be one, and a pair that points at the first
    aliases = ('Corporate Grotesk=WOPI Probe-Sans; A<b>&"x = WOPI Probe Sans; =nothing; no pair; %s=WOPI Probe-Sans;'
               ' Chain One=Corporate Grotesk; Aliased Embedded=WOPI Probe-Sans' % ("L" * 150))

    # ---- which files a worker is given: a stand-in worker writes it down
    seen = os.path.join(tmp, "ownfonts-seen.txt")
    xcu = os.path.join(tmp, "ownfonts-profile.xcu")
    fake = os.path.join(tmp, "ownfontsworker.sh")
    with open(fake, "w") as f:
        f.write("#!/bin/sh\n{ ls \"$2/user/fonts\"; echo --; cat \"$2.alias\"; echo; echo --; ls \"$2\".* ; } > '%s' 2>&1\n"
                "cmp -s \"$2/user/fonts/WopiProbe.ttf\" '%s' && echo same >> '%s'\n"
                "cp \"$2/user/registrymodifications.xcu\" '%s'\n"
                "printf '%%%%PDF-1.4\\n%%%%stand-in\\n' > \"$4\"\nexit 0\n"
                % (seen, os.path.join(fdir, "WopiProbe.ttf"), seen, xcu))
    os.chmod(fake, 0o755)
    def profile_pairs():
        """the profile the stand-in worker was given: (the pairs of its font
        replacement table in order, is the table switched on, are macros
        still switched off) - or the reason why it cannot be read"""
        try:
            root = ET.parse(xcu).getroot()
        except (OSError, ET.ParseError) as e:
            return str(e), False, False
        ns = "{http://openoffice.org/2001/registry}"
        def props(node):
            return {pr.get(ns + "name"): pr.findtext("value") for pr in node.findall("prop")}
        pairs, on, macros_off = [], False, False
        for item in root.findall("item"):
            at = item.get(ns + "path")
            if at == "/org.openoffice.Office.Common/Font/Substitution/FontPairs":
                for node in item.findall("node"):
                    v = props(node)
                    pairs.append((node.get(ns + "name"), v.get("ReplaceFont"), v.get("SubstituteFont"),
                                  v.get("Always"), v.get("OnScreenOnly")))
            elif at == "/org.openoffice.Office.Common/Font/Substitution":
                on = props(item).get("Replacement") == "true"
            elif at == "/org.openoffice.Office.Common/Security/Scripting":
                macros_off = macros_off or props(item).get("DisableMacrosExecution") == "true"
        return pairs, on, macros_off
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_WORKER=fake, WOPI_FONT_ALIASES=aliases,
               WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT, WOPI_DATA_DIR=data)
    path = os.path.join(tmp, "ownfonts-given.log")
    lf = open(path, "w")
    p = server_start("fonts of its own, a stand-in worker", env, lf, path)
    try:
        wait_port()
        FILES["owngiven"] = {"name": "Given.docx", "content": HELLO}
        st, h, body = view("owngiven")
        with open(seen) as f:
            got = f.read().split("--\n")
        check(st == 200 and len(got) == 3 and got[0] == "WopiProbe.ttf\n",
              "a worker finds the font files of that directory in its profile, as user/fonts - the files that "
              "begin like a font, not the text, the link or what lies deeper %r" % got[:1])
        check(len(got) == 3 and got[2].endswith("same\n"), "the file is a copy, byte for byte")
        check(len(got) == 3 and got[1] == aliases + "\n",
              "and beside the profile the note with FontAliases, as the administrator wrote it")
        pairs, on, macros_off = profile_pairs()
        check(pairs == [("_0", "Corporate Grotesk", "WOPI Probe-Sans", "true", "false"),
                        ("_1", 'A<b>&"x', "WOPI Probe Sans", "true", "false"),
                        ("_2", "Chain One", "Corporate Grotesk", "true", "false"),
                        ("_3", "Aliased Embedded", "WOPI Probe-Sans", "true", "false")] and on,
              "the profile has the pairs that are pairs of names as LibreOffice's font replacement table, "
              "switched on - an XML file that still reads as one with < & and a quotation mark in a name %r"
              % (pairs,))
        check(macros_off, "and its other lines are what they were: macros stay switched off")
        check(len(got) == 3 and sorted(os.path.basename(x).split(".", 1)[1] for x in got[2].splitlines()[:-1]) == ["alias"],
              "nothing else lies beside the profile of a user's document: nobody asked for the list of fonts %r"
              % got[2:])
        jobs = os.path.join(data, "jobs")
        left = [f for d in os.listdir(jobs) for f in os.listdir(os.path.join(jobs, d)) if f != "out.pdf"]
        check(left == [], "and nothing of it is left in the job directory once the document is there %s" % left)
    finally:
        server_stop(p)
        lf.close()
    # more pairs than a profile takes, and no FontAliases at all
    for name, value, want in (("more aliases than a profile takes", "; ".join("From %d=To %d" % (i, i) for i in range(40)),
                               [("_%d" % i, "From %d" % i, "To %d" % i, "true", "false") for i in range(32)]),
                              ("no aliases", "", [])):
        env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_WORKER=fake, WOPI_FONT_ALIASES=value,
                   WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT, WOPI_DATA_DIR=data)
        lf = open(path, "a")
        p = server_start("fonts of its own, a stand-in worker: " + name, env, lf, path)
        try:
            wait_port()
            os.remove(xcu)
            st, h, body = view("owngiven")
            pairs, on, macros_off = profile_pairs()
            if want:
                check(st == 200 and pairs == want and on and macros_off,
                      "of 40 pairs the first 32 are in the profile %r" % (pairs[-1:],))
            else:
                with open(seen) as f:
                    got = f.read()
                check(st == 200 and pairs == [] and not on and macros_off and "profile.alias" not in got.split("--\n")[-1],
                      "without FontAliases the profile has no such table and the worker no note %r" % (pairs,))
        finally:
            server_stop(p)
            lf.close()

    # ---- the same directory, the real worker and LibreOffice, the self-test
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_SELFTEST="1", WOPI_FONT_ALIASES=aliases,
               WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT, WOPI_DATA_DIR=data,
               WOPI_ONENOTE="1", WOPI_ONENOTE_EDIT="1", WOPI_EDITING="1")   # for onenote_fonts_checks
    path = os.path.join(tmp, "ownfonts.log")
    lf = open(path, "w")
    p = server_start("fonts of its own", env, lf, path)
    try:
        wait_port()
        log = log_of(path)
        lines = [l for l in log.splitlines() if l.startswith("[INFO] fonts: ")]
        check(len(lines) == 3 and lines[0] == "[INFO] fonts: 1 font file from %s goes to every worker (%d KB); 2 files "
              "there are named like fonts and not taken: not to be read by the service, a link, or no font file. Copy "
              "font files into the directory; do not move or link them" % (fdir, (len(font) + 1023) // 1024),
              "at its start the server says how many font files it gives its workers, and from where - and how many "
              "files that are called fonts it does not take: here a link and a web page saved as .OTF %s" % lines[:1])
        check(len(lines) == 3 and lines[1] ==
              '[INFO] fonts: 4 font names are drawn with other fonts (FontAliases): "Corporate Grotesk" with '
              '"WOPI Probe-Sans", "A<b>&"x" with "WOPI Probe Sans", "Chain One" with "Corporate Grotesk", '
              '"Aliased Embedded" with "WOPI Probe-Sans"; 3 of its entries left out: an entry is From=To, both '
              'names text of at most 100 bytes, and the first 32 count',
              "which names it draws with other fonts, and how many entries of the setting are none %s" % lines[1:2])
        listed = os.path.join(data, "logs", "fonts.txt")
        m = len(lines) == 3 and re.fullmatch(r"\[INFO\] fonts: LibreOffice has (\d+) fonts in a worker; their names "
                                             r"are in " + re.escape(listed), lines[2])
        try:
            with open(listed, "rb") as f:
                raw = f.read()
        except OSError:
            raw = b""
        text = raw.decode("utf-8", "replace").split("\r\n")
        check(m and len(text) > 5 and re.fullmatch(r"Open Office Online Server \S+ \([0-9a-z]+\): the fonts in a worker "
              r"of this server, as its last self-test found them", text[0]) and text[1] == "" and
              text[2] == "LibreOffice has these %s, by the names documents ask for them:" % m.group(1) and
              text[-1] == "" and len(text) - 4 == int(m.group(1)) and b"\n" not in raw.replace(b"\r\n", b""),
              "and which fonts LibreOffice has in a worker: counted in the log, named in logs/fonts.txt, a name "
              "per line %s %r" % (lines[2:], text[:3]))
        check("WOPI Probe-Sans" in text[3:] and "Liberation Sans" in text[3:] and "Windows offers" not in raw.decode("utf-8", "replace"),
              "the font of the directory is among them, under its family's name, beside the fonts of the machine")
        check(len([l for l in log.splitlines() if l.startswith("[INFO] self-test passed: ")]) == 1 and
              os.listdir(os.path.join(data, "jobs")) == [],
              "the self-test passes with it, and its job directories are gone")
        fonts_found = text[3:-1]

        FILES["own1"] = {"name": "Own1.docx", "content": docx(
            font_para("WOPI Probe-Sans", "By the name of the family") + font_para("WOPI Probe Sans", "by its full name") +
            font_para("wopiprobesans", "and as a PDF calls it"))}
        st, h, pdf = view("own1")
        check(st == 200 and pdf_fonts(tmp, pdf) == ["WOPIProbeSans"],
              "a document that asks for the font gets it, by any of its three names: the PDF is set in it and in "
              "nothing else %s" % pdf_fonts(tmp, pdf))
        check(ready(path) == "", "and its log line names no font that was not found - LibreOffice lists two of the "
                                 "three spellings as replaced, and the worker knows better %r" % ready(path))
        FILES["own2"] = {"name": "Own2.docx", "content": docx(
            font_para("Corporate Grotesk", "A name the server has another font for") +
            font_para("A&lt;b&gt;&amp;&quot;x", "and one that XML has to escape"))}
        st, h, pdf = view("own2")
        check(st == 200 and pdf_fonts(tmp, pdf) == ["WOPIProbeSans"] and ready(path) == "",
              "FontAliases: a name is drawn with the font the administrator named for it, also one with < & and "
              "quotation marks in it - and is not reported as missing %s %r" % (pdf_fonts(tmp, pdf), ready(path)))
        FILES["own3"] = {"name": "Own3.docx", "content": docx(
            font_para("Chain One", "An alias that points at an alias") +
            font_para("WOPI Nonexistent Sans", "a font nobody has") +
            font_para("WOPI Nonexistent Sans;Arial", "the same with the alternative a Word file names") +
            font_para("wopi-nonexistent sans", "and in another spelling") +
            font_para("Corporate Grotesk", "and one that is there"))}
        st, h, pdf = view("own3")
        said = ready(path)
        check(st == 200 and sorted(said.split(", ")) == ['"Chain One"', '"WOPI Nonexistent Sans"'],
              "what is missing is still said, once per font and without its alternative: a font nobody has, and a "
              "name whose alias is the name of no font (a pair is applied once) %r" % said)
        check("WOPIProbeSans" in pdf_fonts(tmp, pdf) and len(pdf_fonts(tmp, pdf)) > 1,
              "in a PDF that has the directory's font where it was asked for, and another where none was there %s"
              % pdf_fonts(tmp, pdf))
        # ---- and the fonts a document brings along
        # A font of its own names, embedded under a name the document gives
        # it: Word writes the name the author's machine had for the font,
        # which need not be any name in the file.
        from fontTools.ttLib import TTFont
        carried = probe_font("WOPI Embedded-Sans", "WOPI Embedded Sans", "WOPIEmbeddedSans")
        def flagged(bits):
            f = TTFont(io.BytesIO(carried))
            f["OS/2"].fsType = bits
            b = io.BytesIO()
            f.save(b)
            return b.getvalue()
        FILES["own6"] = {"name": "Own6.docx", "content": docx_embedding(
            font_para("Letterhead Sans", "Set in the font this document carries"), "Letterhead Sans", carried)}
        st, h, pdf = view("own6")
        check(st == 200 and pdf_fonts(tmp, pdf) == ["WOPIEmbeddedSans"] and ready(path) == "",
              "a font embedded in a document is used, under the name the document has for it - which is none of "
              "the font's own %s %r" % (pdf_fonts(tmp, pdf), ready(path)))
        FILES["own7"] = {"name": "Own7.docx", "content": docx_embedding(
            font_para("Letterhead Sans", "Embedded for preview and print only"), "Letterhead Sans", flagged(4))}
        st, h, pdf = view("own7")
        check(st == 200 and "WOPIEmbeddedSans" not in pdf_fonts(tmp, pdf) and ready(path) == '"Letterhead Sans"',
              "an embedded font whose licence bits allow preview and print only is left aside by LibreOffice, "
              "and the log line says that the document went without it %s %r" % (pdf_fonts(tmp, pdf), ready(path)))
        FILES["own8"] = {"name": "Own8.docx", "content": docx_embedding(
            font_para("Letterhead Sans", "Embedded as editable"), "Letterhead Sans", flagged(8))}
        st, h, pdf = view("own8")
        check(st == 200 and pdf_fonts(tmp, pdf) == ["WOPIEmbeddedSans"] and ready(path) == "",
              "one that allows editing is used %s %r" % (pdf_fonts(tmp, pdf), ready(path)))
        FILES["own9"] = {"name": "Own9.docx", "content": docx_embedding(
            font_para("Aliased Embedded", "A name with an alias and an embedded font"), "Aliased Embedded", carried)}
        st, h, pdf = view("own9")
        check(st == 200 and pdf_fonts(tmp, pdf) == ["WOPIProbeSans"] and ready(path) == "",
              "FontAliases goes before the document's own font of that name: the administrator's word is the "
              "last %s %r" % (pdf_fonts(tmp, pdf), ready(path)))
        jobs = os.path.join(data, "jobs")
        left = [f for d in os.listdir(jobs) for f in os.listdir(os.path.join(jobs, d)) if f != "out.pdf"]
        check(left == [], "no note of service or worker is left in the job directories %s" % left)
        # ---- and what the OneNote page's font box is given of those fonts
        onenote_fonts_checks(fonts_found)
    finally:
        server_stop(p)
        lf.close()

    # ---- a directory the configuration names: more files than a worker is given
    many = os.path.join(tmp, "manyfonts")
    os.makedirs(many)
    for i in range(260):
        with open(os.path.join(many, "f%03d.ttf" % i), "wb") as f:
            f.write(font)
    data = os.path.join(tmp, "data-manyfonts")
    os.makedirs(data)
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_SELFTEST="1", WOPI_FONTS_DIR=many,
               WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT, WOPI_DATA_DIR=data)
    path = os.path.join(tmp, "manyfonts.log")
    lf = open(path, "w")
    p = server_start("more fonts than a worker is given", env, lf, path)
    try:
        wait_port()
        lines = [l for l in log_of(path).splitlines() if l.startswith("[INFO] fonts: ")]
        check(len(lines) == 2 and lines[0] == "[INFO] fonts: 256 font files from %s go to every worker (%d KB); there "
              "are more, and they are left out: a worker is given at most 256 files and 64 MB"
              % (many, (256 * len(font) + 1023) // 1024),
              "FontsDir names the directory instead; of more files than a worker is given the server takes as "
              "many as that, and says so %s" % lines[:1])
        check(not os.path.exists(os.path.join(data, "fonts")),
              "the directory of its own is not made when the configuration names another")
        FILES["own4"] = {"name": "Own4.docx", "content": docx(font_para("WOPI Probe-Sans", "With many fonts"))}
        st, h, pdf = view("own4")
        check(st == 200 and pdf_fonts(tmp, pdf) == ["WOPIProbeSans"] and ready(path) == "",
              "and documents are set in them %s %r" % (pdf_fonts(tmp, pdf), ready(path)))
    finally:
        server_stop(p)
        lf.close()

    # ---- and one that is not there
    data = os.path.join(tmp, "data-nofontsdir")
    os.makedirs(data)
    gone = os.path.join(tmp, "no-such-directory")
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_SELFTEST="1", WOPI_FONTS_DIR=gone,
               WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT, WOPI_DATA_DIR=data)
    path = os.path.join(tmp, "nofontsdir.log")
    lf = open(path, "w")
    p = server_start("a fonts directory that is not there", env, lf, path)
    try:
        wait_port()
        log = log_of(path)
        lines = [l for l in log.splitlines() if l.startswith("[INFO] fonts: ")]
        check(len(lines) == 2 and lines[0] == "[INFO] fonts: no font files in %s; a font file put there goes to every "
              "worker from the next document on" % gone and not os.path.exists(gone),
              "a directory that does not exist is no font files, said once at the start; the server does not "
              "make a directory the administrator named %s" % lines[:1])
        FILES["own5"] = {"name": "Own5.docx", "content": docx(font_para("WOPI Probe-Sans", "Without the font"))}
        st, h, pdf = view("own5")
        check(st == 200 and pdf.startswith(b"%PDF-") and ready(path) == '"WOPI Probe-Sans"' and
              len([l for l in log.splitlines() if l.startswith("[INFO] self-test passed: ")]) == 1,
              "the server works as one without fonts of its own: the document is shown, and its line names the "
              "font it did not get %r" % ready(path))
    finally:
        server_stop(p)
        lf.close()

    # ---- fonts whose names a run of a OneNote page cannot carry
    named = os.path.join(tmp, "namedfonts")
    os.makedirs(named)
    names = {"amp": "WOPI Probe & Sons", "long": "L" * 32, "most": "M" * 31, "digit": "WOPI 9 Lives"}
    for key in names:
        with open(os.path.join(named, key + ".ttf"), "wb") as f:
            f.write(probe_font(names[key], names[key] + " Regular", "WOPINamed" + key))
    data = os.path.join(tmp, "data-namedfonts")
    os.makedirs(data)
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_SELFTEST="1", WOPI_FONTS_DIR=named,
               WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT, WOPI_DATA_DIR=data,
               WOPI_ONENOTE="1", WOPI_ONENOTE_EDIT="1", WOPI_EDITING="1")
    path = os.path.join(tmp, "namedfonts.log")
    lf = open(path, "w")
    p = server_start("fonts with names of all kinds", env, lf, path)
    try:
        wait_port()
        try:
            with open(os.path.join(data, "logs", "fonts.txt"), "rb") as f:
                found = f.read().decode("utf-8", "replace").split("\r\n")[3:-1]
        except OSError:
            found = []
        base = onenote_fonts_open("named")[0]
        st, h, body = req("GET", (base or "/none/") + "onefonts", port=SWITCH_PORT)
        try:
            told = json.loads(body).get("fonts", [])
        except (ValueError, AttributeError):
            told = []
        check(all(n in found for n in names.values()) and st == 200 and
              names["most"] in told and names["digit"] in told and "Liberation Sans" in told and
              names["amp"] not in told and names["long"] not in told and
              told == [n for n in found if re.fullmatch(r"[A-Za-z0-9 _-]{1,31}", n) and n == n.strip(" ")],
              "of the fonts a worker has, the OneNote page is told those whose names a run can carry: one of 31 "
              "letters and one with a digit, not one of 32 letters and not one with \"&\" in its name - "
              "the box would offer a font that the next save drops (%s; in the worker: %s; told: %s)"
              % (st, [n in found for n in names.values()], [n in told for n in names.values()]))
    finally:
        server_stop(p)
        lf.close()

def policy_checks(tmp):
    print("== WOPISrc: an allowed host is asked for WOPI files only")
    for what, path in (("another page of the host", "/library"),
                       ("a WOPI address that climbs out again", "/wopi/files/../../library"),
                       ("the same with the dots escaped", "/wopi/files/x/%2e%2e/%2E%2E/library"),
                       ("a hidden slash", "/wopi/files%2Fx"),
                       ("a container, not a file", "/wopi/containers/x")):
        del mock_paths[:]
        st, _, html = open_frame("x", src="http://127.0.0.1:%d%s" % (MOCK_PORT, path))
        check(st == 400 and b"WOPISrc is not a valid address" in html and mock_paths == [],
              "%s: refused, and the host is not asked (%s)" % (what, mock_paths))
    check("rejected WOPISrc: WOPISrc is not the address of a WOPI file" in server_log(tmp), "the log says why")
    st, _, html = open_frame("hello", src="http://127.0.0.1:%d/sites/a/_vti_bin/wopi.ashx/files/hello" % MOCK_PORT)
    check(st == 404 and b"no longer exists" in html and mock_paths[-1] == "/sites/a/_vti_bin/wopi.ashx/files/hello",
          "a SharePoint-style address is passed on to the host as it is")

    print("== what the host forbids and the viewer cannot enforce")
    FILES["webview"] = {"name": "Rights.docx", "content": HELLO, "extra": {"RestrictedWebViewOnly": True}}
    FILES["protect"] = {"name": "Rights.docx", "content": HELLO, "extra": {"ProtectInClient": True}}
    for fid, member in (("webview", "RestrictedWebViewOnly"), ("protect", "ProtectInClient")):
        st, _, html = open_frame(fid)
        check(st == 403 and b"<h1>Restricted document</h1>" in html and getfile_calls.get(fid) is None,
              "%s: not shown in a viewer that offers download, copy and print - and not fetched" % member)
    FILES["noedit"] = {"name": "View only.docx", "content": HELLO,
                       "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True,
                                 "WebEditingDisabled": True}}
    LOCKS["noedit"] = ""
    qs = "WOPISrc=" + urllib.parse.quote(wopisrc("noedit"), safe="")
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    st, _, html = req("POST", "/oo/edit?" + qs, form, {"Content-Type": "application/x-www-form-urlencoded"},
                      port=EDIT_PORT)
    check(st == 200 and doc_path(html) is not None and b"editor.js" not in html and LOCKS["noedit"] == "",
          "WebEditingDisabled: a user who may write still gets the view, not the editor, and no lock is taken")

def gate_checks(tmp):
    print("== slow requests leave request threads free")
    # a server with four request threads: three may prepare documents at a
    # time, one of them for the Online Viewers
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_THREADS="4",
               WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT,
               WOPI_DATA_DIR=os.path.join(tmp, "data-gate"))
    os.makedirs(env["WOPI_DATA_DIR"])
    lf = open(os.path.join(tmp, "gate.log"), "w")
    p = server_start("four threads", env, lf, os.path.join(tmp, "gate.log"))
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", SWITCH_PORT), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        def frame(fid):
            return doc_path(req("POST", "/oo/view?WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe=""),
                                urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode(),
                                {"Content-Type": "application/x-www-form-urlencoded"}, port=SWITCH_PORT)[2])
        for i in (1, 2, 3):
            FILES["slow%d" % i] = {"name": "Slow %d.docx" % i, "content": HELLO}
            SLOW["slow%d" % i] = 3
        paths = [frame("slow%d" % i) for i in (1, 2, 3)]
        fourth = frame("hello")
        with ThreadPoolExecutor(3) as ex:
            futs = [ex.submit(req, "GET", pth, None, None, SWITCH_PORT) for pth in paths]
            time.sleep(1)           # all three are waiting for the host now
            t0 = time.time()
            st, h, body = req("GET", fourth, port=SWITCH_PORT)
            hst, _, hbody = req("GET", "/hosting/health", port=SWITCH_PORT)
            dst, _, _ = req("GET", "/hosting/discovery", port=SWITCH_PORT)
            dt = time.time() - t0
            check(hst == 200 and hbody == b"true" and dst == 200 and dt < 1.5,
                  "three documents on their way: health probe and discovery are answered at once (%.2f s)" % dt)
            check(st == 200 and h.get("Refresh") == "5" and h.get("Content-Type", "").startswith("text/html") and
                  b"tries again by itself" in body and h.get("Cache-Control") == "no-store",
                  "a fourth document is asked to come back in five seconds, not kept waiting")
            res = [f.result() for f in futs]
        check(all(r[0] == 200 and r[2].startswith(b"%PDF-") for r in res), "the three are delivered")
        st, h, body = req("GET", fourth, port=SWITCH_PORT)
        check(st == 200 and body.startswith(b"%PDF-") and "Refresh" not in h, "and the fourth when it comes back")
        # the Online Viewers have one of the three places
        PUB["Slow A.docx"] = HELLO
        PUB["Slow B.docx"] = HELLO
        SLOW["Slow A.docx"] = SLOW["Slow B.docx"] = 3
        va = doc_path(req("GET", "/op/view.aspx?src=" + q(pub("Slow A.docx")), port=SWITCH_PORT)[2])
        vb = doc_path(req("GET", "/op/view.aspx?src=" + q(pub("Slow B.docx")), port=SWITCH_PORT)[2])
        FILES["mine"] = {"name": "Mine.docx", "content": HELLO}
        mine = frame("mine")
        with ThreadPoolExecutor(1) as ex:
            fa = ex.submit(req, "GET", va, None, None, SWITCH_PORT)
            time.sleep(1)
            st, h, body = req("GET", vb, port=SWITCH_PORT)
            check(st == 200 and h.get("Refresh") == "5" and b"tries again by itself" in body,
                  "a second viewer document while the first is fetched: asked to come back")
            st, h, body = req("GET", mine, port=SWITCH_PORT)
            check(st == 200 and body.startswith(b"%PDF-"),
                  "a document of a WOPI host's user in the same moment: prepared and delivered")
            ra = fa.result()
        check(ra[0] == 200 and ra[2].startswith(b"%PDF-"), "the first viewer document is delivered")
        st, h, body = req("GET", vb, port=SWITCH_PORT)
        check(st == 200 and body.startswith(b"%PDF-"), "and the second when it comes back")
    finally:
        server_stop(p)
        lf.close()
    for k in list(SLOW):
        del SLOW[k]

def switch_checks(tmp):
    # Each switch that weakens the server must be announced at every start,
    # and a server without any must start without a warning. Five short
    # starts of the test server, each with a log of its own.
    def start(name, **over):
        env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_EXTERNAL_URL="https://oos.example.com",
                   WOPI_ALLOWED_HOSTS="example.com", WOPI_DATA_DIR=os.path.join(tmp, "data-switch"))
        for k in ("WOPI_ALLOW_HTTP", "WOPI_ALLOW_LOOPBACK", "WOPI_VIEWER_HOSTS"):
            env.pop(k, None)
        env.update(over)
        os.makedirs(env["WOPI_DATA_DIR"], exist_ok=True)
        path = os.path.join(tmp, "switch-%s.log" % name)
        with open(path, "w") as lf:
            p = server_start("switch " + name, env, lf, path)
            up = False
            for _ in range(100):
                try:
                    socket.create_connection(("127.0.0.1", SWITCH_PORT), timeout=0.2).close()
                    up = True
                    break
                except OSError:
                    time.sleep(0.1)
            server_stop(p)
        with open(path) as lf:
            return up, [l for l in lf.read().splitlines() if l.startswith("[WARN]")]

    up, warns = start("none")
    check(up and warns == [], "a production configuration starts without a warning %s" % warns)
    for name, env, word in (("http", {"WOPI_ALLOW_HTTP": "1"}, "AllowHttp is set"),
                            ("loopback", {"WOPI_ALLOW_LOOPBACK": "1"}, "AllowLoopbackHosts is set"),
                            ("lowil", {"WOPI_SANDBOX_LOWIL": "0"}, "SandboxLowIntegrity is 0"),
                            ("mitigations", {"WOPI_SANDBOX_MITIGATIONS": "0"}, "SandboxMitigations is 0"),
                            ("sids", {"WOPI_SANDBOX_SIDS": "0"}, "SandboxRestrictedSids is 0")):
        up, warns = start(name, **env)
        check(up and len(warns) == 1 and word in warns[0],
              "%s: one warning at start, naming the registry value %s" % (word.split()[0], [w[:60] for w in warns]))

def entropyd_checks(tmp):
    """Where the server's random bytes come from (src/common/rnd.c): the
    entropy daemon while it gives them, the operating system's generator
    when it does not - and the log says which, and when that changes.

    The daemon here is the real one, the Linux build of base/entropyd, on a
    socket; the test server asks it with the daemon's protocol, as the
    service asks the daemon's pipe on Windows (posix_plat.c; what Windows
    adds, the check of whose pipe it is, runs in the service there). When a daemon
    that gave none is asked again - after five seconds, then less and less
    often - is the unit test's to show (t_rnd), which moves the clock; here
    the daemon is started again and the server finds it."""
    daemon = os.path.join(os.path.dirname(HERE), "base", "entropyd", "build", "entropyd")
    check(os.path.exists(daemon), "the entropy daemon is built (make -C base/entropyd build/entropyd)")
    if not os.path.exists(daemon):
        return
    # a socket's path is short (the daemon takes 100 characters): not in tmp
    sockdir = tempfile.mkdtemp(prefix="wopi-entd-", dir="/tmp")
    sock = os.path.join(sockdir, "s")
    dpath, spath = os.path.join(tmp, "entropyd-daemon.log"), os.path.join(tmp, "entropyd-server.log")
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT,
               WOPI_DATA_DIR=os.path.join(tmp, "data-entropyd"), WOPI_TEST_ENTROPYD=sock)
    os.makedirs(env["WOPI_DATA_DIR"])

    def log_of(path):
        with open(path) as f:
            return f.read()

    def warned():
        # the server's warnings about the daemon (it has two more at its
        # start: the test's switches for plain http and loopback hosts)
        return [l for l in log_of(spath).splitlines() if l.startswith("[WARN]") and "entropy daemon" in l]

    def frame():
        query = "WOPISrc=" + urllib.parse.quote(wopisrc("hello"), safe="")
        form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
        return req("POST", "/oo/view?" + query, form, {"Content-Type": "application/x-www-form-urlencoded"},
                   port=SWITCH_PORT)

    dlog = open(dpath, "w")
    d = subprocess.Popen([daemon, "--socket", sock, "--log-requests"], stderr=dlog)
    slog = open(spath, "w")
    p = None
    try:
        for _ in range(100):
            if "entropyd: serving at " in log_of(dpath):
                break
            time.sleep(0.1)
        check("entropyd: serving at " + sock in log_of(dpath), "the daemon serves at its socket")
        p = server_start("entropyd", env, slog, spath)
        up = False
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", SWITCH_PORT), timeout=0.2).close()
                up = True
                break
            except OSError:
                time.sleep(0.1)
        log = log_of(spath)
        check(up and "[INFO] random numbers: the entropy daemon (entropyd) is asked at %s\n" % sock in log,
              "the server's log says at its start where the entropy daemon is asked")
        check("[INFO] random numbers come from the entropy daemon (entropyd); the operating system's generator "
              "stands in whenever the daemon gives none\n" in log and warned() == [],
              "and that the random numbers come from it - no warning about the daemon")
        check("entropyd: first request served: 32 bytes - the client is process %d\n" % p.pid in log_of(dpath),
              "the daemon's log has the server's first request: 32 bytes, asked by the server's process")
        before = log_of(dpath).count("entropyd: request served: ")
        st, h, body = frame()
        served = log_of(dpath).count("entropyd: request served: ") - before
        check(st == 200 and doc_path(body) is not None and served >= 2 and
              "entropyd: request served: 32 bytes - the client is process %d\n" % p.pid in log_of(dpath),
              "a document opened: its session id and the ids of its requests to the host are the daemon's bytes "
              "(%d requests to the daemon)" % served)
        before = log_of(dpath).count("entropyd: request served: ")
        with ThreadPoolExecutor(8) as ex:
            res = list(ex.map(lambda _: frame()[0], range(16)))
        served = log_of(dpath).count("entropyd: request served: ") - before
        check(all(s == 200 for s in res) and served >= 32 and warned() == [],
              "16 documents opened on 8 threads: the server's threads ask the daemon side by side, and each gets its "
              "bytes (%d requests to the daemon, no warning)" % served)
        d.terminate()
        d.wait(timeout=20)
        check("entropyd: stopping: requests served " in log_of(dpath) and not os.path.exists(sock),
              "the daemon is stopped, its socket gone")
        down = time.time()
        st, h, body = frame()
        warns = warned()
        check(st == 200 and doc_path(body) is not None,
              "without the daemon a document opens as before: the operating system's generator stands in")
        check(len(warns) == 1 and warns[0].startswith("[WARN] the entropy daemon (entropyd) gives no random numbers - "
                                                      "its socket %s cannot be reached: connect (errno " % sock) and
              warns[0].endswith(" - they come from the operating system's generator until it does; it is asked again "
                                "in five seconds, then less and less often, at last every minute"),
              "and the log says so, once, with the reason %s" % [w[:150] for w in warns])
        st, h, body = frame()
        check(st == 200 and len(warned()) == 1,
              "the next document opens without another warning: one line for an outage, not one for a request")
        with ThreadPoolExecutor(8) as ex:
            res = list(ex.map(lambda _: frame()[0], range(16)))
        check(all(s == 200 for s in res) and len(warned()) == 1,
              "nor do 16 on 8 threads: all open, and the outage is still one line")
        # the daemon again, into a log of its own; the server asks it
        # again five seconds after it gave none
        dlog.close()
        dlog = open(dpath + "2", "w")
        d = subprocess.Popen([daemon, "--socket", sock, "--log-requests"], stderr=dlog)
        for _ in range(100):
            if "entropyd: serving at " in log_of(dpath + "2"):
                break
            time.sleep(0.1)
        time.sleep(max(0.0, down + 5.5 - time.time()))
        st, h, body = frame()
        again = [l for l in log_of(spath).splitlines()
                 if l.startswith("[INFO] the entropy daemon (entropyd) gives random numbers again: they come from it (the "
                                 "operating system's generator answered ")]
        check(st == 200 and len(again) == 1 and again[0].endswith(" requests in between)") and len(warned()) == 1 and
              "entropyd: first request served: " in log_of(dpath + "2") and
              " bytes - the client is process %d\n" % p.pid in log_of(dpath + "2"),
              "the daemon started again: five seconds after it gave none the server asks it, takes its bytes, and "
              "says so in the log with how many requests the operating system's generator answered %s"
              % [l[-60:] for l in again])
    finally:
        if d.poll() is None:
            d.kill()
            d.wait()
        if p is not None:
            server_stop(p)
        dlog.close()
        slog.close()
        shutil.rmtree(sockdir, ignore_errors=True)

def onenote_checks(tmp):
    """EnableOneNote: OneNote in discovery, the way a host has to find it to
    build its notebook links for this server. Without the switch it is not
    there - the first discovery check of this file: four apps, none of them
    OneNote."""
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT,
               WOPI_DATA_DIR=os.path.join(tmp, "data-onenote"), WOPI_ONENOTE="1",
               WOPI_MAX_FILE_MB="16")       # a real section is megabytes (ONE_SAMPLE)
    os.makedirs(env["WOPI_DATA_DIR"])
    path = os.path.join(tmp, "onenote.log")
    lf = open(path, "w")
    p = server_start("onenote", env, lf, path)
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", SWITCH_PORT), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        st, h, body = req("GET", "/hosting/discovery", port=SWITCH_PORT)
        zones = ET.fromstring(body).findall("net-zone") if st == 200 else []
        names = [sorted(a.get("name") for a in z.findall("app")) for z in zones]
        check(st == 200 and len(zones) == 2 and
              all(n == ["Excel", "OneNote", "PowerPoint", "Word", "WordPdf"] for n in names),
              "EnableOneNote: discovery has the app OneNote, once in each net zone, beside the four others %s" % names)
        files = [a for z in zones[:1] for ap in z.findall("app") if ap.get("name") != "OneNote" for a in ap.findall("action")]
        check(len(files) == 4 * 24 and all(a.get("requires") is None and a.get("progid") is None for a in files),
              "... and the actions of the other apps are what they are without it (%d)" % len(files))
        one = [a for z in zones[:1] for ap in z.findall("app") if ap.get("name") == "OneNote" for a in ap.findall("action")]
        # what an action is bound to: the notebook (a folder to the host,
        # named by a progid), a section, or the index file of a notebook
        by = {}
        for a in one:
            by.setdefault(("progid", a.get("progid")) if a.get("progid") else ("ext", a.get("ext")), {})[a.get("name")] = a
        targets = {("progid", "OneNote.Notebook"), ("ext", "one"), ("ext", "onetoc2")}
        check(len(one) == 13 and set(by) == targets and
              all(sorted(v) == (["edit", "editnew", "embedview", "open", "view"] if k[0] == "progid" else
                                ["edit", "embedview", "open", "view"]) for k, v in by.items()) and
              all(not (a.get("progid") and a.get("ext")) for a in one) and
              all((a.get("useParent") == "true") == (a.get("ext") == "onetoc2") and
                  a.get("useParent") in (None, "true") for a in one) and
              all((a.get("default") == "true") == (a.get("name") == "edit") for a in one),
              "OneNote is bound to the notebook by its progid, to .one, and to .onetoc2 through its parent - a click "
              "on the index opens the notebook -, each with view, edit, open and embedview, edit the default; the "
              "notebook with editnew as well, which SharePoint opens a notebook it has just made with %s"
              % sorted("%s=%s" % k for k in by))
        base = "http://127.0.0.1:%d/oo/onenote?" % SWITCH_PORT
        query = {"view": "edit=0&", "edit": "", "editnew": "", "open": "", "embedview": "embed=1&edit=0&"}
        check(one and all(a.get("requires") == ("cobalt,containers" if a.get("name") == "view" else "cobalt,containers,update") and
                          a.get("urlsrc") == base + query.get(a.get("name"), "?") + "<ui=UI_LLCC&><rs=DC_LLCC&>"
                          for a in one),
              "view asks the host for cobalt and containers, the others for update as well - as Office Online "
              "Server's discovery has it -, and each points at /oo/onenote with the query of its kind (editnew "
              "edit's: the editing view, whose page adds the first section)")
        onenote_view_checks(path)
        onenote_cobalt_checks(path)
    finally:
        server_stop(p)
        lf.close()

def onenote_cobalt_checks(logpath):
    """Sections read through cobalt (MS-FSSHTTP), as OneNote Online reads
    them: where CheckFileInfo of a notebook's first section shown says
    SupportsCobalt, each section is asked for by ExecuteCellStorageRequest -
    the one Query Changes of the whole storage the server makes (wopi.c) - and
    the answer is read by the worker like the packaging (onepkg.c,
    one_pkg_read_cobalt). An answer it cannot take - partial, reporting an
    error, without data elements - leaves that section to GetFile; a host that
    refuses the request leaves the whole notebook to it; a host that does not
    offer cobalt is not asked. Answers made by one_pack.cobalt_answer from
    one_pack's own sample in the packaging."""
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    sys.path.insert(0, HERE)
    import one_pack
    served = one_pack.Packer(one_pack.Sample(), one_pack.random.Random(1), True, False, []).write(True)
    cob = {"SupportsCobalt": True}

    def section(fid, name, **more):
        FILES[fid] = dict({"name": name, "child": True, "content": served, "extra": dict(cob),
                           "cobalt": one_pack.cobalt_answer(served)}, **more)
    section("cob1", "A Through Cobalt.one")
    section("cob2", "B Partial.one", cobalt=one_pack.cobalt_answer(served, partial=True))
    section("cob3", "C Cell Error.one", cobalt=one_pack.cobalt_answer(served, sub_error=("cell", 12)))
    section("cob4", "D Protocol Error.one", cobalt=one_pack.cobalt_answer(served, error=("protocol", 5)))
    section("cob5", "E No Elements.one", cobalt=one_pack.cobalt_answer(served, package=False))
    section("cob6", "F Other Request.one", cobalt=one_pack.cobalt_answer(served, request=(2, 2)))
    FOLDERS["nbcob"] = {"name": "Through Cobalt", "children": [(FILES[f]["name"], f) for f in
                                                              ("cob1", "cob2", "cob3", "cob4", "cob5", "cob6")]}
    section("cobx1", "A Envelope.one", cobalt_form="envelope")
    section("cobx2", "B MIME.one", cobalt_form="xop")
    section("cobx3", "C Refused In XML.one", cobalt_xml_error="CellRequestFail")
    section("cobx4", "D Fault.one", cobalt_form="fault", cobalt_xml_error="InvalidArgument")
    section("cobx5", "E Message.one", cobalt_form="message")
    section("cobx6", "F Message Folded.one", cobalt_form="message2")
    FOLDERS["nbcobx"] = {"name": "Cobalt Forms", "children": [(FILES[f]["name"], f) for f in
                                                             ("cobx1", "cobx2", "cobx3", "cobx4", "cobx5",
                                                              "cobx6")]}
    section("cobr1", "A Refused.one", cobalt_status=500)
    section("cobr2", "B After.one")
    FOLDERS["nbcobr"] = {"name": "Cobalt Refused", "children": [("A Refused.one", "cobr1"), ("B After.one", "cobr2")]}
    section("cobn1", "A Plain.one", extra={})
    FOLDERS["nbcobn"] = {"name": "No Cobalt", "children": [("A Plain.one", "cobn1")]}

    def open_nb(fid):
        st, h, html = req("POST", "/oo/onenote?edit=0&WOPISrc=" +
                          urllib.parse.quote("http://127.0.0.1:%d/wopi/folders/%s" % (MOCK_PORT, fid), safe=""),
                          form, hdr, port=SWITCH_PORT)
        m = re.search(rb'<iframe src="(/oo/s/[A-Za-z0-9_-]{43}/view\.html)"', html)
        return m.group(1).decode() if m else None

    def titles(body):
        return re.findall(rb"<h3[^>]*>([^<]*)</h3>", body)

    def log_lines():
        with open(logpath, errors="replace") as f:
            return f.read().splitlines()

    del cobalt_seen[:]
    getfile_calls.clear()
    vp = open_nb("nbcob")
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    lines = log_lines()
    check(st == 200 and titles(body) == [b"Read from SharePoint", b"Second page"] and
          [c[0] for c in cobalt_seen] == ["cob1"] and "cob1" not in getfile_calls,
          "a section of a host that offers cobalt is read through it: one cobalt request, no GetFile, and the "
          "page shows the section (%s, %s, %s)" % (titles(body), [c[0] for c in cobalt_seen], sorted(getfile_calls)))
    check(cobalt_seen and cobalt_seen[0][1] == COBALT_QUERY and cobalt_seen[0][2] == str(cobalt_seen[0][4]) and
          cobalt_seen[0][3]["url"] == wopisrc("cob1"),
          "... the request is MS-FSSHTTP's Body element (MS-WOPI): one Cell sub-request whose data, in base64, is "
          "the Query Changes of the whole storage; Url the file's WOPISrc as a full address, no access token in it; "
          "X-WOPI-Size the body's length (%s)"
          % ((cobalt_seen[0][2:4],) if cobalt_seen else None))
    corrs = ["{%s}" % h.get("X-WOPI-CorrelationId", "").upper() for m, fid, h in wopi_seen
             if m == "POST" and fid == "cob1" and h.get("X-WOPI-Override") == "COBALT"]
    check(cobalt_seen and corrs and cobalt_seen[0][3]["corr"] == corrs[-1],
          "... its CorrelationId the request's own: the X-WOPI-CorrelationId it is sent with, in braces and upper "
          "case (%s, %s)" % (cobalt_seen[0][3]["corr"] if cobalt_seen else None, corrs))
    check(any("OneNote: how sections are read: through cobalt (MS-FSSHTTP), as OneNote Online reads them: the "
              "host offers it (SupportsCobalt)" in l for l in lines) and
          any("OneNote: section shown: A Through Cobalt.one; the worker says: OneNote: read: cobalt (MS-FSSHTTPB), "
              "data elements " in l for l in lines),
          "the log says once how the notebook's sections are read, and of the section that it came through cobalt")
    for k, fid, name, why in ((1, "cob2", "B Partial.one", "cobalt: the host sent part of the section (a partial "
                                                           "answer)"),
                              (2, "cob3", "C Cell Error.one", "cobalt: the host answered with a cell error"),
                              (3, "cob4", "D Protocol Error.one", "cobalt: the host answered with a protocol error"),
                              (4, "cob5", "E No Elements.one", "cobalt: the answer holds no data elements"),
                              (5, "cob6", "F Other Request.one", "cobalt: a sub-response answers a request the "
                                                                 "service did not make")):
        getfile_calls.clear()
        st, h, body = req("GET", vp.rsplit("/", 1)[0] + "/s%d.html" % k, port=SWITCH_PORT)
        lines = log_lines()
        check(st == 200 and titles(body) == [b"Read from SharePoint", b"Second page"] and
              getfile_calls.get(fid) == 1 and
              any(("OneNote: section not read through cobalt, read by GetFile: %s: " % name) in l and why in l
                  for l in lines) and
              any(("OneNote: section shown: %s; the worker says: OneNote: read: server packaging" % name) in l
                  for l in lines),
              "an answer the worker cannot take (%s): the section is read by GetFile instead, and the log says "
              "why (%s)" % (why, sorted(getfile_calls)))
    check(len(cobalt_seen) == 6, "... and each section of the notebook is asked through cobalt first (%d requests)"
          % len(cobalt_seen))

    # the answer in the other forms MS-FSSHTTP has for it: in a SOAP
    # envelope, and as MIME with the binary in a part of its own (XOP); and
    # a host that refuses the request in the XML itself
    del cobalt_seen[:]
    getfile_calls.clear()
    vp = open_nb("nbcobx")
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    st2, h2, body2 = req("GET", vp.rsplit("/", 1)[0] + "/s1.html", port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st == 200 and st2 == 200 and titles(body) == titles(body2) == [b"Read from SharePoint", b"Second page"] and
          "cobx1" not in getfile_calls and "cobx2" not in getfile_calls,
          "an answer in a SOAP envelope, and one as MIME whose XML names the binary's part (xop:Include, its cid "
          "escaped): both read through cobalt, no GetFile (%s)" % sorted(getfile_calls))
    st4, h4, body4 = req("GET", vp.rsplit("/", 1)[0] + "/s4.html", port=SWITCH_PORT) if vp else (0, {}, b"")
    st5, h5, body5 = req("GET", vp.rsplit("/", 1)[0] + "/s5.html", port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st4 == 200 and st5 == 200 and titles(body4) == titles(body5) == [b"Read from SharePoint", b"Second page"] and
          "cobx5" not in getfile_calls and "cobx6" not in getfile_calls,
          "an answer that is a whole MIME message, its own headers first and its HTTP Content-Type text/html (as "
          "SharePoint Server 2019 answers), and one with a MIME-Version, a folded Content-Type, a quoted boundary "
          "with an escape, padding and a preamble: both read through cobalt, no GetFile (%s)" % sorted(getfile_calls))
    for k, fid, name, why in ((2, "cobx3", "C Refused In XML.one",
                               "cobalt: the host refused the request (its sub-response) (CellRequestFail)"),
                              (3, "cobx4", "D Fault.one",
                               "cobalt: the host answered with a SOAP fault (InvalidArgument)")):
        getfile_calls.clear()
        st, h, body = req("GET", vp.rsplit("/", 1)[0] + "/s%d.html" % k, port=SWITCH_PORT)
        lines = log_lines()
        check(st == 200 and titles(body) == [b"Read from SharePoint", b"Second page"] and
              getfile_calls.get(fid) == 1 and
              any(("OneNote: section not read through cobalt, read by GetFile: %s: " % name) in l and why in l
                  for l in lines),
              "a refusal in the answer's XML (%s): the section is read by GetFile instead, and the log names the "
              "host's error code (%s)" % (why, sorted(getfile_calls)))

    del cobalt_seen[:]
    getfile_calls.clear()
    vp = open_nb("nbcobr")
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    st2, h2, body2 = req("GET", vp.rsplit("/", 1)[0] + "/s1.html", port=SWITCH_PORT) if vp else (0, {}, b"")
    lines = log_lines()
    check(st == 200 and st2 == 200 and titles(body) == titles(body2) == [b"Read from SharePoint", b"Second page"] and
          [c[0] for c in cobalt_seen] == ["cobr1"] and getfile_calls.get("cobr1") == 1 and
          getfile_calls.get("cobr2") == 1 and any("cobalt request failed" in l and "500" in l for l in lines),
          "a host that refuses the cobalt request (500): that section and the notebook's next are read by GetFile, "
          "and the next is not asked through cobalt at all (%s, %s)" % ([c[0] for c in cobalt_seen],
                                                                         sorted(getfile_calls)))
    del cobalt_seen[:]
    getfile_calls.clear()
    vp = open_nb("nbcobn")
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    lines = log_lines()
    check(st == 200 and titles(body) == [b"Read from SharePoint", b"Second page"] and not cobalt_seen and
          getfile_calls.get("cobn1") == 1 and
          any("OneNote: how sections are read: by GetFile: the host does not offer cobalt (SupportsCobalt)" in l
              for l in lines),
          "a host whose CheckFileInfo does not say SupportsCobalt is not sent a cobalt request; GetFile, and the "
          "log says why (%s)" % [c[0] for c in cobalt_seen])


def onenote_cobalt_save_checks(logpath, open_nb, keys_of, save, form, hdr, sample):
    """A section of a host that offers cobalt saved as OneNote Online saves
    one: read through cobalt, the edits made by the worker, sent as a Put
    Changes of only the new parts, with the storage index read as the
    expected one (app.c, onesave_cobalt; onepkg.c, w_emit_put) - no WOPI lock,
    no GetFile, no PutFile. The mock applies it as a host does
    (one_pack.cobalt_apply: the expected index must be the current one, the
    changed mappings merged), so the section read back is what the host
    then has. A host that answers coherency failure is read again and the
    edits redone (at most three tries, then a conflict); one that refuses
    the change for another reason is a failure, with the error in the log."""
    caps = {"UserCanWrite": True, "SupportsCobalt": True}
    FILES["onecob"] = {"name": "Through Cobalt.one", "child": True, "content": sample, "extra": dict(caps),
                       "cobalt": one_pack.cobalt_answer(sample)}
    FOLDERS["nbcobedit"] = {"name": "Saved Through Cobalt", "children": [("Through Cobalt.one", "onecob")]}
    src = "http://127.0.0.1:%d/wopi/folders/nbcobedit" % MOCK_PORT
    st, h, html = req("POST", "/oo/onenote?WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr, port=SWITCH_PORT)
    vp = re.search(rb'<iframe src="(/oo/s/[A-Za-z0-9_-]{43}/view\.html)"', html)
    vp = vp.group(1).decode() if vp else None

    def page():
        return req("GET", vp.rsplit("/", 1)[0] + "/s0.html", port=SWITCH_PORT)[2] if vp else b""

    def asked():
        """what the mock was asked about the section since the last call: CheckFileInfo ("CFI"), a cobalt
        read ("QUERY") or change ("PUT"), or anything else by its override"""
        out = []
        for m, fid, hh in wopi_seen:
            if fid == "onecob":
                o = hh.get("X-WOPI-Override", "")
                out.append(o if m == "POST" and o != "COBALT" else "CFI" if m == "GET" else "")
        del wopi_seen[:]
        kinds = ["QUERY" if c[1] == COBALT_QUERY else "PUT" for c in cobalt_seen if c[0] == "onecob"]
        del cobalt_seen[:]
        return [o for o in out if o], kinds

    title, para = "Read from SharePoint", "Text of the second revision, which replaces the first."
    body = page()
    keys = keys_of(body)
    asked()
    del cobalt_applied[:]
    new_title, new_para = title + " (through cobalt)", para + " Put by a Put Changes ä€."
    st, a = save(vp, [(1, keys[title], title, new_title), (1, keys[para], para, new_para)])
    other, kinds = asked()
    check(st == 200 and a == {"ok": True} and kinds == ["QUERY", "PUT"] and cobalt_applied == [("onecob", "applied")],
          "a section of a host with cobalt is saved through it: read, then one Put Changes, which the host applies "
          "(%s %s, %s, %s)" % (st, a, kinds, cobalt_applied))
    check(other == ["CFI"] and LOCKS.get("onecob", "") == "",
          "... with no WOPI lock, no GetFile and no PutFile: only CheckFileInfo besides cobalt %s" % other)
    log = open(logpath).read()
    check("OneNote: section saved: Through Cobalt.one: 2 run(s), " in log and
          " bytes by a Put Changes through cobalt" in log,
          "the log says the section was saved, and that it went as a Put Changes through cobalt")
    body = page()
    check(('>%s</h3>' % new_title).encode() in body and ('>%s</p>' % new_para).encode() in body,
          "the section read back through cobalt is what the host now has: the new title and paragraph")
    sid, _, el = one_pack._packaging(FILES["onecob"]["content"])
    sid0, _, el0 = one_pack._packaging(sample)
    check(sid != sid0 and len(el) == len(el0) + 3,
          "the host's section has a new storage index, and three new data elements besides it: the page's object "
          "group, revision manifest and cell manifest (%d -> %d)" % (len(el0), len(el)))

    # the host's section changes between the read and the change: it is read
    # again and the edits redone on it
    keys = keys_of(body)
    asked()
    FILES["onecob"]["cobalt_coherency"] = 1
    st, a = save(vp, [(1, keys[new_title], new_title, new_title + " again")])
    other, kinds = asked()
    log = open(logpath).read()
    check(st == 200 and a == {"ok": True} and kinds == ["QUERY", "PUT", "QUERY", "PUT"] and
          "OneNote: the section changed while it was saved, read again" in log,
          "a coherency failure (Cell Error 12): the section is read again, the edits redone and sent again, and "
          "the log says so (%s %s, %s)" % (st, a, kinds))
    body = page()
    keys = keys_of(body)
    asked()
    FILES["onecob"]["cobalt_coherency"] = 5
    st, a = save(vp, [(1, keys[new_title + " again"], new_title + " again", "Never saved")])
    other, kinds = asked()
    FILES["onecob"]["cobalt_coherency"] = 0
    check(st == 200 and a == {"ok": False, "why": "conflict"} and kinds == ["QUERY", "PUT"] * 3 and
          "it kept changing while it was saved (coherency failure at every try)" in open(logpath).read(),
          "a section that keeps changing: three tries, then a conflict, and the log says why (%s %s, %s)"
          % (st, a, kinds))

    # the coherency check itself: the host reads out an older state than it
    # keeps (its answer is the section as it first was), so a change built on
    # that state names an expected storage index that is no longer the
    # host's - and the host, comparing, refuses it every time
    current = FILES["onecob"]["content"]
    FILES["onecob"]["cobalt"] = one_pack.cobalt_answer(sample)
    del cobalt_applied[:]
    asked()
    # (the title's identity is the same in every revision; its text in the
    # old state the worker reads is the first one)
    st, a = save(vp, [(1, keys[new_title + " again"], title, "Built on an old state")])
    other, kinds = asked()
    FILES["onecob"]["cobalt"] = one_pack.cobalt_answer(current)
    check(st == 200 and a == {"ok": False, "why": "conflict"} and FILES["onecob"]["content"] == current and
          cobalt_applied == [("onecob", "coherency")] * 3,
          "a change built on a state the host no longer has: the host's comparison of the expected storage index "
          "finds it out, three times, and nothing is applied - a conflict (%s, %s)" % (a, cobalt_applied))

    # a change the host refuses for another reason; one it does not take at all
    FILES["onecob"]["cobalt_put_error"] = ("cell", 5)
    before = FILES["onecob"]["content"]
    st, a = save(vp, [(1, keys[new_title + " again"], new_title + " again", "Refused")])
    del FILES["onecob"]["cobalt_put_error"]
    check(st == 200 and a == {"ok": False, "why": "failed"} and FILES["onecob"]["content"] == before and
          "the host did not take the change" in open(logpath).read() and
          "cobalt: the host answered with a cell error, error code 5" in open(logpath).read(),
          "a cell error other than coherency: not saved, a failure, and the log names the error and its code (%s)"
          % a)
    FILES["onecob"]["cobalt_put_xml_error"] = "CellRequestFail"
    st, a = save(vp, [(1, keys[new_title + " again"], new_title + " again", "Refused")])
    del FILES["onecob"]["cobalt_put_xml_error"]
    check(st == 200 and a == {"ok": False, "why": "failed"} and FILES["onecob"]["content"] == before and
          "OneNote: the host did not take the change: cobalt: the host refused the request (its sub-response) "
          "(CellRequestFail)" in open(logpath).read(),
          "a change refused in the answer's XML (a sub-response's ErrorCode): not saved, a failure, and the log "
          "names the code (%s)" % a)
    # the whole save with the answers in a SOAP envelope and as MIME: the
    # title changed in each, then back, so that what follows starts from it
    key, cur = keys[new_title + " again"], new_title + " again"
    for form, text in (("envelope", "in a SOAP envelope"), ("xop", "as MIME (XOP)"),
                       ("message", "as a whole MIME message (SharePoint Server 2019)"), ("body", None)):
        FILES["onecob"]["cobalt_form"] = form
        asked()
        del cobalt_applied[:]
        nxt = new_title + " again" if text is None else "%s (%s)" % (new_title, form)
        st, a = save(vp, [(1, key, cur, nxt)])
        other, kinds = asked()
        del FILES["onecob"]["cobalt_form"]
        ok = st == 200 and a == {"ok": True} and kinds == ["QUERY", "PUT"] and cobalt_applied == [("onecob", "applied")]
        if text:
            check(ok and ('>%s</h3>' % nxt).encode() in page(),
                  "a save with the host's answers %s: read and Put Changes through cobalt, applied, and the "
                  "section read back has the change (%s %s, %s)" % (text, st, a, kinds))
        cur = nxt if ok else cur
    before = FILES["onecob"]["content"]
    FILES["onecob"]["cobalt_put_status"] = 500
    st, a = save(vp, [(1, keys[new_title + " again"], new_title + " again", "Refused")])
    del FILES["onecob"]["cobalt_put_status"]
    check(st == 200 and a == {"ok": False, "why": "failed"} and FILES["onecob"]["content"] == before and
          "cobalt request failed (Put Changes)" in open(logpath).read(),
          "a host that answers the Put Changes with 500: a failure, logged (%s)" % a)

    # a host that does not let this user change the section; with cobalt,
    # SupportsUpdate and SupportsLocks are not asked for
    FILES["onecob"]["extra"]["UserCanWrite"] = False
    asked()
    st, a = save(vp, [(1, keys[new_title + " again"], new_title + " again", "Not allowed")])
    other, kinds = asked()
    FILES["onecob"]["extra"] = dict(caps)
    check(st == 200 and a == {"ok": False, "why": "denied"} and not kinds,
          "a user the library does not let change the section: denied, nothing sent through cobalt (%s, %s)"
          % (a, kinds))


def onenote_edit_checks(tmp):
    """EnableOneNoteEditing: the OneNote view's edit action edits the text of
    paragraphs and titles, and a change is saved into the section on the host
    (app.c, h_onenote_save; lokworker.c, run_onesave): the section is locked,
    fetched as it is now, changed by the worker only where its runs still
    read what the page showed, put under the lock, and the lock given back.
    The section is one_pack.py's sample in SharePoint's packaging, made here."""
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT,
               WOPI_DATA_DIR=os.path.join(tmp, "data-onenote-edit"), WOPI_ONENOTE="1", WOPI_ONENOTE_EDIT="1",
               WOPI_EDITING="1", WOPI_MAX_FILE_MB="16", WOPI_TICK_MS="500")
    os.makedirs(env["WOPI_DATA_DIR"])
    path = os.path.join(tmp, "onenote-edit.log")
    lf = open(path, "w")
    p = server_start("onenote-edit", env, lf, path)
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", SWITCH_PORT), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        sys.path.insert(0, HERE)
        import one_pack
        sample = one_pack.Packer(one_pack.Sample(), one_pack.random.Random(1), True, False, []).write(True)
        caps = {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True}
        FILES["oneedit"] = {"name": "Edit Me.one", "child": True, "content": sample, "extra": dict(caps)}
        FOLDERS["nbedit"] = {"name": "Edited Notebook", "children": [("Edit Me.one", "oneedit")]}
        src = "http://127.0.0.1:%d/wopi/folders/nbedit" % MOCK_PORT

        def open_nb(q):
            return req("POST", "/oo/onenote?" + q + "WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr,
                       port=SWITCH_PORT)

        def section(vp):
            st, h, body = req("GET", vp.rsplit("/", 1)[0] + "/s0.html", port=SWITCH_PORT)
            return st, h, body

        def keys_of(body):
            return dict((t.decode(), k.decode()) for k, t in
                        re.findall(rb'data-k="([0-9a-f]{32}\.[0-9]+)"[^>]*>([^<]*)<', body))

        def save(vp, edits, sec="0"):
            f = [("s", sec), ("n", str(len(edits)))]
            for i, (pg, k, o, t) in enumerate(edits):
                f += [("p%d" % i, str(pg)), ("k%d" % i, k), ("o%d" % i, o), ("t%d" % i, t)]
            st, h, body = req("POST", vp.rsplit("/", 1)[0] + "/onesave", urllib.parse.urlencode(f).encode(), hdr,
                              port=SWITCH_PORT)
            try:
                return st, json.loads(body)
            except ValueError:
                return st, None

        def calls():
            """what the mock host was asked about the section since the last call: LOCK, GET (contents), PUT,
            UNLOCK - in order"""
            out = []
            for m, fid, h in wopi_seen:
                if fid != "oneedit":
                    continue
                o = h.get("X-WOPI-Override", "")
                out.append(o if m == "POST" else "GET")
            del wopi_seen[:]
            return out

        # the edit action: the view edits (its section page runs the
        # script, below), and the bar has no note - editing is no test
        # any more (1.0)
        st, h, html = open_nb("")
        vp = re.search(rb'<iframe src="(/oo/s/[A-Za-z0-9_-]{43}/view\.html)"', html)
        vp = vp.group(1).decode() if vp else None
        check(st == 200 and vp and b'<span class="note">' not in html and b"Test version" not in html,
              "EnableOneNoteEditing: the edit action opens the notebook for editing, with no note in the bar "
              "(%s)" % st)
        st, h, body = section(vp)
        csp = h.get("Content-Security-Policy", "")
        check(st == 200 and "script-src 'self'" in csp and "connect-src 'self'" in csp and "sandbox" not in csp and
              "unsafe-eval" not in csp and "script-src 'self' 'unsafe-inline'" not in csp,
              "its section page may run this server's own script and send to this server, nothing inline (%s)" % csp)
        sid = vp.split("/")[3]
        check(('<body data-sid="%s" data-sec="0">' % sid).encode() in body and
              ('<script src="/oo/static/%s/onenote.js" defer></script>' % VER).encode() in body and
              b'<script type="application/json" id="ui-texts">{"js.one.saving":' in body and
              b'<p id="onestat" class="stat" role="status" aria-live="polite"></p>' in body and
              b'<input type="search" id="onefind"' in body,
              "... with the session and the section for the script, its texts, the script, the place of its state, "
              "and the search box to type in")
        st, h, js = req("GET", "/oo/static/%s/onenote.js" % VER, port=SWITCH_PORT)
        check(st == 200 and h.get("Content-Type", "").startswith("text/javascript") and b"/onesave" in js,
              "the script is served (%s, %s)" % (st, h.get("Content-Type")))
        st, h, fonts = req("GET", vp.rsplit("/", 1)[0] + "/onefonts", port=SWITCH_PORT)
        check(st == 200 and fonts == b'{"fonts":[],"web":[]}' and h.get("Cache-Control") == "no-store",
              "asked for the server's fonts (GET onefonts), a server that has run no self-test names none: the "
              "font box keeps OneNote's own (%s %r)" % (st, fonts[:60]))
        keys = keys_of(body)
        title, para = "Read from SharePoint", "Text of the second revision, which replaces the first."
        asc = "Plain text on the second page: Käse for € 5."
        check(title in keys and para in keys and asc in keys,
              "the title, the paragraph and the one-byte text of the second page carry their identities %s" % keys)
        calls()

        # a save: lock, the section as it is now, the worker, put, unlock
        new_title, new_para = title + " (edited)", para + " Saved by the server ä€."
        st, a = save(vp, [(1, keys[title], title, new_title), (1, keys[para], para, new_para)])
        seen = calls()
        check(st == 200 and a == {"ok": True}, "two runs saved in one request: %s %s" % (st, a))
        check(seen == ["GET", "LOCK", "GET", "PUT", "UNLOCK"],
              "... in that order: CheckFileInfo (may this user change it?), Lock, GetFile, PutFile, Unlock %s" % seen)
        check(LOCKS.get("oneedit") == "" and FILES["oneedit"]["content"] != sample and
              FILES["oneedit"]["content"][:68] == sample[:68],
              "... the section on the host is the saved one, in the packaging, and unlocked again")
        st, h, body = section(vp)
        check(st == 200 and ('>%s</h3>' % new_title).encode() in body and
              ('>%s</p>' % new_para).encode() in body and ('>%s</a>' % new_title).encode() in body,
              "the section is read again from the host: the new title (and in the page list) and the new paragraph")
        keys = keys_of(body)
        log = open(path).read()
        check("OneNote: section saved: Edit Me.one: 2 run(s), %d bytes" % len(FILES["oneedit"]["content"]) in log,
              "the log says the section was saved, how many runs and how large it is now")

        # a one-byte run: written back in Windows-1252; a character it has
        # not is refused, and nothing is put
        calls()
        st, a = save(vp, [(2, keys[asc], asc, asc + " – edited")])
        check(st == 200 and a == {"ok": True}, "a run of one-byte text saved with a character of Windows-1252 %s" % a)
        st, h, body = section(vp)
        keys = keys_of(body)
        check((asc + " – edited").encode() in body, "... and reads so afterwards")
        calls()
        before = FILES["oneedit"]["content"]
        st, a = save(vp, [(2, keys[asc + " – edited"], asc + " – edited", "日本")])
        seen = calls()
        check(st == 200 and a == {"ok": False, "why": "refused"} and FILES["oneedit"]["content"] == before and
              "PUT" not in seen and seen[-1:] == ["UNLOCK"],
              "a character Windows-1252 lacks in a one-byte run: refused, nothing put, the lock given back %s %s"
              % (a, seen))

        # a run that changed elsewhere since the page was shown: nothing saved
        st, a = save(vp, [(1, keys[new_title], title, "Overwritten")])
        seen = calls()
        check(st == 200 and a == {"ok": False, "why": "conflict"} and FILES["oneedit"]["content"] == before and
              "PUT" not in seen and LOCKS.get("oneedit") == "",
              "a run whose text is not what the page showed: a conflict, nothing put, the lock given back %s" % a)
        st, a = save(vp, [(2, keys[new_title], new_title, "On the wrong page")])
        check(st == 200 and a == {"ok": False, "why": "conflict"}, "a run looked for on another page: a conflict %s" % a)

        # somebody else's lock; a user who may not change the section
        calls()
        LOCKS["oneedit"] = "someone-else"
        st, a = save(vp, [(1, keys[new_title], new_title, "Locked out")])
        seen = calls()
        check(st == 200 and a == {"ok": False, "why": "locked"} and LOCKS["oneedit"] == "someone-else" and
              "PUT" not in seen and "UNLOCK" not in seen,
              "a section somebody else has locked: not saved, and their lock left alone %s %s" % (a, seen))
        LOCKS["oneedit"] = ""
        FILES["oneedit"]["extra"]["UserCanWrite"] = False
        st, a = save(vp, [(1, keys[new_title], new_title, "Not allowed")])
        seen = calls()
        check(st == 200 and a == {"ok": False, "why": "denied"} and "LOCK" not in seen,
              "a user the library does not let change the section: denied, not even locked %s %s" % (a, seen))
        FILES["oneedit"]["extra"] = dict(caps)
        check("section is locked by another program; its lock: someone-else" in open(path).read(),
              "the log names the other lock")

        # what the page may not send
        for what, edits in (("no runs", []),
                            ("a malformed identity", [(1, "xyz", new_title, "a")]),
                            ("a line feed in the text", [(1, keys[new_title], new_title, "two\nlines")]),
                            ("page 0", [(0, keys[new_title], new_title, "a")])):
            st, a = save(vp, edits)
            check(st == 400 and a == {"ok": False, "why": "bad"},
                  "a request with %s is refused, the page told so as this server's refusal (%s %s)" % (what, st, a))
        st, a = save(vp, [(1, keys[new_title], new_title, "a")], sec="7")
        check(st == 400 and a == {"ok": False, "why": "bad"}, "a section the view does not have is refused (%s)" % st)
        check("PUT" not in calls(), "... and none of them reaches the host")
        log = open(path).read()
        check("OneNote: request refused: a save of text: it is not of the form the editing page sends" in log and
              "OneNote: request refused: a save of text: the notebook has no such section" in log,
              "each refusal is in the log, with why (from 1.0: before, nothing was)")

        # the view action of the same notebook does not edit; nor does the
        # edit action of a server that is not told to (onenote_checks)
        st, h, html = open_nb("edit=0&")
        vv = re.search(rb'<iframe src="(/oo/s/[A-Za-z0-9_-]{43}/view\.html)"', html)
        vv = vv.group(1).decode() if vv else None
        st, h, body = section(vv)
        check(st == 200 and "sandbox" in h.get("Content-Security-Policy", "") and b"<script" not in body,
              "the view action shows the same notebook read-only: no script, a sandbox")
        st, a = save(vv, [(1, keys[new_title], new_title, "From a view")])
        check(st == 404 and a == {"ok": False, "why": "session"} and
              "OneNote: request refused: the notebook was opened to be viewed, not edited: /onesave" in open(path).read(),
              "a view's session has no onesave: refused as no editing session, and logged (%s %s)" % (st, a))
        # a session this server does not have: the page is told so, and the
        # log says once a minute how many there were and the two reasons
        lost = "/oo/s/" + "A" * 43 + "/"
        st, h, b = req("POST", lost + "onechange?s=0", b"remove x y\n", {"Content-Type": "text/plain"},
                       port=SWITCH_PORT)
        st2, h2, b2 = req("POST", lost + "onesave", b"s=0&n=1", hdr, port=SWITCH_PORT)
        answers = []
        for x in (b, b2):
            try:
                answers.append(json.loads(x))
            except ValueError:
                answers.append(x[:40])
        said = None
        for _ in range(100):
            said = re.search(r"OneNote: changes refused in the last minute, as their editing session is not this "
                             r"server's: (\d+) \(the session ended", open(path).read())
            if said:
                break
            time.sleep(0.1)
        check(st == 404 and st2 == 404 and answers == [{"ok": False, "why": "session"}] * 2 and said and
              said.group(1) == "2",
              "changes for a session this server does not have: \"session\" to the page, counted in the log "
              "with why (%s %s %s %s)" % (st, st2, answers, said and said.group(1)))
        onenote_edit_browser_checks(vp, new_title)
        onenote_cobalt_save_checks(path, open_nb, keys_of, save, form, hdr, sample)
        onenote_new_section_checks(path, form, hdr, sample)
        onenote_new_page_checks(path, form, hdr, sample)
        onenote_change_checks(path, form, hdr, sample)
        onenote_version_checks(path, form, hdr)
        onenote_copy_checks(path, form, hdr, sample)
        onenote_level_checks(path, form, hdr, sample)
        onenote_edit_ahead_checks(form, hdr)
    finally:
        server_stop(p)
        lf.close()


def onenote_edit_ahead_checks(form, hdr):
    """The colours of the tabs in the view that edits (onenote_ahead_checks
    has the view that does not): the page does not link the stylesheet - a
    stylesheet the parser finds holds the page's script back until it has
    come - but says that there is one to ask for (data-ahead), and the
    script adds the link (web/onenote.js). In Chromium: the page can be
    edited while the sections are read ahead, and the tabs get their
    colours when they have been."""
    sys.path.insert(0, HERE)
    import one_pack
    caps = {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True}
    for fid, name, colour in (("eaA", "A Yellow.one", 0x0069D8FF), ("eaB", "B Green.one", 0x00AEBA91),
                              ("eaC", "C Purple.one", 0x00DE9EB4)):
        FILES[fid] = {"name": name, "child": True, "extra": dict(caps),
                      "content": one_pack.Packer(one_pack.Sample(colour), one_pack.random.Random(1), True, False,
                                                 []).write(True)}
    FOLDERS["nbea"] = {"name": "Coloured For Editing",
                       "children": [(FILES[f]["name"], f) for f in ("eaA", "eaB", "eaC")]}
    src = "http://127.0.0.1:%d/wopi/folders/nbea" % MOCK_PORT

    def open_nb():
        st, h, html = req("POST", "/oo/onenote?WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr,
                          port=SWITCH_PORT)
        m = re.search(rb'<iframe src="(/oo/s/[A-Za-z0-9_-]{43}/view\.html)"', html)
        return m.group(1).decode() if m else None

    vp = open_nb()
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    csp = h.get("Content-Security-Policy", "")
    check(st == 200 and re.search(rb'<body data-sid="[A-Za-z0-9_-]{43}" data-sec="0" data-ahead="1">', body) and
          re.findall(rb'rel="stylesheet" href="([^"]*)"', body)[1:] == [] and b'/onetags.css">' in body and
          "style-src 'unsafe-inline' 'self'; script-src 'self'" in csp and "sandbox" not in csp,
          "the view that edits: a page whose notebook has sections to read ahead says so to its script "
          "(data-ahead) and links no stylesheet itself but the tags' drawings; its policy lets it load this "
          "server's (%s)" % csp)
    st, h, css = req("GET", vp.rsplit("/", 1)[0] + "/s0.css", port=SWITCH_PORT) if vp else (0, {}, b"")
    st2, h2, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    csp = h2.get("Content-Security-Policy", "")
    check(st == 200 and css.count(b"border-color:#") == 3 and st2 == 200 and b"data-ahead" not in body and
          "style-src 'unsafe-inline' 'self'; script-src 'self'" in csp,
          "... and once they are read, the page says nothing of it (%s)" % csp)
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - the colours of the tabs of the editing page in a browser are skipped")
        return
    # a session of its own: its sections are not read yet; one takes two
    # seconds to fetch
    SLOW["eaB"] = 2.0
    vp = open_nb()
    grey = "rgb(187, 187, 187)"
    want = ["rgb(242, 168, 47)", "rgb(74, 185, 210)", "rgb(111, 69, 155)"]
    with sync_playwright() as p:
        b = p.chromium.launch()
        pg = b.new_page(viewport={"width": 1280, "height": 720})
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.on("console", lambda m: errs.append(m.text) if m.type == "error" else None)
        colours = lambda: pg.evaluate("[...document.querySelectorAll('.tabs a')].map(function (e) "
                                      "{ return getComputedStyle(e).borderInlineStartColor; })")
        t0 = time.time()
        pg.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, vp), wait_until="commit")
        # the script has run when a run can be edited: long before the
        # stylesheet has come
        editable = None
        for _ in range(100):
            editable = pg.evaluate("(document.querySelector('#s0-1 h3') || {}).contentEditable")
            if editable == "true":
                break
            time.sleep(0.05)
        ran = time.time() - t0
        early = colours()
        link = pg.evaluate("(document.querySelector('head link[rel=stylesheet]:last-of-type') || {}).href || ''")
        late = early
        for _ in range(100):
            late = colours()
            if late == want:
                break
            time.sleep(0.1)
        b.close()
    SLOW.pop("eaB", None)
    # that the script ran before the stylesheet came is what the grey tabs
    # say: the stylesheet takes the two seconds of the slow section at least
    check(editable == "true" and early == [want[0], grey, grey] and
          link.endswith(vp.rsplit("/", 1)[0] + "/s0.css") and late == want and not errs,
          "in Chromium, the view that edits: the page can be edited %.1f s after it was asked for, before the "
          "stylesheet has come (the tabs still grey) - the stylesheet its script asks for holds nothing back - "
          "and the tabs have their colours when the sections are read %s %s %s" % (ran, early, late, errs[:1]))


def onenote_edit_browser_checks(vp, title):
    """The editing page in Chromium: a title is changed, the paragraph is
    left, and the page says it saved - the script under the page's policy,
    with no error."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - the editing page in a browser is skipped")
        return
    with sync_playwright() as p:
        b = p.chromium.launch()
        pg = b.new_page(viewport={"width": 1280, "height": 720})
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.on("console", lambda m: errs.append(m.text) if m.type == "error" else None)
        pg.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, vp.rsplit("/", 1)[0] + "/s0.html"))
        h3 = pg.locator("#s0-1 h3")
        editable = h3.get_attribute("contenteditable")
        h3.click()
        pg.keyboard.press("End")
        pg.keyboard.type(" in Chromium")
        pg.keyboard.press("Enter")          # leaves the title, does not split it
        # waited for from here, not with wait_for_function: that evaluates
        # its predicate as a string in the page, which the page's policy
        # forbids (no unsafe-eval) - as it should
        said = ""
        for _ in range(300):
            said = pg.evaluate("document.getElementById('onestat').textContent")
            if said not in ("", "Saving\u2026"):
                break
            time.sleep(0.1)
        link = pg.evaluate("document.querySelector('.plist a').textContent")
        b.close()
    check(editable == "true" and said == "Saved" and link == title + " in Chromium" and not errs,
          "in Chromium a title is edited and saved when it is left; the page says so and the page list shows it "
          "(%s, %r, %r, errors %s)" % (editable, said, link, errs))
    check((title + " in Chromium").encode() in FILES["oneedit"]["content"].replace(b"\x00", b"") or
          (title + " in Chromium").encode("utf-16-le") in FILES["oneedit"]["content"],
          "... and the section on the host has it")


def onenote_new_section_checks(logpath, form, hdr, sample):
    """A section added to a notebook as OneNote Online adds one (app.c,
    h_onenote_new): the edit view's band has a button for it; the name
    sent is checked, the worker writes the Put Changes that makes a new
    file (onepkg.c, one_pkg_new_section), and it goes to the notebook's
    folder through cobalt - ExecuteCellStorageRelativeRequest, the file's
    name as X-WOPI-RelativeTarget in UTF-7. The test host applies it as a
    host does (one_pack.cobalt_apply: no expected storage index and flag A,
    so only where no file of that name is), and the new section is then one
    of the notebook's, read through cobalt when its page is asked for."""
    caps = {"UserCanWrite": True, "SupportsCobalt": True}
    FILES["onefirst"] = {"name": "First.one", "child": True, "content": sample, "extra": dict(caps),
                         "cobalt": one_pack.cobalt_answer(sample)}
    FOLDERS["nbadd"] = {"name": "Gets Sections", "children": [("First.one", "onefirst")]}
    src = "http://127.0.0.1:%d/wopi/folders/nbadd" % MOCK_PORT
    st, h, html = req("POST", "/oo/onenote?WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr, port=SWITCH_PORT)
    vp = re.search(rb'<iframe src="(/oo/s/([A-Za-z0-9_-]{43})/view\.html)"', html)
    base = "/oo/s/%s/" % vp.group(2).decode() if vp else "/oo/s/none/"
    st, h, body = req("GET", base + "view.html", port=SWITCH_PORT)
    check(st == 200 and b'<button type="button" class="add" id="onenew">Section</button>' in body,
          "the edit view of a notebook listed as a folder: the band's Section is a button")

    def new(name):
        st, h, b = req("POST", base + "onenew", urllib.parse.urlencode({"name": name}).encode(), hdr,
                       port=SWITCH_PORT)
        try:
            return st, json.loads(b)
        except ValueError:
            return st, b

    del folder_cobalt[:]
    name = "Neuer Abschnitt ä + 1"
    st, a = new(name)
    made = [t for n, t in FOLDERS["nbadd"]["children"] if n == name + ".one"]
    seen = list(folder_cobalt)
    check(st == 200 and a == {"ok": True, "section": 1} and len(seen) == 1 and seen[0][1] == name + ".one" and
          seen[0][4] == "applied" and len(made) == 1,
          "a new section: one ExecuteCellStorageRelativeRequest to the notebook's folder, the file's name as "
          "X-WOPI-RelativeTarget in UTF-7 (decoded: %r), applied by the host, and the page told its number (%s %s)"
          % (seen[0][1] if seen else None, st, a))
    posts = [hh for m, fid, hh in wopi_seen if m == "FOLDERPOST" and fid == "nbadd"]
    check(posts and posts[-1].get("X-WOPI-Override") == "COBALT" and seen and
          seen[0][3]["url"] == src and
          seen[0][2][:12] == bytes.fromhex("0c000b009ccf29f33994069b"),
          "... a POST to the folder with X-WOPI-Override COBALT, MS-FSSHTTP's XML naming the folder by its full "
          "address, a Put Changes inside")
    check(posts and posts[-1].get("Accept-Encoding") == "identity",
          "... asking for an answer without a content coding (Accept-Encoding: identity): the server decodes none "
          "(%r)" % (posts[-1].get("Accept-Encoding") if posts else None))
    rel = posts[-1].get("X-WOPI-RelativeTarget", "") if posts else ""
    check(rel and all(32 <= ord(c) < 127 for c in rel) and "+" in rel,
          "... the header itself is ASCII: the name in UTF-7 (%r)" % rel)
    log = open(logpath).read()
    check(("OneNote: section created: %s.one: " % name) in log and " bytes through cobalt" in log,
          "the log says the section was made, and how")
    st, h, body = req("GET", base + "s1.html", port=SWITCH_PORT)
    log = open(logpath).read()
    check(st == 200 and ("OneNote: section shown: %s.one; the worker says: OneNote: read: cobalt" % name) in log and
          ('>%s</a>' % name).encode() in body.replace(b"&#43;", b"+"),
          "its page: the new section, read through cobalt from what the host now holds, its tab in the notebook "
          "(%s)" % st)
    st, a = new(name)
    check(st == 200 and a == {"ok": False, "why": "exists"} and len(folder_cobalt) == 1,
          "the same name again: \"exists\", and the host is not asked (%s)" % a)
    # a file of that name that someone else made after the view was opened:
    # the host refuses (coherency failure), nothing is overwritten
    FILES["othermade"] = {"name": "Other.one", "child": True, "content": sample, "extra": dict(caps),
                          "cobalt": one_pack.cobalt_answer(sample)}
    FOLDERS["nbadd"]["children"].append(("Other.one", "othermade"))
    st, a = new("Other")
    check(st == 200 and a == {"ok": False, "why": "exists"} and folder_cobalt[-1][4] == "coherency" and
          FILES["othermade"]["content"] == sample,
          "a file of that name the view did not know of: the host answers coherency failure, nothing is "
          "overwritten, the page is told \"exists\" (%s)" % a)
    before = len(folder_cobalt)
    bad = [(n, new(n)) for n in ("a/b", "a:b", " lead", "trail.", "~tmp", "", "x" * 121)]
    check(all(r == (200, {"ok": False, "why": "name"}) for n, r in bad[:5] + bad[6:]) and bad[5][1][0] == 200 and
          len(folder_cobalt) == before,
          "names a document library does not take are refused before the host is asked (%s)"
          % [(n[:6], r[1]) for n, r in bad])
    FOLDERS["nbadd"]["cobalt_status"] = 501
    st, a = new("Without Cobalt")
    del FOLDERS["nbadd"]["cobalt_status"]
    check(st == 200 and a == {"ok": False, "why": "unsupported"} and
          "cobalt request failed (a new section)" in open(logpath).read(),
          "a host that does not take cobalt (501): \"unsupported\", logged (%s)" % a)
    FOLDERS["nbadd"]["cobalt_xml_error"] = "CellRequestFail"
    st, a = new("Refused In XML")
    del FOLDERS["nbadd"]["cobalt_xml_error"]
    check(st == 200 and a == {"ok": False, "why": "failed"} and
          "OneNote: section not created: Refused In XML.one: the host did not take it" in open(logpath).read() and
          "(CellRequestFail)" in open(logpath).read(),
          "a refusal in the answer's XML: \"failed\", and the log names the host's code (%s)" % a)
    FOLDERS["nbadd"]["cobalt_form"] = "message"
    st, a = new("As SharePoint Answers")
    del FOLDERS["nbadd"]["cobalt_form"]
    log = open(logpath).read()
    check(st == 200 and isinstance(a, dict) and a.get("ok") is True and isinstance(a.get("section"), int) and
          folder_cobalt[-1][4] == "applied" and
          "OneNote: section created: As SharePoint Answers.one: " in log and
          "OneNote: new section: As SharePoint Answers.one" not in log,
          "the host's answer as a whole MIME message (SharePoint Server 2019): read, the section made, and no "
          "word of an unread answer in the log (%s)" % a)
    onenote_new_section_browser_checks(base)
    FOLDERS["nbraw"] = {"name": "Answers Unread", "children": [("First.one", "onefirst")],
                        "cobalt_raw": b"\x00\x01 not an answer"}
    src = "http://127.0.0.1:%d/wopi/folders/nbraw" % MOCK_PORT
    st, h, html = req("POST", "/oo/onenote?WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr, port=SWITCH_PORT)
    vp = re.search(rb'<iframe src="(/oo/s/([A-Za-z0-9_-]{43})/view\.html)"', html)
    onenote_new_section_unread_browser_checks("/oo/s/%s/" % vp.group(2).decode() if vp else "/oo/s/none/", logpath)

    # a notebook the document library has just made - an empty folder - in
    # the editing view: it opens, its page has the button and says why it
    # shows no section, and the first section added is section 0
    FOLDERS["nbempty"] = {"name": "Just Made", "children": []}
    src = "http://127.0.0.1:%d/wopi/folders/nbempty" % MOCK_PORT
    st, h, html = req("POST", "/oo/onenote?WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr, port=SWITCH_PORT)
    vp = re.search(rb'<iframe src="(/oo/s/([A-Za-z0-9_-]{43})/view\.html)"', html)
    base = "/oo/s/%s/" % vp.group(2).decode() if vp else "/oo/s/none/"
    st, h, body = req("GET", base + "view.html", port=SWITCH_PORT)
    log = open(logpath).read()
    check(st == 200 and b'id="onenew"' in body and b"This notebook has no sections yet." in body and
          b'<a class="d' not in body and
          "OneNote: notebook without sections: Just Made: the host lists no section in it (an index: no, folders: 0)."
          " A notebook the document library has just made is empty until a section is added to it; this editing "
          "view adds one with its Section button" in log,
          "a notebook just made, an empty folder, in the editing view: it opens, its page has the Section button "
          "and says it has no section yet, no tab; the log says so (%s)" % st)
    st, h, b = req("POST", base + "onenew", urllib.parse.urlencode({"name": "Erster"}).encode(), hdr,
                   port=SWITCH_PORT)
    try:
        a = json.loads(b)
    except ValueError:
        a = b
    st2, h2, body2 = req("GET", base + "s0.html", port=SWITCH_PORT)
    check(st == 200 and a == {"ok": True, "section": 0} and st2 == 200 and b">Erster</a>" in body2 and
          [n for n, t in FOLDERS["nbempty"]["children"]] == ["Erster.one"],
          "... and its first section is made in the folder and shown as the notebook's section 0 (%s %s, %s)"
          % (st, a, st2))
    # its first page, the only one: the page list does not offer to take it
    # out (onehtml.c, data-x), and the worker would not (lokworker.c,
    # "unpage") - a section without a page is read as a file that does not
    # list its pages
    st, h, b = req("POST", base + "onepage", urllib.parse.urlencode({"s": "0", "name": "Only page"}).encode(), hdr,
                   port=SWITCH_PORT)
    st2, h2, body2 = req("GET", base + "s0.html", port=SWITCH_PORT)
    only = re.search(rb'<article class="page" id="s0-1" data-g="([0-9a-f]{32}\.[0-9]+)">', body2)
    st3, h3, b3 = req("POST", base + "onechange?s=0", b"unpage %s\n" % (only.group(1) if only else b"none"),
                      {"Content-Type": "text/plain; charset=utf-8"}, port=SWITCH_PORT)
    check(st == 200 and json.loads(b) == {"ok": True} and b'<a href="#s0-1">Only page</a>' in body2 and
          st3 == 200 and json.loads(b3) == {"ok": False, "why": "failed"} and
          "the section's only page is not taken out of it" in open(logpath).read(),
          "the section's only page: not marked as one that can be taken out, and not taken out when asked - the "
          "log says why (%s %s)" % (b[:60], b3[:60]))


def onenote_new_page_checks(logpath, form, hdr, sample):
    """A page added to a section as OneNote Online adds one (app.c,
    h_onenote_page): the editing view's page column has a button for it; the
    title sent is checked, the section is read through cobalt, the worker
    writes the Put Changes that adds the page (onepkg.c, one_pkg_new_page),
    the test host applies it as a host does (one_pack.cobalt_apply: the
    expected storage index must be its own), and the section read again has
    the page last, with its title, written by the user (an author object
    with the name of the section's CheckFileInfo). In SharePoint's answer
    form too; a
    section changed meanwhile is read again and the page made anew; a host
    without cobalt, a user who may not write, and titles the server does not
    take are refused before anything changes."""
    caps = {"UserCanWrite": True, "SupportsCobalt": True}
    FILES["pgsec"] = {"name": "A With Pages.one", "child": True, "content": sample, "extra": dict(caps),
                      "cobalt": one_pack.cobalt_answer(sample)}
    FILES["pgplain"] = {"name": "B Without Cobalt.one", "child": True, "content": sample,
                        "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True}}
    FILES["pgro"] = {"name": "C Read Only.one", "child": True, "content": sample,
                     "extra": {"UserCanWrite": False, "SupportsCobalt": True}, "cobalt": one_pack.cobalt_answer(sample)}
    # the notebook lists its sections by name: A, B, C are sections 0, 1, 2
    FOLDERS["nbpage"] = {"name": "Gets Pages", "children": [("A With Pages.one", "pgsec"),
                                                            ("B Without Cobalt.one", "pgplain"),
                                                            ("C Read Only.one", "pgro")]}
    src = "http://127.0.0.1:%d/wopi/folders/nbpage" % MOCK_PORT
    st, h, html = req("POST", "/oo/onenote?WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr, port=SWITCH_PORT)
    vp = re.search(rb'<iframe src="(/oo/s/([A-Za-z0-9_-]{43})/view\.html)"', html)
    base = "/oo/s/%s/" % vp.group(2).decode() if vp else "/oo/s/none/"

    def titles(k):
        st, h, body = req("GET", base + "s%d.html" % k, port=SWITCH_PORT)
        # the editing view's titles are its h3s (onehtml.c), one a page
        return st, re.findall(rb"<h3[^>]*>([^<]*)</h3>", body), body

    def add(k, title):
        st, h, b = req("POST", base + "onepage", urllib.parse.urlencode({"s": str(k), "name": title}).encode(),
                       hdr, port=SWITCH_PORT)
        try:
            return st, json.loads(b)
        except ValueError:
            return st, b

    st, before, body = titles(0)
    check(st == 200 and b'<button type="button" class="add" id="onepage">Page</button>' in body and
          b'<div class="bp"><div class="srch"><input type="search" id="onefind" spellcheck="false" autocomplete="off" '
          b'placeholder="Search this page" aria-label="Search this page"><span class="cnt" id="onefindn" '
          b'aria-live="polite"></span>' in body and b'class="pin"' not in body and b'aria-disabled="true" title' not in body,
          "the editing view of a section: the page column's Page is a button, the search box a field to type in "
          "(Search this page), no pin")
    del cobalt_applied[:]
    title = "Neue Seite ä + 1"
    st, a = add(0, title)
    log = open(logpath).read()
    st2, after, body = titles(0)
    check(st == 200 and a == {"ok": True} and cobalt_applied == [("pgsec", "applied")] and
          after == before + [title.encode()] and
          ("OneNote: page added: A With Pages.one: %s (" % title) in log and " bytes by a Put Changes through cobalt)" in log,
          "a new page: the section read through cobalt, the Put Changes applied by the host, the section read again "
          "with the page last and its title, the log says so (%s %s, %s)" % (st, a, after[-1:]))
    # its title written by the user (1.0.1430): the name of the section's
    # CheckFileInfo - the notebook's CheckFolderInfo has none - on an author
    # object the title's element references as both its authors
    keyed = re.findall(rb'<h3[^>]*data-k="([0-9a-f]{32}\.[0-9]+)"[^>]*>([^<]*)</h3>', body)
    who = onenote_authors(FILES["pgsec"]["content"], [keyed[-1][0].decode()] if keyed else [])
    check(who["names"] == ["Test User"] and who["paras"] == [("Test User", "Test User")],
          "the new page's title written by the user: one author object, \"Test User\" (the section's "
          "CheckFileInfo), both authors of the title (%s)" % who)
    FILES["pgsec"]["cobalt_form"] = "message"
    st, a = add(0, "Second New")
    del FILES["pgsec"]["cobalt_form"]
    st2, after2, body = titles(0)
    check(st == 200 and a == {"ok": True} and after2 == after + [b"Second New"],
          "... with the host's answers as a whole MIME message, as SharePoint Server 2019 sends them (%s)" % a)
    FILES["pgsec"]["cobalt_coherency"] = 1
    st, a = add(0, "After A Change")
    st2, after3, body = titles(0)
    check(st == 200 and a == {"ok": True} and after3 == after2 + [b"After A Change"] and
          "OneNote: the section changed while a page was added, read again" in open(logpath).read(),
          "a section that changed meanwhile (coherency failure): read again, the page made anew, added once (%s)" % a)
    # the new page's title is a run like any: the editing view marks it, and
    # a save changes it (the writer stored RichEditTextUnicode, with its null)
    keyed = re.findall(rb'<h3[^>]*data-k="([0-9a-f.]+)"[^>]*>([^<]*)</h3>', body)
    st = a = None
    if keyed and keyed[-1][1] == b"After A Change":
        f = [("s", "0"), ("n", "1"), ("p0", str(len(after3))), ("k0", keyed[-1][0].decode()),
             ("o0", "After A Change"), ("t0", "Renamed In The View")]
        st, h, b = req("POST", base + "onesave", urllib.parse.urlencode(f).encode(), hdr, port=SWITCH_PORT)
        try:
            a = json.loads(b)
        except ValueError:
            a = b
    st2, after4, body = titles(0)
    check(st == 200 and a == {"ok": True} and after4 == after2 + [b"Renamed In The View"],
          "the new page's title can be changed in the editing view and saved, as any title (%s %s)" % (st, a))
    after3 = after4
    content = FILES["pgsec"]["content"]
    bad = [add(0, t) for t in ("x" * 256, "a\tb", "line\nbreak")]
    check(all(r == (200, {"ok": False, "why": "name"}) for r in bad) and FILES["pgsec"]["content"] == content,
          "titles the server does not take - 256 characters, a control character - are refused before the host is "
          "asked (%s)" % [r[1] for r in bad])
    st, a = add(1, "Nowhere")
    check(st == 200 and a == {"ok": False, "why": "unsupported"} and
          "OneNote: page not added: B Without Cobalt.one: the host does not offer cobalt for the section" in
          open(logpath).read(),
          "a host that does not offer cobalt for the section: \"unsupported\", logged (%s)" % a)
    st, a = add(2, "Nowhere")
    check(st == 200 and a == {"ok": False, "why": "denied"},
          "a section this user may not change: \"denied\" (%s)" % a)
    st, a = add(9, "Nowhere")
    check(st == 400, "a section the view does not have is refused (%s)" % st)
    onenote_new_page_browser_checks(base, len(after3))


def onenote_authors(section, keys):
    """who a section says wrote paragraphs (onepkg.c, "Who wrote a
    paragraph"): {"names": the names of all its author objects, "paras":
    for each paragraph's identity in keys (data-k), the names of the first
    and last author of an element holding it, the latest such element of the
    section's objects - None for one it lacks}"""
    objs = one_pack.section_objects(section)
    names = [one_pack.author_name(o) for o in objs.values() if o.get("jcid") == one_pack.JCID_AUTHOR]
    held = {}
    for o in objs.values():
        props = one_pack.object_props(o) if o.get("jcid") == one_pack.JCID_ELEMENT else None
        for c in (props or {}).get(0x24001C1F) or []:
            g, n = one_pack.xguid_parts(c)
            held["%s.%d" % (g.hex(), n)] = tuple(
                one_pack.author_name(objs.get(props.get(prid), {})) if props.get(prid) else None
                for prid in (one_pack.PRID_AUTHOR_FIRST, one_pack.PRID_AUTHOR_LAST))
    return {"names": names, "paras": [held.get(k, (None, None)) for k in keys]}


# the contexts of the two versions of the sample with a history (one_pack.py,
# Sample: the older first), as the view names them in the versions' entries
VER_CTX = [(hashlib.md5(t).hexdigest() + ".1").encode() for t in (b"version one", b"version two")]


def onenote_version_checks(logpath, form, hdr):
    """A page's versions (app.c, h_onenote_version; lokworker.c,
    run_oneversion; web/onenote.js, "the versions of a page"), on the sample
    with a history (one_pack.py: page one has two versions): the section's
    page lists them, hidden; a version asked of the server is its article,
    read through cobalt and by GetFile alike; one that is not there is
    "gone", a request not of the form is refused, a host that does not give
    the section a failure. In Chromium the page list's menu has Show
    Versions for the page that has versions and for no other; the versions
    are listed with their day and who made them; one chosen is read and
    shown with its bar, read-only; Hide Versions takes them away again."""
    hist = one_pack.Packer(one_pack.Sample(history=True), one_pack.random.Random(1), True, False, []).write(True)
    FILES["versec"] = {"name": "A Versions.one", "child": True, "content": hist,
                       "extra": {"UserCanWrite": True, "SupportsCobalt": True}, "cobalt": one_pack.cobalt_answer(hist)}
    FILES["verplain"] = {"name": "B By GetFile.one", "child": True, "content": hist,
                         "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True}}
    FILES["verdel"] = {"name": "C Deletes.one", "child": True, "content": hist,
                       "extra": {"UserCanWrite": True, "SupportsCobalt": True}, "cobalt": one_pack.cobalt_answer(hist)}
    FILES["verkeep"] = {"name": "D In Chromium.one", "child": True, "content": hist,
                        "extra": {"UserCanWrite": True, "SupportsCobalt": True}, "cobalt": one_pack.cobalt_answer(hist)}
    FOLDERS["nbver"] = {"name": "Has Versions", "children": [("A Versions.one", "versec"),
                                                             ("B By GetFile.one", "verplain"),
                                                             ("C Deletes.one", "verdel"),
                                                             ("D In Chromium.one", "verkeep")]}
    src = "http://127.0.0.1:%d/wopi/folders/nbver" % MOCK_PORT
    st, h, html = req("POST", "/oo/onenote?WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr, port=SWITCH_PORT)
    vp = re.search(rb'<iframe src="(/oo/s/([A-Za-z0-9_-]{43})/view\.html)"', html)
    base = "/oo/s/%s/" % vp.group(2).decode() if vp else "/oo/s/none/"

    def ver(k, key, place, n):
        st, h, b = req("GET", base + "onever?s=%s&p=%s&n=%s&v=%s" % (k, key, place, n), port=SWITCH_PORT)
        return st, h, b

    st, h, body = req("GET", base + "s0.html", port=SWITCH_PORT)
    nav = re.search(rb'<nav class="plist">\n(.*?)</nav>', body, re.S)
    key = re.search(rb'<article class="page" id="s0-1" data-g="([0-9a-f]{32}\.[0-9]+)">', body)
    key = key.group(1).decode() if key else "0" * 32 + ".1"
    check(st == 200 and nav is not None and nav.group(1).split(b"\n")[:3] == [
        b'<a href="#s0-1" data-v="2">Read from SharePoint</a>',
        b'<a class="pv" hidden href="#s0-1v2" data-t="1463479187" data-c="%s">Ada &lt;Example&gt;</a>' % VER_CTX[1],
        b'<a class="pv" hidden href="#s0-1v1" data-t="1463055390" data-c="%s">Ben Example</a>' % VER_CTX[0]] and
          b".plist a[hidden]{display:none}" in body,
          "a section's page lists the versions of a page after it, hidden, and its style keeps them hidden (%s)" % st)
    st, h, b = ver(0, key, 1, 1)
    log = open(logpath).read()
    check(st == 200 and h.get("Content-Type", "").startswith("text/html") and
          b.startswith(b'<article class="page ver" id="s0-1v1">') and b.count(b"<article") == 1 and
          b">First title</h3>" in b and b">Text of the oldest version.</p>" in b and b"{{" not in b and
          re.search(rb' data-(?:g|o|k|c|p)="', b) is None and "sandbox" in h.get("Content-Security-Policy", "") and
          h.get("Cache-Control") == "no-store" and "OneNote: version shown: A Versions.one, version 1" in log,
          "a version asked of the server: its article, placed in the section, its notes filled in, nothing in it "
          "that names an object; not kept by a browser, a sandbox when opened by itself; logged (%s)" % st)
    st2, h2, b2 = ver(1, key, 1, 2)
    check(st2 == 200 and b2.startswith(b'<article class="page ver" id="s1-1v2">') and
          b">Text of the newer version.</p>" in b2,
          "... and of a section the host gives by GetFile only: the same way, the other version (%s)" % st2)
    st, h, b = ver(0, key, 1, 3)
    st2, h2, b2 = ver(0, "0" * 32 + ".9", 1, 1)
    check(st == 404 and json.loads(b) == {"ok": False, "why": "gone"} and st2 == 404 and
          "OneNote: version not shown: the page or the version is not in the section any more" in open(logpath).read(),
          "a version the page does not have, and a page the section does not have: 404, \"gone\", logged (%s %s)"
          % (st, st2))
    bad = [ver(0, key, 1, 0)[0], ver(0, key, 0, 1)[0], ver(0, "nokey", 1, 1)[0], ver(0, key + "x", 1, 1)[0],
           ver(9, key, 1, 1)[0], req("GET", base + "onever?s=0&p=%s&n=1" % key, port=SWITCH_PORT)[0],
           req("POST", base + "onever?s=0&p=%s&n=1&v=1" % key, b"", port=SWITCH_PORT)[0]]
    check(bad == [400, 400, 400, 400, 400, 400, 404],
          "a request not of the form - a version or a place of 0, what is no identity, a section the notebook does "
          "not have, a value missing - is refused, and only GET is answered (%s)" % bad)
    kept = FILES["verplain"]["content"]
    FILES["verplain"]["content"] = b"not a section"
    st, h, b = ver(1, key, 1, 1)
    FILES["verplain"]["content"] = kept
    check(st == 502 and json.loads(b) == {"ok": False, "why": "failed"} and
          "OneNote: version not shown: B By GetFile.one, version 1" in open(logpath).read(),
          "a section that cannot be read: 502, \"failed\", and the log says which version of which section (%s)" % st)

    # a version deleted (app.c, h_onenote_change: "unversion"; lokworker.c;
    # onepkg.c, one_pkg_remove_version): taken off its page's history by the
    # context its page is in, as its entry in the page list names it
    def unversion(k, page, ctx):
        st, h, b = req("POST", base + "onechange?s=%d" % k, ("unversion %s%s\n" % (page, ctx)).encode(),
                       port=SWITCH_PORT)
        try:
            return st, json.loads(b)
        except ValueError:
            return st, b

    def listed(k):
        st, h, body = req("GET", base + "s%d.html" % k, port=SWITCH_PORT)
        nav = re.search(rb'<nav class="plist">\n(.*?)</nav>', body, re.S)
        return nav.group(1).split(b"\n")[:3] if nav else [], re.findall(rb'<article class="page".*?</article>', body, re.S)

    nav0, arts0 = listed(2)
    del cobalt_applied[:]
    st, a = unversion(2, key, " " + VER_CTX[1].decode())
    nav1, arts1 = listed(2)
    st2, h2, b2 = ver(2, key, 1, 1)
    st3, h3, b3 = ver(2, key, 1, 2)
    check(st == 200 and a.get("ok") is True and cobalt_applied == [("verdel", "applied")] and nav1[:2] == [
        b'<a href="#s2-1" data-v="1">Read from SharePoint</a>',
        b'<a class="pv" hidden href="#s2-1v1" data-t="1463055390" data-c="%s">Ben Example</a>' % VER_CTX[0]] and
          b'class="pv"' not in nav1[2] and arts1 == arts0 and st2 == 200 and b">Text of the oldest version.</p>" in b2 and
          st3 == 404 and "OneNote: page changed: C Deletes.one: a version of a page taken off the page's history (" in
          open(logpath).read(),
          "a version deleted: the Put Changes applied by the host, the page lists one version, the one that is "
          "left, which is still read; the pages are as they were; logged (%s %s, %s)" % (st, a, nav1[:2]))
    st, a = unversion(2, key, " " + VER_CTX[1].decode())
    check(st == 200 and a == {"ok": False, "why": "conflict"},
          "... the same version again, which the page lists no more: \"conflict\", nothing changed (%s)" % (a,))
    st, a = unversion(2, key, " " + VER_CTX[0].decode())
    nav2, arts2 = listed(2)
    check(st == 200 and a.get("ok") is True and nav2[0] == b'<a href="#s2-1">Read from SharePoint</a>' and
          b'class="pv"' not in b"\n".join(nav2) and arts2 == arts0,
          "... the last version deleted: the page lists none and says so no more (%s, %s)" % (a, nav2[:1]))
    content = FILES["verplain"]["content"]
    bad = [unversion(1, key, " " + VER_CTX[0].decode()), unversion(0, key, ""), unversion(0, key, " nocontext"),
           unversion(0, "0" * 32 + ".9", " " + VER_CTX[0].decode())]
    check([r[1] for r in bad] == [{"ok": False, "why": "unsupported"}, {"ok": False, "why": "failed"},
                                  {"ok": False, "why": "failed"}, {"ok": False, "why": "conflict"}] and
          FILES["verplain"]["content"] == content and listed(0)[0][0] == b'<a href="#s0-1" data-v="2">Read from SharePoint</a>',
          "what cannot be: a section without cobalt (\"unsupported\"), no context or what is none (\"failed\"), a "
          "page that is not there (\"conflict\") - nothing changed (%s)" % [r[1] for r in bad])
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - the versions in a browser are skipped")
        return
    with sync_playwright() as p:
        br = p.chromium.launch()
        pg = br.new_page(viewport={"width": 1400, "height": 900}, locale="en-US", timezone_id="UTC")
        errs, got = [], None
        pg.on("pageerror", lambda e: errs.append(str(e)))
        try:
            pg.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, base + "s0.html"))
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            items = ("[].map.call(document.querySelectorAll('.pmenu button'), function (b) { return b.textContent; })")
            listed = ("[].map.call(document.querySelectorAll('.plist a'), function (a) { return [a.textContent, "
                      "a.offsetHeight > 0, a.className]; })")
            # the page with versions, and the one without
            pg.click(".plist a >> nth=0", button="right")
            first = pg.evaluate(items)
            pg.keyboard.press("Escape")
            pg.click(".plist a[href='#s0-2']", button="right")
            second = pg.evaluate(items)
            pg.keyboard.press("Escape")
            before = pg.evaluate(listed)
            pg.click(".plist a >> nth=0", button="right")
            pg.click(".pmenu button >> text=Show Versions")
            shown = pg.evaluate(listed)
            # a version chosen: read, shown in the place of the page, its
            # entry marked, a bar over it; nothing in it can be typed in
            with pg.expect_response(lambda r: "/onever?" in r.url, timeout=60000) as ri:
                pg.click(".plist a.pv >> nth=1")
            pg.wait_for_selector("#s0-1v1 .vbar", timeout=30000)
            pg.click("#s0-1v1 p")
            pg.keyboard.type("x")
            one = pg.evaluate("""(function () {
                var a = document.getElementById('s0-1v1'), b = a.querySelector('.vbar'), p = document.getElementById('s0-1');
                return [location.hash, a.offsetHeight > 0, p.offsetHeight > 0, b.querySelector('span').textContent,
                        b.querySelector('button').textContent, a.querySelector('h3').textContent,
                        a.querySelector('.el p').textContent, a.querySelectorAll('[contenteditable]').length,
                        document.querySelector('.plist a.pv.on').textContent, document.querySelectorAll('.el.unsaved').length];
            })()""")
            asked = ri.value.url.split("/onever?")[1]
            # the menu says Hide Versions now; the bar's button hides them:
            # the page itself is shown again, the version's article is gone
            pg.click(".plist a >> nth=0", button="right")
            menu2 = pg.evaluate(items)
            pg.keyboard.press("Escape")
            pg.click("#s0-1v1 .vbar button")
            hidden = pg.evaluate("[location.hash, document.getElementById('s0-1v1') === null, "
                                 "document.getElementById('s0-1').offsetHeight > 0, %s]" % listed)
            # a version that is gone meanwhile: said, nothing shown
            pg.click(".plist a >> nth=0", button="right")
            pg.click(".pmenu button >> text=Show Versions")
            pg.route("**/onever?*", lambda r: r.fulfill(status=404, content_type="application/json",
                                                      body='{"ok":false,"why":"gone"}'))
            pg.click(".plist a.pv >> nth=0")
            for _ in range(300):
                if pg.evaluate("/not in the section/.test(document.getElementById('onestat').textContent)"):
                    break
                pg.wait_for_timeout(100)
            gone = pg.evaluate("[document.getElementById('onestat').textContent, document.querySelectorAll('.page.ver').length]")
            # Delete on a version's bar, in a section of its own: it asks,
            # with Cancel in focus, and Escape leaves the version; Delete
            # takes it off the history - the page is shown, and the version
            # that is left is the only one listed
            pg2 = br.new_page(viewport={"width": 1400, "height": 900}, locale="en-US", timezone_id="UTC")
            pg2.on("pageerror", lambda e: errs.append(str(e)))
            pg2.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, base + "s3.html"))
            pg2.wait_for_selector(".rib .rtab.on", timeout=30000)
            pg2.click(".plist a >> nth=0", button="right")
            pg2.click(".pmenu button >> text=Show Versions")
            pg2.click(".plist a.pv >> nth=0")
            pg2.wait_for_selector("#s3-1v2 .vbar", timeout=30000)
            bar = pg2.evaluate("[].map.call(document.querySelectorAll('#s3-1v2 .vbar button'), function (b) { "
                               "return b.textContent; })")
            pg2.click("#s3-1v2 .vbar button >> text=Delete")
            ask = pg2.evaluate("""(function () {
                var m = document.querySelector('.pmenu');
                return [m.getAttribute('role'), m.querySelector('.pmttl').textContent, m.querySelector('.pmask').textContent,
                        [].map.call(m.querySelectorAll('button'), function (b) { return b.textContent; }),
                        document.activeElement.textContent];
            })()""")
            pg2.keyboard.press("Escape")
            kept = pg2.evaluate("[document.querySelector('.pmenu') === null, document.getElementById('s3-1v2') !== null]")
            pg2.click("#s3-1v2 .vbar button >> text=Delete")
            with pg2.expect_request(lambda r: "/onechange" in r.url, timeout=60000) as qi:
                with pg2.expect_navigation(timeout=120000):
                    pg2.click(".pmrow button >> text=Delete")
            pg2.wait_for_selector(".rib .rtab.on", timeout=30000)
            pg2.click(".plist a >> nth=0", button="right")
            pg2.click(".pmenu button >> text=Show Versions")
            deleted = [bar, ask, kept, qi.value.post_data, pg2.evaluate("location.hash"),
                       pg2.evaluate(listed.replace("s0", "s3"))]
            got = [first, second, before, shown, one, asked, menu2, hidden, gone, errs, deleted]
        except Exception as e:
            got = "%s: %s" % (type(e).__name__, str(e)[:300])
        br.close()
    plain = [["Read from SharePoint", True, ""], ["Ada <Example>", False, "pv"], ["Ben Example", False, "pv"],
             ["Second page", True, "l2"]]
    dated = [["Read from SharePoint", True, ""], ["05/17/2016 Ada <Example>", True, "pv"],
             ["05/12/2016 Ben Example", True, "pv"], ["Second page", True, "l2"]]
    again = [dated[0], dated[1][:1] + [False, "pv"], dated[2][:1] + [False, "pv"], dated[3]]
    check(got == [["New Page", "Move/Copy\u2026", "Show Versions"], ["New Page", "Move/Copy\u2026"], plain, dated,
                  ["#s0-1v1", True, False, "Version 1 (read-only): an earlier state of this page, as the section keeps it.",
                   "Hide Versions", "First title", "Text of the oldest version.", 0, "05/12/2016 Ben Example", 0],
                  "s=0&p=%s&n=1&v=1" % key, ["New Page", "Move/Copy\u2026", "Hide Versions"],
                  ["#s0-1", True, True, again],
                  ["This version is not in the section any more. Reload the page.", 0], []] + (got[10:] if
                                                                                               isinstance(got, list)
                                                                                               else []),
          "in Chromium: Show Versions for the page that has versions and no other; the versions listed with their "
          "day and who made them; one chosen is read and shown with its bar, read-only, its entry marked; Hide "
          "Versions shows the page again; a version that is gone is said (%s)"
          % (got[:10] if isinstance(got, list) else got,))
    want = [["Hide Versions", "Delete\u2026"],
            ["alertdialog", "Version 2: 05/17/2016 Ada <Example>",
             "Delete this version of the page? It cannot be restored here.", ["Delete", "Cancel"], "Cancel"],
            [True, True], "unversion %s %s\n" % (key, VER_CTX[1].decode()), "#s3-1",
            [["Read from SharePoint", True, ""], ["05/12/2016 Ben Example", True, "pv"], ["Second page", True, "l2"]]]
    check(isinstance(got, list) and len(got) == 11 and got[10] == want,
          "... Delete on a version's bar asks first, with Cancel in focus, and Escape leaves the version; Delete "
          "names the version by its context, and afterwards the page is shown and lists the version that is left "
          "(%s)" % (got[10] if isinstance(got, list) and len(got) == 11 else got,))


def onenote_copy_checks(logpath, form, hdr, sample):
    """A page moved or copied to a section (app.c, h_onenote_copy;
    lokworker.c, run_onecopy; onepkg.c, one_pkg_copy_page; web/onenote.js,
    "a page moved or copied"), in a notebook of four sections: A, the sample
    with a history; B, the sample itself - whose pages have the identities
    of A's, as a copy of a section file in a library has -; C, which this
    user may not change; D, which the host gives by GetFile only. A page of
    A copied to B is B's last page, read as it is in A, with its picture
    and without its versions; copied within A; a page of D, read by GetFile,
    copied to B; a page that is moved keeps the GUID it is named by, and is
    taken out of its section by the request the editing page sends next; a
    section that changed meanwhile is read again; what cannot be - a target
    without cobalt, a target or, for a move, a source this user may not
    change, a page that is gone, a request not of the form - is refused
    and changes nothing. In Chromium the page list's menu has Move/Copy,
    its box lists the notebook's sections, Copy and Move do what they say,
    and Move is there only for a page that can be taken out."""
    caps = {"UserCanWrite": True, "SupportsCobalt": True}
    hist = one_pack.Packer(one_pack.Sample(history=True), one_pack.random.Random(1), True, False, []).write(True)
    FILES["cpa"] = {"name": "A Source.one", "child": True, "content": hist, "extra": dict(caps),
                    "cobalt": one_pack.cobalt_answer(hist)}
    FILES["cpb"] = {"name": "B Target.one", "child": True, "content": sample, "extra": dict(caps),
                    "cobalt": one_pack.cobalt_answer(sample)}
    FILES["cpc"] = {"name": "C Read Only.one", "child": True, "content": sample,
                    "extra": {"UserCanWrite": False, "SupportsCobalt": True}, "cobalt": one_pack.cobalt_answer(sample)}
    FILES["cpd"] = {"name": "D By GetFile.one", "child": True, "content": sample,
                    "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True}}
    FOLDERS["nbcopy"] = {"name": "Moves Pages", "children": [("A Source.one", "cpa"), ("B Target.one", "cpb"),
                                                             ("C Read Only.one", "cpc"), ("D By GetFile.one", "cpd")]}
    src = "http://127.0.0.1:%d/wopi/folders/nbcopy" % MOCK_PORT
    st, h, html = req("POST", "/oo/onenote?WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr, port=SWITCH_PORT)
    vp = re.search(rb'<iframe src="(/oo/s/([A-Za-z0-9_-]{43})/view\.html)"', html)
    base = "/oo/s/%s/" % vp.group(2).decode() if vp else "/oo/s/none/"

    def pages(k):
        """section k as its editing view has it: (its titles, its articles
        without what names them, its pages' identities, its page list)"""
        st, h, body = req("GET", base + "s%d.html" % k, port=SWITCH_PORT)
        arts = re.findall(rb'<article class="page".*?</article>', body, re.S)
        bare = [re.sub(rb'id="s[0-9]+-[0-9]+"', b'id=""', re.sub(rb'(data-[a-z]+)="[0-9a-f]{32}\.[0-9]+"', rb'\1=""', a))
                for a in arts]
        keys = [m.group(1).decode() for m in (re.search(rb'data-g="([0-9a-f]{32}\.[0-9]+)"', a) for a in arts) if m]
        nav = re.search(rb'<nav class="plist">\n(.*?)</nav>', body, re.S)
        return ([re.findall(rb"<h3[^>]*>([^<]*)</h3>", a)[:1] for a in arts], bare, keys,
                nav.group(1).split(b"\n") if nav else [])

    def copy(s, key, t, m, **more):
        f = {"s": str(s), "p": key, "t": str(t), "m": str(m)}
        f.update(more)
        f = dict((k, v) for k, v in f.items() if v is not None)
        st, h, b = req("POST", base + "onecopy", urllib.parse.urlencode(f).encode(), hdr, port=SWITCH_PORT)
        try:
            return st, json.loads(b)
        except ValueError:
            return st, b

    ta, aa, ka, na = pages(0)
    tb, ab, kb, nb = pages(1)
    del cobalt_applied[:]
    st, a = copy(0, ka[0] if ka else "x", 1, 0)
    tb2, ab2, kb2, nb2 = pages(1)
    ta2, aa2, ka2, na2 = pages(0)
    log = open(logpath).read()
    check(st == 200 and a == {"ok": True} and cobalt_applied == [("cpb", "applied")] and
          "OneNote: page copied: A Source.one -> B Target.one (" in log,
          "a page of one section copied to another: read through cobalt, the Put Changes applied by the host of "
          "the section it goes to, logged from where to where (%s %s, %s)" % (st, a, cobalt_applied))
    check(len(ab2) == len(ab) + 1 and ab2[:len(ab)] == ab and bool(aa) and ab2[-1] == aa[0] and b"<img" in ab2[-1] and
          len(set(kb2)) == len(kb2) and (aa2, na2) == (aa, na),
          "... the section has one page more, the last, which reads as the page does - text, places, the picture -, "
          "the pages before it as they were, and the page's own section is as it was (%d -> %d pages)"
          % (len(ab), len(ab2)))
    check(len(nb2) >= 1 and nb2[-2:-1] == [b'<a href="#s1-%d" data-x="1">Read from SharePoint</a>' % len(ab2)] and
          b"data-v" in na[0] and b'class="pv"' not in b"\n".join(nb2),
          "... listed as a page of its own under its title, one that can be taken out again, and without the "
          "versions its page has (%s)" % nb2[-2:-1])
    del cobalt_applied[:]
    st, a = copy(0, ka[0] if ka else "x", 0, 0)
    ta3, aa3, ka3, na3 = pages(0)
    check(st == 200 and a == {"ok": True} and cobalt_applied == [("cpa", "applied")] and len(aa3) == len(aa) + 1 and
          aa3[:len(aa)] == aa and aa3[-1] == aa[0] and len(set(ka3)) == len(ka3),
          "a page copied within its section: one page more, read as the page, which is as it was, each under an "
          "identity of its own (%s %s, %d -> %d)" % (st, a, len(aa), len(aa3)))
    td, ad, kd, nd = pages(3)
    del cobalt_applied[:]
    st, a = copy(3, kd[1] if len(kd) > 1 else "x", 1, 0)
    tb3, ab3, kb3, nb3 = pages(1)
    check(st == 200 and a == {"ok": True} and cobalt_applied == [("cpb", "applied")] and len(ab3) == len(ab2) + 1 and
          len(ad) > 1 and ab3[-1] == ad[1] and b"<svg" in ab3[-1],
          "a page of a section the host gives by GetFile only, copied to one it offers cobalt for: read by GetFile, "
          "the copy with the page's ink (%s %s)" % (st, a))
    # a move: the page a request added to A (a page of its own, with the
    # GUID the notebook names it by), copied with m=1 and then taken out
    # as the editing page does it
    st, h, b = req("POST", base + "onepage", urllib.parse.urlencode({"s": "0", "name": "Moves"}).encode(), hdr,
                   port=SWITCH_PORT)
    ta4, aa4, ka4, na4 = pages(0)
    guids = lambda fid: set(g for o in one_pack.section_objects(FILES[fid]["content"]).values()
                            if o.get("jcid") == 0x00020030
                            for g in [(one_pack.object_props(o) or {}).get(0x1C001C30)] if g)
    had_b = guids("cpb")
    st, a = copy(0, ka4[-1] if ka4 else "x", 1, 1)
    kept = guids("cpb") - had_b
    st2, h2, b2 = req("POST", base + "onechange?s=0", b"unpage %s\n" % (ka4[-1].encode() if ka4 else b"x"),
                      port=SWITCH_PORT)
    ta5, aa5, ka5, na5 = pages(0)
    tb4, ab4, kb4, nb4 = pages(1)
    log = open(logpath).read()
    check(st == 200 and a == {"ok": True} and ta4[-1:] == [[b"Moves"]] and st2 == 200 and
          json.loads(b2).get("ok") is True and aa5 == aa4[:-1] and tb4[-1:] == [[b"Moves"]] and
          len(kept) == 1 and kept <= guids("cpa") and
          "OneNote: page copied: A Source.one -> B Target.one (to be moved: its section is asked to let it go next; "
          in log,
          "a page moved: copied under the GUID the notebook names it by, then taken out of its section - it is "
          "the other section's last page, and its own section has it no more (%s %s, %s, %d kept)"
          % (st, a, st2, len(kept)))
    FILES["cpb"]["cobalt_coherency"] = 1
    del cobalt_applied[:]
    st, a = copy(0, ka[1] if len(ka) > 1 else "x", 1, 0)
    tb5, ab5, kb5, nb5 = pages(1)
    check(st == 200 and a == {"ok": True} and len(ab5) == len(ab4) + 1 and
          "OneNote: the section changed while a page was copied to it, read again" in open(logpath).read(),
          "a section that changed meanwhile (coherency failure): read again, the page copied anew, once (%s)" % a)
    content = dict((f, FILES[f]["content"]) for f in ("cpa", "cpb", "cpc", "cpd"))
    st, a = copy(0, ka[0] if ka else "x", 3, 0)
    st2, a2 = copy(0, ka[0] if ka else "x", 2, 0)
    tc, ac, kc, nc = pages(2)
    st3, a3 = copy(2, kc[0] if kc else "x", 1, 1)
    st4, a4 = copy(0, "0" * 32 + ".7", 1, 0)
    log = open(logpath).read()
    check((st, a) == (200, {"ok": False, "why": "unsupported"}) and (st2, a2) == (200, {"ok": False, "why": "denied"}) and
          (st3, a3) == (200, {"ok": False, "why": "denied"}) and (st4, a4) == (200, {"ok": False, "why": "conflict"}) and
          "OneNote: page not copied: D By GetFile.one: the host does not offer cobalt for the section" in log and
          "OneNote: page not copied: A Source.one: the page is not in its section any more: nothing copied" in log and
          content == dict((f, FILES[f]["content"]) for f in content),
          "what cannot be: a section without cobalt to copy to (\"unsupported\"), one this user may not change "
          "(\"denied\"), a move out of one this user may not change (\"denied\", before anything is copied), a "
          "page that is not there (\"conflict\") - logged, and no section changed (%s)" % [a, a2, a3, a4])
    st, a = copy(2, kc[0] if kc else "x", 1, 0)
    check(st == 200 and a == {"ok": True},
          "... but a page of a section this user may only read is copied out of it (%s)" % a)
    key = ka[0] if ka else "x"
    bad = [copy(0, key, 9, 0)[0], copy(9, key, 1, 0)[0], copy(0, key, 1, 2)[0], copy(0, "nokey", 1, 0)[0],
           copy(0, key + "x", 1, 0)[0], copy(0, None, 1, 0)[0], copy(0, key, None, 0)[0], copy(0, key, 1, None)[0],
           req("GET", base + "onecopy?s=0&t=1&m=0&p=" + key, port=SWITCH_PORT)[0]]
    check(bad == [400, 400, 400, 400, 400, 400, 400, 400, 404],
          "a request not of the form - a section the notebook does not have, a mode that is none, what is no "
          "identity, a value missing - is refused, and only POST is answered (%s)" % bad)
    onenote_copy_browser_checks(base)


def onenote_level_checks(logpath, form, hdr, sample):
    """A page made a subpage, and a subpage a page again (app.c,
    h_onenote_change: "level"; lokworker.c, run_onechange; onepkg.c,
    one_pkg_page_level; web/onenote.js, pageLevel): Increase Indent and
    Decrease Indent of the page list's menu. On the sample with four pages
    added through the server - a page this server made has what a section
    SharePoint keeps has for each page, a copy of its metadata in the
    section's own space, which the sample's two pages do not have. The list
    marks the pages whose level may change (data-i, data-d): none of the
    sample's, and not the first page after them, whose series before it
    could not be written anew. A page becomes a subpage, the next one a
    subpage of the page and then of the subpage; each back again - the Put
    Changes applied by the host, the list read again with the new levels,
    the pages themselves as they were. What cannot be is refused and changes
    nothing. Then Delete for pages that share a series (from 1.0.1730): a
    subpage, and a page with a subpage, which the page before it gets. In
    Chromium the menu has the two entries where the list marks the page,
    and each does what it says."""
    caps = {"UserCanWrite": True, "SupportsCobalt": True}
    FILES["lvsec"] = {"name": "A Levels.one", "child": True, "content": sample, "extra": dict(caps),
                      "cobalt": one_pack.cobalt_answer(sample)}
    FILES["lvplain"] = {"name": "B Without Cobalt.one", "child": True, "content": sample,
                        "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True}}
    FILES["lvweb"] = {"name": "C In Chromium.one", "child": True, "content": sample, "extra": dict(caps),
                      "cobalt": one_pack.cobalt_answer(sample)}
    FOLDERS["nblevel"] = {"name": "Has Subpages", "children": [("A Levels.one", "lvsec"),
                                                               ("B Without Cobalt.one", "lvplain"),
                                                               ("C In Chromium.one", "lvweb")]}
    src = "http://127.0.0.1:%d/wopi/folders/nblevel" % MOCK_PORT
    st, h, html = req("POST", "/oo/onenote?WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr, port=SWITCH_PORT)
    vp = re.search(rb'<iframe src="(/oo/s/([A-Za-z0-9_-]{43})/view\.html)"', html)
    base = "/oo/s/%s/" % vp.group(2).decode() if vp else "/oo/s/none/"

    def add(k, title):
        st, h, b = req("POST", base + "onepage", urllib.parse.urlencode({"s": str(k), "name": title}).encode(),
                       hdr, port=SWITCH_PORT)
        return st == 200 and json.loads(b) == {"ok": True}

    def level(k, page, way):
        st, h, b = req("POST", base + "onechange?s=%d" % k, ("level %s%s\n" % (page, way)).encode(), port=SWITCH_PORT)
        try:
            return st, json.loads(b)
        except ValueError:
            return st, b

    def listed(k):
        """the section's page list, a link a line; its pages' identities; its articles"""
        st, h, body = req("GET", base + "s%d.html" % k, port=SWITCH_PORT)
        nav = re.search(rb'<nav class="plist">\n(.*?)</nav>', body, re.S)
        return ([l.decode() for l in nav.group(1).split(b"\n") if l] if nav else [],
                [m.decode() for m in re.findall(rb'<article class="page" id="s%d-[0-9]+" data-g="([0-9a-f]{32}\.[0-9]+)"' % k,
                                                body)],
                re.findall(rb'<article class="page".*?</article>', body, re.S))

    def link(k, n, name, lvl=1, marks=""):
        return '<a %shref="#s%d-%d"%s>%s</a>' % ('class="l%d" ' % lvl if lvl > 1 else "", k, n, marks, name)

    X, I, D = ' data-x="1"', ' data-i="1"', ' data-d="1"'
    head = [link(0, 1, "Read from SharePoint"), link(0, 2, "Second page", 2)]
    # the section's page first, as a browser asks for it: the notebook's
    # sections are known to the session from then on
    sample_nav = listed(0)[0]
    made = all([add(0, name) for name in ("Alpha", "Beta", "Gamma", "Delta")])
    nav0, keys, arts0 = listed(0)
    check(made and sample_nav == head and len(keys) == 6 and nav0 == head + [
        link(0, 3, "Alpha", 1, X), link(0, 4, "Beta", 1, X + I), link(0, 5, "Gamma", 1, X + I), link(0, 6, "Delta", 1, X + I)],
          "the page list marks the pages that may become subpages (data-i): the pages this server made but the "
          "first, whose series before it - the sample's, which has no copies of its pages' metadata - could not be "
          "written anew; none of the sample's own (%s)" % nav0[2:])
    keys = (keys + ["0" * 32 + ".1"] * 6)[:6]

    # a page a subpage of the page before it: its series goes into that
    # page's; the next one too, and then a subpage of the subpage
    del cobalt_applied[:]
    st, a = level(0, keys[3], " in")
    nav1, keys1, arts1 = listed(0)
    check(st == 200 and a.get("ok") is True and cobalt_applied == [("lvsec", "applied")] and nav1 == head + [
        link(0, 3, "Alpha"), link(0, 4, "Beta", 2, X + D), link(0, 5, "Gamma", 1, X + I), link(0, 6, "Delta", 1, X + I)] and
          keys1 == keys and arts1 == arts0 and
          "OneNote: page changed: A Levels.one: a page made a level deeper (a subpage of the page before it) (" in
          open(logpath).read(),
          "a page made a subpage: the Put Changes applied by the host, the list shows it a level in and offers the "
          "way back; the page before it has a subpage now, which the sample's series before it could not take (no "
          "Delete); every page is as it was; logged (%s %s, %s)"
          % (st, a, nav1[2:]))
    st, a = level(0, keys[4], " in")
    nav2, keys2, arts2 = listed(0)
    check(st == 200 and a.get("ok") is True and nav2 == head + [
        link(0, 3, "Alpha"), link(0, 4, "Beta", 2, X + D), link(0, 5, "Gamma", 2, X + I + D),
        link(0, 6, "Delta", 1, X + I)] and arts2 == arts0,
          "... the page after it too: a second subpage, which may go a level deeper, below the first (%s, %s)"
          % (a, nav2[2:]))
    st, a = level(0, keys[4], " in")
    nav3, keys3, arts3 = listed(0)
    check(st == 200 and a.get("ok") is True and nav3 == head + [
        link(0, 3, "Alpha"), link(0, 4, "Beta", 2), link(0, 5, "Gamma", 3, X + D), link(0, 6, "Delta", 1, X + I)] and
          keys3 == keys and arts3 == arts0,
          "... and a level deeper: level 3, a save of the two metadata objects; the subpage above it can go "
          "neither way now, nor out of the section - either would leave this one two levels below the page "
          "before it (%s, %s)" % (a, nav3[2:]))

    # what cannot be: refused, nothing sent to the host, nothing changed
    del cobalt_applied[:]
    plain = FILES["lvplain"]["content"]
    def unpage(k, page):
        st, h, b = req("POST", base + "onechange?s=%d" % k, ("unpage %s\n" % page).encode(), port=SWITCH_PORT)
        try:
            return st, json.loads(b)
        except ValueError:
            return st, b

    bad = [level(0, keys[3], " out"), level(0, keys[4], " in"), level(0, keys[2], " in"), level(0, keys[0], " in"),
           level(0, keys[1], " out"), level(0, "0" * 32 + ".9", " in"), level(0, keys[3], ""), level(0, keys[3], " up"),
           level(0, keys[3], " in out"), level(1, keys[0], " in")]
    # ... and a page that cannot go out of the section: the subpage whose
    # subpage would be left two levels below the page before it, the page
    # whose subpages the sample's series before it cannot take
    gone = [unpage(0, keys[3]), unpage(0, keys[2])]
    nav4, keys4, arts4 = listed(0)
    failed, conflict = {"ok": False, "why": "failed"}, {"ok": False, "why": "conflict"}
    check([r[1] for r in bad] == [failed, failed, failed, failed, failed, conflict, failed, failed, failed,
                                  {"ok": False, "why": "unsupported"}] and [r[1] for r in gone] == [failed, failed] and
          cobalt_applied == [] and nav4 == nav3 and
          arts4 == arts0 and FILES["lvplain"]["content"] == plain,
          "what cannot be: a subpage back while the one after it is at level 3, a level below 3, a page whose "
          "series before it cannot be written anew, the section's first page, a subpage of the sample (no copy of "
          "its metadata) - \"failed\" -, a page that is not there - \"conflict\" -, no way or what is none - "
          "\"failed\" -, a section without cobalt - \"unsupported\"; and Delete for a subpage whose own subpage "
          "would be left two levels below the page before it, and for a page whose subpages the series before it "
          "cannot take - \"failed\": nothing changed (%s, %s)" % ([r[1] for r in bad], [r[1] for r in gone]))

    # back: level 3 to 2, and the first subpage a page of its own again,
    # which heads a new series with the subpage after it
    st, a = level(0, keys[4], " out")
    st2, a2 = level(0, keys[3], " out")
    nav5, keys5, arts5 = listed(0)
    check(st == 200 and a.get("ok") is True and st2 == 200 and a2.get("ok") is True and nav5 == head + [
        link(0, 3, "Alpha", 1, X), link(0, 4, "Beta", 1, X + I), link(0, 5, "Gamma", 2, X + D),
        link(0, 6, "Delta", 1, X + I)] and keys5 == keys and arts5 == arts0 and
          "OneNote: page changed: A Levels.one: a subpage made a level less deep (" in open(logpath).read(),
          "back again: level 3 to 2, then the first subpage a page of its own, with the subpage after it as its "
          "subpage - the page before it is alone in its series again (Delete); logged (%s %s, %s)" % (a, a2, nav5[2:]))
    st, a = level(0, keys[4], " out")
    st2, a2 = level(0, keys[4], " in")
    nav6, keys6, arts6 = listed(0)
    check(st == 200 and a.get("ok") is True and st2 == 200 and a2.get("ok") is True and nav6 == nav5 and arts6 == arts0,
          "... and the last subpage a page and a subpage again: the list as before (%s %s)" % (a, a2))

    # a page out of a series it shares (lokworker.c, "unpage"; onepkg.c,
    # one_pkg_page_out; from 1.0.1730): a subpage - its series written anew
    # without it -, and a page with a subpage, which the page before it gets
    def bodies(arts):
        # an article without its address, which counts the pages before it
        return [re.sub(rb' id="s0-[0-9]+"', b"", a) for a in arts]

    del cobalt_applied[:]
    st, a = unpage(0, keys[4])
    nav7, keys7, arts7 = listed(0)
    check(st == 200 and a.get("ok") is True and cobalt_applied == [("lvsec", "applied")] and nav7 == head + [
        link(0, 3, "Alpha", 1, X), link(0, 4, "Beta", 1, X + I), link(0, 5, "Delta", 1, X + I)] and
          keys7 == keys[:4] + keys[5:] and bodies(arts7) == bodies(arts0[:4] + arts0[5:]) and
          open(logpath).read().count("OneNote: page changed: A Levels.one: a page taken out of the section (") == 1,
          "a subpage deleted: the Put Changes applied by the host, the list without it, the page it was a subpage "
          "of alone in its series again; every other page as it was; logged (%s %s, %s)" % (st, a, nav7[2:]))
    st, a = level(0, keys[5], " in")
    nav8 = listed(0)[0]
    st2, a2 = unpage(0, keys[3])
    nav9, keys9, arts9 = listed(0)
    check(st == 200 and a.get("ok") is True and nav8 == head + [
        link(0, 3, "Alpha", 1, X), link(0, 4, "Beta", 1, X + I), link(0, 5, "Delta", 2, X + D)] and
          st2 == 200 and a2.get("ok") is True and nav9 == head + [link(0, 3, "Alpha"), link(0, 4, "Delta", 2, X + D)] and
          keys9 == keys[:3] + keys[5:] and bodies(arts9) == bodies(arts0[:3] + arts0[5:]),
          "a page with a subpage deleted: the subpage keeps its level and is the subpage of the page before it "
          "now, which has no Delete any more - the sample's series before it could not take the subpage (%s %s, "
          "%s)" % (a, a2, nav9[2:]))
    st, a = unpage(0, keys[3])
    check(st == 200 and a == conflict, "... deleted a second time: a conflict, the page is not there (%s)" % (a,))
    onenote_level_browser_checks(base, add)


def onenote_level_browser_checks(base, add):
    """Chromium: the page list's menu has Increase Indent for a page the list
    marks (data-i) and Decrease Indent for one it marks so (data-d), and no
    such entry for any other page; each sends the change, and the section
    read again shows the page at its new level, with the entry for the way
    back. Section 2 of the notebook, with three pages added."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - subpages in a browser are skipped")
        return
    made = all([add(2, name) for name in ("One", "Two", "Three")])
    with sync_playwright() as p:
        br = p.chromium.launch()
        pg = br.new_page(viewport={"width": 1400, "height": 900}, locale="en-US", timezone_id="UTC")
        errs, got = [], None
        pg.on("pageerror", lambda e: errs.append(str(e)))
        items = "[].map.call(document.querySelectorAll('.pmenu button'), function (b) { return b.textContent; })"
        levels = ("[].map.call(document.querySelectorAll('.plist a:not(.pv)'), function (a) { return a.textContent + '|' + "
                  "a.className + '|' + getComputedStyle(a).paddingLeft; })")

        def menu(n):
            pg.click(".plist a[href='#s2-%d']" % n, button="right")
            m = pg.evaluate(items)
            pg.keyboard.press("Escape")
            return m

        try:
            pg.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, base + "s2.html"))
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            key = pg.evaluate("document.getElementById('s2-4').getAttribute('data-g')")
            before = [menu(1), menu(2), menu(3), menu(4), pg.evaluate(levels)]
            pg.click(".plist a[href='#s2-3']")
            pg.click(".plist a[href='#s2-4']", button="right")
            with pg.expect_request(lambda r: "/onechange" in r.url, timeout=60000) as qi:
                with pg.expect_navigation(timeout=120000):
                    pg.click(".pmenu button >> text=Increase Indent")
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            inn = [qi.value.post_data, pg.evaluate("location.hash"), menu(3), menu(4), pg.evaluate(levels)]
            pg.click(".plist a[href='#s2-4']", button="right")
            with pg.expect_request(lambda r: "/onechange" in r.url, timeout=60000) as qo:
                with pg.expect_navigation(timeout=120000):
                    pg.click(".pmenu button >> text=Decrease Indent")
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            out = [qo.value.post_data, pg.evaluate("location.hash"), menu(3), menu(4), pg.evaluate(levels)]
            # the last page a subpage of the one before it, and that one
            # deleted: Delete asks, and says that the subpage stays
            pg.click(".plist a[href='#s2-5']", button="right")
            with pg.expect_navigation(timeout=120000):
                pg.click(".pmenu button >> text=Increase Indent")
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            sub = [menu(4), menu(5)]
            # ... and the Move/Copy box says that a move leaves the subpage
            pg.click(".plist a[href='#s2-4']", button="right")
            pg.click(".pmenu button >> text=Move/Copy")
            sub.append(pg.evaluate("[].map.call(document.querySelectorAll('.pmenu .pmnote'), function (d) { "
                                   "return d.textContent; })"))
            pg.keyboard.press("Escape")
            pg.click(".plist a[href='#s2-4']", button="right")
            pg.click(".pmenu button >> text=Delete")
            ask = pg.evaluate("""(function () {
                var m = document.querySelector('.pmenu');
                return [m.getAttribute('role'), m.querySelector('.pmttl').textContent,
                        [].map.call(m.querySelectorAll('.pmask'), function (d) { return d.textContent; }),
                        [].map.call(m.querySelectorAll('button'), function (b) { return b.textContent; }),
                        document.activeElement.textContent];
            })()""")
            with pg.expect_request(lambda r: "/onechange" in r.url, timeout=60000) as qd:
                with pg.expect_navigation(timeout=120000):
                    pg.click(".pmrow button >> text=Delete")
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            dele_ = [sub, ask, qd.value.post_data, pg.evaluate("location.hash"), pg.evaluate(levels), menu(3), menu(4)]
            got = [before, inn, out, errs, dele_]
        except Exception as e:
            got = "%s: %s" % (type(e).__name__, str(e)[:300])
        br.close()
    new, move, dele = "New Page", "Move/Copy\u2026", "Delete\u2026"
    flat = ["Read from SharePoint||12px", "Second page|l2|32px", "One||12px", "Two||12px", "Three||12px"]
    want = [[[new, move], [new, move], [new, dele, move], [new, dele, move, "Increase Indent"], flat],
            ["level %s in\n" % (key if isinstance(got, list) else ""), "#s2-3", [new, move],
             [new, dele, move, "Decrease Indent"], flat[:3] + ["Two|l2|32px", "Three||12px"]],
            ["level %s out\n" % (key if isinstance(got, list) else ""), "#s2-3", [new, dele, move],
             [new, dele, move, "Increase Indent"], flat], []]
    check(made and isinstance(got, list) and got[:4] == want,
          "in Chromium: Increase Indent in the menu of a page that may become a subpage and of no other - not the "
          "section's first, not the sample's, not the one after them -; chosen, the change is sent, the section "
          "read again shows the page indented, the page shown stays, and its menu has Decrease Indent, the page "
          "before it no Delete; chosen, all is as before (%s)" % (got[:4] if isinstance(got, list) else got,))
    want = [[[new, dele, move, "Increase Indent"], [new, dele, move, "Decrease Indent"],
             ["If the page is moved, its subpages stay here, as subpages of the page before it."]],
            ["alertdialog", "Two",
             ["Delete this page? It does not go to the notebook's recycle bin, and it cannot be restored here.",
              "Its subpages stay: they become subpages of the page before it."], ["Delete", "Cancel"], "Cancel"],
            "unpage %s\n" % (key if isinstance(got, list) else ""), "#s2-3",
            flat[:3] + ["Three|l2|32px"], [new, move], [new, dele, move, "Decrease Indent"]]
    check(isinstance(got, list) and len(got) == 5 and got[4] == want,
          "... a subpage has Delete in its menu, and so has the page above it, whose Move/Copy box says that a "
          "move leaves the subpage here; Delete of that page asks first and says that its subpages stay; chosen, "
          "the page is gone and its subpage is the subpage of the page before it (%s)"
          % (got[4] if isinstance(got, list) and len(got) == 5 else got,))


def onenote_copy_browser_checks(base):
    """Move/Copy in Chromium (web/onenote.js, "a page moved or copied"), in
    the notebook onenote_copy_checks made, section A shown: the page list's
    menu has Move/Copy for a page; its box names the page, lists the
    notebook's sections with the page's own chosen, and has Move only for a
    page that can be taken out; the arrow keys choose; Copy copies the page
    to the section chosen and says so, Move moves it and shows the page
    before it; a page added in a section whose pages have versions is the
    one shown afterwards (its place counts pages, not versions)."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - Move/Copy in a browser is skipped")
        return
    titles = lambda k: [t[0] for t in re.findall(rb'<article class="page".*?<h3[^>]*>([^<]*)</h3>()',
                                                 req("GET", base + "s%d.html" % k, port=SWITCH_PORT)[2], re.S)]
    said = "document.getElementById('onestat').textContent"

    def wait_said(pg, what):
        # polled: the page's policy refuses a string given to be evaluated
        for _ in range(600):
            if pg.evaluate("%s.indexOf(%s) >= 0" % (said, json.dumps(what))):
                return True
            pg.wait_for_timeout(100)
        return False

    with sync_playwright() as p:
        br = p.chromium.launch()
        pg = br.new_page(viewport={"width": 1400, "height": 900}, locale="en-US", timezone_id="UTC")
        errs, got = [], None
        pg.on("pageerror", lambda e: errs.append(str(e)))
        try:
            pg.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, base + "s0.html"))
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            items = "[].map.call(document.querySelectorAll('.pmenu button'), function (b) { return b.textContent; })"
            box = """(function () {
                var m = document.querySelector('.pmenu.pmmove'), l = m.querySelector('.pmlist');
                return [m.getAttribute('role'), m.querySelector('.pmttl').textContent, m.querySelector('.pmask').textContent,
                        [].map.call(l.children, function (o) { return [o.textContent, o.getAttribute('role'),
                                                                          o.getAttribute('aria-selected')]; }),
                        l.getAttribute('aria-activedescendant'), document.activeElement === l,
                        [].map.call(m.querySelectorAll('.pmrow button'), function (b) { return b.textContent; })];
            })()"""
            # a page that shares its series: Move/Copy, and in its box no Move
            pg.click(".plist a[href='#s0-2']", button="right")
            menu = pg.evaluate(items)
            pg.click(".pmenu button >> text=Move/Copy")
            shared = pg.evaluate(box)
            unnoted = pg.evaluate("document.querySelectorAll('.pmenu .pmnote').length")
            pg.keyboard.press("ArrowDown")
            pg.keyboard.press("ArrowDown")
            pg.keyboard.press("End")
            pg.keyboard.press("ArrowUp")
            pg.keyboard.press("Home")
            pg.keyboard.press("ArrowDown")
            picked = pg.evaluate("[document.querySelector('.pmlist').getAttribute('aria-activedescendant'), "
                                 "document.querySelectorAll('.pmlist [aria-selected=true]').length]")
            before_b = titles(1)
            with pg.expect_response(lambda r: r.url.endswith("/onecopy"), timeout=120000) as ri:
                pg.click(".pmrow button >> text=Copy")
            sent = ri.value.request.post_data
            ok1 = wait_said(pg, "Page copied to")
            copied = [pg.evaluate(said), pg.evaluate("document.querySelector('.pmenu') === null"), titles(1)[len(before_b):]]
            # a page that has versions: the box says that they stay behind;
            # Escape closes the box and sends nothing
            pg.click(".plist a[href='#s0-1']", button="right")
            pg.click(".pmenu button >> text=Move/Copy")
            notes = "[].map.call(document.querySelectorAll('.pmenu .pmnote'), function (n) { return n.textContent; })"
            noted = pg.evaluate(notes)
            pg.keyboard.press("Escape")
            closed = [pg.evaluate("document.querySelector('.pmenu') === null"), titles(1)[len(before_b):], noted]
            # a page added here, where pages have versions: it is the one
            # shown afterwards - then moved to B: gone here, the page before
            # it shown, the last page there
            n0 = len(titles(0))
            pg.click("#onepage")
            pg.keyboard.type("Goes Away")
            with pg.expect_navigation(timeout=120000):
                pg.keyboard.press("Enter")
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            added = [pg.evaluate("location.hash"), pg.evaluate("document.querySelector('.page:target h3') ? "
                                                              "document.querySelector('.page:target h3').textContent : ''")]
            # changed here while it is copied to be moved: the copy's
            # request is held back until a change of the page's title is
            # saved - the page is then not taken away, and that is said
            held = []
            pg.route("**/onecopy", lambda r: held.append(r))
            pg.click(".plist a[href='#s0-%d']" % (n0 + 1), button="right")
            pg.click(".pmenu button >> text=Move/Copy")
            pg.click(".pmlist [role=option] >> text=B Target")
            pg.click(".pmrow button >> text=Move")
            for _ in range(300):
                if held:
                    break
                pg.wait_for_timeout(100)
            pg.click("#s0-%d h3" % (n0 + 1))
            pg.keyboard.press("End")
            pg.keyboard.type(" now")
            with pg.expect_response(lambda r: r.url.endswith("/onesave"), timeout=120000):
                pg.keyboard.press("Control+s")
            held[0].continue_()
            ok2 = wait_said(pg, "changed here meanwhile")
            pg.unroute("**/onecopy")
            stays = [ok2, pg.evaluate(said), titles(0)[n0:], titles(1)[-1:]]
            pg.click(".plist a[href='#s0-%d']" % (n0 + 1), button="right")
            pg.click(".pmenu button >> text=Move/Copy")
            own = pg.evaluate(box)
            pg.click(".pmlist [role=option] >> text=B Target")
            with pg.expect_navigation(timeout=180000):
                pg.click(".pmrow button >> text=Move")
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            moved = [pg.evaluate("location.hash"), titles(0)[n0:], titles(1)[-2:]]
            got = [menu, shared, picked, sent, ok1, copied, closed, added, own[2], own[6], moved, errs, stays, unnoted]
        except Exception as e:
            got = "%s: %s" % (type(e).__name__, str(e)[:300])
        br.close()
    secs = [["A Source", "option", "true"], ["B Target", "option", "false"], ["C Read Only", "option", "false"],
            ["D By GetFile", "option", "false"]]
    key = re.search(r"p=([0-9a-f]{32}\.[0-9]+)", got[3] if isinstance(got, list) and got[3] else "")
    check(isinstance(got, list) and got[0] == ["New Page", "Move/Copy\u2026"] and
          got[1] == ["dialog", "Move or Copy Page", "Choose the section \u201cSecond page\u201d goes to. The page is "
                     "added there as the last one.", secs, "pmsec0", True, ["Copy", "Cancel"]],
          "in Chromium: the page list's menu has Move/Copy for a page; its box names the page and lists the "
          "notebook's sections, the page's own chosen, the list in focus - and, for a page that shares its page "
          "series, Copy and Cancel but no Move (%s)" % (got if not isinstance(got, list) else got[:2],))
    check(isinstance(got, list) and got[2] == ["pmsec1", 1] and key is not None and
          got[3] == "s=0&t=1&m=0&p=" + key.group(1) and got[4] and
          got[5] == ["Page copied to \u201cB Target\u201d.", True, [b"Second page"]] and
          got[6] == [True, [b"Second page"], ["The page\u2019s earlier versions are not copied: they stay in this "
                                              "section."]] and got[13] == 0,
          "... the arrow keys, Home and End choose a section; Copy sends the page there and says so; for a page "
          "that has versions the box says that they stay behind, and for no other; Escape closes the box and sends "
          "nothing (%s)" % (got if not isinstance(got, list) else got[2:7] + got[13:],))
    check(isinstance(got, list) and got[7][1] == "Goes Away" and re.match(r"#s0-[0-9]+$", got[7][0] or "") is not None and
          got[12] == [True, "The page was copied to \u201cB Target\u201d, but it was changed here meanwhile, so it was "
                            "not taken out of this section: it is in both now.", [b"Goes Away now"], [b"Goes Away now"]],
          "... a page added where pages have versions is the one shown afterwards; a page that is changed here "
          "while it is copied to be moved is not taken out of its section, and that is said (%s)"
          % (got if not isinstance(got, list) else [got[7], got[12]],))
    check(isinstance(got, list) and "\u201cGoes Away now\u201d" in got[8] and got[9] == ["Move", "Copy", "Cancel"] and
          got[10][1] == [] and got[10][2] == [b"Goes Away now", b"Goes Away now"] and got[10][0] != got[7][0] and
          got[11] == [],
          "... its box has Move; moved, it is the other section's last page and gone here, the page before it "
          "shown; no script error (%s)" % (got if not isinstance(got, list) else got[8:12],))


def onenote_change_checks(logpath, form, hdr, sample):
    """Changes to a page as the editing view sends them (app.c,
    h_onenote_change, h_onenote_upload): the section read through cobalt, the
    worker making the request (lokworker.c, run_onechange; onepkg.c,
    "changes to a page"), the test host applying it as a host does
    (one_pack.cobalt_apply), the section read again. A new outline with a
    heading and a bold red bullet, written by the session's user ("Test
    User", the UserFriendlyName of the section's CheckFileInfo - the
    notebook's CheckFolderInfo names nobody, as [MS-WOPI] allows: one author
    object on the page, both authors of each paragraph), the answer giving
    the paragraphs' identities; the outline rewritten, its heading kept by
    its identity, the bullet changed and named as the paragraph it was
    ("was"), the answer giving each paragraph's identity after the change,
    the user's author object the one the page has (none made again); a
    rewrite that keeps a paragraph that is not there (a conflict, nothing
    sent); a picture uploaded in parts with its web version
    and put on the page; a picture whose name does not match its bytes
    (refused); the picture taken away; bodies not of the change's form, a
    part out of order, a host without cobalt and a user who may not write,
    refused before anything changes."""
    caps = {"UserCanWrite": True, "SupportsCobalt": True}
    FILES["chsec"] = {"name": "A Changes.one", "child": True, "content": sample, "extra": dict(caps),
                      "cobalt": one_pack.cobalt_answer(sample)}
    FILES["chplain"] = {"name": "B Without Cobalt.one", "child": True, "content": sample,
                        "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True}}
    FILES["chro"] = {"name": "C Read Only.one", "child": True, "content": sample,
                     "extra": {"UserCanWrite": False, "SupportsCobalt": True}, "cobalt": one_pack.cobalt_answer(sample)}
    FOLDERS["nbchange"] = {"name": "Gets Changes", "children": [("A Changes.one", "chsec"),
                                                                ("B Without Cobalt.one", "chplain"),
                                                                ("C Read Only.one", "chro")]}
    src = "http://127.0.0.1:%d/wopi/folders/nbchange" % MOCK_PORT
    st, h, html = req("POST", "/oo/onenote?WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr, port=SWITCH_PORT)
    vp = re.search(rb'<iframe src="(/oo/s/([A-Za-z0-9_-]{43})/view\.html)"', html)
    base = "/oo/s/%s/" % vp.group(2).decode() if vp else "/oo/s/none/"
    plain_hdr = {"Content-Type": "text/plain; charset=utf-8"}

    def page1(k=0):
        st, h, body = req("GET", base + "s%d.html" % k, port=SWITCH_PORT)
        art = re.search(rb'<article class="page" id="s%d-1"( data-g="([0-9a-f]{32}\.[0-9]+)")?>(.*?)</article>' % k,
                        body, re.S)
        return st, (art.group(2).decode() if art and art.group(2) else None), (art.group(3) if art else b"")

    def change(text, k=0):
        st, h, b = req("POST", base + "onechange?s=%d" % k, text.encode("utf-8"), plain_hdr, port=SWITCH_PORT)
        try:
            return st, json.loads(b)
        except ValueError:
            return st, b

    def upload(parts, k=0):
        out = []
        for i, part in enumerate(parts):
            st, h, b = req("POST", base + "oneup?s=%d&n=%d" % (k, i), part, {"Content-Type": "application/octet-stream"},
                           port=SWITCH_PORT)
            out.append(st)
        return out

    st, g, art = page1()
    check(st == 200 and g is not None and b'data-o="' in art,
          "the editing view names the page (data-g) and each outline it can rebuild (data-o) %s" % g)
    if g is None:
        return
    del cobalt_applied[:]
    st, a = change("outline %s new 2 20 14\nfmt 0 0 - - -\nfmt 1 0 ff0000 - -\npara 1 1 0\nrun 0 Typed heading\n"
                   "para 1 0 1\nrun 0 a \nrun 1 bold red\n" % g)
    log = open(logpath).read()
    st2, g2, art = page1()
    box = re.search(rb'<div class="el w" data-o="([0-9a-f]{32}\.[0-9]+)" style="margin:960px 0 0 96px;min-width:672px">\n'
                    rb'(.*?)</div>', art, re.S)
    paras = re.findall(rb'<p data-k="([0-9a-f]{32}\.[0-9]+)"([^>]*)>(.*?)</p>', box.group(2)) if box else []
    check(st == 200 and changed(a) and a["keys"] == [p[0].decode() for p in paras] and
          cobalt_applied == [("chsec", "applied")] and len(paras) == 2 and
          paras[0][2] == b"Typed heading" and b'data-s="1"' in paras[0][1] and b'data-li="b"' in paras[1][1] and
          paras[1][2] == b'a <span style="font-weight:bold;color:#ff0000;">bold red</span>' and
          "OneNote: page changed: A Changes.one: an outline added (" in log,
          "a new outline: the section read through cobalt, the request applied by the host, the section read again "
          "with the outline where it was put - a Heading 1, a bullet with a bold red run -, the log says so (%s %s)"
          % (st, a))
    if not box or len(paras) != 2:
        return
    okey, hkey, bkey = box.group(1).decode(), paras[0][0].decode(), paras[1][0].decode()
    who = onenote_authors(FILES["chsec"]["content"], [hkey, bkey])
    check(who["names"] == ["Test User"] and who["paras"] == [("Test User", "Test User")] * 2,
          "the new outline written by the session's user: one author object, \"Test User\" (the section's "
          "CheckFileInfo), both authors of each paragraph (%s)" % who)
    st, a = change("outline %s %s 0 0 0\nfmt 0 0 - - -\npara 1 1 0 %s\npara 2 0 2 was %s\nrun 0 Rewritten second\n"
                   % (g, okey, hkey, bkey))
    st2, g2, art = page1()
    box = re.search(rb'<div class="el w" data-o="%s" style="margin:960px 0 0 96px;min-width:672px">\n(.*?)</div>'
                    % okey.encode(), art, re.S)
    paras = re.findall(rb'<p data-k="([0-9a-f]{32}\.[0-9]+)"([^>]*)>(.*?)</p>', box.group(1)) if box else []
    keys = [p[0].decode() for p in paras]
    check(st == 200 and changed(a) and a["keys"] == keys and len(paras) == 2 and keys[0] == hkey and
          keys[1] != bkey and paras[0][2] == b"Typed heading" and paras[1][2] == b"Rewritten second" and
          b'data-li="n"' in paras[1][1] and b'data-l="2"' in paras[1][1] and
          "OneNote: page changed: A Changes.one: an outline changed (" in open(logpath).read(),
          "the outline rewritten: its heading kept by its identity, a numbered paragraph a level in after it, the "
          "answer giving each paragraph's identity as the page reads it again (%s %s)" % (st, a))
    who = onenote_authors(FILES["chsec"]["content"], keys)
    check(who["names"] == ["Test User"] and who["paras"] == [("Test User", "Test User")] * 2,
          "the rewrite by the same user: the page's author object referenced again, none made (%s)" % who)
    # the view marks them as OneNote does (onehtml.c, para_open): the name,
    # the initials, the colour the answer gave, the initials once at the top
    marks = [dict(re.findall(rb' data-a([cniu])="([^"]*)"', p[1])) for p in paras]
    check(len(marks) == 2 and all(m.get(b"n") == b"Test User" and m.get(b"i") == b"TU" for m in marks) and
          marks[0].get(b"u") == b"TU" and b"u" not in marks[1] and isinstance(a, dict) and
          all(m.get(b"c") == str(a.get("who", {}).get("c")).encode() for m in marks),
          "the view marks both paragraphs \"Test User\", TU, in the colour of the answer, the initials once (%s)"
          % marks)
    st2, h2, page0 = req("GET", base + "s0.html", port=SWITCH_PORT)
    check(b'data-an="Unknown" data-ai="Unknown" data-au="Unknown"' in page0 and b"{{one.unknown}}" not in page0,
          "the sample's own paragraphs, which name nobody, are marked \"Unknown\" in the page's language, as "
          "OneNote marks them")
    content = FILES["chsec"]["content"]
    st, a = change("outline %s %s 0 0 0\npara 1 1 0 %s\n" % (g, okey, "0" * 32 + ".7"))
    check(st == 200 and a == {"ok": False, "why": "conflict"} and FILES["chsec"]["content"] == content and
          "was taken away meanwhile: nothing changed" in open(logpath).read(),
          "a paragraph to be kept that the outline does not have: a conflict, nothing sent (%s)" % a)

    # a picture: 150000 bytes in three parts, its web version after it
    big = bytearray(150000)
    big[:8] = b"\x89PNG\r\n\x1a\n"
    for i in range(8, len(big)):
        big[i] = (i * 13 + (i >> 7)) & 0xFF
    # a 1 x 1 PNG as its web version
    small = bytes.fromhex("89504e470d0a1a0a0000000d4948445200000001000000010802000000907753de0000000c4944415478"
                          "9c6328975c05000245013b5dbb1d030000000049454e44ae426082")
    data = bytes(big) + small
    ups = upload([data[i:i + 60000] for i in range(0, len(data), 60000)])
    st, a = change("picture %s 3 30 4 2 8 4 .png %d\n" % (g, len(big)))
    st2, g2, art = page1()
    # as OneNote inserts a picture: the one paragraph of an outline of its
    # own, as wide (onepkg.h, one_pkg_new_picture), marked as the user's
    pic = re.search(rb'<div class="el w" data-o="([0-9a-f]{32}\.[0-9]+)" style="margin:1440px 0 0 144px;min-width:192px">\n'
                    rb'<p class="pic" data-c="[0-9a-f]{32}\.[0-9]+" data-l="1" style="margin-left:0px;"([^>]*)>'
                    rb'<img alt="" src="data:image/png;base64,([A-Za-z0-9+/=]+)" style="width:192px;height:96px"></p>',
                    art)
    import base64
    check(ups == [200, 200, 200] and st == 200 and a == {"ok": True} and pic is not None and
          base64.b64decode(pic.group(3)) == bytes(big) and b'data-an="Test User"' in pic.group(2) and
          "OneNote: page changed: A Changes.one: a picture added (" in open(logpath).read(),
          "a picture uploaded in three parts with its web version, put on the page as OneNote inserts one - the "
          "paragraph of an outline of its own, where it was put, at its size, with the file's own bytes, marked as "
          "the user's (%s %s %s)" % (ups, st, a))
    content = FILES["chsec"]["content"]
    upload([bytes(big[i:i + 60000]) for i in range(0, len(big), 60000)])
    st, a = change("picture %s 3 40 4 2 8 4 .jpg %d\n" % (g, len(big)))
    check(st == 200 and a == {"ok": False, "why": "failed"} and FILES["chsec"]["content"] == content and
          "the picture is not a PNG or a JPEG as its name says" in open(logpath).read(),
          "a PNG named .jpg: refused before the host is asked, and the log says why (%s)" % a)
    ups = upload([b"x", b"y"])
    st, h, b = req("POST", base + "oneup?s=0&n=5", b"z", {"Content-Type": "application/octet-stream"}, port=SWITCH_PORT)
    check(ups == [200, 200] and st == 400 and json.loads(b) == {"ok": False, "why": "bad"} and
          "OneNote: request refused: a part of a picture: a part out of order" in open(logpath).read(),
          "a part out of order is refused, and logged (%s %s)" % (ups, st))
    # a picture in an outline's change (lokworker.c, run_onechange:
    # "picture"): the upload split by the size its line names, the picture
    # a paragraph after the text, marked as the user's
    upload([data[i:i + 60000] for i in range(0, len(data), 60000)])
    st, a = change("outline %s new 2 80 14\nfmt 0 0 - - -\npara 1 0 0\nrun 0 Above the picture\n"
                   "picture 1 4 2 8 4 .png %d\n" % (g, len(big)))
    st2, g2, art = page1()
    inol = re.search(rb'<div class="el w" data-o="[0-9a-f]{32}\.[0-9]+" style="margin:3840px 0 0 96px;min-width:672px">\n'
                     rb'<p [^>]*>Above the picture</p>\n<p class="pic" data-c="([0-9a-f]{32}\.[0-9]+)"[^>]*>'
                     rb'<img alt="" src="data:image/png;base64,([A-Za-z0-9+/=]+)"', art)
    check(st == 200 and changed(a) and len(a["keys"]) == 2 and inol and a["keys"][1] == inol.group(1).decode() and
          base64.b64decode(inol.group(2)) == bytes(big),
          "a picture in an outline's change: a paragraph after the text, the answer naming it, the file's own bytes "
          "(%s %s)" % (st, a))
    if pic:
        st, a = change("remove %s %s\n" % (g, pic.group(1).decode()))
        st2, g2, art = page1()
        check(st == 200 and a == {"ok": True} and pic.group(1) not in art and b"Typed heading" in art and
              "OneNote: page changed: A Changes.one: an outline or a picture taken away (" in open(logpath).read(),
              "the picture taken away: the page shows it no more, everything else as it was (%s %s)" % (st, a))
    # ink on the second page, which has the sample's drawing (onepkg.h,
    # one_pkg_ink): a stroke put on - its container named in the answer -
    # and taken away again; what is not ink is not taken away as ink; a
    # stroke with no point is no change of the page's form
    st, h, body = req("GET", base + "s0.html", port=SWITCH_PORT)
    art2 = re.search(rb'<article class="page" id="s0-2" data-g="([0-9a-f]{32}\.[0-9]+)">(.*?)</article>', body, re.S)
    g2 = art2.group(1).decode() if art2 else "none"
    ol2 = re.search(rb'<div class="el(?: w)?" data-o="([0-9a-f]{32}\.[0-9]+)"', art2.group(2)).group(1).decode() if art2 else "x"
    st, a = change("ink %s\npen 102040 50 50 0 0 0\nstroke 0 2540 12700 5080 13970\n" % g2)
    key = a.get("keys", [None])[0] if isinstance(a, dict) else None
    st, h, body = req("GET", base + "s0.html", port=SWITCH_PORT)
    drawn = re.search(rb'<svg class="ink" data-o="%s" data-b="2515 12675 1000 1000"[^>]*>\n<polyline points="25,25 '
                      rb'2565,1295" stroke="#102040" stroke-width="50" data-i="50 50 0 0 0"/>' % (key or "-").encode(),
                      body)
    check(st == 200 and changed(a) and len(a["keys"]) == 1 and drawn and
          "OneNote: page changed: A Changes.one: ink drawn, erased or moved (" in open(logpath).read(),
          "a stroke put on the second page: the answer names its container, which the page shows with the stroke's "
          "points and pen, and the log says so (%s %s)" % (st, a))
    content = FILES["chsec"]["content"]
    st, a = change("ink %s\ndrop %s\n" % (g2, ol2))
    check(st == 200 and a == {"ok": False, "why": "conflict"} and FILES["chsec"]["content"] == content,
          "an outline is not taken away as ink: a conflict, the section as it was (%s)" % a)
    st, a = change("ink %s\npen 102040 50 50 0 0 0\nstroke 0\n" % g2)
    check(st == 200 and a == {"ok": False, "why": "failed"} and FILES["chsec"]["content"] == content,
          "a stroke without a point: not made, the section as it was (%s)" % a)
    st, a = change("ink %s\ndrop %s\n" % (g2, key))
    st2, h, body = req("GET", base + "s0.html", port=SWITCH_PORT)
    check(st == 200 and a == {"ok": True} and key and ('data-o="%s"' % key).encode() not in body and
          body.count(b'<svg class="ink"') == 1,
          "the stroke's container taken away: the page shows only the sample's drawing again (%s)" % a)
    # Arrange (onepkg.h, one_pkg_arrange): the sample's drawing, which lies
    # on the outline, sent back, brought to the front, sent backward and
    # brought forward - each way moving it in the order of the page's
    # children, which the view then shows: where the order is not the one
    # it writes in (the outline, then the drawing), every element says
    # where it lies (z-index: onehtml.c, page_stacked)
    sample_ink = re.search(rb'<svg class="ink[^"]*" data-o="([0-9a-f]{32}\.[0-9]+)"', body)
    sample_ink = sample_ink.group(1).decode() if sample_ink else "none"

    def stack():
        """where the outline and the drawing of the second page lie: their
        z-index, None where the view writes none"""
        st, h, body = req("GET", base + "s0.html", port=SWITCH_PORT)
        art = re.search(rb'<article class="page" id="s0-2".*?</article>', body, re.S)
        art = art.group(0) if art else b""
        box = re.search(rb'<div class="el(?: w)?" data-o="%s" style="[^"]*?(?:;z-index:([0-9]+))?[;"]' % ol2.encode(), art)
        ink = re.search(rb'<svg class="ink[^"]*" data-o="%s"[^>]*?(?:z-index:([0-9]+);)?width' %
                        sample_ink.encode(), art)
        num = lambda m: int(m.group(1)) if m and m.group(1) else None
        return num(box), num(ink)

    ways = []
    for way in ("back", "front", "backward", "forward"):
        st, a = change("arrange %s %s\nchild %s\n" % (g2, way, sample_ink))
        ways.append((way, st, a, stack()))
    under = lambda z: z[0] is not None and z[1] is not None and z[1] < z[0]
    natural = lambda z: z == (None, None)
    check([w[1:3] for w in ways] == [(200, {"ok": True})] * 4 and under(ways[0][3]) and natural(ways[1][3]) and
          under(ways[2][3]) and natural(ways[3][3]) and
          "OneNote: page changed: A Changes.one: elements arranged (" in open(logpath).read(),
          "the drawing sent to the back lies under the outline, each saying where it lies; brought to the front "
          "it lies on it again, as the view writes them; sent backward under it, brought forward on it - and "
          "the log says so (%r)" % ways)
    content = FILES["chsec"]["content"]
    st, a = change("arrange %s back\nchild %s\n" % (g2, g))
    st2, a2 = change("arrange %s sideways\nchild %s\n" % (g2, sample_ink))
    st3, a3 = change("arrange %s back\nchild %s\nchild %s\n" % (g2, sample_ink, sample_ink))
    check(st == 200 and a == {"ok": False, "why": "conflict"} and st2 == 200 and a2 == {"ok": False, "why": "failed"} and
          st3 == 200 and a3 == {"ok": False, "why": "failed"} and FILES["chsec"]["content"] == content,
          "Arrange refused for what is not a child of the page (the page itself: a conflict), a way that is "
          "none and a child named twice - the section as it was (%s %s %s)" % (a, a2, a3))
    # a table (onepkg.h, one_para): a new outline with a table of one row of
    # two cells, the answer naming the table and each cell's text; the
    # outline rewritten with the table kept by its identity; a table not
    # ended, and a cell outside a table, are not of the change's form
    st, a = change("outline %s new 2 60 14\nfmt 0 0 - - -\ntable 1 1 2 1 2 3\ncell\npara 1 0 0\nrun 0 Cell A\n"
                   "cell\npara 1 0 0\nrun 0 Cell B\nendtable\n" % g)
    keys = a.get("keys", []) if isinstance(a, dict) else []
    st2, g2, art = page1()
    tb = re.search(rb'<div class="el w" data-o="([0-9a-f]{32}\.[0-9]+)" style="margin:2880px 0 0 96px(?:;z-index:[0-9]+)?;'
                   rb'min-width:672px">\n'
                   rb'<table class="tb" data-t="([0-9a-f]{32}\.[0-9]+)" data-l="1"[^>]*><colgroup>'
                   rb'<col style="width:103px" data-w="2.000"><col style="width:151px" data-w="3.000"></colgroup>\n'
                   rb'<tr><td><p data-k="([^"]+)"[^>]*>Cell A</p>\n</td>'
                   rb'<td><p data-k="([^"]+)"[^>]*>Cell B</p>\n</td></tr>\n</table>', art)
    check(st == 200 and changed(a) and len(keys) == 3 and tb and
          [tb.group(2).decode(), tb.group(3).decode(), tb.group(4).decode()] == keys,
          "a new outline with a table of one row of two cells: the answer names the table and each cell's text, "
          "and the page shows them, its columns as wide as the 2 and 3 half-inches their cells hold and a cell's "
          "frame more, 103 and 151 px (%s %s)" % (st, a))
    if tb:
        st, a = change("outline %s %s 0 0 0\nfmt 0 0 - - -\npara 1 0 0 %s\npara 1 0 0\nrun 0 After the table\n"
                       % (g, tb.group(1).decode(), tb.group(2).decode()))
        st2, g2, art = page1()
        check(st == 200 and changed(a) and a["keys"][0] == tb.group(2).decode() and
              (b'<table class="tb" data-t="%s"' % tb.group(2)) in art and b">After the table</p>" in art,
              "the outline rewritten with its table kept by its identity: the same table, a paragraph after it (%s)"
              % a)
    content = FILES["chsec"]["content"]
    st, a = change("outline %s new 2 70 14\nfmt 0 0 - - -\ntable 1 1 1 1 2\ncell\npara 1 0 0\nrun 0 x\n" % g)
    st2, a2 = change("outline %s new 2 70 14\nfmt 0 0 - - -\ncell\npara 1 0 0\nrun 0 x\n" % g)
    check(st == 200 and a == {"ok": False, "why": "failed"} and st2 == 200 and a2 == {"ok": False, "why": "failed"} and
          FILES["chsec"]["content"] == content,
          "a table not ended and a cell outside a table: not made, the section as it was (%s %s)" % (a, a2))
    content = FILES["chsec"]["content"]
    bad = [change(t) for t in ("outline %s new 1 1 1\npara 1 0 0" % g, "delete %s\n" % g,
                               "outline %s new 1 1 1\npara 1 0 0\nrun 0 a\x01b\n" % g)]
    check(all(r[0] == 400 and r[1] == {"ok": False, "why": "bad"} for r in bad) and
          FILES["chsec"]["content"] == content and
          open(logpath).read().count("OneNote: request refused: a change to a page: it is not of the form the editing "
                                     "page sends") >= 3,
          "a body not of a change's form - no line feed at its end, an unknown change, a control character - is "
          "refused before the host is asked, and logged (%s)" % [r[0] for r in bad])
    st, a = change("remove %s %s\n" % (g, okey), 1)
    check(st == 200 and a == {"ok": False, "why": "unsupported"} and
          "OneNote: page not changed: B Without Cobalt.one: the host does not offer cobalt for the section" in
          open(logpath).read(),
          "a host that does not offer cobalt for the section: \"unsupported\", logged (%s)" % a)
    st, a = change("remove %s %s\n" % (g, okey), 2)
    check(st == 200 and a == {"ok": False, "why": "denied"}, "a section this user may not change: \"denied\" (%s)" % a)
    # a page taken out of the section (lokworker.c, "unpage": the page
    # list's menu): the sample's two pages are named by one page series,
    # a page added through the server by a series of its own - only that
    # one can go, and the view says so (onehtml.c, data-x)

    def listed():
        st, h, body = req("GET", base + "s0.html", port=SWITCH_PORT)
        nav = re.search(rb'<nav class="plist">\n(.*?)</nav>', body, re.S)
        links = re.findall(rb'<a (?:class="l[23]" )?href="#s0-([0-9]+)"( data-x="1")?(?: data-[id]="1")*>([^<]*)</a>',
                           nav.group(1) if nav else b"")
        keys = re.findall(rb'<article class="page" id="s0-[0-9]+" data-g="([0-9a-f]{32}\.[0-9]+)">', body)
        return [(t.decode(), bool(x)) for _, x, t in links], [k.decode() for k in keys]

    st, h, b = req("POST", base + "onepage", urllib.parse.urlencode({"s": "0", "name": "Spare page"}).encode(), hdr,
                   port=SWITCH_PORT)
    pages0, keys0 = listed()
    check(st == 200 and json.loads(b) == {"ok": True} and len(pages0) == 3 and len(keys0) == 3 and
          [x for _, x in pages0] == [False, False, True] and pages0[2][0] == "Spare page",
          "the page list says which page can be taken out of the section: the one alone in its page series, not "
          "the two that share one (%s)" % pages0)
    if len(keys0) == 3:
        content = FILES["chsec"]["content"]
        st, a = change("unpage %s\n" % keys0[0])
        st2, a2 = change("unpage %s more\n" % keys0[2])
        st3, a3 = change("unpage %s\n" % okey)
        log = open(logpath).read()
        check(st == 200 and a == {"ok": False, "why": "failed"} and st2 == 200 and a2 == {"ok": False, "why": "failed"} and
              st3 == 200 and a3 == {"ok": False, "why": "conflict"} and FILES["chsec"]["content"] == content and
              "the page's metadata does not say its GUID and its level" in log,
              "a page that shares its series, in a section whose pages are named by no GUID (the sample), is not "
              "taken out, and the log says why; nor is anything for a line that says more than the page, or for "
              "what is no page (a conflict) - the section as it was (%s %s %s)" % (a, a2, a3))
        del cobalt_applied[:]
        st, a = change("unpage %s\n" % keys0[2])
        pages1, keys1 = listed()
        check(st == 200 and a == {"ok": True} and cobalt_applied == [("chsec", "applied")] and
              pages1 == [(t, False) for t, _ in pages0[:2]] and keys1 == keys0[:2] and
              "OneNote: page changed: A Changes.one: a page taken out of the section (" in open(logpath).read(),
              "the spare page taken out of the section: the list has the two pages it had, each with its identity, "
              "and the log says what was done (%s %s)" % (a, pages1))
        st, a = change("unpage %s\n" % keys0[2])
        check(st == 200 and a == {"ok": False, "why": "conflict"},
              "taken out a second time: a conflict, as the page is not there any more (%s)" % a)
    onenote_change_browser_checks(base)
    onenote_ink_browser_checks(base)
    onenote_kept_browser_checks(base)
    onenote_clipboard_browser_checks(src)

def onenote_clipboard_browser_checks(src):
    """Paste on the ribbon, in Chromium, with the notebook in a host's frame
    as SharePoint has it (another origin): where the host's frame gives it
    clipboard-read (allow=, as Office Online's hosts must) and the user said
    yes, the button reads the clipboard through this server's own frame
    (the browser gives it on to that frame, of the same origin) and puts
    the text in at the cursor; where the host's frame does not, the button says to use Ctrl+V -
    a word in the save's place, not a fault. The tooltips name the keys."""
    global EDIT_HOST_PAGE
    from playwright.sync_api import sync_playwright
    host = """<!DOCTYPE html><html><body>
<form id="f" target="frame" method="post" action="http://127.0.0.1:%d/oo/onenote?WOPISrc=%s">
<input type="hidden" name="access_token" value="%s"><input type="hidden" name="access_token_ttl" value="0"></form>
<iframe name="frame" id="frame" %s style="width:1300px;height:850px"></iframe>
<script>document.getElementById('f').submit();</script></body></html>"""
    out = {}

    def until(f, expr, secs):
        # polled with evaluate: the page's policy has no eval, which
        # wait_for_function would need to poll an expression
        for _ in range(int(secs * 10)):
            if f.evaluate(expr):
                return True
            f.page.wait_for_timeout(100)
        raise RuntimeError("not within %d s: %s" % (secs, expr))

    with sync_playwright() as p:
        b = p.chromium.launch()
        for allow in (True, False):
            EDIT_HOST_PAGE = host % (SWITCH_PORT, urllib.parse.quote(src, safe=""), TOKEN,
                                     # the frame has no src (a form's POST fills it), so
                                     # the allowlist names any origin, not 'src'
                                     'allow="clipboard-read *; clipboard-write *"' if allow else "")
            c = b.new_context(viewport={"width": 1400, "height": 900},
                              permissions=["clipboard-read", "clipboard-write"])
            pg = c.new_page()
            errs = []
            pg.on("pageerror", lambda e: errs.append(str(e)))
            res = {"errs": errs}
            try:
                pg.goto("http://127.0.0.1:%d/edithost.html" % MOCK_PORT)
                f = None
                for _ in range(150):
                    f = next((x for x in pg.frames if x.url.endswith("/view.html")), None)
                    if f and f.evaluate("!!document.querySelector('.rib') && document.readyState === 'complete'"):
                        break
                    pg.wait_for_timeout(100)
                pg.evaluate("navigator.clipboard.writeText('pasted by the button')")
                para = f.locator(".page:first-of-type .el[data-o]").first.locator("p:not(.pic)").last
                para.click()
                f.locator("body").press("End")
                btn = f.locator("button.rbtn.big", has_text="Paste").first
                res["tip"] = btn.get_attribute("title")
                btn.click()
                if allow:
                    until(f, "[].some.call(document.querySelectorAll('.el[data-o] p'), function (p) {"
                             " return /pasted by the button$/.test(p.textContent); })", 15)
                    res["pasted"] = True
                    until(f, "document.getElementById('onestat').textContent === 'Saved'", 60)
                    res["saved"] = True
                else:
                    until(f, "document.getElementById('onestat').className === 'stat hint'", 15)
                    res["hint"] = f.evaluate("document.getElementById('onestat').textContent")
            except Exception as e:
                res["error"] = str(e)[:300]
            out[allow] = res
            c.close()
        b.close()
    a, n = out[True], out[False]
    check(a.get("pasted") and a.get("saved") and a.get("tip") == "Paste (Ctrl+V)" and not a["errs"],
          "Paste on the ribbon, in a host's frame that gives it the clipboard: the text read and put in at the "
          "cursor, through this server's own frame, and saved (%s)" % a)
    check(n.get("hint") == "The browser does not let the page read the clipboard: paste with Ctrl+V." and
          not n["errs"],
          "... in a frame that does not: the button says to use Ctrl+V, as a word, not a fault (%s)" % n)

def changed(a):
    """an outline's change made, as the server answers it (app.c,
    onechange_answer): ok, with the identity of each paragraph after it -
    a list of the view's form of identities (data-k) - and who wrote it, as
    the view marks a paragraph (oneauthor.h): the test host's user, "Test
    User", TU, a colour of the style sheet's"""
    keys = a.get("keys") if isinstance(a, dict) else None
    who = a.get("who") if isinstance(a, dict) else None
    return (isinstance(a, dict) and a.get("ok") is True and set(a) == {"ok", "t", "keys", "who"} and
            isinstance(a["t"], int) and abs(a["t"] - time.time()) < 600 and
            isinstance(keys, list) and len(keys) > 0 and
            all(isinstance(k, str) and re.match(r"^[0-9a-f]{32}\.[0-9]{1,10}$", k) for k in keys) and
            isinstance(who, dict) and set(who) == {"n", "i", "c"} and who["n"] == "Test User" and who["i"] == "TU" and
            isinstance(who["c"], int) and 0 <= who["c"] <= 7)


def onenote_change_browser_checks(base):
    """The editor in Chromium (web/onenote.js): the ribbon above the page as
    OneNote Online has it - six tabs, Home shown, what is not done yet
    left out, File with Save and Print -; a word of an outline made bold with
    the ribbon is saved (POST onechange) and shown bold when the page is
    read again; a paragraph given Heading 2 and bullets the same way; text
    typed and Ctrl+S, sent at once and said in the tab row, the paragraph
    sent with the identity it was shown with ("was"), given the one the
    answer names, and named by that one in its next change (1.0.1430); a click on an
    empty place opens a new outline, its text saved when it is left; text
    dropped on the page becomes an outline; a picture chosen with Insert, Pictures is
    uploaded and put on the page in an outline of its own; the Insert tab's groups side by side;
    Insert, Table after a paragraph (Tab from cell to cell, saved, shown
    when read again) and in a new outline; an outline dragged by the bar above it
    is saved where it was let go, without the page being read again (1.0);
    Insert, Pictures with the caret in an outline puts the picture after
    the caret's paragraph, marked as the user's."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - the OneNote editor in a browser is skipped")
        return
    # a picture large enough to be grabbed with the mouse (1.0: it is moved
    # below)
    png = tiny_png(96, 64)
    with sync_playwright() as p:
        b = p.chromium.launch()
        pg = b.new_page(viewport={"width": 1400, "height": 900})
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.on("console", lambda m: errs.append(m.text) if m.type == "error" else None)

        def stat_until(expr, secs=30):
            """expr true in the page within secs seconds, polled with
            evaluate: wait_for_function evaluates a string predicate in the
            page, which the page's policy forbids (no unsafe-eval) - it
            passes only where the first look already finds it true"""
            for _ in range(int(secs * 10)):
                if pg.evaluate(expr):
                    return True
                pg.wait_for_timeout(100)
            raise RuntimeError("not within %d s: %s" % (secs, expr))

        url = "http://127.0.0.1:%d%s" % (SWITCH_PORT, base + "s0.html")
        pg.goto(url)
        pg.wait_for_selector(".rib .rtab.on", timeout=30000)
        ribbon = pg.evaluate("""(function () {
            var t = [].map.call(document.querySelectorAll('.rib .rtab'), function (x) {
              return [x.textContent, x.className, x.disabled]; });
            var r = document.querySelector('.rib').getBoundingClientRect();
            var g = [].map.call(document.querySelectorAll('.rtb')[1].querySelectorAll('.rname'),
                                function (x) { return x.textContent; });
            return [t, Math.round(r.height), g, document.querySelectorAll('.rtb')[1].querySelectorAll('button:disabled').length,
                    Math.round(document.querySelector('.tabs a').getBoundingClientRect().top - r.bottom),
                    Math.round(document.querySelector('.plist a').getBoundingClientRect().top - r.bottom)];
          })()""")
        check(len(ribbon[0]) == 6 and [x[0] for x in ribbon[0]] == ["File", "Home", "Insert", "Draw", "View", "Print"] and
              ribbon[0][1][1] == "rtab on" and not ribbon[0][0][2] and ribbon[1] == 124 and
              ribbon[2] == ["Undo", "Clipboard", "Basic Text", "Styles", "Tags", "Spelling"] and ribbon[3] == 0 and
              ribbon[4:] == [90, 90],
              "in Chromium the ribbon stands above the page, 124 px high: File, Home (shown), Insert, Draw, View, "
              "Print; Home's groups as OneNote Online's; nothing greyed: what is not done is left out; under it the band "
              "with + Section, the search box and + Page, the first tab and page 90 px below it %s" % ribbon)

        def saved(action):
            try:
                with pg.expect_response(lambda r: "/onechange" in r.url, timeout=60000) as info:
                    action()
                return info.value.status, info.value.json()
            except Exception as e:
                errs.append("no change sent: %s" % e)
                return None, None

        # a word made bold: double click on the first word of the first
        # paragraph of an outline that begins with a word of letters
        at = pg.evaluate("""(function () {
            var bs = document.querySelectorAll('.page:first-of-type .el[data-o]'), i, j, ps;
            for (i = 0; i < bs.length; i++) {
              ps = bs[i].querySelectorAll('p');
              for (j = 0; j < ps.length; j++)
                if (/^[A-Za-z]{2,}( |$)/.test(ps[j].textContent) && !ps[j].querySelector('span') &&
                    ps[j].firstChild && ps[j].firstChild.nodeType === 3) {
                  /* where its first letter is drawn, from the paragraph's
                   * corner: past a list's marker */
                  var r = document.createRange(), pr = ps[j].getBoundingClientRect(), cr;
                  r.setStart(ps[j].firstChild, 0);
                  r.setEnd(ps[j].firstChild, 1);
                  cr = r.getBoundingClientRect();
                  return [i, j, Math.round(cr.left - pr.left + 2), Math.round(cr.top - pr.top + cr.height / 2)];
                }
            }
            return null; })()""")
        word, st, a, bold = None, None, None, None
        if at:
            para = pg.locator(".page:first-of-type .el[data-o]").nth(at[0]).locator("p").nth(at[1])
            word = para.evaluate("p => p.textContent.split(' ')[0]")
            para.dblclick(position={"x": at[2], "y": at[3]})
            st, a = saved(lambda: pg.click(".rib .rbtn.rb"))
            pg.goto(url)
            bold = pg.evaluate("""(function (at) {
                var p = document.querySelectorAll('.page:first-of-type .el[data-o]')[at[0]].querySelectorAll('p')[at[1]];
                var s = p && p.querySelector('span[style*="font-weight:bold"]');
                return s ? s.textContent : null; })""", at)
        check(st == 200 and changed(a) and bold == word,
              "a word double-clicked and made bold with the ribbon: saved, and bold when the page is read again "
              "(%s %s %r %r)" % (st, a, word, bold))
        # Heading 2 and bullets for the first paragraph of the first outline
        box = pg.locator(".page:first-of-type .el[data-o]").first
        box.locator("p").first.click(position={"x": 5, "y": 8})
        pg.click(".rib .rtile:nth-child(3)")
        st, a = saved(lambda: pg.click(".rib .rbtn[aria-label='Bullets']"))
        pg.goto(url)
        look = pg.evaluate("""(function () {
            var p = document.querySelectorAll('.page:first-of-type .el[data-o]')[0].querySelector('p');
            return [p.getAttribute('data-s'), p.getAttribute('data-li'), p.getAttribute('data-n')]; })()""")
        check(st == 200 and changed(a) and look == ["2", "b", "\u2022"],
              "a paragraph given Heading 2 and bullets with the ribbon: saved, and so when the page is read again "
              "(%s %s %s)" % (st, a, look))
        # saving now (1.0): text typed into an outline and Ctrl+S - the
        # change goes at once, not after the 1.5 seconds the typing waits
        # for; how it went is said in the tab row, where nothing covers it;
        # Save with nothing left to save says so; File has Save and Print
        def state():
            return pg.evaluate("""(function () {
                var s = document.getElementById('onestat'), r = s.getBoundingClientRect();
                var at = r.width ? document.elementFromPoint(r.left + r.width / 2, r.top + r.height / 2) : null;
                return [s.textContent, !!s.parentNode && s.parentNode.className === 'rstate',
                        at === s || (!!at && s.contains(at))]; })()""")
        last = pg.locator(".page:first-of-type .el[data-o]").first.locator("p:not(.pic)").last
        last.click()
        pg.keyboard.press("End")
        pg.keyboard.type(" kept by Ctrl+S")
        st, a, now, shown, sent1 = None, None, None, last.get_attribute("data-k"), None
        try:
            with pg.expect_request(lambda r: "/onechange" in r.url, timeout=1000) as rq:
                pg.keyboard.press("Control+s")
            r = rq.value.response()
            sent1, st, a = rq.value.post_data, r.status, r.json()
            stat_until("document.getElementById('onestat').textContent === 'Saved'")
            now = state()
        except Exception as e:
            errs.append("Ctrl+S: %s" % e)
        # who changed it, marked at once as OneNote marks it (onenote.js,
        # authorMark): the name, initials and colour of the answer, the
        # time in the browser's clock; the initials where the group begins
        mark = last.evaluate("""function (p) {
            var a = window.getComputedStyle(p, '::after');
            return [p.getAttribute('data-an'), p.getAttribute('data-ai'), p.getAttribute('data-ac'),
                    !!p.getAttribute('data-ad'), a.display, a.borderLeftStyle]; }""")
        check(isinstance(a, dict) and mark[:4] == ["Test User", "TU", str(a.get("who", {}).get("c")), True] and
              mark[4] != "none" and mark[5] == "solid",
              "the changed paragraph is marked at once as the user's, in the answer's colour, with a bar beside "
              "it (%s)" % mark)
        # the paragraph takes the identity the answer gives it (1.0.1430),
        # and its next change names it as the paragraph it was - so the
        # writer keeps who wrote it first (onepkg.c, "Who wrote a paragraph")
        keyed, sent2 = last.get_attribute("data-k"), None
        try:
            last.click()
            pg.keyboard.press("End")
            pg.keyboard.type(" and named")
            with pg.expect_request(lambda r: "/onechange" in r.url, timeout=1000) as rq:
                pg.keyboard.press("Control+s")
            rq.value.response()
            sent2 = rq.value.post_data
            stat_until("document.getElementById('onestat').textContent === 'Saved'")
        except Exception as e:
            errs.append("Ctrl+S again: %s" % e)
        check(shown and sent1 and (" was %s\n" % shown) in sent1 and changed(a) and keyed in a.get("keys", []) and
              keyed != shown and sent2 and (" was %s\n" % keyed) in sent2,
              "a changed paragraph is sent with the identity it was shown with (\"was\"), takes the one the answer "
              "gives it, and its next change names that one (%s -> %s)" % (shown, keyed))
        pg.click(".rib .rsave")
        nothing = state()
        # View, Hide Authors: the marks away, the button pressed; kept for
        # the next page of this browser (checked below)
        pg.click(".rib .rtab:text-is('View')")
        pg.click(".rib .rbtn:has-text('Hide Authors')")
        hidden = pg.evaluate("""[document.body.className.indexOf('noauthors') >= 0,
            window.getComputedStyle(document.querySelector('.el p[data-ac]'), '::after').display,
            [].filter.call(document.querySelectorAll('.rib .rbtn'), function (b) {
                return b.textContent === 'Hide Authors' && / on$/.test(b.className); }).map(function (b) {
                return b.getAttribute('aria-pressed'); })[0] || null]""")
        pg.click(".rib .rtab:text-is('File')")
        filetab = pg.evaluate("""[].map.call(document.querySelectorAll('.rtb')[0].querySelectorAll('button'),
                                             function (x) { return x.textContent; })""")
        pg.goto(url)
        kept = pg.evaluate("[].some.call(document.querySelectorAll('.el[data-o] p'), function (p) {"
                           " return / kept by Ctrl\\+S and named$/.test(p.textContent); })")
        still = pg.evaluate("document.body.className.indexOf('noauthors') >= 0")
        pg.click(".rib .rtab:text-is('View')")
        pg.click(".rib .rbtn:has-text('Hide Authors')")
        shown_again = pg.evaluate("""[document.body.className.indexOf('noauthors') >= 0,
            window.getComputedStyle(document.querySelector('.el p[data-ac]'), '::after').display]""")
        check(hidden == [True, "none", "true"] and still and shown_again[0] is False and shown_again[1] != "none",
              "View, Hide Authors takes the marks away and shows the button pressed; the next page of this browser "
              "keeps them away; pressed again, they are back (%s %s %s)" % (hidden, still, shown_again))
        check(st == 200 and changed(a) and now == ["Saved", True, True] and kept,
              "Ctrl+S sends an outline's change at once; the tab row says it is saved, visible above the page; "
              "it is there when the page is read again (%s %s %s %s)" % (st, a, now, kept))
        check(nothing == ["All changes are saved", True, True] and filetab == ["Save", "Print"],
              "Save with nothing left to save says that every change is saved; File has Save and Print "
              "(%s %s)" % (nothing, filetab))
        # an answer that is not this server's - a firewall's page, here
        # made by the browser - is said as such, with its status
        pg.route("**/onechange*", lambda route: route.fulfill(status=403, content_type="text/html",
                                                              body="<html><body>Request blocked</body></html>"))
        last = pg.locator(".page:first-of-type .el[data-o]").first.locator("p:not(.pic)").last
        last.click()
        pg.keyboard.press("End")
        pg.keyboard.type(" blocked")
        pg.keyboard.press("Control+s")
        notours = None
        try:
            stat_until("/HTTP 403/.test(document.getElementById('onestat').textContent)")
            notours = state()
        except Exception as e:
            errs.append("no word of the blocked change: %s" % e)
        pg.unroute("**/onechange*")
        # the browser's own note of the 403 is what was asked for here
        errs[:] = [e for e in errs if "status of 403" not in e]
        check(notours and notours[0] == "Not saved: the answer (HTTP 403) is not this server's - a proxy or a "
              "firewall between the browser and the server may have refused the request." and notours[2],
              "an answer that is not this server's (a firewall's page): the tab row says so, with its status "
              "(%s)" % notours)
        # Save sends it again, and the outline is no longer marked unsaved
        st, a, cls = None, None, None
        try:
            with pg.expect_response(lambda r: "/onechange" in r.url, timeout=60000) as info:
                pg.click(".rib .rsave")
            st, a = info.value.status, info.value.json()
            stat_until("document.getElementById('onestat').textContent === 'Saved'")
            cls = pg.evaluate("document.querySelector('.page:first-of-type .el[data-o]').className")
        except Exception as e:
            errs.append("Save after a refusal: %s" % e)
        check(st == 200 and changed(a) and cls is not None and "unsaved" not in cls,
              "Save sends again what did not save before, and the outline is no longer marked unsaved "
              "(%s %s %r)" % (st, a, cls))
        # a click on an empty place - one the window shows - a new outline,
        # saved when it is left
        pt = pg.evaluate("""(function () {
            var cv = document.querySelector('.page:first-of-type .cv'), r = cv.getBoundingClientRect(), x, y;
            for (y = Math.max(r.top, 0) + 40; y < Math.min(r.bottom, innerHeight) - 10; y += 23)
              for (x = r.left + 300; x < Math.min(r.right, innerWidth) - 10; x += 37)
                if (document.elementFromPoint(x, y) === cv) return [x, y];
            return null; })()""")
        if pt:
            pg.mouse.click(pt[0], pt[1])
        opened = pg.evaluate("!!document.querySelector('.el.newbox[contenteditable]')")
        pg.keyboard.type("Typed in the browser")
        try:
            with pg.expect_event("load", timeout=60000):
                pg.click(".rib .rstate")
        except Exception as e:
            errs.append("no reload after a new outline: %s" % e)
        typed = pg.evaluate("[].some.call(document.querySelectorAll('.el[data-o] p'), function (p) {"
                            " return p.textContent === 'Typed in the browser'; })")
        check(opened and typed, "a click on an empty place opens a new outline; its text is saved when it is left, "
              "and the page read again shows it (%s %s)" % (opened, typed))
        # text dropped on the page
        try:
            with pg.expect_event("load", timeout=60000):
                pg.evaluate("""(function () {
                    var cv = document.querySelector('.page:first-of-type .cv'), r = cv.getBoundingClientRect();
                    var dt = new DataTransfer();
                    dt.setData('text/plain', 'Dropped line one\\nDropped line two');
                    cv.dispatchEvent(new DragEvent('drop', { bubbles: true, cancelable: true, dataTransfer: dt,
                                                              clientX: r.left + 700, clientY: r.top + 300 }));
                  })()""")
        except Exception as e:
            errs.append("no reload after a drop: %s" % e)
        dropped = pg.evaluate("""(function () {
            var b = [].filter.call(document.querySelectorAll('.el[data-o]'), function (x) {
              return x.textContent.indexOf('Dropped line one') >= 0; })[0];
            return b ? [].map.call(b.querySelectorAll('p'), function (p) { return p.textContent; }) : null; })()""")
        check(dropped == ["Dropped line one", "Dropped line two"],
              "text dropped on the page becomes an outline there, a paragraph a line (%s)" % dropped)
        # a picture with Insert, Pictures
        pg.click(".rib .rtab:text-is('Insert')")
        try:
            with pg.expect_event("load", timeout=60000):
                pg.set_input_files("input[type=file]", files=[{"name": "dot.png", "mimeType": "image/png",
                                                                "buffer": png}])
        except Exception as e:
            errs.append("no reload after a picture: %s" % e)
        pics = pg.evaluate("document.querySelectorAll('.el[data-o] p.pic img').length")
        check(pics >= 1, "a picture chosen with Insert, Pictures with the caret in no outline is uploaded and put on "
              "the page in an outline of its own, as OneNote inserts one (%s)" % pics)
        # the Insert tab: its groups side by side within the ribbon
        pg.click(".rib .rtab:text-is('Insert')")
        lay = pg.evaluate("""(function () {
            var t = document.querySelectorAll('.rtb')[2], r = document.querySelector('.rib').getBoundingClientRect();
            var bs = [].map.call(t.querySelectorAll('.rbtn.big'), function (b) { return b.getBoundingClientRect(); });
            return [[].map.call(t.querySelectorAll('.rname'), function (x) { return x.textContent; }),
                    bs.length, bs.every(function (b) { return Math.abs(b.top - bs[0].top) < 1 && b.bottom <= r.bottom; }),
                    bs.length > 1 && bs[1].left >= bs[0].right]; })()""")
        check(lay[0] == ["Tables", "Images", "Links"] and lay[1] == 3 and lay[2] and lay[3],
              "Insert as OneNote has it: Tables, Images, Links, their buttons side by side within the ribbon %s" % lay)
        # Insert, Table: three columns and two rows after the caret's
        # paragraph of the dropped outline, Tab from cell to cell, Ctrl+S
        tbody, tans, shown = "", None, None
        try:
            last = pg.locator(".el[data-o] p:text-is('Dropped line two')")
            last.click()
            pg.keyboard.press("End")
            pg.click(".rib button[aria-label='Table']")
            grid = pg.evaluate("[document.querySelectorAll('.rgrid span').length,"
                               " document.querySelector('.rtable .rmhead').textContent]")
            pg.hover(".rgrid span >> nth=10")
            said = pg.evaluate("document.querySelector('.rtable .rmhead').textContent")
            pg.click(".rgrid span >> nth=10")
            for i, word in enumerate(["One", "Two", "Three", "Four", "Five", "Six"]):
                pg.keyboard.type(word)
                if i < 5:
                    pg.keyboard.press("Tab")
            with pg.expect_request(lambda r: "/onechange" in r.url and "\ntable " in (r.post_data or ""),
                                   timeout=30000) as rq:
                pg.keyboard.press("Control+s")
            tbody, tans = rq.value.post_data, rq.value.response().json()
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            shown = pg.evaluate("""(function () {
                var t = [].filter.call(document.querySelectorAll('.el[data-o] table.tb[data-t]'), function (x) {
                  return x.textContent.indexOf('Three') >= 0; })[0];
                return t ? [].map.call(t.rows, function (r) {
                  return [].map.call(r.cells, function (c) { return c.textContent.trim(); }); }) : null; })()""")
        except Exception as e:
            errs.append("Insert Table: %s" % e)
            grid, said = None, None
        tl = tbody.split("\n")
        head = [x for x in tl if x.startswith("table ")]
        check(grid == [48, "Insert Table"] and said == "3 \u00d7 2 Table" and len(head) == 1 and
              head[0].split()[1:5] == ["1", "2", "3", "1"] and head[0].split()[5:] == ["1.031"] * 3 and
              tl.count("cell") == 6 and "endtable" in tl and
              [x.split(" ", 2)[2] for x in tl if x.startswith("run ")][-6:] == ["One", "Two", "Three", "Four", "Five",
                                                                               "Six"] and
              tans and tans.get("ok") is True and shown == [["One", "Two", "Three"], ["Four", "Five", "Six"]],
              "Insert, Table: a grid of eight columns and six rows, \"3 \u00d7 2 Table\" over the squares chosen; a "
              "table of two rows of three cells after the caret's paragraph, Tab from cell to cell, Ctrl+S sends it "
              "with its borders and widths - a new column's own, 1.031 half-inches, not the wider column the page "
              "draws -, cell by cell; read again, the page shows it (%s %s %s %s)"
              % (grid, said, head, shown))
        # Insert, Table with no caret in an outline: a new outline below
        # what the page shows, the caret in its first cell
        made = None
        try:
            pg.click(".rib .rtab:text-is('Insert')")
            pg.click(".rib button[aria-label='Table']")
            pg.click(".rgrid span >> nth=9")
            pg.keyboard.type("Alone")
            # left twice before the first send runs (the focus going out of
            # it, each time): sent once
            with pg.expect_event("load", timeout=60000):
                pg.evaluate("""(function () { var b = document.querySelector('.el.newbox');
                    document.activeElement.blur();
                    b.dispatchEvent(new FocusEvent('focusout', { bubbles: true }));
                    b.dispatchEvent(new FocusEvent('focusout', { bubbles: true })); })()""")
            made = pg.evaluate("""(function () {
                var ts = [].filter.call(document.querySelectorAll('.el[data-o] table.tb'), function (x) {
                  return x.textContent.indexOf('Alone') >= 0; }), t = ts[0];
                return t ? [t.rows.length, t.rows[0].cells.length, t.rows[0].cells[0].textContent.trim(),
                            t.parentNode.querySelectorAll('p').length - 4, ts.length] : null; })()""")
        except Exception as e:
            errs.append("Insert Table, no caret: %s" % e)
        check(made == [2, 2, "Alone", 0, 1],
              "Insert, Table with the caret in no outline: a new outline below the page's, a table of two by two, "
              "the text typed in its first cell; read again, the page shows it - once (%s)" % made)

        # moving: an element's identity and place (the view's margins, in
        # px: half-inches of 48), a drag with the mouse in steps, and a
        # mark on the window that a reading of the page again would lose
        def place(sel):
            return pg.evaluate("""(function (sel) {
                var e = document.querySelector(sel);
                return e ? [e.getAttribute('data-o') || e.getAttribute('data-p'),
                            Math.round(parseFloat(e.style.marginLeft) || 0),
                            Math.round(parseFloat(e.style.marginTop) || 0)] : null; })""", sel)

        def drag(handle, dx, dy):
            handle.scroll_into_view_if_needed()
            r = handle.bounding_box()
            x, y = r["x"] + r["width"] / 2, r["y"] + r["height"] / 2
            pg.mouse.move(x, y)
            pg.mouse.down()
            pg.mouse.move(x + dx / 2, y + dy / 2, steps=4)
            pg.mouse.move(x + dx, y + dy, steps=4)
            pg.mouse.up()

        # an outline by its bar: shown while the pointer is over it
        ol = place(".page:first-of-type .el[data-o]")
        shown, st, a, kept, moved = None, None, None, None, None
        if ol:
            pg.locator('.page:first-of-type .el[data-o="%s"]' % ol[0]).hover()
            shown = pg.evaluate("(function () { var g = document.querySelector('.grip');"
                                " return !!g && g.style.display === 'block'; })()")
            pg.evaluate("window.oneMark = 1")
            st, a = saved(lambda: drag(pg.locator(".grip"), 96, 48))
            kept = pg.evaluate("window.oneMark === 1")
            pg.goto(url)
            moved = place('.page:first-of-type .el[data-o="%s"]' % ol[0])
        check(shown and st == 200 and a == {"ok": True} and kept and ol and moved == [ol[0], ol[1] + 96, ol[2] + 48],
              "an outline dragged by the bar above it: saved without the page read again, and where it was let go "
              "when it is read again (%s %s %s %s %s -> %s)" % (shown, st, a, kept, ol, moved))
        # Insert, Pictures with the caret in an outline: the picture after the
        # caret's paragraph, as OneNote inserts one, marked as the user's
        # - the page not read again (from 1.0.1590): the picture is the
        # outline's from then on, and the next change of the outline names it,
        # it does not put it in again
        inpic, again = None, None
        try:
            pg.locator(".el[data-o] p:text-is('Dropped line one')").click()
            pg.keyboard.press("End")
            pg.click(".rib .rtab:text-is('Insert')")
            pg.evaluate("window.oneMark = 2")
            saved(lambda: pg.set_input_files("input[type=file]", files=[{"name": "dot.png", "mimeType": "image/png",
                                                                          "buffer": png}]))
            stat_until("document.querySelectorAll('.el p.pic[data-np]').length === 0")
            pg.locator(".el[data-o] p:text-is('Dropped line one')").click()
            pg.keyboard.press("End")
            pg.keyboard.type("!")
            pg.keyboard.press("Backspace")
            with pg.expect_request(lambda r: "/onechange" in r.url, timeout=30000) as rq:
                pg.keyboard.press("Control+s")
            again = [pg.evaluate("window.oneMark === 2"),
                     [x.split(" ")[0] for x in (rq.value.post_data or "").split("\n") if x.startswith("picture")]]
            rq.value.response()
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            inpic = pg.evaluate("""(function () {
                var b = [].filter.call(document.querySelectorAll('.el[data-o]'), function (x) {
                  return x.textContent.indexOf('Dropped line one') >= 0; })[0], ks = b ? b.children : [], out = [], k;
                for (k = 0; k < ks.length; k++)
                  out.push(ks[k].className === 'pic' ? 'pic ' + (ks[k].getAttribute('data-an') || '') :
                           ks[k].nodeName === 'TABLE' ? 'table' : ks[k].textContent.trim());
                return out; })()""")
        except Exception as e:
            errs.append("Insert, Pictures in an outline: %s" % e)

        # an element chosen and taken away (web/onenote.js, "an element
        # chosen, and Delete"): the outline with the dropped lines, as the
        # page shows it
        def dropped():
            return pg.evaluate("""(function () {
                var b = [].filter.call(document.querySelectorAll('.el[data-o]'), function (x) {
                  return x.textContent.indexOf('Dropped line one') >= 0; })[0], ks = b ? b.children : [], out = [], k;
                for (k = 0; k < ks.length; k++)
                  out.push(/(^| )pic\\b/.test(ks[k].className) ? 'pic' : ks[k].nodeName === 'TABLE' ? 'table' :
                           ks[k].textContent.trim());
                return out; })()""")
        # the picture chosen by a click - Escape lets go of it - and taken
        # away with Delete: the outline's change without it
        pick_st, pick_body, pic_left = None, "", None
        try:
            pic_id = pg.evaluate("""(function () {
                var b = [].filter.call(document.querySelectorAll('.el[data-o]'), function (x) {
                  return x.textContent.indexOf('Dropped line one') >= 0; })[0];
                return b.querySelector('p.pic[data-c]').getAttribute('data-c'); })()""")
            pic = pg.locator('.el[data-o] p.pic[data-c="%s"] img' % pic_id)
            pic.click()
            pick_st = [pg.evaluate("document.querySelectorAll('p.pic.picked').length")]
            pg.keyboard.press("Escape")
            pick_st.append(pg.evaluate("document.querySelectorAll('.picked').length"))
            pic.click()
            pick_st.append(pg.evaluate("[document.querySelector('p.pic.picked').getAttribute('data-c') === %s,"
                                       " !document.querySelector(\".rib button[aria-label='Delete']\").disabled,"
                                       " !document.activeElement || !document.activeElement.isContentEditable]"
                                       % json.dumps(pic_id)))
            with pg.expect_request(lambda r: "/onechange" in r.url and (r.post_data or "").startswith("outline "),
                                   timeout=30000) as rq:
                pg.keyboard.press("Delete")
            pick_body = rq.value.post_data
            pick_st.append(rq.value.response().json())
            pick_st.append(dropped())
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            pic_left = dropped()
        except Exception as e:
            errs.append("a picture chosen and taken away: %s" % e)
        # the table's cells selected whole - as a drag from the first to the
        # last would - and Delete: the table goes, not only its text
        tab_body, tab_ans, tab_left = "", None, None
        try:
            pg.evaluate("""(function () {
                var t = [].filter.call(document.querySelectorAll('.el[data-o] table.tb'), function (x) {
                  return x.textContent.indexOf('Three') >= 0; })[0], cs = t.querySelectorAll('td');
                var f = cs[0], l = cs[cs.length - 1], r = document.createRange(), sel = window.getSelection();
                while (f.firstChild) f = f.firstChild;
                while (l.lastChild) l = l.lastChild;
                t.parentNode.focus();
                r.setStart(f, 0);
                r.setEnd(l, l.nodeType === 3 ? l.length : 0);
                sel.removeAllRanges();
                sel.addRange(r); })()""")
            with pg.expect_request(lambda r: "/onechange" in r.url and (r.post_data or "").startswith("outline "),
                                   timeout=30000) as rq:
                pg.keyboard.press("Delete")
            tab_body, tab_ans = rq.value.post_data, rq.value.response().json()
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            tab_left = [dropped(), pg.evaluate("[].filter.call(document.querySelectorAll('table.tb'), function (x) {"
                                               " return x.textContent.indexOf('Three') >= 0; }).length")]
        except Exception as e:
            errs.append("a table selected whole and taken away: %s" % e)
        # an outline chosen by its bar - a click, no drag - and taken away
        # with Delete: the outline with the table typed alone
        bar_st, bar_left = None, None
        try:
            alone = pg.evaluate("""(function () {
                var t = [].filter.call(document.querySelectorAll('.el[data-o] table.tb'), function (x) {
                  return x.textContent.indexOf('Alone') >= 0; })[0];
                return t ? t.parentNode.getAttribute('data-o') : null; })()""")
            pg.locator('.el[data-o="%s"]' % alone).hover()
            pg.locator(".grip").click()
            bar_st = [pg.evaluate("[].map.call(document.querySelectorAll('.picked'), function (x) {"
                                  " return x.getAttribute('data-o'); })")]
            with pg.expect_response(lambda r: "/onechange" in r.url, timeout=30000) as rs:
                pg.keyboard.press("Delete")
            bar_st.append(rs.value.request.post_data)
            bar_st.append(rs.value.json())
            pg.wait_for_timeout(300)
            bar_st.append(pg.evaluate("!document.querySelector('.el[data-o=\"%s\"]')" % alone))
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            bar_left = pg.evaluate("[].filter.call(document.querySelectorAll('table.tb'), function (x) {"
                                   " return x.textContent.indexOf('Alone') >= 0; }).length")
        except Exception as e:
            errs.append("an outline chosen by its bar and taken away: %s" % e)
            alone = None
        # Search this page: Ctrl+F to the box; a phrase in quotes, the words
        # each by itself, Enter and Shift+Enter, the page changing under the
        # marks, nothing found, Escape - and not one element added to the
        # outline's text
        found, found_hint = [], None
        try:
            def fstate():
                return pg.evaluate("""(function () {
                    var ps = [].filter.call(document.querySelectorAll('.el[data-o] p'), function (x) {
                      return /^Dropped line (one|two)/.test(x.textContent); });
                    var ms = document.querySelectorAll('.findhl i'), cur = document.querySelectorAll('.findhl i.cur');
                    var r = cur.length ? cur[0].getBoundingClientRect() : null, p = ps.length ? ps[0].getBoundingClientRect() : null;
                    return [document.getElementById('onefindn').textContent, ms.length, cur.length,
                            ps.map(function (x) { return x.innerHTML.indexOf('<') < 0 ? 1 : x.querySelectorAll('*').length; }),
                            document.activeElement && document.activeElement.id,
                            !!r && !!p && r.left >= p.left - 1 && r.right <= p.right + 1 && r.top >= p.top - 1 &&
                            r.bottom <= p.bottom + 1,
                            ms.length ? getComputedStyle(ms[0].parentNode).mixBlendMode : '']; })()""")
            # the box's hint whole, not cut where the count goes
            found_hint = pg.evaluate("""(function () {
                var f = document.getElementById('onefind'), s = document.createElement('span'), w;
                s.style.font = getComputedStyle(f).font;
                s.style.whiteSpace = 'pre';
                s.textContent = f.placeholder;
                document.body.appendChild(s);
                w = s.getBoundingClientRect().width;
                document.body.removeChild(s);
                return [f.placeholder, w <= f.clientWidth]; })()""")
            pg.locator(".el[data-o] p:text-is('Dropped line one')").click()
            pg.keyboard.press("Control+f")
            pg.keyboard.type('"dropped LINE"')
            pg.wait_for_timeout(500)
            found.append(fstate())
            pg.keyboard.press("Enter")
            found.append(fstate()[0])
            pg.keyboard.press("Enter")
            found.append(fstate()[0])
            pg.keyboard.press("Shift+Enter")
            found.append(fstate()[0])
            pg.fill("#onefind", "  dropped   line  ")
            pg.wait_for_timeout(500)
            found.append(fstate()[:3])
            pg.fill("#onefind", "line two")
            pg.wait_for_timeout(500)
            found.append(fstate()[:3])
            pg.fill("#onefind", '"dropped line"')
            pg.wait_for_timeout(500)
            pg.evaluate("""(function () {
                var p = [].filter.call(document.querySelectorAll('.el[data-o] p'), function (x) {
                  return x.textContent === 'Dropped line two'; })[0];
                p.appendChild(document.createTextNode(' and dropped line three')); })()""")
            pg.wait_for_timeout(800)
            found.append(fstate()[:3])
            pg.fill("#onefind", "zzqqxx")
            pg.wait_for_timeout(500)
            found.append(fstate()[:2])
            pg.keyboard.press("Escape")
            pg.wait_for_timeout(200)
            found.append(fstate()[:2] + [pg.evaluate("document.getElementById('onefind').value")])
        except Exception as e:
            errs.append("Search this page: %s" % e)
        # a hyperlink, as OneNote writes one (onepkg.h, ONE_FMT_LINK): put
        # on the page by a change of the editor's form, shown as a link
        # (onehtml.c, link_open), opened at a click, and kept when its
        # paragraph is changed in the page - its field code and link text
        # written back (runsOf); hidden text that is no link refused
        link_st = []
        try:
            sid, g = pg.evaluate("[document.body.getAttribute('data-sid'), "
                                 "document.querySelector('.page:target, .page').getAttribute('data-g')]")
            base = "/oo/s/%s/" % sid
            hdr = {"Content-Type": "text/plain; charset=utf-8"}
            text = ("outline %s new 2 40 14\nfmt 0 0 - - -\nfmt 192 0 - - -\nfmt 128 0 - - -\npara 1 0 0\n"
                    "run 0 Mail: \nrun 1 \ufddfHYPERLINK \"mailto:user@example.com\"\nrun 2 user@example.com\n" % g)
            st, h, a = req("POST", base + "onechange?s=0", text.encode("utf-8"), hdr, port=SWITCH_PORT)
            link_st.append(st == 200 and json.loads(a).get("ok") is True)
            bad = ("outline %s new 2 44 14\nfmt 0 0 - - -\nfmt 64 0 - - -\npara 1 0 0\nrun 0 Seen \n"
                   "run 1 unseen\n" % g)
            st, h, a = req("POST", base + "onechange?s=0", bad.encode("utf-8"), hdr, port=SWITCH_PORT)
            link_st.append(json.loads(a) if st == 200 else st)
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            link_st.append(pg.evaluate("""(function () {
                var a = [].filter.call(document.querySelectorAll('.el[data-o] a[data-f]'), function (x) {
                  return x.textContent === 'user@example.com'; })[0];
                return a ? [a.getAttribute('data-f'), a.getAttribute('href'), a.getAttribute('target'),
                            a.getAttribute('rel'), a.parentNode.textContent,
                            a.parentNode.innerHTML.indexOf('\ufddf') < 0] : null; })()"""))
            pg.evaluate("window.open = function (u, t, f) { window.__opened = [u, t, f]; return null; }")
            pg.locator(".el[data-o] a[data-f]:text-is('user@example.com')").click()
            link_st.append(pg.evaluate("window.__opened || null"))
            # a page of the page list, and back: in this tab, not a new one
            pg.evaluate("window.__opened = null")
            pg.locator(".plist a").nth(1).click()
            pg.wait_for_timeout(300)
            nav = [pg.evaluate("[location.hash, window.__opened]")]
            pg.locator(".plist a").nth(0).click()
            pg.wait_for_timeout(300)
            nav.append(pg.evaluate("[location.hash, window.__opened]"))
            link_st.append(nav)
            # the cursor at the paragraph's start, "My " typed, saved
            pg.evaluate("""(function () {
                var a = [].filter.call(document.querySelectorAll('.el[data-o] a[data-f]'), function (x) {
                  return x.textContent === 'user@example.com'; })[0], p = a.parentNode, r = document.createRange(),
                  sel = window.getSelection();
                p.parentNode.focus();
                r.setStart(p.firstChild, 0);
                r.collapse(true);
                sel.removeAllRanges();
                sel.addRange(r); })()""")
            pg.keyboard.type("My ")
            with pg.expect_request(lambda r: "/onechange" in r.url and "My Mail" in (r.post_data or ""),
                                   timeout=30000) as rq:
                pg.keyboard.press("Control+s")
            body = rq.value.post_data
            fm = re.findall(r"^fmt (.*)$", body, re.M)
            runs = re.findall(r"^run ([0-9]+) (.*)$", body, re.M)
            link_st.append([(fm[int(i)] if int(i) < len(fm) else None, t) for i, t in runs])
            link_st.append(rq.value.response().json().get("ok"))
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            link_st.append(pg.evaluate("""(function () {
                var a = [].filter.call(document.querySelectorAll('.el[data-o] a[data-f]'), function (x) {
                  return x.textContent === 'user@example.com'; })[0];
                return a ? [a.parentNode.textContent, a.getAttribute('href')] : null; })()"""))
        except Exception as e:
            errs.append("a hyperlink: %s" % e)
        b.close()
    check(inpic and inpic[:3] == ["Dropped line one", "pic Test User", "Dropped line two"] and
          inpic.count("pic Test User") == 1 and again == [True, []] and not errs,
          "Insert, Pictures with the caret in an outline: the picture after the caret's paragraph, as OneNote "
          "inserts one, without the page read again; the outline's next change does not put it in a second time; read "
          "again, it is there once, marked as the user's (%s %s, errors %s)" % (inpic, again, errs))
    check(pick_st and pick_st[0] == 1 and pick_st[1] == 0 and pick_st[2] == [True, True, True] and
          (pick_st[3] or {}).get("ok") is True and pick_st[4] == ["Dropped line one", "Dropped line two", "table"] and
          pic_id not in pick_body and "\npicture " not in pick_body and
          pic_left == ["Dropped line one", "Dropped line two", "table"],
          "a picture of an outline chosen by a click (framed; Escape lets go; the Draw tab's Delete offered; the "
          "cursor out of the text) and Delete: the outline's change without it, its paragraphs on either side kept "
          "apart; read again, it is gone (%s, %s)" % (pick_st, pic_left))
    check((tab_ans or {}).get("ok") is True and "\ntable " not in tab_body and tab_body.count("\npara ") == 2 and
          tab_left == [["Dropped line one", "Dropped line two"], 0],
          "the cells of a table selected whole and Delete: the table goes, not only its text - the outline's change "
          "without it; read again, it is gone (%s)" % (tab_left,))
    check(len(found) == 9 and found[0][:3] == ["1 of 2", 2, 1] and found[0][4] == "onefind" and found[0][5] and
          found[1:4] == ["2 of 2", "1 of 2", "2 of 2"] and found[4] == ["1 of 2", 2, 1] and
          found[5] == ["1 of 1", 1, 1] and found[6] == ["1 of 3", 3, 1] and found[7] == ["No results", 0] and
          found[8] == ["", 0, ""],
          "Search this page: Ctrl+F to the box; what is typed found as one, not minding case - \"1 of 2\", the "
          "first marked over its text -, Enter to the next and round, Shift+Enter back; without the quotes and "
          "with spaces around and in it the same; \"line two\" only where the two words stand together, not "
          "every \"line\"; text added to the page found as the marks are made again; nothing found said; Escape "
          "empties it (%s)" % found)
    check(len(link_st) == 8 and link_st[0] and link_st[1] == {"ok": False, "why": "failed"} and
          link_st[2] == ['HYPERLINK "mailto:user@example.com"', "mailto:user@example.com", "_blank",
                         "noopener noreferrer", "Mail: user@example.com", True],
          "a hyperlink as OneNote writes one, put on the page: shown as a link - its field code hidden and kept "
          "(data-f), its address opened in a page of its own -; hidden text that is no link refused (%s)"
          % link_st[:3])
    check(len(link_st) == 8 and link_st[3] == ["mailto:user@example.com", "_blank", "noopener,noreferrer"],
          "... a click on it opens its address in a page of its own, which learns nothing of the view (%s)"
          % (link_st[3:4],))
    check(len(link_st) == 8 and link_st[4] == [["#s0-2", None], ["#s0-1", None]],
          "... and a page of the page list, a link too, opens in this tab, not in a new one (%s)" % (link_st[4:5],))
    check(len(link_st) == 8 and link_st[5] == [("0 0 - - -", "My Mail: "),
                                               ("192 0 - - -", '\ufddfHYPERLINK "mailto:user@example.com"'),
                                               ("128 0 - - -", "user@example.com")] and link_st[6] is True and
          link_st[7] == ["My Mail: user@example.com", "mailto:user@example.com"],
          "... its paragraph changed in the page: the link written back as OneNote writes one - its field code "
          "hidden, its text a link run -, and read again it is the same link (%s)" % (link_st[5:],))
    check(found_hint == ["Search this page", True],
          "... the box's hint whole, not cut where the count would go (%s)" % (found_hint,))
    check(len(found) == 9 and found[0][3] == [1, 1] and found[0][6] == "multiply",
          "... and the marks lie over the text, not in it: the outline's paragraphs hold no element more, and the "
          "marks' layer is multiplied with the page, so the text shows through (%s)" % (found[0][3:4] + found[0][6:],))
    check(bar_st and alone and bar_st[0] == [alone] and bar_st[1].startswith("remove ") and
          bar_st[1].rstrip("\n").endswith(" " + alone) and bar_st[2] == {"ok": True} and bar_st[3] and bar_left == 0,
          "an outline chosen by a click on its bar and Delete: sent as a removal, gone from the page, and gone when "
          "it is read again (%s %s)" % (bar_st, bar_left))

def onenote_kept_browser_checks(base):
    """What the editing page holds and the section does not, in Chromium
    (web/onenote.js, unsaved): a change of an outline the server refuses,
    and a new outline it refuses, are asked about before the page is left
    and sent again by Save - the new outline can be written in again
    meanwhile, and the page is read again only once it is saved. A stroke
    moved while the change fails goes again with the container it was in,
    not beside it. After another page is shown the ribbon writes on the
    page shown: Insert Table there, Bullets nowhere, and a table changed
    just before keeps its columns' widths. The font list belongs to the new
    outline being written; Color & Thickness opens at the first click after
    another menu closed it; a table says when it was changed. An address
    typed as text is a link that opens and is written back without a field
    code; a paragraph saved by itself is sent with its link's field code;
    text dropped into an outline comes without the other page's markup.
    Paragraph Alignment moves the paragraph the caret is in and is read back
    from the section; Link makes a link of the text chosen, or of the address
    where nothing is, changes and removes one, and refuses an address OneNote
    does not lead to; with no paragraph to write in both say so. A note tag
    from the menu stands beside its paragraph and moves nothing, is read back
    from the section, ticked with a click on its box, kept when the text
    changes, goes on with Enter where it is a box and not where it is a
    star, and is taken off again; Ctrl+1 is To Do. A paragraph three levels
    in after one at the edge stays there when another of its outline
    changes, and Tab takes one as far in."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - what the page keeps in a browser is skipped")
        return
    asks = ("(function () { var e = new Event('beforeunload', { cancelable: true }); window.dispatchEvent(e); "
            "return e.defaultPrevented; })()")
    refuse = {"status": 200, "content_type": "application/json", "body": '{"ok":false,"why":"failed"}'}
    url = "http://127.0.0.1:%d%s" % (SWITCH_PORT, base + "s0.html")
    with sync_playwright() as p:
        b = p.chromium.launch()

        def fresh(hash_=""):
            """the page read anew, its requests for a change listed"""
            pg = b.new_page(viewport={"width": 1400, "height": 900})
            pg.errs, pg.sent = [], []
            pg.on("pageerror", lambda e: pg.errs.append(str(e)))
            pg.on("request", lambda r: pg.sent.append(r.post_data or "") if "/onechange" in r.url else None)
            pg.goto(url + hash_)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            return pg

        def step(name, action, want, words):
            """one check: what action answers, or what went wrong in it"""
            try:
                got = action()
            except Exception as e:
                got = "%s: %s" % (type(e).__name__, str(e)[:200])
            check(got == want, "%s (%s)" % (words, got))

        def caret(pg, where, at_end=True):
            """the caret in the first paragraph with text of an outline of
            the page where (an article's selector)"""
            return pg.evaluate("""([where, end]) => {
                var q = [].filter.call(document.querySelectorAll(where + ' .el[data-o] > p[data-k]'), function (x) {
                  return x.textContent.trim() && !x.querySelector('a'); })[0], r = document.createRange(),
                  s = window.getSelection();
                q.scrollIntoView({ block: 'center' });
                q.parentNode.focus();
                r.selectNodeContents(q);
                r.collapse(!end);
                s.removeAllRanges();
                s.addRange(r);
                return q.textContent; }""", [where, at_end])

        def stat(pg, text, secs=60):
            for _ in range(secs * 10):
                if pg.evaluate("document.getElementById('onestat').textContent") == text:
                    return True
                pg.wait_for_timeout(100)
            return False

        def refused_outline():
            pg = fresh()
            pg.route("**/onechange*", lambda r: r.fulfill(**refuse))
            caret(pg, "#s0-1")
            pg.keyboard.type(" kept")
            waiting = pg.evaluate(asks)
            pg.keyboard.press("Control+s")
            stat(pg, "Not saved: the server could not save the change.")
            out = [waiting, pg.evaluate("document.querySelectorAll('.el.unsaved').length"), pg.evaluate(asks)]
            pg.unroute("**/onechange*")
            pg.keyboard.press("Control+s")
            out += [stat(pg, "Saved"), pg.evaluate("document.querySelectorAll('.el.unsaved').length"),
                    pg.evaluate(asks), len(pg.sent), pg.errs]
            pg.close()
            return out
        step("outline", refused_outline, [True, 1, True, True, 0, False, 2, []],
             "a change of an outline the server refuses: marked, asked about before the page is left; Save sends it "
             "again, and then nothing is asked")

        def refused_new():
            pg = fresh()
            pg.route("**/onechange*", lambda r: r.fulfill(**refuse))
            at = pg.evaluate("(function () { var c = document.querySelector('#s0-1 .cv').getBoundingClientRect(); "
                             "return [c.left + 700, c.top + 30]; })()")
            pg.mouse.click(*at)
            pg.keyboard.type("Not lost")
            before = pg.evaluate(asks)
            pg.keyboard.press("Control+s")
            stat(pg, "Not saved: the server could not save the change.")
            box = ("(function () { var x = document.querySelector('.newbox'); return x ? [x.getAttribute("
                   "'contenteditable'), / unsaved/.test(x.className), x.textContent] : null; })()")
            out = [before, pg.evaluate(box), pg.evaluate(asks)]
            pg.unroute("**/onechange*")
            with pg.expect_navigation(timeout=60000):
                pg.keyboard.press("Control+s")
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            out += [pg.evaluate("[].filter.call(document.querySelectorAll('.el[data-o] p'), function (x) { return "
                                "x.textContent === 'Not lost'; }).length"), len(pg.sent), pg.errs]
            pg.close()
            return out
        step("new outline", refused_new, [True, ["true", True, "Not lost"], True, 1, 2, []],
             "a new outline the server refuses: asked about, still one to write in; Save sends it again and it is on "
             "the page once")

        def refused_ink():
            pg = fresh("#s0-2")
            box = pg.evaluate("""(function () {
                var s = document.querySelectorAll('#s0-2 svg.ink[data-o]'), r;
                s = s[s.length - 1];
                s.scrollIntoView({ block: 'center' });
                r = s.getBoundingClientRect();
                return [r.left - 12, r.top - 12, r.right + 12, r.bottom + 12, s.getAttribute('data-o')]; })()""")
            pg.click(".rib .rtab:text-is('Draw')")
            pg.locator(".rib button", has_text="Lasso").first.click()
            x0, y0, x1, y1, key = box
            pg.mouse.move(x0, y0)
            pg.mouse.down()
            for x, y in ((x1, y0), (x1, y1), (x0, y1), (x0, y0)):
                pg.mouse.move(x, y, steps=6)
            pg.mouse.up()
            pg.route("**/onechange*", lambda r: r.fulfill(**refuse))
            pg.mouse.move((x0 + x1) / 2, (y0 + y1) / 2)
            pg.mouse.down()
            pg.mouse.move((x0 + x1) / 2 + 30, (y0 + y1) / 2 + 20, steps=5)
            pg.mouse.up()
            stat(pg, "Not saved: the server could not save the change.", 15)
            pg.wait_for_timeout(300)
            asked, n = pg.evaluate(asks), len(pg.sent)
            pg.unroute("**/onechange*")
            pg.keyboard.press("Control+s")
            saved = stat(pg, "Saved")
            ink = [x for x in pg.sent[n:] if x.startswith("ink ")]
            pg.goto(url + "#s0-2")
            left = pg.evaluate("[].filter.call(document.querySelectorAll('#s0-2 svg.ink'), function (x) { return "
                               "x.getAttribute('data-o') === '%s'; }).length" % key)
            out = [asked, saved, len(ink), bool(ink) and ("drop " + key) in ink[0], left, pg.errs]
            pg.close()
            return out
        step("ink", refused_ink, [True, True, 1, True, 0, []],
             "ink moved, the change refused: asked about; Save puts it on again and takes the container it was in "
             "away - it is on the page once, not twice")

        def other_page():
            pg = fresh("#s0-1")
            pg.route("**/onechange*", lambda r: r.fulfill(**refuse))
            caret(pg, "#s0-1")
            before = pg.evaluate("document.querySelectorAll('#s0-1 table').length")
            pg.locator(".plist a").nth(1).click()
            pg.wait_for_timeout(300)
            pg.click(".rib .rbtn[aria-label='Bullets']")
            pg.wait_for_timeout(1800)
            listed = len(pg.sent)
            pg.click(".rib .rtab:text-is('Insert')")
            pg.click(".rib button[aria-label='Table']")
            pg.locator(".rgrid span").nth(9).click()
            pg.wait_for_timeout(300)
            out = [listed, pg.evaluate("document.querySelectorAll('#s0-1 table').length") - before,
                   pg.evaluate("document.querySelectorAll('#s0-2 .newbox table').length"), pg.errs]
            pg.close()
            return out
        step("another page", other_page, [0, 0, 1, []],
             "the caret on page 1, then page 2 shown: Bullets change nothing on the page left, Insert Table puts the "
             "table on the page shown")

        def widths():
            pg = fresh("#s0-1")
            pg.route("**/onechange*", lambda r: r.fulfill(**refuse))
            want = pg.evaluate("""(function () {
                var t = document.querySelector('#s0-1 .el[data-o] table'), q = t.rows[0].cells[0].querySelector('p'),
                  r = document.createRange(), s = window.getSelection();
                t.scrollIntoView({ block: 'center' });
                window.__box = t.parentNode;
                t.parentNode.focus();
                r.selectNodeContents(q);
                r.collapse(false);
                s.removeAllRanges();
                s.addRange(r);
                return [].map.call(t.querySelectorAll('col'), function (c) { return c.getAttribute('data-w'); }); })()""")
            # a cell as OneNote draws it: the column a cell's frame wider than
            # the width the file has for what the cell holds, the margins of
            # the stylesheet, and the table a grid line and a margin left of
            # its outline's text
            frame = pg.evaluate("""(function () {
                var t = document.querySelector('#s0-1 .el[data-o] table'), c = t.rows[0].cells, s, out = [], k,
                  cols = t.querySelectorAll('col');
                for (k = 0; k < c.length; k++)
                  out.push(Math.round((c[k].getBoundingClientRect().width - parseFloat(cols[k].getAttribute('data-w')) * 48) * 2) / 2);
                s = window.getComputedStyle(c[0]);
                return [out, [s.paddingTop, s.paddingRight, s.paddingBottom, s.paddingLeft].join(' '),
                        Math.round(t.getBoundingClientRect().left - t.parentNode.getBoundingClientRect().left)]; })()""")
            pg.keyboard.type("x")
            pg.evaluate("location.hash = '#s0-2'")
            pg.wait_for_timeout(1800)
            line = [x for t in pg.sent for x in t.split("\n") if x.startswith("table ")]
            got = line[0].split(" ")[5:] if line else None
            out = [got == want and len(want) > 0 and all(re.fullmatch(r"[0-9]+\.[0-9]{3}", w) for w in want),
                   all(abs(f - 6.5) <= 0.5 for f in frame[0]), frame[1], frame[2], pg.errs]
            pg.close()
            return out
        step("widths", widths, [True, True, "2px 1.5px 3.5px 4px", -4, []],
             "a table as OneNote draws it - a column a cell's frame (6.5 px) wider than the width the file has for "
             "what its cells hold, the cell's margins, the table a grid line and a margin left of its outline's "
             "text; and changed, with another page shown before it is sent: its columns keep the widths the file "
             "had, to the thousandth")

        def empty_place(pg):
            """a place of the first page with nothing on it"""
            return pg.evaluate("""(function () {
                var c = document.querySelector('#s0-1 .cv').getBoundingClientRect(), x, y, e, out = null;
                for (y = c.top + 30; !out && y < window.innerHeight - 40; y += 20)
                  for (x = c.left + 60; !out && x < window.innerWidth - 60; x += 40) {
                    e = document.elementFromPoint(x, y);
                    if (e && (e.className === 'cv' || e.nodeName === 'ARTICLE')) out = [x, y];
                  }
                return out; })()""")

        def font_list():
            pg = fresh()
            pg.route("**/onechange*", lambda r: r.fulfill(**refuse))
            at = empty_place(pg)
            pg.mouse.click(*at)
            pg.locator("select.rfont").focus()
            pg.wait_for_timeout(200)
            listed = pg.evaluate("[].map.call(document.querySelectorAll('select.rfont option'), "
                                 "function (o) { return o.value; })")
            empty = pg.evaluate("document.querySelectorAll('.newbox').length")
            pg.mouse.click(at[0] + 5, at[1] + 8)
            pg.keyboard.type("In Georgia")
            pg.keyboard.press("Control+a")
            pg.locator("select.rfont").select_option("Georgia")
            pg.wait_for_timeout(200)
            early = len(pg.sent)
            pg.keyboard.press("Control+s")
            pg.wait_for_timeout(500)
            out = [empty, early, len(pg.sent) == 1 and "Georgia" in pg.sent[0] and "In Georgia" in pg.sent[0], pg.errs,
                   listed]
            pg.close()
            return out
        step("font list", font_list,
             [1, 0, True, [], ["Calibri", "Calibri Light", "Arial", "Cambria", "Consolas", "Courier New", "Georgia",
                               "Segoe UI", "Tahoma", "Times New Roman", "Verdana"]],
             "a new outline and the ribbon's font list: the outline stays, the font is its text's, and it is sent "
             "when it is saved - the list OneNote's own eleven fonts in OneNote's order, on a server that has run "
             "no self-test and so names no fonts of its own")

        def pen_dialog():
            pg = fresh("#s0-2")
            pg.click(".rib .rtab:text-is('Draw')")
            cw = pg.locator(".rib button.big", has_text="Color").first
            seen = "document.querySelectorAll('.inkdlg').length"
            out = []
            cw.click()
            out.append(pg.evaluate(seen))
            pg.locator(".rib .rshapes button.rmore").click()
            out.append(pg.evaluate(seen))
            cw.click()
            out.append(pg.evaluate(seen))
            cw.click()
            out += [pg.evaluate(seen), pg.errs]
            pg.close()
            return out
        step("pen dialog", pen_dialog, [1, 0, 1, 0, []],
             "Color & Thickness: opened, closed by another menu, opened again by one click, closed by the next")

        def times():
            pg = fresh()
            out = pg.evaluate("""(function () {
                var t = document.querySelectorAll('.el table[data-at]'), all = document.querySelectorAll('.el [data-at]');
                return [t.length > 0, [].every.call(all, function (x) { return !!x.getAttribute('data-ad'); })]; })()""")
            out.append(pg.errs)
            pg.close()
            return out
        step("times", times, [True, True, []], "a table says when it was changed, as a paragraph does")

        def addresses():
            pg = fresh()
            g = pg.evaluate("document.querySelector('.page').getAttribute('data-g')")
            text = ("outline %s new 2 48 14\nfmt 0 0 - - -\nfmt 384 0 - - -\npara 1 0 0\n"
                    "run 0 See \nrun 1 www.example.org/a\nrun 0  too\n" % g)
            st, h, a = req("POST", base + "onechange?s=0", text.encode("utf-8"),
                           {"Content-Type": "text/plain; charset=utf-8"}, port=SWITCH_PORT)
            out = [st == 200 and json.loads(a).get("ok") is True]
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            pg.sent[:] = []
            out.append(pg.evaluate("""(function () {
                var a = document.querySelector('.el[data-o] a[data-u]');
                return a ? [a.textContent, a.getAttribute('href'), a.parentNode.textContent] : null; })()"""))
            pg.evaluate("window.open = function (u) { window.__opened = u; return null; }")
            pg.locator(".el[data-o] a[data-u]").first.click()
            out.append(pg.evaluate("window.__opened || null"))
            pg.evaluate("""(function () {
                var q = document.querySelector('.el[data-o] a[data-u]').parentNode, r = document.createRange(),
                  s = window.getSelection();
                q.parentNode.focus();
                r.setStart(q.firstChild, 0);
                r.collapse(true);
                s.removeAllRanges();
                s.addRange(r); })()""")
            pg.keyboard.type("Now ")
            pg.keyboard.press("Control+s")
            out.append(stat(pg, "Saved"))
            lines = pg.sent[0].split("\n") if pg.sent else []
            fmts = [x[4:] for x in lines if x.startswith("fmt ")]
            out += [[(fmts[int(x.split(" ")[1])], x.split(" ", 2)[2]) for x in lines
                     if x.startswith("run ") and ("example.org" in x or "Now" in x)], pg.errs]
            pg.close()
            return out
        step("address", addresses,
             [True, ["www.example.org/a", "http://www.example.org/a", "See www.example.org/a too"],
              "http://www.example.org/a", True,
              [("0 0 - - -", "Now See "), ("384 0 - - -", "www.example.org/a")], []],
             "an address typed as text: a link, opened at a click, and written back as one without a field code")

        def single():
            pg = b.new_page(viewport={"width": 1400, "height": 900})
            errs, forms = [], []
            pg.on("pageerror", lambda e: errs.append(str(e)))

            def with_link(route):
                r = route.fetch()
                body = re.sub(r"(<h3[^>]* data-k=[^>]*>)[^<]*</h3>",
                              lambda m: m.group(1) + 'To <a data-f="HYPERLINK &quot;https://example.org/&quot;">there'
                              "</a></h3>", r.text(), count=1)
                route.fulfill(response=r, body=body)

            def take(route):
                forms.append(urllib.parse.parse_qs(route.request.post_data))
                route.fulfill(status=200, content_type="application/json", body='{"ok":true}')
            pg.route("**/s0.html*", with_link)
            pg.route("**/onesave", take)
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            pg.locator("#s0-1 h3").click(position={"x": 3, "y": 10})
            pg.keyboard.press("Home")
            pg.keyboard.type("On ")
            pg.keyboard.press("Enter")
            pg.wait_for_timeout(500)
            out = [[f.get("o0"), f.get("t0")] for f in forms]
            out += [pg.evaluate("document.querySelector('.plist a').textContent"), errs]
            pg.close()
            return out
        field = '\ufddfHYPERLINK "https://example.org/"'
        step("single", single, [[["To " + field + "there"], ["On To " + field + "there"]], "On To there", []],
             "a paragraph saved by itself: what it read and reads now with its link's field code, which the server "
             "compares; the page list shows it without")

        def dropped():
            pg = fresh()
            pg.route("**/onechange*", lambda r: r.fulfill(**refuse))
            out = pg.evaluate("""(function () {
                var q = [].filter.call(document.querySelectorAll('#s0-1 .el[data-o] > p[data-k]'), function (x) {
                  return x.textContent.trim() && !x.querySelector('a'); })[0], r, dt = new DataTransfer(), e;
                q.scrollIntoView({ block: 'center' });
                r = q.getBoundingClientRect();
                dt.setData('text/plain', 'Dropped in');
                dt.setData('text/html', '<h1 class="x">Dropped in</h1><img src="https://example.org/p.png">');
                e = new DragEvent('drop', { bubbles: true, cancelable: true, dataTransfer: dt, clientX: r.left + 3,
                                            clientY: r.top + r.height / 2 });
                q.dispatchEvent(e);
                return [e.defaultPrevented, q.parentNode.textContent.indexOf('Dropped in') >= 0,
                        q.parentNode.querySelectorAll('h1,img[src^="https"]').length]; })()""")
            out.append(pg.errs)
            pg.close()
            return out
        step("dropped", dropped, [True, True, 0, []],
             "text dropped into an outline: its text where it is let go, not the other page's markup")

        def lines_of(pg, head):
            """the lines of the last change sent that begin with one of
            head, each run with its format instead of its number"""
            lines = pg.sent[-1].split("\n") if pg.sent else []
            fmts = [x[4:] for x in lines if x.startswith("fmt ")]
            return [(fmts[int(x.split(" ")[1])], x.split(" ", 2)[2]) if x.startswith("run ") else
                    re.sub(r"[0-9a-f]{32}\.[0-9]+", "KEY", x) for x in lines if x.split(" ")[0] in head]

        def new_text(pg, *texts):
            """a new outline of these paragraphs on the first page, put there
            as the page sends one, and the page read again"""
            g = pg.evaluate("document.querySelector('.page').getAttribute('data-g')")
            text = "outline %s new 2 60 14\nfmt 0 0 - - -\nfmt 1 0 - - -\n" % g
            text += "".join("para 1 0 0\n" + "".join("run %d %s\n" % (k, t) for k, t in runs_) for runs_ in texts)
            st, h, a = req("POST", base + "onechange?s=0", text.encode("utf-8"),
                           {"Content-Type": "text/plain; charset=utf-8"}, port=SWITCH_PORT)
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            pg.sent[:] = []
            return st == 200 and json.loads(a).get("ok") is True

        def choose(pg, first, last=None):
            """the text first chosen, or all from first to last"""
            return pg.evaluate("""([a, z]) => {
                var it = document.createTreeWalker(document.querySelector('#s0-1'), NodeFilter.SHOW_TEXT), n, from, to,
                  r = document.createRange(), s = window.getSelection();
                while ((n = it.nextNode())) {
                  if (!from && n.nodeValue.indexOf(a) >= 0) from = n;
                  if (from && !to && n.nodeValue.indexOf(z || a) >= 0) to = n;
                }
                if (!from || !to) return null;
                from.parentNode.scrollIntoView({ block: 'center' });
                from.parentElement.closest('[contenteditable]').focus();
                r.setStart(from, from.nodeValue.indexOf(a));
                r.setEnd(to, to.nodeValue.indexOf(z || a) + (z || a).length);
                s.removeAllRanges();
                s.addRange(r);
                return s.toString(); }""", [first, last])

        def saved_again(pg, js):
            """saved now, the page read anew, and what js says of it"""
            pg.keyboard.press("Control+s")
            out = [stat(pg, "Saved")]
            pg.wait_for_timeout(100)
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            return out + [pg.evaluate(js)]

        def align_as(pg, name):
            pg.click(".rib button[aria-label='Paragraph Alignment']")
            pg.click(".rib .ralign button[aria-label='%s']" % name)

        def deep():
            pg = fresh()
            g = pg.evaluate("document.querySelector('.page').getAttribute('data-g')")
            text = ("outline %s new 2 70 14\nfmt 0 0 - - -\npara 1 0 0\nrun 0 Edge\npara 3 0 0\nrun 0 Deep\n"
                    "para 2 0 0\nrun 0 Half way\n" % g)
            st, h, a = req("POST", base + "onechange?s=0", text.encode("utf-8"),
                           {"Content-Type": "text/plain; charset=utf-8"}, port=SWITCH_PORT)
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            pg.sent[:] = []
            see = ("[].filter.call(document.querySelectorAll('#s0-1 .el[data-o] > p'), function (x) { return "
                   "/Edge|Deep|Half/.test(x.textContent); }).map(function (x) { return [x.textContent, "
                   "x.getAttribute('data-l'), x.style.marginLeft]; })")
            out = [st == 200, pg.evaluate(see)]
            choose(pg, "Edge")
            pg.keyboard.press("End")
            pg.keyboard.type("!")
            pg.keyboard.press("Control+s")
            stat(pg, "Saved")
            out.append(lines_of(pg, ["para", "run"]))
            choose(pg, "Half way")
            pg.keyboard.press("Tab")
            pg.keyboard.press("Tab")
            out += saved_again(pg, see)
            out.append(pg.errs)
            pg.close()
            return out
        step("deep", deep,
             [True, [["Edge", "1", "0px"], ["Deep", "3", "72px"], ["Half way", "2", "36px"]],
              ["para 1 0 0 was KEY", ("0 0 - - -", "Edge!"), "para 3 0 0 KEY", "para 2 0 0 KEY"], True,
              [["Edge!", "1", "0px"], ["Deep", "3", "72px"], ["Half way", "4", "108px"]], []],
             "a paragraph two levels below the one before it: shown so, sent at its level when another one changes, "
             "and Tab takes a paragraph a level in each time")

        def aligned():
            pg = fresh()
            out = [new_text(pg, [(0, "Alpha stands here")], [(0, "Beta stands there")])]
            look = ("[].map.call(document.querySelectorAll('.el[data-o] > p'), function (x) { return [x.textContent, "
                    "x.getAttribute('data-al'), getComputedStyle(x).textAlign]; }).filter(function (x) { return "
                    "/stands (t?here)/.test(x[0]); })")
            choose(pg, "Alpha")
            align_as(pg, "Center")
            out += saved_again(pg, look)
            out.append(lines_of(pg, ["para", "align", "run"])[-4:])
            choose(pg, "Alpha")
            pg.keyboard.type("Gamma")
            # the ribbon follows the selection, which the browser reports
            # after the key (selectionchange): waited for, as a busy
            # machine answers the question below before that event comes
            # (asked again and again: the page's policy lets no string be
            # evaluated in it, which is how a browser waits for a condition)
            for _ in range(50):
                if pg.evaluate("document.querySelector('.ralign button.on') !== null"):
                    break
                pg.wait_for_timeout(100)
            out.append(pg.evaluate("[].map.call(document.querySelectorAll('.ralign button.on'), function (x) { return "
                                   "x.textContent; })"))
            pg.keyboard.press("Control+s")
            stat(pg, "Saved")
            out.append(lines_of(pg, ["para", "align", "run"])[-4:])
            choose(pg, "Gamma", "Beta")
            align_as(pg, "Align Right")
            choose(pg, "Gamma")
            align_as(pg, "Align Left")
            out += saved_again(pg, look)
            out.append(pg.errs)
            pg.close()
            return out
        step("align", aligned,
             [True, True, [["Alpha stands here", "1", "center"], ["Beta stands there", None, "start"]],
              ["para 1 0 0 was KEY", "align 1", ("0 0 - - -", "Alpha stands here"), "para 1 0 0 KEY"],
              ["Center"], ["para 1 0 0 was KEY", "align 1", ("0 0 - - -", "Gamma stands here"), "para 1 0 0 KEY"],
              True, [["Gamma stands here", None, "start"], ["Beta stands there", "2", "right"]], []],
             "Paragraph Alignment: a paragraph centred and read back so, still centred once its text changes; the "
             "menu marks it; two paragraphs set right and one of them left again")

        def spaced():
            """the room around a paragraph's lines (ParagraphSpaceBefore,
            ParagraphSpaceAfter, ParagraphLineSpacingExact) and an outline's
            width: nothing in the ribbon sets them, so the outline comes as
            a change with "space" lines - what the page would send back"""
            pg = fresh()
            g = pg.evaluate("document.querySelector('.page').getAttribute('data-g')")
            long_ = "wide " * 60

            def post(text):
                st, h, a = req("POST", base + "onechange?s=0", text.encode("utf-8"),
                               {"Content-Type": "text/plain; charset=utf-8"}, port=SWITCH_PORT)
                return st == 200 and json.loads(a).get("ok") is True

            # 0.416667 half-inches (20 px) before and after and for a line;
            # 0.208333 (10 px) after; a line of 10 px, which is less than
            # the letters need; none - and what is no length refused
            made = post("outline %s new 2 90 14\nfmt 0 0 - - -\npara 1 0 0\nspace 1054168405 1054168405 1054168405\n"
                        "run 0 Roomy stands\npara 1 0 0\nspace - 1045779797 -\nrun 0 After stands\n"
                        "para 1 0 0\nspace - - 1045779797\nrun 0 Tight stands\n"
                        "para 1 0 0\nrun 0 Close stands\n" % g)
            bad = [post("outline %s new 2 95 14\nfmt 0 0 - - -\npara 1 0 0\n%s\nrun 0 Askew\n" % (g, line))
                   for line in ("space 1120403457 - -", "space - - -", "space 1 2", "space 1 2 3 4",
                                "space 1 - -\nspace 1 - -")]
            # a narrow outline (4 half-inches: 192 px) whose picture is
            # 768 px wide, and one as narrow with text alone
            png = tiny_png(64, 16)
            up = req("POST", base + "oneup?s=0&n=0", png, {"Content-Type": "application/octet-stream"},
                     port=SWITCH_PORT)[0]
            wide = post("outline %s new 2 100 4\nfmt 0 0 - - -\npara 1 0 0\nrun 0 %sstands\n"
                        "picture 1 16 4 16 4 .png %d\n" % (g, long_, len(png)))
            slim = post("outline %s new 2 120 4\nfmt 0 0 - - -\npara 1 0 0\nrun 0 %sstays\n" % (g, long_))
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            pg.sent[:] = []
            look = ("[].map.call(document.querySelectorAll('.el[data-o] > p'), function (x) { var s = "
                    "getComputedStyle(x); return [x.textContent, x.getAttribute('data-sp'), s.marginTop, s.marginBottom, "
                    "s.lineHeight]; }).filter(function (x) { return / stands$/.test(x[0]) && x[0].length < 40; })")
            out = [made, bad, up, wide, slim, pg.evaluate(look)]
            # the line's height is the least one: 20 px where the letters
            # need less, and what they need - as in the paragraph without -
            # where it is 10 px
            out.append(pg.evaluate("""(function () {
                var h = {};
                [].forEach.call(document.querySelectorAll('.el[data-o] > p'), function (x) {
                  var m = /^(Roomy|Tight|Close) stands$/.exec(x.textContent);
                  if (m) h[m[1]] = Math.round(x.getBoundingClientRect().height);
                });
                return [h.Roomy, h.Tight === h.Close && h.Close > 10]; })()"""))
            # the widths: the outline with the picture is as wide as the
            # picture and its text runs to that width; the other keeps the
            # width the section says, however long its text
            out.append(pg.evaluate("""(function () {
                var r = [];
                [].forEach.call(document.querySelectorAll('.el.w[data-o]'), function (b) {
                  var p = b.querySelector('p:not(.pic)'), i = b.querySelector('p.pic img');
                  if (p && /wide (stands|stays)$/.test(p.textContent)) r.push([b.style.minWidth,
                    Math.round(p.getBoundingClientRect().width), i ? Math.round(i.getBoundingClientRect().width) : 0]);
                });
                return r; })()"""))
            # the paragraph with room changed: sent with its room, bit for
            # bit; Enter in the one with room after it: the new paragraph
            # has the same
            choose(pg, "Roomy")
            pg.keyboard.press("End")
            pg.keyboard.type(" still")
            pg.keyboard.press("Control+s")
            stat(pg, "Saved")
            out.append(lines_of(pg, ["para", "space", "run"]))
            choose(pg, "After stands")
            pg.keyboard.press("End")
            pg.keyboard.press("Enter")
            pg.keyboard.type("Next stands")
            look = look.replace("/ stands$/", "/ stands( still)?$/")
            out += saved_again(pg, look)
            out.append(pg.errs)
            pg.close()
            return out
        step("space", spaced,
             [True, [False] * 5, 200, True, True,
              [["Roomy stands", "1054168405 1054168405 1054168405", "20px", "20px", "20px"],
               ["After stands", "- 1045779797 -", "0px", "10px", "normal"],
               ["Tight stands", "- - 1045779797", "0px", "0px", "10px"],
               ["Close stands", None, "0px", "0px", "normal"]],
              [20, True],
              [["192px", 768, 768], ["192px", 192, 0]],
              ["para 1 0 0 was KEY", "space 1054168405 1054168405 1054168405", ("0 0 - - -", "Roomy stands still"),
               "para 1 0 0 KEY", "para 1 0 0 KEY", "para 1 0 0 KEY"],
              True,
              [["Roomy stands still", "1054168405 1054168405 1054168405", "20px", "20px", "20px"],
               ["After stands", "- 1045779797 -", "0px", "10px", "normal"],
               ["Next stands", "- 1045779797 -", "0px", "10px", "normal"],
               ["Tight stands", "- - 1045779797", "0px", "0px", "10px"],
               ["Close stands", None, "0px", "0px", "normal"]], []],
             "the room around a paragraph's lines: shown, refused where it is no length, the line's height the "
             "least one, kept bit for bit when its text changes, taken by the paragraph Enter makes; an outline as "
             "wide as its picture, its text running to that width, and no wider than the section says for text "
             "alone")

        def dialog(pg):
            """the Link dialog as it is: its fields' values, what it says
            is wrong, its buttons"""
            return pg.evaluate("""(function () {
                var d = document.querySelector('.linkdlg');
                return d ? [[].map.call(d.querySelectorAll('input'), function (x) { return x.value; }),
                            d.querySelector('.linkbad').textContent !== '',
                            [].map.call(d.querySelectorAll('button'), function (x) { return x.textContent; })] : null; })()""")
        see_links = ("[].map.call(document.querySelectorAll('#s0-1 .el[data-o] a[data-f]'), function (x) { return "
                     "[x.textContent, x.getAttribute('data-f'), x.getAttribute('href')]; }).filter(function (x) { return "
                     "/%s/.test(x[1]); })")

        def linked():
            pg, guide = fresh(), "a b%22c|com\\/new"
            out = [new_text(pg, [(0, "Study "), (1, "the bold"), (0, " manual now")], [(0, "And the other one")])]
            pg.click(".rib .rtab:text-is('Insert')")
            choose(pg, "the bold", " manual")
            pg.click(".rib button[aria-label='Link']")
            out.append(dialog(pg))
            pg.keyboard.type("javascript:alert(1)")
            pg.keyboard.press("Enter")
            out.append(dialog(pg)[1])
            pg.locator(".linkdlg input").nth(1).fill("www.example.net/a b\"c")
            pg.keyboard.press("Enter")
            out.append(dialog(pg))
            pg.keyboard.type("!")
            out += saved_again(pg, see_links % guide)
            out.append(lines_of(pg, ["run"])[:5])
            # the caret into the link with the keyboard, then Ctrl+K
            choose(pg, "Study ")
            pg.keyboard.press("ArrowRight")
            pg.keyboard.press("ArrowRight")
            pg.keyboard.press("ArrowRight")
            pg.keyboard.press("Control+k")
            out.append(dialog(pg))
            pg.locator(".linkdlg input").nth(0).fill("the guide")
            pg.locator(".linkdlg input").nth(1).fill("example.com/new")
            pg.click(".linkdlg button:text-is('OK')")
            out += saved_again(pg, see_links % guide)
            choose(pg, "the guide")
            pg.keyboard.press("Control+k")
            pg.click(".linkdlg button:text-is('Remove Link')")
            out += saved_again(pg, "[" + see_links % guide + ", [].some.call(document.querySelectorAll('.el[data-o] p'), "
                               "function (x) { return x.textContent === 'Study the guide! now'; })]")
            out.append(pg.errs)
            pg.close()
            return out
        field_ = 'HYPERLINK "http://www.example.net/a b%22c"'
        step("link", linked,
             [True, [["the bold manual", ""], False, ["OK", "Cancel"]], True, None, True,
              [["the bold manual", field_, 'http://www.example.net/a b%22c']],
              [("0 0 - - -", "Study "), ("192 0 - - -", "\ufddf" + field_), ("129 0 - - -", "the bold"),
               ("128 0 - - -", " manual"), ("0 0 - - -", "! now")],
              [["the bold manual", "http://www.example.net/a b%22c"], False, ["Remove Link", "OK", "Cancel"]], True,
              [["the guide", 'HYPERLINK "http://example.com/new"', "http://example.com/new"]], True, [[], True], []],
             "Link: the text chosen, its bold word staying bold, made one link as OneNote writes it; javascript: "
             "refused; text written after it no link; Ctrl+K in it changes its text and address; Remove Link leaves "
             "the text")

        def link_places():
            pg = fresh()
            out = [new_text(pg, [(0, "First of them")], [(0, "Second of all")])]
            # two paragraphs: a link in each, no text asked for
            choose(pg, "of them", "Second")
            pg.keyboard.press("Control+k")
            out.append(dialog(pg))
            pg.keyboard.type("\\\\srv\\share\\a.docx")
            pg.keyboard.press("Enter")
            # nothing chosen, no text given: the address is the text
            choose(pg, " of all")
            pg.keyboard.press("ArrowRight")
            pg.keyboard.press("Control+k")
            pg.locator(".linkdlg input").nth(1).fill("me@example.net")
            pg.keyboard.press("Enter")
            out += saved_again(pg, see_links % "srv|me@")
            # taken back by Undo
            choose(pg, "First")
            pg.keyboard.press("Control+k")
            pg.keyboard.type("example.net/undo")
            pg.keyboard.press("Enter")
            made = pg.evaluate("document.querySelectorAll('a[data-f*=undo]').length")
            pg.keyboard.press("Control+z")
            out.append([made, pg.evaluate("document.querySelectorAll('a[data-f*=undo]').length")])
            # Escape: nothing done, the text still chosen
            choose(pg, "First")
            pg.keyboard.press("Control+k")
            pg.keyboard.press("Escape")
            out.append([dialog(pg), pg.evaluate("window.getSelection().toString()")])
            pg.goto(url)
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            pg.click(".rib .rtab:text-is('Insert')")
            pg.click(".rib button[aria-label='Link']")
            out += [dialog(pg), pg.evaluate("document.getElementById('onestat').textContent")[:28], pg.errs]
            pg.close()
            return out
        share = 'HYPERLINK "\\\\srv\\share\\a.docx"'
        step("link places", link_places,
             [True, [[""], False, ["OK", "Cancel"]], True,
              [["of them", share, None], ["Second", share, None],
               ["me@example.net", 'HYPERLINK "mailto:me@example.net"', "mailto:me@example.net"]],
              [1, 0], [None, "First"], None, "Click into the text of a par", []],
             "Link over two paragraphs: one in each, to a share, which the browser does not open; at the caret with no "
             "text: the address its text; Undo takes a link back, Escape does nothing; no caret: said what to do")

        # each paragraph with a tag, or of the texts looked for: its text, its
        # tags' shapes and whether they are done, how many drawings it has
        # and that they are drawings
        see_tags = """(function () {
            return [].map.call(document.querySelectorAll('#s0-1 .el[data-o] > p'), function (p) {
              var c = getComputedStyle(p), t = p.getAttribute('data-tg');
              return [p.textContent, t ? t.split(';').map(function (g) { return g.split(' ').slice(1, 3).join(':'); }).join(' ') : '',
                      (c.backgroundImage.match(/url\\("data:image\\/svg/g) || []).length]; }).filter(function (x) {
              return /%s/.test(x[0]); }); })()"""

        def tag_as(pg, name):
            pg.click(".rib button[aria-label='Tag']")
            pg.click(".rib .rtags button[aria-label='%s']" % name)

        def tagged():
            pg = fresh()
            out = [new_text(pg, [(0, "Call the baker")], [(0, "Write it down")])]
            see, where = see_tags % "baker|down", """(function () {
                /* where the two paragraphs' texts begin and their boxes end,
                 * from the outline's corner */
                return [].filter.call(document.querySelectorAll('#s0-1 .el[data-o] > p'), function (p) {
                  return /baker|down/.test(p.textContent); }).map(function (p) {
                  var r = document.createRange(), q = p.getBoundingClientRect(), o = p.parentNode.getBoundingClientRect(), b;
                  r.selectNodeContents(p);
                  b = r.getBoundingClientRect();
                  return [Math.round(b.left - o.left), Math.round(b.top - o.top), Math.round(q.right - o.left)]; }); })()"""
            choose(pg, "baker")
            before = pg.evaluate(where)
            pg.click(".rib button[aria-label='Tag']")
            out.append(pg.evaluate("[document.querySelectorAll('.rtags button').length, "
                                   "document.querySelectorAll('.rtags button.on').length, "
                                   "getComputedStyle(document.querySelector('.rtags .rtagi')).backgroundImage.slice(0, 14)]"))
            pg.click(".rib .rtags button[aria-label='To Do']")
            out.append(pg.evaluate(where) == before)
            out += saved_again(pg, see)
            out.append(lines_of(pg, ["tagdef", "para", "tag", "run"])[:4])
            out.append(pg.evaluate(where) == before)
            # ticked with a click on its box, then its text changed
            box = pg.evaluate("""(function () {
                var p = document.querySelector('#s0-1 p[data-tg]'), r;
                p.scrollIntoView({ block: 'center' });
                r = p.getBoundingClientRect();
                return [r.left + 8, r.top + 9, r.left + 30, r.top + 9]; })()""")
            pg.mouse.click(box[0], box[1])
            pg.wait_for_timeout(100)
            pg.keyboard.press("Control+s")
            stat(pg, "Saved")
            out.append([re.sub(r"tag 0 1 [1-9][0-9]{8,9} 0$", "tag 0 1 THEN 0", x) for x in
                        lines_of(pg, ["tagdef", "tag"])])
            pg.mouse.click(box[2], box[3])
            pg.keyboard.press("End")
            pg.keyboard.type(" today")
            out += saved_again(pg, see)
            # a tag put on and saved, then its paragraph changed without the
            # page being read again: put there when it was, not once more
            choose(pg, "Write it down")
            tag_as(pg, "Important")
            pg.keyboard.press("Control+s")
            stat(pg, "Saved")
            first = pg.evaluate("document.getElementById('onestat').textContent")
            pg.wait_for_timeout(1200)
            choose(pg, "Write it down")
            pg.keyboard.press("End")
            pg.keyboard.type(" too")
            pg.keyboard.press("Control+s")
            pg.wait_for_timeout(300)
            stat(pg, "Saved")
            times = [x.split(" ")[3:] for x in pg.sent[-1].split("\n") if x.startswith("tag ")]
            stamped = pg.evaluate("[].filter.call(document.querySelectorAll('#s0-1 p[data-tg]'), function (p) { return "
                                  "/Write it down/.test(p.textContent); })[0].getAttribute('data-tg').split(' ').slice(3)")
            out.append([first, len(times) == 1 and times[0][0] == times[0][1] and int(times[0][0]) > 1400000000 and
                        times[0] == stamped])
            # a title with a tag, as the view writes one: beside it, once
            out.append(pg.evaluate("""(function () {
                var h = document.querySelector('#s0-1 h3'), c;
                h.setAttribute('data-tg', '0.0 13 1 5 5');
                h.style.cssText = '--tn:1;background-image:var(--t13d,var(--t13,var(--tx)));';
                c = getComputedStyle(h);
                return [c.backgroundRepeat, c.backgroundSize, c.paddingLeft]; })()"""))
            out.append(pg.errs)
            pg.close()
            return out
        step("tags", tagged,
             [True, [30, 0, 'url("data:imag'], True, True, [["Call the baker", "3:0", 1], ["Write it down", "", 0]],
              ["tagdef new 3 0 - To Do", "para 1 0 0 was KEY", "tag 0 0 0 0", ("0 0 - - -", "Call the baker")], True,
              ["tagdef KEY", "tag 0 1 THEN 0"], True, [["Call the baker today", "3:1", 1], ["Write it down", "", 0]],
              ["Saved", True], ["no-repeat", "16px 16px", "18px"], []],
             "a tag from the menu: To Do beside the paragraph, whose text stays where it was, read back from the "
             "section; a click on its box ticks it, named by the page's own definition and put there when it was; its "
             "text changed, it is still ticked; a tag saved and its paragraph changed again says when it was put "
             "there, the server's time; a title's tag stands beside it")

        def tag_keys():
            pg, see = fresh(), see_tags % "flour|sugar"
            out = [new_text(pg, [(0, "Buy flour")], [(0, "Weigh sugar")])]
            choose(pg, "flour")
            pg.keyboard.press("End")
            pg.keyboard.press("Control+1")
            pg.keyboard.press("Enter")
            pg.keyboard.type("and more flour")
            choose(pg, "Weigh sugar")
            tag_as(pg, "Important")
            tag_as(pg, "Remember for later")
            choose(pg, "Weigh sugar")
            pg.keyboard.press("End")
            pg.keyboard.press("Enter")
            pg.keyboard.type("sugar again")
            out.append(pg.evaluate(see))
            choose(pg, "Buy flour", "and more")
            pg.keyboard.press("Control+1")
            out.append([x[1] for x in pg.evaluate(see)])
            choose(pg, "Buy flour")
            pg.keyboard.press("Control+1")
            out += saved_again(pg, see)
            out.append(pg.evaluate("[].filter.call(document.querySelectorAll('#s0-1 p[data-tg]'), function (p) { return "
                                   "/Weigh/.test(p.textContent); }).map(function (p) { return "
                                   "getComputedStyle(p).backgroundColor; })"))
            # taken off with Remove Tag, on all of them
            choose(pg, "Buy flour", "Weigh sugar")
            pg.click(".rib button[aria-label='Tag']")
            pg.click(".rib .rtags button[aria-label='Remove Tag']")
            out += saved_again(pg, see)
            out.append(pg.errs)
            pg.close()
            return out
        step("tag keys", tag_keys,
             [True, [["Buy flour", "3:0", 1], ["and more flour", "3:0", 1], ["Weigh sugar", "13:1 0:1", 1],
                     ["sugar again", "", 0]], ["3:1", "3:1", "13:1 0:1", ""], True,
              [["Buy flour", "", 0], ["and more flour", "3:1", 1], ["Weigh sugar", "13:1 0:1", 1], ["sugar again", "", 0]],
              ["rgb(255, 255, 0)"], True,
              [["Buy flour", "", 0], ["and more flour", "", 0], ["Weigh sugar", "", 0], ["sugar again", "", 0]], []],
             "Ctrl+1: To Do put on, ticked for two paragraphs at once, taken off; Enter goes on with an open box, not "
             "with a star; Remember for later marks its paragraph yellow; Remove Tag takes all off")

        def tag_ticks():
            """two To Do boxes, one of them ticked before: Ctrl+1 on both
            ticks the other one and leaves the first ticked when it was
            (up to 1.0.1640 it was written as ticked anew)"""
            pg = fresh()
            out = [new_text(pg, [(0, "Call Anna")], [(0, "Call Ben")])]
            tg = ("[].filter.call(document.querySelectorAll('#s0-1 p[data-tg]'), function (p) { return "
                  "/%s/.test(p.textContent); })[0].getAttribute('data-tg').split(' ').slice(2)")
            choose(pg, "Call Anna", "Call Ben")
            pg.keyboard.press("Control+1")
            pg.keyboard.press("Control+s")
            stat(pg, "Saved")
            box = pg.evaluate("""(function () {
                var p = [].filter.call(document.querySelectorAll('#s0-1 p[data-tg]'), function (p) {
                  return /Anna/.test(p.textContent); })[0], r;
                p.scrollIntoView({ block: 'center' });
                r = p.getBoundingClientRect();
                return [r.left + 8, r.top + 9]; })()""")
            pg.mouse.click(box[0], box[1])
            pg.wait_for_timeout(100)
            pg.keyboard.press("Control+s")
            stat(pg, "Saved")
            anna = pg.evaluate(tg % "Anna")
            pg.wait_for_timeout(2200)
            choose(pg, "Call Anna", "Call Ben")
            pg.keyboard.press("Control+1")
            pg.keyboard.press("Control+s")
            pg.wait_for_timeout(300)
            stat(pg, "Saved")
            again, ben = pg.evaluate(tg % "Anna"), pg.evaluate(tg % "Ben")
            out.append([anna[0], int(anna[2]) > 0, again == anna, ben[0], int(ben[2]) > int(anna[2])])
            out.append(pg.errs)
            pg.close()
            return out
        step("tag ticks", tag_ticks, [True, ["1", True, True, "1", True], []],
             "Ctrl+1 on two To Do boxes of which one is ticked: the other is ticked now, the first when it was")

        def repaired():
            """a section whose picture is in the form of 1.0.1220 to
            1.0.1540, in the place of the one the checks before changed"""
            f, old = FILES["chsec"], dict(FILES["chsec"])
            f["content"] = one_pack.Packer(one_pack.Sample(), one_pack.random.Random(1), False, False,
                                           ["ext-open"]).write(False)
            f["cobalt"] = one_pack.cobalt_answer(f["content"])
            exts = lambda: sorted((one_pack.object_props(o) or {}).get(0x1C003424, b"").endswith(b"\0\0")
                                  for o in one_pack.section_objects(f["content"]).values() if o.get("jcid") == 0x00080039)
            try:
                # a change of its own first: the session reads the section
                # again after one, and so the one put in its place
                pg = fresh()
                g = pg.evaluate("document.querySelector('.page').getAttribute('data-g')")
                pg.close()
                text = "outline %s new 2 30 14\nfmt 0 0 - - -\npara 1 0 0\nrun 0 Beside a picture\n" % g
                req("POST", base + "onechange?s=0", text.encode(), {"Content-Type": "text/plain; charset=utf-8"},
                    port=SWITCH_PORT)
                pg = fresh()
                bar = pg.evaluate("(function () { var x = document.querySelector('#s0-1 .lost'); return x ? "
                                  "[x.offsetHeight > 0, x.querySelector('button').textContent] : null; })()")
                before = [exts(), pg.evaluate("document.querySelectorAll('.page img[data-r]').length")]
                src_ = pg.evaluate("document.querySelector('#s0-1 img').src.length")
                pg.click("#s0-1 .lost button")
                saved = stat(pg, "Saved")
                pg.wait_for_timeout(200)
                gone = pg.evaluate("document.querySelector('#s0-1 .lost').offsetHeight === 0")
                sent = [x.split(" ")[0] for x in pg.sent]
                pg.goto(url)
                pg.wait_for_selector(".rib .rtab.on", timeout=30000)
                after = [exts()[-1:], pg.evaluate("document.querySelectorAll('.page img[data-r], .page .lost').length"),
                         pg.evaluate("document.querySelector('#s0-1 img').src.length") == src_]
                out = [bar, before, saved, gone, sent, after, pg.errs]
                pg.close()
            finally:
                f.clear()
                f.update(old)
            return out
        step("repair", repaired, [[True, "Repair"], [[False], 1], True, True, ["repair"], [[True], 0, True], []],
             "a picture OneNote for Windows does not show, of an earlier version of this server: a bar over the page "
             "offers to repair it; its file is written anew as OneNote finds it, the picture the same")

        def page_menu():
            """the page list's menu (web/onenote.js, pageMenuOpen): what it
            offers for a page that shares its page series, for one that is
            alone in its own, and on the list's empty part; its keys; and
            Delete, which asks first and takes the page shown out of the
            section"""
            pg = fresh()
            n0 = pg.evaluate("document.querySelectorAll('.plist a').length")
            # a page of its own series: added as the page column's button
            # adds one, shown once the page is read again
            pg.click("#onepage")
            pg.fill(".newsec", "Spare page")
            with pg.expect_event("load", timeout=60000):
                pg.keyboard.press("Enter")
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            menu = ("(function () { var m = document.querySelector('.pmenu'); return m ? [m.getAttribute('role'), "
                    "[].map.call(m.querySelectorAll('button'), function (b) { return b.textContent; }), "
                    "m.querySelectorAll('button:disabled, [aria-disabled]').length, "
                    "document.activeElement ? document.activeElement.textContent : null] : null; })()")
            out = [pg.evaluate("[document.querySelectorAll('.plist a').length, location.hash, "
                               "[].map.call(document.querySelectorAll('.plist a'), function (a) { return "
                               "a.getAttribute('data-x'); })]") == [n0 + 1, "#s0-%d" % (n0 + 1), [None] * n0 + ["1"]]]
            # the first page shares its series: New Page and Move/Copy, no
            # Delete, nothing greyed; Escape closes it and the page's link
            # has the focus
            pg.click(".plist a >> nth=0", button="right")
            out.append(pg.evaluate(menu))
            pg.keyboard.press("Escape")
            out.append(pg.evaluate("[document.querySelector('.pmenu') === null, document.activeElement === "
                                   "document.querySelector('.plist a')]"))
            # the list's empty part: New Page, which opens the title's box
            box = pg.evaluate("(function () { var r = document.querySelector('.plist').getBoundingClientRect(); "
                              "return [r.left + r.width / 2, r.bottom - 12]; })()")
            pg.mouse.click(box[0], box[1], button="right")
            out.append(pg.evaluate(menu))
            pg.click(".pmenu button")
            out.append(pg.evaluate("[document.querySelector('.pmenu') === null, document.querySelector('.newsec') "
                                   "!== null && document.querySelector('.newsec').value]"))
            pg.keyboard.press("Escape")
            # the spare page, by the keyboard: the menu under its link, with
            # Delete too, the arrow keys and End go round; Delete asks,
            # Cancel has the focus, and Escape leaves the page where it is
            last = pg.locator(".plist a").last
            last.focus()
            pg.evaluate("document.activeElement.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, "
                        "cancelable: true, button: 0, clientX: 0, clientY: 0 }))")
            at = pg.evaluate("(function () { var m = document.querySelector('.pmenu').getBoundingClientRect(), a = "
                             "document.querySelectorAll('.plist a'), r = a[a.length - 1].getBoundingClientRect(); "
                             "return Math.abs(m.top - r.bottom) < 2 && m.left > r.left && m.right < window.innerWidth; })()")
            out.append([pg.evaluate(menu), at])
            pg.keyboard.press("ArrowDown")
            down = pg.evaluate("document.activeElement.textContent")
            pg.keyboard.press("End")
            end = pg.evaluate("document.activeElement.textContent")
            pg.keyboard.press("ArrowDown")
            round_ = pg.evaluate("document.activeElement.textContent")
            pg.keyboard.press("ArrowDown")
            pg.keyboard.press("Enter")
            out.append([down, end, round_, pg.evaluate(menu), pg.evaluate(
                "[document.querySelector('.pmttl').textContent, /recycle bin/.test(document.querySelector('.pmask')"
                ".textContent)]")])
            pg.keyboard.press("Escape")
            out.append(pg.evaluate("[document.querySelector('.pmenu') === null, document.querySelectorAll('.plist a')"
                                   ".length]") == [True, n0 + 1] and not pg.sent)
            # Delete: the page shown goes, the one before it is shown, and
            # the list is as long as it was
            pg.click(".plist a >> nth=%d" % n0, button="right")
            pg.click(".pmenu button >> nth=1")
            with pg.expect_event("load", timeout=60000):
                pg.click(".pmrow button >> nth=0")
            pg.wait_for_selector(".rib .rtab.on", timeout=30000)
            out.append([pg.sent[-1].split(" ")[0] if pg.sent else None,
                        pg.evaluate("[document.querySelectorAll('.plist a').length, location.hash, "
                                    "[].some.call(document.querySelectorAll('.plist a'), function (a) { return "
                                    "a.textContent === 'Spare page'; }), document.querySelector('.page:target') !== null]")
                        == [n0, "#s0-%d" % n0, False, True]])
            out.append(pg.errs)
            pg.close()
            return out
        step("page menu", page_menu,
             [True, ["menu", ["New Page", "Move/Copy\u2026"], 0, "New Page"], [True, True],
              ["menu", ["New Page"], 0, "New Page"], [True, "Untitled Page"],
              [["menu", ["New Page", "Delete\u2026", "Move/Copy\u2026"], 0, "New Page"], True],
              ["Delete\u2026", "Move/Copy\u2026", "New Page", ["alertdialog", ["Delete", "Cancel"], 0, "Cancel"],
               ["Spare page", True]],
              True, ["unpage", True], []],
             "the page list's menu: New Page and Move/Copy for a page that shares its series, New Page alone on the "
             "list's empty part, Delete too for a page of its own series, nothing greyed; its keys; Delete asks "
             "with Cancel in focus, and takes the page shown out of the section, the one before it shown then")
        b.close()


def onenote_ink_browser_checks(base):
    """The Draw tab in Chromium (web/onenote.js, "ink: the Draw tab"), on the
    second page, which has the sample's drawing: its groups as OneNote for
    Windows has them but Convert, what needs a choice greyed; a stroke drawn with the
    first favourite pen goes to the section as one stroke with its pen
    (POST onechange, "ink") and takes the container the answer names; a
    highlighter's stroke is drawn multiplied with the page; the stroke
    eraser takes a stroke's container away; the medium eraser cuts a line
    in two (its container away, two pieces on); erasing one stroke of the
    sample's container of several takes the container away and puts its
    other drawn strokes on again, each in a container of its own; Lasso
    Select chooses a stroke, and dragging its box moves it (its container
    away, the stroke on again where it was let go); a rectangle is a stroke
    of five points; Insert Space moves what lies below its line down;
    Rotate turns the rectangle chosen about its middle; Lasso Select
    chooses the page's outline, Arrange sends it to the back (under every
    drawing) and Delete takes it away; Type takes the pads away; read
    again, the page shows what was drawn where it was left, and nothing of
    what was erased or taken away."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - the Draw tab in a browser is skipped")
        return
    HM = 2540 / 96
    with sync_playwright() as p:
        b = p.chromium.launch()
        pg = b.new_page(viewport={"width": 1400, "height": 900})
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.on("console", lambda m: errs.append(m.text) if m.type == "error" else None)
        url = "http://127.0.0.1:%d%s" % (SWITCH_PORT, base + "s0.html#s0-2")
        pg.goto(url)
        pg.wait_for_selector(".rib .rtab.on", timeout=30000)
        pg.click(".rib .rtab:text-is('Draw')")
        tab = pg.evaluate("""(function () {
            var b = document.querySelectorAll('.rtb')[3];
            return [[].map.call(b.querySelectorAll('.rname'), function (x) { return x.textContent; }),
                    [].map.call(b.querySelectorAll('button:disabled'), function (x) { return x.getAttribute('aria-label'); }),
                    b.querySelectorAll('.rpens > .rrows .rpen').length]; })()""")
        check(tab[0] == ["Tools", "Shapes", "Edit"] and tab[1] == ["Delete", "Arrange", "Rotate"] and tab[2] == 14,
              "the Draw tab as OneNote for Windows has it, but Convert (Ink to Text, Ink to Math - Windows' and "
              "Microsoft 365's, not the server's): Tools, Shapes, Edit; fourteen favourite pens; Delete, Arrange and "
              "Rotate greyed while nothing is chosen %s" % tab)
        g = pg.evaluate("document.getElementById('s0-2').getAttribute('data-g')")

        def pad_box():
            return pg.locator("#s0-2 .inkpad").bounding_box()

        def sent(head, action):
            """the change beginning with head that an action sends: its body
            and the answer"""
            try:
                with pg.expect_request(lambda r: "/onechange" in r.url and (r.post_data or "").startswith(head),
                                       timeout=15000) as rq:
                    action()
                r = rq.value.response()
                return rq.value.post_data, r.json()
            except Exception as e:
                errs.append("no %r sent: %s" % (head, e))
                return "", None

        def ink_sent(action):
            """the ink change an action sends: its body and the answer"""
            return sent("ink ", action)

        def stroke(points):
            """a stroke with the mouse through points (pixels on the page)"""
            bx = pad_box()
            pg.mouse.move(bx["x"] + points[0][0], bx["y"] + points[0][1])
            pg.mouse.down()
            for x, y in points[1:]:
                pg.mouse.move(bx["x"] + x, bx["y"] + y, steps=6)
            pg.mouse.up()

        def svgs():
            return pg.evaluate("""[].map.call(document.querySelectorAll('#s0-2 svg.ink'), function (s) {
                return [s.getAttribute('data-o'), s.getAttribute('class'), s.querySelectorAll('polyline').length,
                        s.getAttribute('data-b')]; })""")

        def numbers(line):
            return [int(v) for v in line.split()[2:]]

        before = svgs()
        # a stroke with the first favourite pen: black, 0.35 mm
        pg.click(".rpens > .rrows .rpen >> nth=0")
        pads = pg.evaluate("document.querySelectorAll('.inkpad').length")
        body, a = ink_sent(lambda: stroke([(400, 300), (450, 330), (500, 300)]))
        lines = body.split("\n")
        pts = numbers(lines[2]) if len(lines) > 2 and lines[2].startswith("stroke 0 ") else []
        key = (a or {}).get("keys", [None])[0]
        after = svgs()
        check(pads >= 1 and lines[:2] == ["ink " + g, "pen 000000 35 35 0 0 0"] and len(lines) == 4 and
              len(pts) >= 6 and abs(pts[0] - 400 * HM) < 30 and abs(pts[1] - 300 * HM) < 30 and
              abs(pts[-2] - 500 * HM) < 30 and abs(pts[-1] - 300 * HM) < 30 and key and
              [x[0] for x in after] == [x[0] for x in before] + [key],
              "a stroke drawn with the first favourite pen: sent as one stroke with its pen, its points in HIMETRIC "
              "from the page's corner; it takes the container the answer names (%s %s)" % (lines[:2], a))
        black = key
        # a highlighter: multiplied with the page under it
        pg.click(".rpens > .rrows .rpen >> nth=5")
        body, a = ink_sent(lambda: stroke([(400, 400), (600, 400)]))
        hl = pg.evaluate("""(function () {
            var s = document.querySelectorAll('#s0-2 svg.ink'), l = s[s.length - 1];
            return [l.getAttribute('class'), getComputedStyle(l).mixBlendMode,
                    getComputedStyle(l.querySelector('polyline')).opacity]; })()""")
        check(body.split("\n")[1:2] == ["pen faf320 500 70 1 127 9"] and hl == ["ink hl", "multiply", "1"],
              "a highlighter: sent with its flat tip, half transparency and MaskPen; drawn multiplied with the page, "
              "as OneNote for Windows draws it (%s %s)" % (body.split("\n")[1:2], hl))
        # the stroke eraser across the black stroke: its container away
        pg.click(".rib button[aria-label='Eraser']")
        body, a = ink_sent(lambda: stroke([(450, 280), (450, 350)]))
        check(body == "ink %s\ndrop %s\n" % (g, black) and a == {"ok": True} and
              black not in [x[0] for x in svgs()],
              "the stroke eraser across it: its container taken away, the stroke gone from the page (%r)" % body)
        # the medium eraser cuts a line in two
        pg.click(".rpens > .rrows .rpen >> nth=2")
        body, a = ink_sent(lambda: stroke([(300, 500), (700, 500)]))
        line = (a or {}).get("keys", [None])[0]
        pg.click(".rib button[aria-label='Erasers']")
        pg.click(".rerase button[aria-label='Medium Eraser']")
        body, a = ink_sent(lambda: stroke([(500, 490), (500, 510)]))
        lines = body.split("\n")
        pieces = [numbers(x) for x in lines if x.startswith("stroke ")]
        check(lines[:3] == ["ink " + g, "drop %s" % line, "pen 0063b1 35 35 0 0 0"] and len(pieces) == 2 and
              pieces[0][-2] < 500 * HM - 100 and pieces[1][0] > 500 * HM + 100 and len(a.get("keys", [])) == 2,
              "the medium eraser across a line: its container taken away and the two pieces left put on with its "
              "pen (%s)" % lines[:3])
        # one stroke of the sample's container of several: the container
        # away, its other drawn strokes on again, each by itself
        sample = before[0][0] if before else None
        pg.click(".rib button[aria-label='Erasers']")
        pg.click(".rerase button[aria-label='Stroke Eraser']")
        body, a = ink_sent(lambda: stroke([(144, 80), (144, 120)]))
        lines = body.split("\n")
        check(sample and lines[:2] == ["ink " + g, "drop %s" % sample] and
              sum(1 for x in lines if x.startswith("stroke ")) == 2 and len(a.get("keys", [])) == 2 and
              sample not in [x[0] for x in svgs()],
              "one stroke of the sample's container of several erased: the container taken away, its two other "
              "drawn strokes put on again, each in a container of its own (%s)" % lines[:2])
        # Lasso Select: a stroke chosen, its box dragged
        pg.click(".rpens > .rrows .rpen >> nth=7")
        body, a = ink_sent(lambda: stroke([(800, 300), (850, 320)]))
        moved = (a or {}).get("keys", [None])[0]
        old = [numbers(x) for x in body.split("\n") if x.startswith("stroke ")]
        pg.click(".rib button[aria-label='Lasso Select']")
        stroke([(780, 280), (880, 280), (880, 340), (780, 340), (781, 281)])
        chosen = pg.evaluate("[document.querySelectorAll('#s0-2 svg.ink.chosen').length,"
                             " !document.querySelector(\".rib button[aria-label='Delete']\").disabled]")
        body, a = ink_sent(lambda: stroke([(825, 310), (873, 334)]))
        lines = body.split("\n")
        new = [numbers(x) for x in lines if x.startswith("stroke ")]
        shift = [new[0][i] - old[0][i] for i in range(min(4, len(new[0]) if new else 0))] if new and old else []
        check(chosen == [1, True] and lines[:2] == ["ink " + g, "drop %s" % moved] and len(new) == 1 and
              len(shift) == 4 and all(abs(v - d * HM) < 30 for v, d in zip(shift, (48, 24, 48, 24))),
              "Lasso Select: the stroke around which the line was drawn chosen (Delete can take it away); its box "
              "dragged 48, 24 px: its container away, the stroke on again moved as far in HIMETRIC (%s %s)"
              % (chosen, shift))
        # a rectangle with the pen
        pg.click(".rib button[aria-label='Rectangle'] >> nth=0")
        body, a = ink_sent(lambda: stroke([(300, 600), (400, 680)]))
        rect = [numbers(x) for x in body.split("\n") if x.startswith("stroke ")]
        check(len(rect) == 1 and len(rect[0]) == 10 and rect[0][:2] == rect[0][-2:],
              "a rectangle drawn: one closed stroke of five points (%s)" % rect)
        rect_key = (a or {}).get("keys", [None])[0]
        # Insert Space: a line at 560 px, dragged down 48 px - the
        # rectangle, wholly below it, moves down as far, its x as it was
        pg.click(".rib button[aria-label='Insert Space']")
        body, a = ink_sent(lambda: stroke([(200, 560), (200, 584), (200, 608)]))
        lines = body.split("\n")
        down = [numbers(x) for x in lines if x.startswith("stroke ")]
        down = [d for d in down if rect and len(d) == 10 and all(abs(d[i] - rect[0][i]) <= 2 for i in range(0, 10, 2))]
        check(("drop %s" % rect_key) in lines and len(down) == 1 and
              all(abs(down[0][i] - rect[0][i] - 48 * HM) < 30 for i in range(1, 10, 2)) and
              ("drop %s" % moved) not in lines,
              "Insert Space, a line dragged down 48 px: the rectangle below it moved down as far (its container away, "
              "the stroke on again), the stroke above it where it was (%s)" % lines[:3])
        rect_key = (a or {}).get("keys", [None])[-1] if a and a.get("keys") else None
        # Rotate: the rectangle chosen and turned right - 100 by 80 px now 80
        # by 100, about the same middle
        pg.click(".rib button[aria-label='Lasso Select']")
        stroke([(280, 630), (420, 630), (420, 745), (280, 745), (281, 631)])
        en = pg.evaluate("[!document.querySelector(\".rib button[aria-label='Rotate']\").disabled,"
                         " !document.querySelector(\".rib button[aria-label='Arrange']\").disabled]")
        pg.click(".rib button[aria-label='Rotate']")
        body, a = ink_sent(lambda: pg.click(".rrotate button[aria-label='Rotate Right 90\u00b0']"))
        turned = [numbers(x) for x in body.split("\n") if x.startswith("stroke ")]
        t = turned[0] if len(turned) == 1 else []
        xs, ys = t[0::2], t[1::2]
        check(en == [True, True] and ("drop %s" % rect_key) in body and len(t) == 10 and
              abs((max(xs) - min(xs)) - 80 * HM) < 60 and abs((max(ys) - min(ys)) - 100 * HM) < 60 and
              abs((max(xs) + min(xs)) / 2 - 350 * HM) < 60 and abs((max(ys) + min(ys)) / 2 - 688 * HM) < 60,
              "Rotate, Rotate Right 90\u00b0: the rectangle chosen turned about its middle - 80 by 100 px where it was "
              "100 by 80 (%s %s)" % (en, t))
        # Arrange: the page's outline chosen and sent to the back - under
        # every drawing; then Delete takes it away
        pg.keyboard.press("Escape")
        ob = pg.evaluate("""(function () { var e = document.querySelector('#s0-2 .el[data-o]');
            return e ? [e.getAttribute('data-o'), parseFloat(e.style.marginLeft) || 0, parseFloat(e.style.marginTop) || 0,
                        e.offsetWidth, e.offsetHeight] : null; })()""")
        arr, ans, under, gone = "", None, None, None
        if ob:
            cx, cy = ob[1] + ob[3] / 2, ob[2] + ob[4] / 2
            stroke([(cx - 8, cy - 6), (cx + 8, cy - 6), (cx + 8, cy + 6), (cx - 8, cy + 6), (cx - 7, cy - 5)])
            pg.click(".rib button[aria-label='Arrange']")
            arr, ans = sent("arrange ", lambda: pg.click(".rarrange button[aria-label='Send to Back']"))
            pg.wait_for_timeout(200)
            under = pg.evaluate("""(function (k) {
                var o = document.querySelector('#s0-2 .el[data-o="' + k + '"]'), s = document.querySelectorAll('#s0-2 svg.ink');
                var z = +(o && o.style.zIndex || 0), all = s.length > 0, i;
                for (i = 0; i < s.length; i++) all = all && +(s[i].style.zIndex || 0) > z;
                return [z, all, !!(o && / chosen\\b/.test(o.className))]; })""", ob[0])
            body, a = sent("remove ", lambda: pg.click(".rib button[aria-label='Delete']"))
            pg.wait_for_timeout(200)
            gone = [body, a, pg.evaluate("!document.querySelector('#s0-2 .el[data-o=\"%s\"]')" % ob[0])]
        check(ob and arr == "arrange %s back\nchild %s\n" % (g, ob[0]) and ans == {"ok": True} and under and
              under[0] > 0 and under[1] and under[2],
              "Lasso Select chooses the outline whose middle the line holds; Arrange, Send to Back sends it to the "
              "section, and the outline lies under every drawing (%r %s %s)" % (arr, ans, under))
        check(gone and gone[0] == "remove %s %s\n" % (g, ob[0]) and gone[1] == {"ok": True} and gone[2],
              "Delete takes the outline chosen away: sent as a removal, gone from the page (%s)" % gone)
        # Type: the page takes text again
        pg.click(".rib button[aria-label='Type']")
        pads = pg.evaluate("document.querySelectorAll('.inkpad').length")
        drawn = [x[0] for x in svgs()]
        pg.wait_for_timeout(300)
        pg.goto(url)
        pg.wait_for_selector(".rib .rtab.on", timeout=30000)
        again = [x[0] for x in svgs()]
        outline_again = pg.evaluate("document.querySelectorAll('#s0-2 .el[data-o]').length")
        b.close()
    check(pads == 0 and drawn == again and black not in again and sample not in again and moved not in again and
          not errs and outline_again == 0,
          "Type takes the pads away; read again, the page shows every drawing it showed - the moved stroke where "
          "it was left -, nothing of what was erased, and not the outline taken away (errors %s)" % errs)


def onenote_new_page_browser_checks(base, pages):
    """The page column's button in Chromium: a click opens the box with the
    title of a new page, Enter adds the page, and the page is read again
    with the new page shown - its address names it."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - adding a page in a browser is skipped")
        return
    with sync_playwright() as p:
        b = p.chromium.launch()
        pg = b.new_page(viewport={"width": 1280, "height": 720})
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.on("console", lambda m: errs.append(m.text) if m.type == "error" else None)
        pg.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, base + "s0.html"))
        pg.click("#onepage")
        offered = pg.evaluate("document.querySelector('.newsec') ? document.querySelector('.newsec').value : null")
        pg.fill(".newsec", "From The Browser")
        # the address changes first (history.replaceState), then the page is
        # loaded again: its load event is what is waited for
        try:
            with pg.expect_event("load", timeout=60000):
                pg.keyboard.press("Enter")
        except Exception as e:
            errs.append("no reload: %s" % e)
        url = pg.url
        shown = pg.evaluate("(function () { var t = document.querySelector('.page:target h3');"
                            " return t ? t.textContent : null; })()")
        b.close()
    check(offered == "Untitled Page" and url.endswith("#s0-%d" % (pages + 1)) and shown == "From The Browser" and
          not errs,
          "in Chromium the button offers the title of a new page, Enter adds it, and the page is read again with "
          "the new page shown (%r, %s, %r, errors %s)" % (offered, url, shown, errs))


def onenote_new_section_browser_checks(base):
    """The button in Chromium: a click opens the name box with a free name,
    Enter makes the section, and the page goes to it."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - adding a section in a browser is skipped")
        return
    with sync_playwright() as p:
        b = p.chromium.launch()
        pg = b.new_page(viewport={"width": 1280, "height": 720})
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.on("console", lambda m: errs.append(m.text) if m.type == "error" else None)
        pg.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, base + "s0.html"))
        pg.click("#onenew")
        offered = pg.evaluate("document.querySelector('.newsec') ? document.querySelector('.newsec').value : null")
        pg.keyboard.press("Enter")
        # waited for by Playwright itself: its page's address is brought up
        # to date only while it runs, not during a sleep of this script
        try:
            pg.wait_for_url(re.compile(r"/s[1-9][0-9]*\.html$"), timeout=30000)
        except Exception:
            pass
        pg.wait_for_load_state()
        url = pg.url
        tab = pg.evaluate("document.querySelector('nav.tabs a.on') ? "
                          "document.querySelector('nav.tabs a.on').textContent : null")
        b.close()
    made = [n for n, t in FOLDERS["nbadd"]["children"] if n == "New Section 1.one"]
    check(offered == "New Section 1" and re.search(r"/s[1-9][0-9]*\.html$", url) and tab == "New Section 1" and made and
          not errs,
          "in Chromium the button offers a free name, Enter makes the section and the page goes to it "
          "(%r, %s, %r, errors %s)" % (offered, url, tab, errs))


def onenote_new_section_unread_browser_checks(base, logpath):
    """In Chromium, the two ways a new section's answer ends with the name box
    closed by the page itself (web/onenote.js, close): a host that makes the
    section and answers with bytes the server cannot read (seen on SharePoint
    Server 2019) - the server finds the file in the folder's listing, and the
    page goes to it; and a name the notebook has - the page says so. Closing
    the box while it has the focus makes the browser send it "blur" during
    the removal; done twice, the second removal threw and the page stayed at
    "Creating the section..."."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - an unread answer in a browser is skipped")
        return
    texts = {}
    with open(os.path.join(HERE, "..", "lang", "en-US.lang"), encoding="utf-8") as f:
        for line in f:
            k, sep, v = line.partition(" = ")
            if sep:
                texts[k.strip()] = v.rstrip("\n")

    def make(pg, name):
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.on("console", lambda m: errs.append(m.text) if m.type == "error" else None)
        pg.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, base + "s0.html"))
        pg.click("#onenew")
        if name is not None:
            pg.fill(".newsec", name)
        answer = None
        try:
            with pg.expect_response(lambda r: r.url.endswith("/onenew"), timeout=60000) as ri:
                pg.keyboard.press("Enter")
            answer = ri.value.status
        except Exception as e:
            errs.append("no answer: %s" % e)
        # the body, while the page has not gone on: a page that went to the
        # new section has left it behind, and the address says what it was
        try:
            answer = (answer, ri.value.text())
        except Exception:
            answer = (answer, None)
        # the page's own handling of the answer: a moment by the browser's
        # clock (Playwright runs it while it waits), then the page it is on
        try:
            pg.wait_for_url(re.compile(r"/s[1-9][0-9]*\.html$"), timeout=3000)
        except Exception:
            pass
        pg.wait_for_load_state()
        stat = pg.evaluate("document.querySelector('.stat') ? document.querySelector('.stat').textContent : null")
        box = pg.evaluate("!!document.querySelector('.newsec')")
        tab = pg.evaluate("document.querySelector('nav.tabs a.on') ? "
                          "document.querySelector('nav.tabs a.on').textContent : null")
        return answer, stat, box, pg.url, tab, errs

    with sync_playwright() as p:
        b = p.chromium.launch()
        unread = make(b.new_page(viewport={"width": 1280, "height": 720}), None)
        exists = make(b.new_page(viewport={"width": 1280, "height": 720}), "First")
        b.close()
    log = open(logpath).read()
    check(unread[0][0] == 200 and unread[0][1] in (None, '{"ok":true,"section":1}') and
          re.search(r"/s1\.html$", unread[3]) and
          unread[4] == "New Section 1" and not unread[5] and
          "OneNote: new section: New Section 1.one: the host's answer was not read; the answer's Content-Type: "
          "application/octet-stream; the worker says: " in log and
          "the file has 16 bytes, beginning 0001206e6f7420616e20616e73776572 (\".. not an answer\")" in log and
          "OneNote: section created: New Section 1.one: " in log and
          "the host's answer was not read, the folder's listing names the file" in log,
          "a host that makes the section and answers with bytes the server cannot read: the log names the answer's "
          "Content-Type, size and first bytes, the folder's listing says it was made, and the page goes to it "
          "(%r, %s, %r, errors %s)" % (unread[0], unread[3], unread[4], unread[5]))
    check(exists[0] == (200, '{"ok":false,"why":"exists"}') and exists[1] == texts.get("js.one.newexists") and
          not exists[2] and not exists[5],
          "a name the notebook has: the page closes the name box and says so, without a script error "
          "(%r, %r, box %s, errors %s)" % (exists[0], exists[1], exists[2], exists[5]))


def onenote_view_checks(logpath):
    """The OneNote view: a notebook - a folder to the host - is shown read-only
    as the pages of its sections, each read by a worker when it is first
    shown; the sections come from EnumerateChildren, and each is asked for
    with the token the host gave for it. ONE_SAMPLE (a section file OneNote
    wrote, as for "make check-one") adds the checks of what a real desktop
    section looks like; without it the failure paths and the packaged
    sample are checked. Section groups: onenote_group_checks."""
    sample = os.environ.get("ONE_SAMPLE")
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}

    def folder_src(fid):
        return "http://127.0.0.1:%d/wopi/folders/%s" % (MOCK_PORT, fid)

    def open_one(src, q="edit=0&", port=SWITCH_PORT):
        return req("POST", "/oo/onenote?" + q + "WOPISrc=" + urllib.parse.quote(src, safe=""), form, hdr, port=port)

    def view_of(html):
        m = re.search(rb'<iframe src="(/oo/s/[A-Za-z0-9_-]{43}/view\.html)"', html)
        return m.group(1).decode() if m else None

    FILES["onebad"] = {"name": "Broken.one", "content": b"this is not a OneNote section", "child": True}
    FILES["onetoc"] = {"name": "Open Notebook.onetoc2", "content": b"index", "child": True}
    if sample:
        with open(sample, "rb") as f:
            FILES["onesec"] = {"name": "Unknown Register.one", "content": f.read(), "child": True}
    FOLDERS["nb"] = {"name": "Field Notes", "children":
                     ([("Unknown Register.one", "onesec")] if sample else []) +
                     [("Open Notebook.onetoc2", "onetoc"), ("Broken.one", "onebad"),
                      ("Elsewhere.one", "http://127.0.0.2:%d/wopi/files/onesec?access_token=x" % MOCK_PORT)]}
    # a section as SharePoint keeps it ([MS-ONESTORE] 2.8): the guidFileType
    # of a .one, then guidFile, guidLegacyFileVersion and the packaging's
    # guidFileFormat {638DE92F-A6D4-4bc1-9A36-B3FC2511A5B7} - but nothing of
    # the package after them, so the reader of the packaging must refuse it
    packed = (bytes.fromhex("e4525c7b8cd8a74daeb15378d02996d3") + bytes(range(16)) + bytes(16) +
              bytes.fromhex("2fe98d63d4a6c14b9a36b3fc2511a5b7") + bytes(4) + bytes(1100))
    FILES["onepack"] = {"name": "Kept By SharePoint.one", "content": packed, "child": True}
    FOLDERS["nbbad"] = {"name": "Only Broken", "children": [("Broken.one", "onebad"),
                                                            ("Kept By SharePoint.one", "onepack")]}
    # a notebook as the document library makes it ("New" - "OneNote
    # notebook"): an empty folder, until OneNote adds its first section
    FOLDERS["nbnew"] = {"name": "Ein Test Book", "children": []}
    # and a whole one: one_pack.py's own sample, made here (no one's notebook
    # is in the repository) - two pages, the first one's paragraph replaced
    # by its second revision, a picture; the second page a subpage; a third
    # page's space that no page series names (a deleted page, as SharePoint
    # keeps it); the section's colour; the pages' spaces stored before the
    # section's; the picture in the forms a reader has to put back together
    # (fragments, a FileDataStoreObject around it, no FileDataObject_GUID)
    sys.path.insert(0, HERE)
    import one_pack
    served = one_pack.Packer(one_pack.Sample(), one_pack.random.Random(1), True, False,
                             ["fragment", "wrap", "no-guid"]).write(True)
    FILES["onesrv"] = {"name": "Server Copy.one", "child": True, "content": served}
    FOLDERS["nbsrv"] = {"name": "Kept By SharePoint", "children": [("Server Copy.one", "onesrv")]}

    def doc_of(vp, k):
        """the address of section k's document beside the view's"""
        return vp.rsplit("/", 1)[0] + "/s%d.html" % k

    def tabs_of(body):
        """the tabs of a view's document: (depth, kind, name, document number
        or None, marked, open) in their order - kind "S" a section, "G" a group"""
        out = []
        for m in re.finditer(rb'<details class="g"( open)?><summary class="d(\d)">([^<]*)</summary>|'
                             rb'<a class="d(\d)( on)?" href="s(\d+)\.html"[^>]*>([^<]*)</a>', body):
            if m.group(3) is not None:
                out.append((int(m.group(2)), "G", m.group(3).decode(), None, False, bool(m.group(1))))
            else:
                out.append((int(m.group(4)), "S", m.group(7).decode(), int(m.group(6)), bool(m.group(5)), False))
        return out

    del file_tokens[:]
    getfile_calls.clear()
    st, h, html = open_one(folder_src("nb"))
    vp = view_of(html)
    check(st == 200 and vp and b"Field Notes" in html,
          "OneNote: a notebook (WOPISrc a folder) opens a frame named by CheckFolderInfo, around view.html (%s)" % st)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    csp = h.get("Content-Security-Policy", "")
    check(st == 200 and h.get("Content-Type", "").startswith("text/html") and "default-src 'none'" in csp and
          "sandbox allow-popups allow-popups-to-escape-sandbox;" in csp and "script" not in csp and
          "img-src data:" in csp and "allow-same-origin" not in csp and "allow-forms" not in csp and
          "allow-top-navigation" not in csp,
          "the notebook's page is HTML under a policy that allows no script, no form and loads nothing - a link "
          "only opening a page of its own (%s)" % csp)
    tabs = tabs_of(body)
    names = [t[2] for t in tabs]
    want = ["Broken", "Elsewhere"] + (["Unknown Register"] if sample else [])
    check(names == want and tabs[0][4] and b"onetoc2" not in body and
          b'<article class="page" id="s0-1"><p class="note">This section could not be shown.' in body,
          "a notebook whose index cannot be read has its sections by name; the first is shown, and one that is no "
          "section leads to a page saying it is unreadable; the index (.onetoc2) is no tab %s" % names)
    check("onesec" not in getfile_calls,
          "a section is read only when it is shown: the view of the first does not fetch the others %s"
          % sorted(getfile_calls))
    if sample:
        st, h, body = req("GET", doc_of(vp, want.index("Unknown Register")), port=SWITCH_PORT)
        body = re.sub(rb' data-k="[0-9a-f]{32}\.[0-9]+"', b"", body)
        check(st == 200 and b'<a class="d0 on" href="s2.html" style="border-color:#f2a82f">Unknown Register</a>'
              in body and b'<nav class="plist">\n<a href="#s2-1">Death Valley</a>' in body and
              b'<article class="page" id="s2-1"><div class="cv">\n<div class="ttl" style="margin:19px 0 0 48px">'
              b'<h3>Death Valley</h3>' in body and b"data:image/jpeg;base64," in body,
              "the readable section as OneNote Online shows it: its tab marked, in its own colour (OneNote's "
              "yellow, drawn as OneNote Online draws it), its page list, its page - the title as heading at the "
              "page's margin, the picture inline")
        check(body.count(b'<svg class="ink"') >= 1 and b"<polyline points=" in body,
              "... and its ink drawn (inline SVG)")
        check(b"<script" not in body.lower(), "and no script is in the page")
        check(file_tokens and all(tok == CHILD_TOKEN for fid, tok in file_tokens if fid in ("onebad", "onesec")),
              "each section is fetched with the token EnumerateChildren gave for it %s" % sorted(set(file_tokens)))
    else:
        print("       (ONE_SAMPLE not set: the checks of a readable desktop section are left out)")
    st, h, body = req("GET", doc_of(vp, 1), port=SWITCH_PORT)
    with open(logpath, errors="replace") as f:
        log = f.read()
    check("section skipped: Elsewhere.one: the address is on another host than the notebook" in log,
          "a section whose address is on another host is not asked for: the notebook's token stays with its host")
    # a child whose Url carries a token with a CR LF in it (percent-encoded,
    # as the host writes a Url): decoded it would end the Authorization
    # header and begin one of its own - the section is not asked for, and
    # no request of this server carries the header
    FOLDERS["nbinj"] = {"name": "Injected Book", "children":
                        [("Injected.one", wopisrc("onesec") + "?access_token=x%0D%0AX-Injected%3A%201")]}
    del wopi_seen[:]
    st, h, html = open_one(folder_src("nbinj"))
    vpi = view_of(html)
    sti = req("GET", doc_of(vpi, 0), port=SWITCH_PORT)[0] if vpi else 0
    with open(logpath, errors="replace") as f:
        log = f.read()
    check(st == 200 and sti == 200 and "section skipped: Injected.one: the address carries a token that is not a Bearer "
          "token (RFC 6750): byte 2 of 16 is 0x0d" in log and
          not any("X-Injected" in hs for _, _, hs in wopi_seen) and wopi_seen,
          "a section whose Url carries a token with CR LF in it is not asked for, and no request carries the header "
          "the token would have begun %s" % [m for m, _, _ in wopi_seen])
    check(any("OneNote: index not read: Open Notebook.onetoc2: worker exit code 17" in l for l in log.splitlines()),
          "an index that cannot be read is logged, and costs the notebook its order only")
    for k, what in ((len(want), "a section beyond the last"), (9999, "a number no section has")):
        st, h, body = req("GET", doc_of(vp, k), port=SWITCH_PORT)
        check(st == 404, "s<n>.html of %s is not found (%s)" % (what, st))
    st, h, html = open_one(folder_src("nbbad"))
    vp = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    st2, h2, body2 = req("GET", doc_of(vp, 1), port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st == 200 and b"This section could not be shown." in body and
          st2 == 200 and b"This section could not be shown." in body2,
          "a notebook none of whose sections can be read shows each tab's page saying so")
    st, h, html = open_one(folder_src("nbnew"))
    vp = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    ref = re.search(rb"([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})", body)
    ref = ref.group(1).decode() if ref else None
    with open(logpath, errors="replace") as f:
        log = f.read()
    check(b"This notebook has no sections that can be shown." in body and ref and
          any("OneNote: notebook without sections: Ein Test Book: the host lists no section in it (an index: no, "
              "folders: 0). A notebook the document library has just made is empty until a section is added to "
              "it; this view does not add sections (it is not an editing view)" in l and ref in l
              for l in log.splitlines()),
          "a notebook just made, an empty folder, in a view that does not edit: the page says it has no sections, "
          "and the log line of its reference says what the host listed and why (%s, %s)" % (st, ref))
    with open(logpath, errors="replace") as f:
        log = f.read()
    check(any("section not shown: Kept By SharePoint.one: worker exit code 17: the OneNote section could not be "
              "read (by the server's own reader, not LibreOffice); the worker says: OneNote: the section could not "
              "be opened: packaging: Packaging Start is missing" in l for l in log.splitlines()),
          "a damaged section in SharePoint's packaging: the log says where it is damaged, and LibreOffice is not blamed")
    st, h, html = open_one(folder_src("nbsrv"))
    vp = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    # every run whose text the writer can save carries its identity (onehtml.c,
    # key_attr), in the view as in the editing view; the checks of the markup
    # below look at the page without it
    keys = re.findall(rb'<(h3|p) data-k="([0-9a-f]{32}\.[0-9]+)"[^>]*>([^<]*)<', body)
    check(len(keys) == 4 and [k[2] for k in keys] ==
          [b"Read from SharePoint", b"Text of the second revision, which replaces the first.", b"Second page",
           "Plain text on the second page: K\u00e4se for \u20ac 5.".encode()] and
          b"contenteditable" not in body,
          "each title and paragraph is marked with its run's identity (data-k) - the one-byte text of a page made "
          "in a browser too -, and nothing is editable in the view %s" % [k[:2] for k in keys])
    body = re.sub(rb' data-k="[0-9a-f]{32}\.[0-9]+"', b"", body)
    # who changed each paragraph last, beside it as OneNote shows it
    # (onehtml.c, para_open): these pages name nobody, so "Unknown", in the
    # page's language, the initials once at the top of each outline
    authors = re.findall(rb'<p [^>]*?((?: data-a[cniu]="[^"]*")+)>', body)
    check(authors == [b' data-ac="u" data-an="Unknown" data-ai="Unknown" data-au="Unknown"',
                      b' data-ac="u" data-an="Unknown" data-ai="Unknown"',
                      b' data-ac="u" data-an="Unknown" data-ai="Unknown" data-au="Unknown"'],
          "each outline's paragraphs are marked as OneNote marks those that name nobody: Unknown, at the top of the "
          "outline - the first outline's picture too, in the group of the text above it %s" % authors)
    body = re.sub(rb' data-a[cniut]="[^"]*"', b"", body)
    # a paragraph's look - its level, style and list, the style's font -
    # and what the editing page may change (onehtml.c, para_open,
    # page_html) are checked with the editing view; here they are left out
    looks = re.findall(rb'<p data-l="1" data-s="0" style="margin-left:0px;[^"]*">', body)
    body = re.sub(rb'<p data-l="[0-9]+" data-s="[0-9]+"(?: data-li="[bn]" data-n="[^"]*")? style="[^"]*">', b"<p>",
                  body)
    body = re.sub(rb' data-[opg]="[0-9a-f]{32}\.[0-9]+"', b"", body)
    check(len(looks) == 2, "the view's paragraphs say their level (1), style (Normal) and look %s" % looks)
    check(st == 200 and b'<nav class="tabs">\n<a class="d0 on" href="s0.html" style="border-color:#4ab9d2">'
          b'Server Copy</a>' in body and
          b'<nav class="plist">\n<a href="#s0-1">Read from SharePoint</a>\n<a class="l2" href="#s0-2">Second page</a>\n'
          b'</nav>' in body and
          b'<article class="page" id="s0-1"><div class="cv">\n<div class="ttl" style="margin:48px 0 0 96px">'
          b'<h3>Read from SharePoint</h3>' in body and
          b'<article class="page" id="s0-2"><div class="cv">\n<div class="ttl" style="margin:19px 0 0 48px">'
          b'<h3>Second page</h3>' in body and b"Deleted page" not in body,
          "a section in SharePoint's packaging is shown: the pages its page series names, in its order - a page "
          "whose space no series names (deleted) is not -, the second a subpage; each title block at its page's "
          "margin - the page's own (2, 1 half-inches) or OneNote's (1, 0.4) (%s)" % st)
    check(b".tabs,.bt{background:#e9f6f8}" in body and b".tabs a.on{background:#c5e3ea;border-color:#4ab9d2}" in body and
          b".plist,.bp{background:#c5e3ea}" in body,
          "... in the colour its metadata gives (OneNote's green-grey), drawn as OneNote Online draws it: the bar, "
          "the chosen tab and the page list in its tint, the column in a paler one")
    check('<div class="el" style="margin:192px 0 0 144px">\n<p>Plain text on the second page: Käse for € 5.</p>'
          .encode() in body and b'<div class="el" style="margin:96px 0 0 0px">\n<p>Text of the second' in body,
          "... each outline at its offset from the page's corner, in half-inches (48 px each)")
    check(re.search(rb'<svg class="ink" data-b="2290 2490 1000 1000" '
                    rb'viewBox="0 0 5580 5380" preserveAspectRatio="none" '
                    rb'style="margin:94px 0 0 87px;width:211px;height:203px">\n'
                    rb'<polyline points="250,50 2790,50" stroke="#0000ff" stroke-width="100" data-i="100 100 0 0 0"/>\n'
                    rb'<polyline points="5330,2590 5330,2590" stroke="#0000ff" stroke-width="100" '
                    rb'data-i="100 100 0 0 0"/>\n'
                    rb'<polyline points="250,5130 5330,5130" stroke="#faf320" stroke-width="500" opacity="0.50" '
                    rb'class="sq" data-i="500 70 1 127 0"/>\n'
                    rb'</svg>\n</div>\n<p class="note">This page has ink, which is not shown here.</p>\n</article>', body),
          "... the ink drawn where its points are, in HIMETRIC: a blue line, a dot with the same pen, a "
          "half-transparent highlighter with square ends - and the stroke whose path is cut short left out, "
          "which the page says; the drawing marked with where its points are (its container's identity, taken "
          "out above with the others) and each stroke with its pen (onehtml.c, ink_svg: harmless where nothing "
          "edits)")
    check(b'<div class="one">\n<nav class="tabs">' in body and b'class="bt"' not in body and
          b'class="add"' not in body and b'class="srch"' not in body and b'aria-disabled' not in body,
          "no band over the lists: the read-only view adds no section and no page, and cannot search without script "
          "- what it cannot do is left out, not grey")
    check(b"Text of the second revision, which replaces the first." in body and
          b"Text of the first revision." not in body and
          "Plain text on the second page: Käse for € 5.".encode() in body and b"Old version" not in body,
          "... each page as its current revision has it (a later revision's object replaces the earlier), "
          "one-byte text read as Windows-1252, no version from the history")
    check(b"data:image/png;base64," in body, "... with its picture, from the package's Object Data BLOB")
    onenote_browser_checks(vp)
    with open(logpath, errors="replace") as f:
        log = f.read()
    line = [l for l in log.splitlines() if "OneNote: section shown: Server Copy.one; the worker says: OneNote: read: "
            "server packaging" in l]
    check(len(line) == 1 and "file data objects 1 (with bytes 1, of these from fragments 1)" in line[0] and
          "pictures 1: shown 1, of a kind not shown 0, without bytes 0; ink strokes 4, not drawn 1" in line[0],
          "... and the log says what the reader met, once - the section is read once, however often it is shown: "
          "the picture put together from fragments, and shown; the strokes of ink, and the one not drawn %s"
          % line[:1])
    onenote_group_checks(logpath, folder_src, open_one, view_of, doc_of, tabs_of, served)
    onenote_ahead_checks(logpath, folder_src, open_one, view_of, doc_of, tabs_of)
    st, h, html = open_one(wopisrc("onebad"), q="")
    check(st == 200 and b"Read-only: this server shows notebooks but does not edit them yet" in html,
          "a section opened with the edit action is shown read-only, and the bar says so")
    st, h, html = req("POST", "/oo/onenote?WOPISrc=" + urllib.parse.quote(wopisrc("onebad"), safe=""), form,
                      dict(hdr, **{"Accept-Language": "de-CH, de;q=0.9, en;q=0.5"}), port=SWITCH_PORT)
    check(st == 200 and "Schreibgeschützt: dieser Server zeigt Notizbücher an, bearbeitet sie aber noch nicht"
          .encode() in html, "... in the browser's language, the reason as well as the word before it")
    st, h, html = open_one(wopisrc("hello"))
    check(st == 415, "a file that is no section is not taken by the OneNote action (%s)" % st)
    st, h, html = req("POST", "/oo/view?WOPISrc=" + urllib.parse.quote(folder_src("nb"), safe=""), form, hdr)
    check(st == 400, "a folder is asked for only by the OneNote action, not by view (%s)" % st)
    st, h, html = open_one(folder_src("nb"), port=None)
    check(st == 404, "without EnableOneNote the OneNote action is not answered (%s)" % st)

def onenote_ahead_checks(logpath, folder_src, open_one, view_of, doc_of, tabs_of):
    """Sections read ahead for the colours of their tabs. A section's colour
    is in the section, so the tab of one not read yet is grey; a page whose
    notebook has such sections asks for their colours - the stylesheet
    s<n>.css, linked at the end of the page - and the server reads those
    sections ahead to answer (app.c, onenote_tints): the tabs the page shows
    first, a section only if it fits into what may be read ahead in a
    session (64 MB, by the sizes CheckFileInfo states), no section begun
    after ten seconds, and a request of the user let in between two
    sections. Sections of one_pack's sample in OneNote's colours; the bars
    are the ones OneNote Online draws for them (app.c, k_palette)."""
    sys.path.insert(0, HERE)
    import one_pack
    unref = lambda l: re.sub(r" \[ref [^\]]*\]$", "", l)
    YELLOW, GREEN, PURPLE, GREY = 0x0069D8FF, 0x00AEBA91, 0x00DE9EB4, 0x00B79CAB
    BAR = {YELLOW: b"f2a82f", GREEN: b"4ab9d2", PURPLE: b"6f459b", GREY: b"6f64ad"}
    made = {}

    def sec(colour):
        if colour not in made:
            made[colour] = one_pack.Packer(one_pack.Sample(colour), one_pack.random.Random(1), True, False,
                                           []).write(True)
        return made[colour]

    def css_of(vp, k):
        """the address of the colours the page of section k asks for"""
        return vp.rsplit("/", 1)[0] + "/s%d.css" % k

    def bars(body):
        """the tabs of a page with the colours of their bars: (name, colour or None)"""
        return [(m.group(2).decode(), m.group(1))
                for m in re.finditer(rb'<a class="d\d(?: on)?" href="s\d+\.html"(?: style="border-color:#([0-9a-f]{6})")?>'
                                     rb'([^<]*)</a>', body)]

    def rules(css):
        """a stylesheet of colours as (section, colour); None if it holds anything else"""
        got = re.findall(rb'^\.tabs a\[href="s(\d+)\.html"\]\{border-color:#([0-9a-f]{6})\}$', css, re.M)
        whole = b"".join(b'.tabs a[href="s%s.html"]{border-color:#%s}\n' % g for g in got)
        return [(int(k), c) for k, c in got] if whole == css else None

    def lines():
        with open(logpath, errors="replace") as f:
            return [unref(l) for l in f.read().splitlines()]

    def asked(since, prefix):
        """the files of the notebook the host was asked for since, in the order of the requests, each once"""
        out = []
        for m, fid, h in wopi_seen[since:]:
            if fid.startswith(prefix) and (not out or out[-1] != fid):
                out.append(fid)
        return out

    def page_asks(h, body, k):
        csp = h.get("Content-Security-Policy", "")
        return (body.endswith(b'</section>\n</div><link rel="stylesheet" href="s%d.css">\n</body></html>\n' % k) and
                "style-src 'unsafe-inline' 'self'; sandbox" in csp and "script" not in csp)

    def page_asks_not(h, body):
        csp = h.get("Content-Security-Policy", "")
        return (len(re.findall(b"<link", body)) == 1 and b'/onetags.css">' in body and
                body.endswith(b"</section>\n</div></body></html>\n") and
                "style-src 'unsafe-inline' 'self'; sandbox" in csp)

    # 1. a notebook of four sections, each in a colour of its own, no index
    for fid, name, colour in (("ahA", "A Yellow.one", YELLOW), ("ahB", "B Green.one", GREEN),
                              ("ahC", "C Purple.one", PURPLE), ("ahD", "D Grey.one", GREY)):
        FILES[fid] = {"name": name, "child": True, "content": sec(colour)}
    FOLDERS["nbah"] = {"name": "Coloured", "children": [(FILES[f]["name"], f) for f in ("ahA", "ahB", "ahC", "ahD")]}
    getfile_calls.clear()
    st, h, html = open_one(folder_src("nbah"))
    vp = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st == 200 and bars(body) == [("A Yellow", BAR[YELLOW]), ("B Green", None), ("C Purple", None),
                                       ("D Grey", None)] and sorted(getfile_calls) == ["ahA"],
          "sections read ahead: when a notebook's page is made, only the section it shows has been read, and "
          "only its tab has its colour %s %s" % (bars(body), sorted(getfile_calls)))
    check(page_asks(h, body, 0),
          "... so the page asks for the colours of the others: a stylesheet of its own, s0.css, linked at the "
          "end of its body, and its policy lets it load this server's stylesheets - and still no script, in a "
          "sandbox (%s)" % h.get("Content-Security-Policy"))
    since = len(wopi_seen)
    st, h, css = req("GET", css_of(vp, 0), port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st == 200 and h.get("Content-Type", "").startswith("text/css") and h.get("Cache-Control") == "no-store" and
          rules(css) == [(0, BAR[YELLOW]), (1, BAR[GREEN]), (2, BAR[PURPLE]), (3, BAR[GREY])],
          "the stylesheet is the answer: a rule for each tab, its bar in the section's colour as OneNote Online "
          "draws it (%s) %s" % (st, css))
    check(asked(since, "ah") == ["ahB", "ahC", "ahD"] and
          [getfile_calls.get(f) for f in ("ahA", "ahB", "ahC", "ahD")] == [1, 1, 1, 1],
          "... for which the server read the three sections ahead, in the order of their tabs, each asked for "
          "its size and fetched once %s %s" % (asked(since, "ah"), getfile_calls))
    check(any(l.endswith("OneNote: sections read ahead for the colours of their tabs: Coloured: 3 read, 0 left "
                         "for when their tabs are chosen, 0 not begun") for l in lines()),
          "... and the log says so: three read, none left, none not begun")
    since = len(wopi_seen)
    st, h, body = req("GET", doc_of(vp, 2), port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st == 200 and bars(body) == [("A Yellow", BAR[YELLOW]), ("B Green", BAR[GREEN]), ("C Purple", BAR[PURPLE]),
                                       ("D Grey", BAR[GREY])] and b"Read from SharePoint" in body and
          asked(since, "ah") == [],
          "a section read ahead is kept: its tab chosen, its page is shown without the host being asked again, "
          "and every tab of the page has its colour %s %s" % (bars(body), asked(since, "ah")))
    check(page_asks_not(h, body),
          "... and a page with nothing left to read ahead asks for nothing: no link, and the policy that loads "
          "nothing (%s)" % h.get("Content-Security-Policy"))
    n_log = len([l for l in lines() if "OneNote: sections read ahead for the colours" in l])
    since = len(wopi_seen)
    st, h, css = req("GET", css_of(vp, 0), port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st == 200 and rules(css) == [(0, BAR[YELLOW]), (1, BAR[GREEN]), (2, BAR[PURPLE]), (3, BAR[GREY])] and
          asked(since, "ah") == [] and
          len([l for l in lines() if "OneNote: sections read ahead for the colours" in l]) == n_log,
          "the stylesheet asked for again is the same rules, with nothing read and nothing logged %s"
          % asked(since, "ah"))
    st, h, body = req("GET", css_of(vp, 0).replace("/s0.css", "/s00000.css"), port=SWITCH_PORT) if vp else (0, {}, b"")
    st2, h, body = req("GET", "/oo/s/%s/s0.css" % ("A" * 43), port=SWITCH_PORT)
    st3, h, body = req("POST", css_of(vp, 0), b"", port=SWITCH_PORT) if vp else (0, {}, b"")
    check((st, st2, st3) == (404, 404, 404),
          "a number of more than four digits, a session that is none and a POST are not answered %s"
          % [st, st2, st3])

    # 2. the bounds: what is read ahead in a session is 64 MB by the sizes the
    # host states; what does not fit, is more than the server reads at all
    # (16 MB here), has no size, cannot be asked for or cannot be read is
    # left for when its tab is chosen. And a section whose colour the index
    # gives is not read ahead at all.
    MBYTES = 1024 * 1024
    big = {"extra": {"Size": 15 * MBYTES}}
    for fid, name, colour, more in (
            ("abA", "A Shown.one", YELLOW, {}),
            ("abB", "B Fits.one", GREEN, big), ("abC", "C Fits.one", GREEN, big),
            ("abD", "D Indexed.one", YELLOW, {}),
            ("abE", "E Fits.one", GREY, big), ("abF", "F Fits.one", GREY, big),
            ("abG", "G No Room.one", GREEN, big),
            ("abI", "I Refused.one", GREY, {"fail": (500, {})}),
            ("abJ", "J Over.one", GREY, {"extra": {"Size": 20 * MBYTES}}),
            ("abL", "L Unsized.one", GREY, {"raw": json.dumps({"BaseFileName": "L Unsized.one", "Version": "1",
                                                               "OwnerId": "o", "UserId": "u"})}),
            ("abM", "M Small.one", PURPLE, {})):
        FILES[fid] = dict({"name": name, "child": True, "content": sec(colour)}, **more)
    FILES["abK"] = {"name": "K Broken.one", "child": True, "content": b"this is not a OneNote section"}
    names = ["A Shown", "B Fits", "C Fits", "D Indexed", "E Fits", "F Fits", "G No Room", "H Elsewhere",
             "I Refused", "J Over", "K Broken", "L Unsized", "M Small"]
    FILES["abtoc"] = {"name": "Open Notebook.onetoc2", "child": True, "content": one_pack.toc_file(
        [(n + ".one", 1 + k, PURPLE if n == "D Indexed" else None, True) for k, n in enumerate(names)])}
    FOLDERS["nbab"] = {"name": "Bounds", "children":
                       [("Open Notebook.onetoc2", "abtoc")] +
                       [(n + ".one", "ab" + n[0]) for n in names if n != "H Elsewhere"] +
                       [("H Elsewhere.one", "http://127.0.0.2:%d/wopi/files/abM?access_token=x" % MOCK_PORT)]}
    getfile_calls.clear()
    st, h, html = open_one(folder_src("nbab"))
    vp = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st == 200 and bars(body) == [(n, BAR[YELLOW] if n == "A Shown" else BAR[PURPLE] if n == "D Indexed" else None)
                                       for n in names] and page_asks(h, body, 0),
          "a notebook with an index: the tab of a section the index gives a colour has it before the section is "
          "read %s" % bars(body))
    since = len(wopi_seen)
    st, h, css = req("GET", css_of(vp, 0), port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st == 200 and rules(css) == [(0, BAR[YELLOW]), (1, BAR[GREEN]), (2, BAR[GREEN]), (3, BAR[PURPLE]),
                                       (4, BAR[GREY]), (5, BAR[GREY]), (12, BAR[PURPLE])],
          "reading ahead has its bounds: the answer gives the colours of the sections that were read ahead, and "
          "of those known before (%s) %s" % (st, css))
    check(asked(since, "ab") == ["abB", "abC", "abE", "abF", "abG", "abI", "abJ", "abK", "abL", "abM"] and
          sorted(k for k in getfile_calls if k.startswith("ab")) == ["abA", "abB", "abC", "abE", "abF", "abK",
                                                                    "abM", "abtoc"],
          "... a section whose colour the index gives is not asked for; one that does not fit, one the server "
          "does not read at all, one without a size and one the host refuses are asked for their size and not "
          "fetched; one on another host is not asked for at all %s %s" % (asked(since, "ab"), sorted(getfile_calls)))
    log = lines()
    late = "OneNote: section not read ahead, read when its tab is chosen: "
    want = [late + "G No Room.one: 15728640 bytes, and 4194304 are left of what is read ahead in a session",
            late + "H Elsewhere.one: the address is on another host than the notebook",
            late + "I Refused.one: the host did not say how large it is (CheckFileInfo)",
            late + "J Over.one: 20971520 bytes, more than this server reads (MaxFileSizeMB)",
            late + "K Broken.one: worker exit code 17: the OneNote section could not be read",
            late + "L Unsized.one: the host did not say how large it is (CheckFileInfo)",
            "OneNote: sections read ahead for the colours of their tabs: Bounds: 5 read, 6 left for when their "
            "tabs are chosen, 0 not begun"]
    missing = [w for w in want if not any(w in l for l in log)]
    check(not missing and not any(l.startswith("[WARN]") and "K Broken.one" in l for l in log),
          "... and the log names each section that was left, and why: 15 MB do not fit into the 4 MB that four "
          "times 15 MB left of 64; another host; refused; more than the server reads; could not be read - no "
          "warning, as nobody asked to see it -; no size - five read, six left %s" % missing)
    st, h, body = req("GET", doc_of(vp, 1), port=SWITCH_PORT) if vp else (0, {}, b"")
    coloured = {"A Shown": BAR[YELLOW], "B Fits": BAR[GREEN], "C Fits": BAR[GREEN], "D Indexed": BAR[PURPLE],
                "E Fits": BAR[GREY], "F Fits": BAR[GREY], "M Small": BAR[PURPLE]}
    check(st == 200 and page_asks_not(h, body) and bars(body) == [(n, coloured.get(n)) for n in names],
          "a section that was left is not tried ahead again: the next page does not ask, and its tab stays grey "
          "%s" % bars(body))
    st, h, body = req("GET", doc_of(vp, 6), port=SWITCH_PORT) if vp else (0, {}, b"")
    st2, h2, body2 = req("GET", doc_of(vp, 10), port=SWITCH_PORT) if vp else (0, {}, b"")
    st3, h3, body3 = req("GET", doc_of(vp, 3), port=SWITCH_PORT) if vp else (0, {}, b"")
    got = dict(bars(body3))
    check(st == 200 and b"Read from SharePoint" in body and (st2, st3) == (200, 200) and
          b"This section could not be shown." in body2 and
          any(l.startswith("[WARN] OneNote: section not shown: K Broken.one: ") for l in lines()) and
          [getfile_calls.get(f) for f in ("abG", "abK", "abD")] == [1, 2, 1] and
          (got.get("G No Room"), got.get("K Broken"), got.get("D Indexed")) == (BAR[GREEN], None, BAR[YELLOW]),
          "... until its tab is chosen: then it is read as any section is - the one there was no room for "
          "shown in its colour, the one that cannot be read tried once more, said to be unreadable and now a "
          "warning in the log - and a section read shows the colour of its file, not the index's %s %s"
          % (got, getfile_calls))

    # 3. the tabs the asking page shows come first: the notebook's own and
    # those of the groups that hold its section, before those in closed groups
    for fid, name in (("aoA", "A.one"), ("aoB", "B.one"), ("aoC", "G1a.one"), ("aoD", "G1b.one"),
                      ("aoE", "G2a.one"), ("aoF", "G2b.one")):
        FILES[fid] = {"name": name, "child": True, "content": sec(GREEN)}
    folder_url = lambda fid: folder_src(fid) + "?access_token=" + urllib.parse.quote(CHILD_TOKEN, safe="")
    FOLDERS["aog1"] = {"name": "G1", "children": [("G1a.one", "aoC"), ("G1b.one", "aoD")]}
    FOLDERS["aog2"] = {"name": "G2", "children": [("G2a.one", "aoE"), ("G2b.one", "aoF")]}
    FOLDERS["nbao"] = {"name": "Grouped", "children": [("A.one", "aoA"), ("B.one", "aoB"),
                                                       ("G1", folder_url("aog1")), ("G2", folder_url("aog2"))]}
    st, h, html = open_one(folder_src("nbao"))
    vp = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    num = dict((name, n) for d, kind, name, n, on, op in tabs_of(body) if kind == "S")
    st, h, body = req("GET", doc_of(vp, num.get("G2b", 0)), port=SWITCH_PORT) if vp else (0, {}, b"")
    since = len(wopi_seen)
    st2, h2, css = req("GET", css_of(vp, num.get("G2b", 0)), port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st == 200 and page_asks(h, body, num.get("G2b", 0)) and st2 == 200 and len(rules(css) or []) == 6 and
          asked(since, "ao") == ["aoB", "aoE", "aoC", "aoD"],
          "the tabs the asking page shows are read first: for the page of a section in a group, the "
          "notebook's own sections and that group's, and only then those of a group it shows closed %s"
          % asked(since, "ao"))

    # 4. time: no section is begun after ten seconds - the rest is read when
    # the next page asks
    slow = 2.6
    for k in range(6):
        FILES["at%d" % k] = {"name": "S%d.one" % k, "child": True, "content": sec((YELLOW, GREEN, PURPLE, GREY)[k % 4])}
        if k:
            SLOW["at%d" % k] = slow
    FOLDERS["nbat"] = {"name": "Slow", "children": [("S%d.one" % k, "at%d" % k) for k in range(6)]}
    getfile_calls.clear()
    st, h, html = open_one(folder_src("nbat"))
    vp = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    t = time.time()
    st, h, css = req("GET", css_of(vp, 0), port=SWITCH_PORT) if vp else (0, {}, b"")
    took = time.time() - t
    got = rules(css) or []
    summary = [l for l in lines() if "OneNote: sections read ahead for the colours of their tabs: Slow: " in l]
    m = re.search(r": (\d+) read, 0 left for when their tabs are chosen, (\d+) not begun: the time of a request "
                  r"is over, the next page asks again$", summary[-1]) if summary else None
    n_read, n_left = (int(m.group(1)), int(m.group(2))) if m else (-1, -1)
    check(st == 200 and m and n_read in (3, 4) and n_read + n_left == 5 and len(got) == 1 + n_read and
          10.0 <= took < 10.0 + slow + 2.5,
          "no section is begun after ten seconds: the request ends with the section then under way, gives the "
          "colours of the sections read, and the log says how many were not begun and why (%d read, %d not "
          "begun, %d rules, %.1f s)" % (n_read, n_left, len(got), took))
    st, h, body = req("GET", doc_of(vp, 1), port=SWITCH_PORT) if vp else (0, {}, b"")
    st2, h2, css = req("GET", css_of(vp, 1), port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st == 200 and page_asks(h, body, 1) and st2 == 200 and len(rules(css) or []) == 6 and
          all(getfile_calls.get("at%d" % k) == 1 for k in range(6)),
          "... and the next page asks again: what was not begun is read then, each section once in all (%s)"
          % [getfile_calls.get("at%d" % k) for k in range(6)])
    for k in range(6):
        SLOW.pop("at%d" % k, None)

    # 5. the user's turn: a tab chosen while sections are read ahead is read
    # after the section under way, and the reading ahead ends there - the
    # page that asked is gone, the new one asks again
    slow = 2.0
    for k in range(6):
        FILES["au%d" % k] = {"name": "T%d.one" % k, "child": True, "content": sec((YELLOW, GREEN, PURPLE, GREY)[k % 4])}
        if k:
            SLOW["au%d" % k] = slow
    FOLDERS["nbau"] = {"name": "Turns", "children": [("T%d.one" % k, "au%d" % k) for k in range(6)]}
    getfile_calls.clear()
    st, h, html = open_one(folder_src("nbau"))
    vp = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    out = {}

    def ask():
        t = time.time()
        out["css"] = req("GET", css_of(vp, 0), port=SWITCH_PORT)
        out["took"] = time.time() - t
    th = threading.Thread(target=ask)
    th.start()
    time.sleep(0.5)
    t = time.time()
    st, h, body = req("GET", doc_of(vp, 5), port=SWITCH_PORT) if vp else (0, {}, b"")
    took = time.time() - t
    th.join()
    check(st == 200 and b"Read from SharePoint" in body and took < 2 * slow + 2.5 and page_asks(h, body, 5),
          "a tab chosen while sections are read ahead has its turn after the section under way: its page comes "
          "after that section's %.0f s and its own, not after all five (%.1f s) - and asks for the colours "
          "itself" % (slow, took))
    st, h, css = out.get("css", (0, {}, b""))
    check(st == 200 and rules(css) == [(0, BAR[YELLOW]), (1, BAR[GREEN])] and out.get("took", 99) < slow + 2.5 and
          any(l.endswith("OneNote: sections read ahead for the colours of their tabs: Turns: 1 read, 0 left for "
                         "when their tabs are chosen, 4 not begun: another page was asked for, which asks again")
              for l in lines()) and
          [getfile_calls.get("au%d" % k) for k in range(6)] == [1, 1, None, None, None, 1],
          "... and the request that read ahead ends with that section: the page it read for is gone (%.1f s, "
          "%s, %s)" % (out.get("took", 99), rules(css), [getfile_calls.get("au%d" % k) for k in range(6)]))
    for k in range(6):
        SLOW.pop("au%d" % k, None)

    # 6. a notebook of more sections than one request has strings for, were
    # those of each section's read not given back (a read takes twelve of a
    # request's 192 here): all read in one request
    for k in range(24):
        FILES["am%02d" % k] = {"name": "N%02d.one" % k, "child": True, "content": sec(PURPLE)}
    FOLDERS["nbam"] = {"name": "Many", "children": [("N%02d.one" % k, "am%02d" % k) for k in range(24)]}
    st, h, html = open_one(folder_src("nbam"))
    vp = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    st, h, css = req("GET", css_of(vp, 0), port=SWITCH_PORT) if vp else (0, {}, b"")
    check(st == 200 and rules(css) == [(k, BAR[PURPLE]) for k in range(24)] and
          any(l.endswith("OneNote: sections read ahead for the colours of their tabs: Many: 23 read, 0 left for "
                         "when their tabs are chosen, 0 not begun") for l in lines()),
          "a request reads ahead as many sections as there are: the strings each read took are given back to "
          "the request (23 sections, %s, %d rules)" % (st, len(rules(css) or [])))

    # 7. in Chromium, under the policy of the view that runs no script: the
    # page is shown at once, its other tabs grey; the stylesheet comes when
    # the sections are read - one of them two seconds late here - and the
    # tabs have their colours
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - the colours of the tabs in a browser are skipped")
        return
    SLOW["ahB"] = 2.0
    st, h, html = open_one(folder_src("nbah"))
    vp = view_of(html)
    grey = "rgb(187, 187, 187)"
    want = ["rgb(242, 168, 47)", "rgb(74, 185, 210)", "rgb(111, 69, 155)", "rgb(111, 100, 173)"]
    with sync_playwright() as p:
        b = p.chromium.launch()
        pg = b.new_page(viewport={"width": 1280, "height": 720})
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.on("console", lambda m: errs.append(m.text) if m.type == "error" else None)
        colours = lambda: pg.evaluate("[...document.querySelectorAll('.tabs a')].map(function (e) "
                                      "{ return getComputedStyle(e).borderInlineStartColor; })")
        pg.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, vp), wait_until="commit")
        pg.wait_for_selector(".tabs a >> nth=3")
        early = colours()
        title = pg.evaluate("(document.querySelector('.page h3') || {}).textContent")
        pg.wait_for_load_state("load")
        late = colours()
        b.close()
    SLOW.pop("ahB", None)
    check(early == [want[0], grey, grey, grey] and title == "Read from SharePoint" and late == want and not errs,
          "in Chromium, the view that runs no script: the page is there before the sections are read ahead, its "
          "other tabs grey; when the stylesheet has come, every tab has its colour %s %s %s"
          % (early, late, errs[:1]))

def onenote_group_checks(logpath, folder_src, open_one, view_of, doc_of, tabs_of, served):
    """A notebook with section groups, as OneNote Online shows it: the
    sections of a folder in the order of its index, those the index does not
    name after them by name, then the folder's groups by name, each with what
    is in it; the recycle bin not shown. An index keeps the names of groups
    deleted long ago, and OneNote Online shows none of them. Three hosts:
    one that lists folders (a name only the index has is not asked for), one
    that lists none (each name asked for by its path, X-WOPI-RelativeTarget
    in UTF-7; a path it does not have answered with 404, an empty listing or
    the notebook's own listing - all three left out), one that ignores the
    header. The log line says which, and why each group was left out."""
    sys.path.insert(0, HERE)
    import one_pack
    # a log line without the reference the service puts at its end
    unref = lambda l: re.sub(r" \[ref [^\]]*\]$", "", l)
    # the sections: the sample, under the names of a notebook's
    for fid, name in (("gA", "Alpha.one"), ("gB", "Beta.one"), ("gC", "Gamma.one"), ("gM", "Mid.one"),
                      ("gI", "Inner.one"), ("gD", "Deepest.one"), ("gR", "Deleted Pages.one")):
        FILES[fid] = {"name": name, "child": True, "content": served}
    zeta = "Zeta Gruppe \u00e4+1"        # a name UTF-7 has to encode: a letter beyond ASCII, a plus
    folder_url = lambda fid: folder_src(fid) + "?access_token=" + urllib.parse.quote(CHILD_TOKEN, safe="")
    # the index of the notebook: two sections, a third it does not name; the
    # groups it names - two the host has, one deleted long ago, the recycle
    # bin - and a section deleted long ago
    FILES["gtoc"] = {"name": "Open Notebook.onetoc2", "child": True, "content": one_pack.toc_file([
        ("Beta.one", 2, None, True), ("Alpha.one", 5, None, True), (zeta, 1, None, True),
        ("Gone Group", 3, None, True), ("OneNote_RecycleBin", 4, None, True), ("Mid Group", 6, None, True),
        ("Old.one", 1, None, False), ("Gamma.one", 9, None, False)])}
    FILES["gtocz"] = {"name": "Notizbuch \u00f6ffnen.onetoc2", "child": True, "content": one_pack.toc_file([
        ("Deep", 1, None, True), ("Inner.one", 2, None, True)])}
    FOLDERS["gdeep"] = {"name": "Deep", "children": [("Deepest.one", "gD")]}
    FOLDERS["gmid"] = {"name": "Mid Group", "children": [("Mid.one", "gM")]}
    FOLDERS["gbin"] = {"name": "OneNote_RecycleBin", "children": [("Deleted Pages.one", "gR")]}

    # 1. a host that lists folders: the groups are the folders it lists
    FOLDERS["gzeta"] = {"name": zeta, "children": [("Notizbuch \u00f6ffnen.onetoc2", "gtocz"), ("Inner.one", "gI"),
                                                   ("Deep", folder_url("gdeep"))]}
    FOLDERS["ngroups"] = {"name": "Team Notes", "children": [
        ("Open Notebook.onetoc2", "gtoc"), ("Alpha.one", "gA"), ("Beta.one", "gB"), ("Gamma.one", "gC"),
        ("Mid Group", folder_url("gmid")), (zeta, folder_url("gzeta")), ("OneNote_RecycleBin", folder_url("gbin"))],
        "paths": {"Gone Group": "gempty"}}
    FOLDERS["gempty"] = {"name": "Gone Group", "children": []}
    del relative_targets[:]
    getfile_calls.clear()
    st, h, html = open_one(folder_src("ngroups"))
    vp = vp_groups = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    tabs = tabs_of(body)
    shape = [(d, kind, name) for d, kind, name, n, on, op in tabs]
    want = [(0, "S", "Beta"), (0, "S", "Alpha"), (0, "S", "Gamma"), (0, "G", "Mid Group"), (1, "S", "Mid"),
            (0, "G", zeta), (1, "S", "Inner"), (1, "G", "Deep"), (2, "S", "Deepest")]
    check(st == 200 and shape == want,
          "a notebook with section groups as OneNote Online shows it: the sections in the order of the index, one it "
          "does not name after them; then the groups by name, a group's own sections and groups in its index's "
          "order; the recycle bin and a group only the index still names not shown %s" % shape)
    check(relative_targets == [],
          "a host that lists folders lists them all: a group only the index names is not asked for %s"
          % relative_targets)
    # sections the index does not place - made by this server, which writes
    # no index entry, or put into the folder by hand: after those it places,
    # by the names their tabs show - "neu" before "neu 2" (compared with
    # ".one", the space put "neu 2.one" first)
    for fid, name in (("oN", "neu.one"), ("oN2", "neu 2.one"), ("oA", "abc.one"), ("oU", "Unknown Register.one")):
        FILES[fid] = {"name": name, "child": True, "content": served}
    FILES["otoc"] = {"name": "Open Notebook.onetoc2", "child": True, "content": one_pack.toc_file([
        ("Unknown Register.one", 1, None, True)])}
    FOLDERS["norder"] = {"name": "TestBook", "children": [
        ("Open Notebook.onetoc2", "otoc"), ("neu 2.one", "oN2"), ("neu.one", "oN"), ("abc.one", "oA"),
        ("Unknown Register.one", "oU")]}
    st, h, html = open_one(folder_src("norder"))
    vo = view_of(html)
    st, h, body = req("GET", vo, port=SWITCH_PORT) if vo else (0, {}, b"")
    order = [name for d, kind, name, n, on, op in tabs_of(body)]
    check(st == 200 and order == ["Unknown Register", "abc", "neu", "neu 2"],
          "sections the index does not place come after those it does, by the names their tabs show: \"neu\" "
          "before \"neu 2\" %s" % order)
    check(sorted(k for k in getfile_calls if k.startswith("g")) == ["gB", "gtoc", "gtocz"],
          "the view reads the indexes and the section it shows, and no other section %s" % sorted(getfile_calls))
    deepest = [n for d, kind, name, n, on, op in tabs if name == "Deepest"][0]
    st, h, body = req("GET", doc_of(vp, deepest), port=SWITCH_PORT)
    tabs = tabs_of(body)
    check(st == 200 and [(name, op) for d, kind, name, n, on, op in tabs if kind == "G"] ==
          [("Mid Group", False), (zeta, True), ("Deep", True)] and
          [name for d, kind, name, n, on, op in tabs if on] == ["Deepest"],
          "a section in a group: its document has its tab marked and the groups it is in open, the others closed")
    with open(logpath, errors="replace") as f:
        log = f.read()
    line = [unref(l) for l in log.splitlines() if "OneNote view ready: 6 sections, 3 section groups" in l]
    check(len(line) == 1 and line[0].endswith("; groups as folders of the listing; groups the index names that "
                                              "the host does not have: 1 (not among the folders it lists 1)"),
          "the log says what the notebook holds, that the host listed its groups as folders, and the group only "
          "the index named %s" % line[:1])

    # 2. a host that lists no folders: each group the index names is asked
    # for by its path; three of them it does not have, each answered
    # differently - 404, an empty listing, the notebook's own listing
    FILES["gtocp"] = {"name": "Open Notebook.onetoc2", "child": True, "content": one_pack.toc_file([
        ("Beta.one", 2, None, True), ("Alpha.one", 5, None, True), (zeta, 1, None, True),
        ("Gone Group", 3, None, True), ("Empty Group", 6, None, True), ("Back Group", 7, None, True),
        ("OneNote_RecycleBin", 4, None, True)])}
    FOLDERS["gzetap"] = {"name": zeta, "children": [("Notizbuch \u00f6ffnen.onetoc2", "gtocz"), ("Inner.one", "gI")]}
    FOLDERS["npath"] = {"name": "Path Host", "children": [
        ("Open Notebook.onetoc2", "gtocp"), ("Alpha.one", "gA"), ("Beta.one", "gB")],
        "paths": {zeta: "gzetap", zeta + "/Deep": "gdeep", "Empty Group": "gempty", "Back Group": "npath"}}
    del relative_targets[:]
    st, h, html = open_one(folder_src("npath"))
    vp = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    shape = [(d, kind, name) for d, kind, name, n, on, op in tabs_of(body)]
    check(st == 200 and shape == [(0, "S", "Beta"), (0, "S", "Alpha"), (0, "G", zeta), (1, "S", "Inner"),
                                  (1, "G", "Deep"), (2, "S", "Deepest")],
          "a host that lists no folders: the groups the index names, each listed by its path; one it does not have "
          "is not shown, whether it answers 404, an empty listing or the notebook's own listing %s" % shape)
    check(sorted(relative_targets) == sorted(["Back Group", "Empty Group", "Gone Group", zeta, zeta + "/Deep"]),
          "... X-WOPI-RelativeTarget the path from the notebook, in UTF-7 (as the host decoded it); the recycle bin "
          "not asked for %s" % relative_targets)
    with open(logpath, errors="replace") as f:
        log = f.read()
    line = [unref(l) for l in log.splitlines() if "OneNote view ready: 4 sections, 2 section groups" in l]
    check(len(line) == 1 and line[0].endswith("; groups listed by their path (X-WOPI-RelativeTarget); groups the "
                                              "index names that the host does not have: 3 (not found 1, an empty "
                                              "listing 1, the notebook's own listing 1)"),
          "... and the log says what the host answered for each group it does not have %s" % line[:1])

    # 3. a host that does not know X-WOPI-RelativeTarget answers every path
    # with the notebook's own listing: the groups only the index names cannot
    # be had, and cannot be told gone either
    FILES["gtoci"] = {"name": "Open Notebook.onetoc2", "child": True, "content": one_pack.toc_file([
        ("Lost Group", 1, None, True), ("Alpha.one", 2, None, True)])}
    FOLDERS["nignore"] = {"name": "Old Host", "ignore_relative": True,
                          "children": [("Open Notebook.onetoc2", "gtoci"), ("Alpha.one", "gA")]}
    st, h, html = open_one(folder_src("nignore"))
    vp = view_of(html)
    st, h, body = req("GET", vp, port=SWITCH_PORT) if vp else (0, {}, b"")
    with open(logpath, errors="replace") as f:
        log = f.read()
    check(st == 200 and [t[2] for t in tabs_of(body)] == ["Alpha"] and
          any(unref(l).endswith("OneNote view ready: 1 sections, 0 section groups; the groups the index names could "
                                "not be listed: the host answered X-WOPI-RelativeTarget with the notebook's own "
                                "listing") for l in log.splitlines()),
          "a host that answers X-WOPI-RelativeTarget with the notebook's own listing for every path: the groups it "
          "does not list are left out, and the log says why - not that they are gone")
    onenote_group_browser_checks(vp_groups, zeta)

def onenote_group_browser_checks(vp, zeta):
    """Section groups in Chromium, without script: a group opens and closes
    by its own row (<details>), shows what is in it indented, and a section in
    it is its own document, its group open there."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - the groups in a browser are skipped")
        return
    with sync_playwright() as p:
        b = p.chromium.launch()
        pg = b.new_page(viewport={"width": 1280, "height": 720})
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, vp))
        # what is drawn: Chromium keeps the content of a closed <details>
        # laid out (content-visibility: hidden, for find in page), so only
        # checkVisibility says that it is not seen
        visible = lambda: pg.evaluate("[...document.querySelectorAll('.tabs a, .tabs summary')]"
                                      ".filter(function (e) { return e.checkVisibility(); })"
                                      ".map(function (e) { return e.textContent; })")
        closed = visible()
        pg.click("summary >> text=%s" % zeta)
        opened = visible()
        x = pg.evaluate("""(function () {
            function left(t) { var e = [...document.querySelectorAll('.tabs a, .tabs summary')]
                                 .filter(function (e) { return e.textContent == t; })[0];
                               return Math.round(e.getBoundingClientRect().left); }
            return [left('Beta'), left('%s'), left('Inner'), left('Deep')];
        })()""" % zeta)
        pg.click(".tabs summary >> text=Deep")
        pg.click(".tabs a >> text=Deepest")
        pg.wait_for_load_state()
        there = (pg.url.rsplit("/", 1)[1], visible())
        pg.go_back()
        pg.wait_for_load_state()
        back = pg.url.rsplit("/", 1)[1]
        check(closed == ["Beta", "Alpha", "Gamma", "Mid Group", zeta] and
              opened == closed + ["Inner", "Deep"] and not errs,
              "in Chromium: the groups closed to begin with; a group's row opens it and shows what is in it "
              "%s" % [closed, opened, errs[:1]])
        check(x == [8, 8, 26, 26],
              "... indented as OneNote Online indents it: the notebook's bars and triangles 8 px in, those of a "
              "group's first level 18 px further %s" % x)
        check(there[0].startswith("s") and there[0].endswith(".html") and "Deepest" in there[1] and
              back == "view.html",
              "... and a section in a group is a document of its own, its groups open there; the back button "
              "goes back %s" % [there, back])
        b.close()

def onenote_browser_checks(vp):
    """The OneNote view in Chromium, under the policy it is served with (no
    script, a sandbox): one page at a time, as OneNote Online shows a
    notebook - the first page to begin with, the page a link of the page
    list names, the page before with the back button - and the tab and the
    link of the page shown are marked, in the section's colour as OneNote
    Online draws it. And a page is a canvas: each element where the file
    puts it."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - the view in a browser is skipped")
        return
    with sync_playwright() as p:
        b = p.chromium.launch()
        pg = b.new_page(viewport={"width": 1280, "height": 720})
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.goto("http://127.0.0.1:%d%s" % (SWITCH_PORT, vp))
        shown = lambda: pg.evaluate("[...document.querySelectorAll('.page')]"
                                    ".filter(function (e) { return getComputedStyle(e).display != 'none'; })"
                                    ".map(function (e) { return e.id; })")
        # the chosen tab in the tint of the section's colour, with a bar of
        # its colour; the chosen page's link white on the tint of the list
        marked = lambda sel, bg: pg.evaluate("[...document.querySelectorAll('%s')]"
                                             ".filter(function (e) { return getComputedStyle(e).backgroundColor "
                                             "== '%s'; }).map(function (e) { return e.textContent; })" % (sel, bg))
        first = shown()
        pg.click(".plist >> text=Second page")
        second = shown()
        marks = [marked(".tabs a", "rgb(197, 227, 234)"), marked(".plist a", "rgb(255, 255, 255)")]
        bar = pg.evaluate("getComputedStyle(document.querySelector('.tabs a')).borderInlineStartColor")
        # where the elements of the second page stand on its canvas, in CSS
        # pixels from its corner: the title block at OneNote's margin (48,
        # 19), the outline at (3, 4) half-inches and a pixel in (its frame),
        # the ink's box at (87, 94), 211 x 203
        at = pg.evaluate("""(function () {
            var cv = document.querySelector('#s0-2 .cv').getBoundingClientRect();
            function r(sel) { var e = document.querySelector(sel).getBoundingClientRect();
                              return [Math.round(e.left - cv.left), Math.round(e.top - cv.top),
                                      Math.round(e.width), Math.round(e.height)]; }
            return [r('#s0-2 .ttl').slice(0, 2), r('#s0-2 .el p').slice(0, 2), r('#s0-2 svg.ink')];
        })()""")
        indent = pg.evaluate("[...document.querySelectorAll('.plist a')].map(function (e) "
                             "{ return getComputedStyle(e).paddingInlineStart; })")
        # no band over the lists: the first tab and the first page at the top
        band = pg.evaluate("""(function () {
            return [document.querySelectorAll('.bt, .bp, .srch, .add').length,
                    Math.round(document.querySelector('.tabs a').getBoundingClientRect().top),
                    Math.round(document.querySelector('.plist a').getBoundingClientRect().top)];
        })()""")
        pg.go_back()
        back = shown()
        check(first == ["s0-1"] and second == ["s0-2"] and back == ["s0-1"] and
              marks == [["Server Copy"], ["Second page"]] and bar == "rgb(74, 185, 210)" and not errs,
              "in Chromium: one page at a time - the first to begin with, the one the page list names, the one "
              "before with the back button - and the section's tab and the page's link are marked %s"
              % [first, second, back, marks, bar, errs[:1]])
        check(indent == ["12px", "32px"], "... a subpage's link 20 px further in %s" % indent)
        check(band == [0, 10, 10],
              "... the lists begin at the top, without OneNote Online's band over them, which the read-only view "
              "cannot use %s" % band)
        check(at == [[48, 19], [145, 193], [87, 94, 211, 203]],
              "... and the page is a canvas: the title at the margin, the outline at its offset, the ink where its "
              "points are %s" % at)
        b.close()

def farm_checks():
    """Two servers of a farm and one document: the host's lock decides who
    edits it (app.c, doc_start: WOPI Lock, 409 for the second server). The
    lock file on a shared folder that stood before it up to 0.52
    (ClusterLockDir) is gone - the farm shares nothing."""
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    q = "WOPISrc=" + urllib.parse.quote(wopisrc("farm"), safe="")
    LOCKS["farm"] = ""

    def open_on(port):
        st, h, html = req("POST", "/oo/edit?" + q, form,
                          {"Content-Type": "application/x-www-form-urlencoded"}, port=port)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        sid = m.group(1).decode() if m else None
        j = json.loads(req("POST", "/oo/s/" + sid + "/load", b"", port=port)[2]) if sid else {}
        return sid, j

    sid1, j1 = open_on(EDIT_PORT)
    check(j1.get("ok"), "server 1 opens the document for editing")
    sid2, j2 = open_on(EDIT2_PORT)
    check(j2 == {"ok": False, "why": "here"},
          "server 2 is refused by the host's lock, which has the form of this product's lock ids: the page says "
          "the document is being edited in the browser elsewhere %s" % j2)
    # server 1 closes and gives the host's lock back; server 2 can now open
    req("POST", "/oo/s/" + sid1 + "/close", b"", port=EDIT_PORT)
    sid3, j3 = open_on(EDIT2_PORT)
    check(j3.get("ok"), "server 2 opens it once server 1 has given the host's lock back")
    req("POST", "/oo/s/" + sid3 + "/close", b"", port=EDIT2_PORT)

def catalogs():
    """{tag: {key: text}} of every catalog in lang/, and the tags written
    right to left - read as tools/mk_lang.py reads them"""
    sys.path.insert(0, os.path.join(HERE, "..", "tools"))
    import mk_lang
    keys, texts = mk_lang.load()
    rtl = set(t for t, _, _, r in mk_lang.LANGUAGES if r)
    return texts, rtl

def esc(t):
    return t.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace('"', "&quot;").replace("'", "&#39;")

def lang_checks(tmp):
    """Each browser is answered in the first of its languages the server
    has (Accept-Language), from the language DLL of that language; English
    where it has none of them. Pages and the editor alike."""
    texts, rtl = catalogs()
    others = sorted(t for t in texts if t != "en-US")
    log = server_log(tmp)
    m = re.search(r"\[INFO\] languages: (en-US[^\r\n]*)", log)
    have = m.group(1).split() if m else []
    check(have[:1] == ["en-US"] and sorted(have[1:]) == others,
          "the server says at its start which languages it has: English and every catalog (%d) %s"
          % (len(others) + 1, " ".join(have[:6]) + (" ..." if len(have) > 6 else "")))

    def start(al):
        st, h, html = req("GET", "/", headers={"Accept-Language": al} if al is not None else {})
        m = re.search(rb'<html lang="([A-Za-z-]+)"( dir="rtl")?', html)
        return st, h, html, (m.group(1).decode() if m else None), bool(m and m.group(2))

    wrong = []
    for tag in others:
        st, h, html, lang, right_to_left = start(tag)
        heading = esc(texts[tag].get("start.heading", texts["en-US"]["start.heading"]))
        if not (st == 200 and lang == tag and heading.encode() in html and right_to_left == (tag in rtl) and
                h.get("Vary") == "Accept-Language"):
            wrong.append(tag)
    check(others and not wrong,
          "each language's start page is in that language, says which in <html lang>, right to left where the "
          "language is written so, and varies with Accept-Language (%d)%s"
          % (len(others), wrong and " - NOT " + ", ".join(wrong) or ""))

    st, h, html, lang, _ = start(None)
    check(lang == "en-US" and b"Open documents in a web browser" in html and h.get("Vary") == "Accept-Language",
          "no Accept-Language: English (%s)" % lang)
    picks = []
    for al, want in (("de-AT", "de-DE"),                          # the language when its region is not there
                     ("DE-de", "de-DE"),                          # tags are case-insensitive
                     ("x-klingon, de;q=0.5", "de-DE"),            # the first the server has
                     ("en;q=0.4, de;q=0.8", "de-DE"),             # by weight, not by order
                     ("de;q=0, xx-YY", "en-US"),                  # q=0: not this one
                     ("de;q=0.001", "de-DE"),                     # a low weight is a weight
                     ("de;Q=0.5", "de-DE"),                       # the name of a parameter in either case
                     ("de;q=0.0001, xx", "en-US"),                # more than three decimals: no weight
                     ("de;q=1.5, xx", "en-US"),                   # a weight above 1: the entry is bad
                     ("*", "en-US"),                              # any: the server's own, English
                     ("", "en-US"),
                     ("zz-ZZ,de-DE;q=0.8,de;q=0.7" + ",xx" * 300, "de-DE")):   # a long list
        lang = start(al)[3]
        if lang != want:
            picks.append("%r: %s, not %s" % (al[:40], lang, want))
    check(not picks, "the language is chosen as the browser weighs its languages, a region falls back to its "
          "language, and a list the server has nothing of gives English%s" % (picks and " - " + "; ".join(picks) or ""))
    check("de-DE" in texts and texts["de-DE"]["start.heading"] != texts["en-US"]["start.heading"],
          "the German catalog is a translation")

    # a page with a message, in the browser's language
    st, h, html = req("GET", "/nothing/here", headers={"Accept-Language": "de"})
    check(st == 404 and ("<h1>%s</h1>" % esc(texts["de-DE"]["page.not_found.title"])).encode() in html and
          b'<html lang="de-DE"' in html and h.get("Vary") == "Accept-Language",
          "a message page in German (%s)" % st)
    st, h, _ = req("GET", "/oo/static/%s/start.js" % VER, headers={"Accept-Language": "de"})
    check(st == 200 and "Vary" not in h, "a file that is the same in every language says nothing of languages")

    # the editor: the page's own texts, the parts of web/ and the texts of
    # the script - all three in the browser's language
    FILES["langedit"] = {"name": "Sprache.docx", "content": HELLO,
                         "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True,
                                   "SupportsGetLock": True}}
    LOCKS["langedit"] = ""
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc("langedit"), safe=""), form,
                      {"Content-Type": "application/x-www-form-urlencoded", "Accept-Language": "de-DE,de;q=0.9"},
                      port=EDIT_PORT)
    m = re.search(rb'<script type="application/json" id="ui-texts">(.*?)</script>', html, re.S)
    try:
        js = json.loads(m.group(1)) if m else {}
    except ValueError:
        js = {}
    de = texts["de-DE"]
    check(st == 200 and b'<html lang="de-DE"' in html and
          ('title="%s"' % esc(de["ed.undo_ctrl_z"])).encode() in html and
          ('>%s<' % esc(de["bar.save"])).encode() in html and
          js.get("js.unsaved") == de["js.unsaved"] and js.get("js.page_of") == de["js.page_of"] and
          all(k.startswith("js.") for k in js) and len(js) == sum(1 for k in texts["en-US"] if k.startswith("js.")) and
          b"{{" not in html,
          "the editor in German: its bar, the ribbon from web/ and the texts its script shows (%d), no key left "
          "unfilled" % len(js))
    sid = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
    if sid:
        req("POST", "/oo/s/" + sid.group(1).decode() + "/close", b"", port=EDIT_PORT)

def lockid_checks(tmp):
    """The id of the lock a server takes on a document's host: no
    credential, the same after a restart, and this server's alone."""
    import hashlib, hmac
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    caps = {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True, "SupportsGetLock": True}

    def open_on(port, fid):
        st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe=""), form, hdr, port=port)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        sid = m.group(1).decode() if m else None
        return sid, (json.loads(req("POST", "/oo/s/" + sid + "/load", b"", port=port)[2]) if sid else {})

    def expected(datadir, fid):
        with open(os.path.join(datadir, "lock.key"), "rb") as f:
            key = f.read()
        mac = hmac.new(key, wopisrc(fid).encode(), hashlib.sha256).digest()
        return len(key), "oos-" + base64.urlsafe_b64encode(mac).decode().rstrip("=")

    # 1. what the host gets
    FILES["lockid"] = {"name": "Lockid.docx", "content": HELLO, "extra": caps}
    LOCKS["lockid"] = ""
    del wopi_seen[:]
    sid, j = open_on(EDIT_PORT, "lockid")
    keylen, want = expected(os.path.join(tmp, "data-edit"), "lockid")
    check(j.get("ok") and keylen == 32 and LOCKS.get("lockid") == want,
          "the lock id is the keyed hash of the document's address under a key of the server (%s...)" % want[:12])
    req("POST", "/oo/s/" + sid + "/save", b"", port=EDIT_PORT)
    req("POST", "/oo/s/" + sid + "/close", b"", port=EDIT_PORT)
    sent = [v for m, fid, h in wopi_seen if fid == "lockid" for v in h.values()]
    check(len(sent) > 20 and not any(sid in v for v in sent) and LOCKS.get("lockid") == "",
          "nothing the host is sent for the document - lock, save, unlock - contains the session id")

    # 2. a server that fails with a document open, the server that comes
    # after it, and a server that knows nothing of either
    FILES["relock"] = {"name": "Relock.docx", "content": HELLO, "extra": caps}
    LOCKS["relock"] = ""
    logpath = os.path.join(tmp, "relock.log")
    lf = open(logpath, "w")

    def start(name, datadir):
        env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(SWITCH_PORT), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % SWITCH_PORT,
                   WOPI_DATA_DIR=os.path.join(tmp, datadir), WOPI_EDITING="1",
                   WOPI_WORKER=os.path.join(BUILD, "mockworker"), WOPI_EDIT_TIMEOUT_S="2")
        os.makedirs(env["WOPI_DATA_DIR"], exist_ok=True)
        p = server_start(name, env, lf, logpath)
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", SWITCH_PORT), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        return p

    p = start("fails with a document open", "data-relock")
    sid, j = open_on(SWITCH_PORT, "relock")
    held = LOCKS.get("relock")
    server_kill(p)
    check(j.get("ok") and held and LOCKS.get("relock") == held,
          "a server fails with a document open: its lock stays on the host")
    p = start("another server", "data-relock-other")
    try:
        sid, j = open_on(SWITCH_PORT, "relock")
        check(j == {"ok": False, "why": "here"} and LOCKS.get("relock") == held,
              "another server has another id for the document: the host tells it that the document is taken, "
              "and the page is told that it is being edited in the browser elsewhere %s" % j)
    finally:
        server_stop(p)
    p = start("comes back", "data-relock")
    try:
        sid, j = open_on(SWITCH_PORT, "relock")
        check(j.get("ok") and LOCKS.get("relock") == held,
              "the server that comes back opens the document at once, under the lock it left")
        req("POST", "/oo/s/" + sid + "/close", b"", port=SWITCH_PORT)
        check(LOCKS.get("relock") == "", "and gives the lock back when the document is closed")
    finally:
        server_stop(p)
        lf.close()

def keepalive_checks(tmp):
    """The host lock of a document that is open: renewed while an editor
    has it open, taken again when the host dropped it, and the end of the
    session when the host no longer has the document for us."""
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    caps = {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True, "SupportsGetLock": True}
    port = SWITCH_PORT
    # a server that renews every second what the service renews every ten minutes
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(port), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % port,
               WOPI_DATA_DIR=os.path.join(tmp, "data-keep"), WOPI_EDITING="1",
               WOPI_WORKER=os.path.join(BUILD, "mockworker"), WOPI_EDIT_TIMEOUT_S="2", WOPI_LOCK_REFRESH_S="1",
               # ... and saves a changed document after a second, not a minute
               WOPI_AUTOSAVE_S="1")
    os.makedirs(env["WOPI_DATA_DIR"])
    logpath = os.path.join(tmp, "keep.log")
    lf = open(logpath, "w")
    p = server_start("renews its locks every second", env, lf, logpath)

    def open_doc(fid):
        FILES[fid] = {"name": fid.capitalize() + ".docx", "content": HELLO, "extra": caps}
        LOCKS[fid] = ""
        st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe=""), form, hdr, port=port)
        b = "/oo/s/" + re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html).group(1).decode()
        return b, json.loads(req("POST", b + "/load", b"", port=port)[2])

    def poll(b, until, limit=4.0):
        """the editor's own poll, until the condition holds or time is up"""
        t0, r = time.time(), None
        while time.time() - t0 < limit:
            r = req("GET", b + "/events", port=port)
            if until(r):
                break
            time.sleep(0.25)
        return r

    def ended_by_host(r):
        try:
            return r[0] == 410 and json.loads(r[2]).get("why") == "host"
        except ValueError:
            return False

    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        # 1. nobody types
        b, j = open_doc("keep")
        held = LOCKS.get("keep")
        del wopi_seen[:]
        renewed = lambda: [h for m, fid, h in wopi_seen if fid == "keep" and h.get("X-WOPI-Override") == "REFRESH_LOCK"]
        poll(b, lambda r: len(renewed()) >= 2)
        check(j.get("ok") and held and len(renewed()) >= 2 and all(h.get("X-WOPI-Lock") == held for h in renewed()),
              "a document that is open and that nobody types into has its host lock renewed (%d times)" % len(renewed()))
        # 2. the host dropped the lock; the file is as it was
        LOCKS["keep"] = ""
        r = poll(b, lambda r: LOCKS.get("keep") == held)
        check(LOCKS.get("keep") == held and r[0] == 200,
              "the host dropped the lock and the file is unchanged: taken again, the session goes on")
        st, h, body = req("POST", b + "/save", b"", port=port)
        check(st == 200 and json.loads(body).get("ok") is True, "and saves as before")
        # 3. the host dropped the lock and the file changed meanwhile
        LOCKS["keep"] = ""
        FILES["keep"]["version"] = 99
        r = poll(b, ended_by_host)
        check(ended_by_host(r) and LOCKS.get("keep") == "",
              "the host dropped the lock and the file changed: the session ends, and the lock taken to find "
              "out is given back")
        st, h, body = req("POST", b + "/save", b"", port=port)
        check(st == 410 and puts.get("keep", b"") != b"" and FILES["keep"]["version"] == 99,
              "nothing is saved over the other change")
        # 4. somebody else has the document
        b2, j2 = open_doc("keep2")
        LOCKS["keep2"] = "somebody-else"
        r = poll(b2, ended_by_host)
        st = req("POST", b2 + "/input", b"t=k&a=0&b=120&c=0", hdr, port=port)[0]
        check(j2.get("ok") and ended_by_host(r) and st == 410 and LOCKS.get("keep2") == "somebody-else",
              "another application holds the lock: the session ends, input is refused, their lock is left alone")
        # (the page is told why an open or a save did not work)
        FILES["taken"] = {"name": "Taken.docx", "content": HELLO, "extra": caps}
        LOCKS["taken"] = "a-desktop-application"
        st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc("taken"), safe=""), form, hdr, port=port)
        bt = "/oo/s/" + re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html).group(1).decode()
        jt = json.loads(req("POST", bt + "/load", b"", port=port)[2])
        b4, j4 = open_doc("mine")
        LOCKS["mine"] = "taken-away"             # somebody replaced our lock on the host
        st, h, body = req("POST", b4 + "/save", b"", port=port)
        check(jt == {"ok": False, "why": "locked"} and j4.get("ok") and st == 200 and
              json.loads(body) == {"ok": False, "why": "conflict"} and "mine" not in puts,
              "a document another application has locked, and a save the host refuses for a lock: each says why")
        # 5. changes nobody saves
        b3, j3 = open_doc("auto")
        unsaved = lambda r: r[0] == 200 and json.loads(r[2]).get("unsaved") is True
        r0 = req("GET", b3 + "/events", port=port)
        req("POST", b3 + "/input", b"t=k&a=0&b=120&c=0", hdr, port=port)
        r1 = req("GET", b3 + "/events", port=port)
        check(j3.get("ok") and not unsaved(r0) and unsaved(r1) and "auto" not in puts,
              "a change is unsaved until it is on the host, and the poll says so to the page")
        r = poll(b3, lambda r: "auto" in puts and not unsaved(r))
        check("auto" in puts and r[0] == 200 and not unsaved(r) and FILES["auto"].get("version") == 2,
              "a second later the server has saved it without being asked, with the token of the editor who polled")
        poll(b3, lambda r: False, limit=2.5)
        check(FILES["auto"].get("version") == 2, "and saves nothing more while nothing changes")
        req("POST", b3 + "/close", b"", port=port)
    finally:
        server_stop(p)
        lf.close()

def leave_checks():
    """What the last editor of a document leaves behind is saved - on the
    edit server, which saves unasked only after a minute, so that what is
    uploaded here was uploaded by the leaving."""
    port = EDIT_PORT
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    FILES["leave"] = {"name": "Leave.docx", "content": HELLO,
                      "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True, "SupportsGetLock": True}}
    LOCKS["leave"] = ""

    def open_doc():
        st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc("leave"), safe=""), form, hdr, port=port)
        b = "/oo/s/" + re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html).group(1).decode()
        return b, json.loads(req("POST", b + "/load", b"", port=port)[2])

    a, ja = open_doc()
    b, jb = open_doc()
    req("POST", a + "/input", b"t=k&a=0&b=120&c=0", hdr, port=port)
    req("POST", a + "/close", b"", port=port)
    check(ja.get("ok") and jb.get("ok") and "leave" not in puts and LOCKS.get("leave"),
          "an editor leaves while another stays: nothing is saved for it, the other one's poll will")
    req("POST", b + "/close", b"", port=port)
    check("leave" in puts and FILES["leave"].get("version") == 2 and LOCKS.get("leave") == "",
          "the last editor leaves: what was typed is saved to the host before the lock is given back")
    # (the mock worker's "document" is a text marker, which the server
    # rightly refuses to open as a .docx: a real one is put back first)
    FILES["leave"]["content"] = HELLO
    a, ja = open_doc()
    req("POST", a + "/close", b"", port=port)
    check(ja.get("ok") and FILES["leave"].get("version") == 2 and LOCKS.get("leave") == "",
          "a document that was only looked at is not saved again")

def stall_checks():
    """One document must not hold up another: the first open of a document
    takes as long as its download and LibreOffice need, and used to hold
    the lock of the whole table of open documents for all that time."""
    port = EDIT_PORT
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    caps = {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True, "SupportsGetLock": True}

    def frame(fid):
        st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe=""), form, hdr, port=port)
        return "/oo/s/" + re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html).group(1).decode()

    def load(b):
        return json.loads(req("POST", b + "/load", b"", port=port)[2])

    for fid in ("quick", "slowopen", "reopen"):
        FILES[fid] = {"name": fid.capitalize() + ".docx", "content": HELLO, "extra": caps}
        LOCKS[fid] = ""
    # 1. a document that is open, and another that takes three seconds to open
    bq = frame("quick")
    jq = load(bq)
    SLOW["slowopen"] = 3
    b1, b2 = frame("slowopen"), frame("slowopen")
    with ThreadPoolExecutor(max_workers=2) as ex:
        t0 = time.time()
        f1 = ex.submit(load, b1)
        time.sleep(0.5)
        f2 = ex.submit(load, b2)                 # a second editor, while the first is still opening it
        time.sleep(0.3)
        worst = 0.0
        while time.time() - t0 < 2.5:
            t = time.time()
            st = req("GET", bq + "/events", port=port)[0]
            st2 = req("GET", bq + "/tile?part=0&x=0&y=0&tw=240&th=240&cw=16&ch=16", port=port)[0]
            worst = max(worst, time.time() - t)
            if st != 200 or st2 != 200:
                worst = 99.0
            time.sleep(0.1)
        j1, j2 = f1.result(), f2.result()
        took = time.time() - t0
    del SLOW["slowopen"]
    check(jq.get("ok") and j1.get("ok") and took >= 3.0 and worst < 0.5,
          "while one document takes %.1f s to open, another one's poll and tile take %.2f s at most" % (took, worst))
    check(j2.get("ok") and getfile_calls.get("slowopen") == 1 and j1.get("view") != j2.get("view"),
          "a second editor who arrives during the open waits for it and joins: one download, two views")
    for b in (bq, b1, b2):
        req("POST", b + "/close", b"", port=port)
    # 2. a page that is reloaded: its old session is still giving the lock
    # back when the new one asks for the document
    b = frame("reopen")
    j = load(b)
    SLOW_UNLOCK["reopen"] = 2
    with ThreadPoolExecutor(max_workers=1) as ex:
        fc = ex.submit(req, "POST", b + "/close", b"", None, port)
        time.sleep(0.5)
        bn = frame("reopen")
        first = load(bn)
        fc.result()
    del SLOW_UNLOCK["reopen"]
    second = load(bn)
    check(j.get("ok") and first == {"ok": False, "again": True} and second.get("ok"),
          "an open that meets the document's last session still closing is told to ask again, and then succeeds %s" % first)
    req("POST", bn + "/close", b"", port=port)
    # 3. a worker that hangs, and a page that asks for twelve tiles at once.
    # Every request of an open editor waits for the worker on a request
    # thread of its own, until the worker's deadline (two seconds here);
    # this server has eight threads. Only so many requests may wait for one
    # document; the others are asked to come back, at once.
    for fid in ("pinned", "free"):
        FILES[fid] = {"name": fid.capitalize() + ".docx", "content": HELLO, "extra": caps}
        LOCKS[fid] = ""
    bp, bf = frame("pinned"), frame("free")
    jp, jf = load(bp), load(bf)
    with ThreadPoolExecutor(max_workers=16) as ex:
        hang = ex.submit(req, "POST", bp + "/input", ("t=k&a=0&b=%d&c=0" % 0xE002).encode(), hdr, port)
        time.sleep(0.3)
        t0 = time.time()
        tiles = [ex.submit(req, "GET", bp + "/tile?part=0&x=0&y=0&tw=240&th=240&cw=16&ch=16", None, None, port)
                 for _ in range(12)]
        time.sleep(0.2)
        worst, others = 0.0, []
        while time.time() - t0 < 1.2:
            t = time.time()
            others.append(req("GET", "/hosting/discovery", port=port)[0])
            others.append(req("GET", bf + "/events", port=port)[0])
            others.append(req("GET", bf + "/tile?part=0&x=0&y=0&tw=240&th=240&cw=16&ch=16", port=port)[0])
            worst = max(worst, time.time() - t)
            time.sleep(0.1)
        res = [f.result() for f in tiles]
        hang.result()
    back = [r for r in res if r[0] == 503]
    gone = [r for r in res if r[0] == 410]
    check(jp.get("ok") and jf.get("ok") and set(others) == {200} and worst < 0.5,
          "a hung worker and twelve tile requests for its document: discovery and another document answer in %.2f s" % worst)
    check(len(back) >= 8 and len(back) + len(gone) == 12 and all(r[1].get("Retry-After") == "1" for r in back),
          "the requests beyond the document's share are asked to come back at once (%d), the others end with the "
          "worker (%d)" % (len(back), len(gone)))
    req("POST", bp + "/close", b"", port=port)
    req("POST", bf + "/close", b"", port=port)

def recovery_checks(tmp):
    port = EDIT_PORT
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    pidfile = os.path.join(tmp, "mock.pid")
    # mockworker.c: keys with these private-use characters make it fail
    CRASH, HANG, DIE_LATER, LINK = 0xE001, 0xE002, 0xE003, 0xE004

    def open_loaded(fid):
        q = "WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe="")
        st, h, html = req("POST", "/oo/edit?" + q, form, hdr, port=port)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        b = "/oo/s/" + m.group(1).decode()
        st, h, body = req("POST", b + "/load", b"", port=port)
        return b, json.loads(body)

    def key(b, cc, kc=0):
        return req("POST", b + "/input", ("t=k&a=0&b=%d&c=%d" % (cc, kc)).encode(), hdr, port=port)

    def is_ended(r):
        st, h, body = r
        try:
            j = json.loads(body)
        except ValueError:
            return False
        return st == 410 and j.get("ended") is True and j.get("ok") is False

    def tile(b):
        return req("GET", b + "/tile?part=0&x=0&y=0&tw=3000&th=3000&cw=16&ch=16", port=port)

    def gone(pid):
        try:
            os.kill(pid, 0)               # a zombie still answers: this checks the reap too
        except ProcessLookupError:
            return True
        return False

    # -- 1. crash: the worker exits while two users edit ----------------------
    LOCKS["crash"] = ""
    ba, ja = open_loaded("crash")
    bb, jb = open_loaded("crash")
    check(ja.get("ok") and jb.get("ok"), "crash: two editors share one document")
    st, h, body = req("POST", ba + "/save", b"", port=port)
    check(st == 200 and json.loads(body).get("ok"), "crash: a save before the crash succeeds")
    r = key(ba, CRASH)
    j = json.loads(r[2]) if r[0] == 410 else {}
    check(is_ended(r) and isinstance(j.get("saved"), int) and 0 <= j["saved"] < 60,
          "crash: the request that hit it is answered 410 ended, with the time of the last save (%s)" % r[0])
    check(LOCKS.get("crash") == "", "crash: the host lock is released at once")
    check(is_ended(tile(bb)), "crash: the other editor's next tile is answered 410 ended")
    check(is_ended(req("GET", bb + "/events", port=port)), "crash: ... and so is its events poll")
    check(is_ended(req("POST", bb + "/save", b"", port=port)), "crash: ... and a save: nothing pretends to succeed")
    # the mock's save uploaded a text marker, not a docx; a reopen would
    # (rightly) be refused by the file-type check, so put a document back
    FILES["crash"]["content"] = HELLO
    bc, jc = open_loaded("crash")
    check(jc.get("ok") and jc.get("w") == 12000, "crash: reopening the document starts a fresh worker")
    check(LOCKS.get("crash", "") != "", "crash: ... which takes the host lock again")
    st, h, body = key(bc, ord("x"))
    check(st == 200 and "inval" in json.loads(body), "crash: ... and accepts editing")
    newlock = LOCKS.get("crash")
    req("POST", ba + "/close", b"", port=port)
    req("POST", bb + "/close", b"", port=port)
    check(LOCKS.get("crash") == newlock, "crash: the old editors leaving does not release the new session's lock")
    req("POST", bc + "/close", b"", port=port)
    check(LOCKS.get("crash") == "", "crash: the new session releases its lock on close")

    # -- 2. hang: the worker stops answering ----------------------------------
    LOCKS["hang"] = ""
    LOCKS["bystander"] = ""
    bh, jh = open_loaded("hang")
    bo, jo = open_loaded("bystander")
    check(jh.get("ok") and jo.get("ok"), "hang: a document and a bystander document are open")
    if os.path.exists(pidfile):
        os.remove(pidfile)
    out = {}

    def hung_request():
        t0 = time.time()
        out["r"] = key(bh, HANG)
        out["secs"] = time.time() - t0
    th = threading.Thread(target=hung_request)
    th.start()
    for _ in range(100):                   # wait until the mock is really hanging
        if os.path.exists(pidfile) and os.path.getsize(pidfile) > 0:
            break
        time.sleep(0.02)
    t0 = time.time()
    other_ok = tile(bo)[0] == 200 and key(bo, ord("y"))[0] == 200
    other_secs = time.time() - t0
    check(other_ok and other_secs < 1.0,
          "hang: another document stays responsive while one worker hangs (%.2f s)" % other_secs)
    th.join(30)
    secs = out.get("secs", 99)
    check(is_ended(out.get("r", (0, {}, b""))) and 1.5 <= secs < 10,
          "hang: the hung request ends after the 2 s deadline, answered 410 ended (%.1f s)" % secs)
    try:
        pid = int(open(pidfile).read().strip())
    except (OSError, ValueError):
        pid = 0
    check(pid > 0 and gone(pid), "hang: the hung worker process was killed and reaped (pid %d)" % pid)
    check(LOCKS.get("hang") == "", "hang: its host lock is released")
    log = open(os.path.join(tmp, "server.log")).read()
    check("did not answer in time" in log, "hang: the server log says why the session ended")
    bh2, jh2 = open_loaded("hang")
    check(jh2.get("ok"), "hang: the document can be opened again at once")
    req("POST", bh + "/close", b"", port=port)
    req("POST", bh2 + "/close", b"", port=port)

    # -- 3. a worker that dies while nobody is typing -------------------------
    LOCKS["idle"] = ""
    bi, ji = open_loaded("idle")
    st, h, body = key(bi, DIE_LATER)
    check(st == 200, "idle crash: the last edit before the exit succeeds")
    seen = False
    for _ in range(30):                    # the editor polls events every 1.5 s
        if is_ended(req("GET", bi + "/events", port=port)):
            seen = True
            break
        time.sleep(0.1)
    check(seen, "idle crash: the events poll notices the dead worker without any input")
    check(LOCKS.get("idle") == "", "idle crash: and releases the host lock")
    req("POST", bi + "/close", b"", port=port)
    # the same, but the next keystroke comes before any poll: the write to
    # the dead worker's pipe must end the session, not the server (SIGPIPE)
    LOCKS["idle"] = ""
    bi, ji = open_loaded("idle")
    key(bi, DIE_LATER)
    time.sleep(0.3)                        # the mock has exited by now
    check(is_ended(key(bi, ord("z"))), "idle crash: a keystroke to the dead worker is answered 410 ended")
    check(req("GET", "/hosting/discovery", port=port)[0] == 200, "idle crash: ... and the server is still up")
    check(LOCKS.get("idle") == "", "idle crash: ... with the host lock released")
    req("POST", bi + "/close", b"", port=port)

    # -- 4. only what the editor sends reaches LibreOffice --------------------
    def uno(cmd):
        return req("POST", bo + "/input", b"t=u&a=" + urllib.parse.quote(cmd, safe="").encode(), hdr, port=port)[0]
    check(uno(".uno:Italic") == 200 and uno(".uno:Undo") == 200, "allowlist: the editor's own commands are accepted")
    refused = [c for c in (".uno:Open", "macro:///Standard.Module1.Main",
                           "vnd.sun.star.script:Tools.Misc.Main?language=Basic&location=application",
                           ".uno:InsertGraphic?FileName:string=file:///etc/passwd", ".uno:Bold?x:string=y",
                           ".uno:bold", " .uno:Bold") if uno(c) != 400]
    check(not refused, "allowlist: macros, scripts, other commands and arguments are refused (%s)" % refused)
    check(key(bo, 0, 0x2000 | 66)[0] == 400, "allowlist: key codes with modifier bits (Ctrl+B) are refused")
    st = req("POST", bo + "/input", b"t=m&a=0&b=10&c=10&d=1&e=1&f=8192", hdr, port=port)[0]
    check(st == 400, "allowlist: mouse events with modifiers (Ctrl+click) are refused")
    # what no page sends is not passed on: a tile, a key and a mouse event
    # have bounds (wframe.h), and each line here is just beyond one of them
    def mouse(a=0, x=10, y=10, d=1, e=1, f=0):
        return req("POST", bo + "/input", ("t=m&a=%d&b=%d&c=%d&d=%d&e=%d&f=%d" % (a, x, y, d, e, f)).encode(),
                   hdr, port=port)[0]
    def tile_at(q):
        return req("GET", bo + "/tile?part=0&" + q, port=port)[0]
    bad = [q for q in ("x=0&y=0&tw=1&th=1&cw=4096&ch=4096",           # the request that ended a worker
                       "x=0&y=0&tw=15360&th=15360&cw=1025&ch=1024",   # a side over 1024 pixels
                       "x=0&y=0&tw=1919&th=1920&cw=1024&ch=1024",     # beyond 800 %
                       "x=0&y=0&tw=24016&th=240&cw=16&ch=16",         # beyond 1 %
                       "x=1073741824&y=0&tw=240&th=240&cw=16&ch=16",  # a position beyond any document
                       "x=0&y=18446744073709551615&tw=240&th=240&cw=16&ch=16",
                       "x=0&y=0&tw=4294967536&th=240&cw=16&ch=16")    # 240 once narrowed to 32 bits
           if tile_at(q) != 400]
    check(not bad and tile_at("x=0&y=0&tw=240&th=240&cw=16&ch=16") == 200,
          "bounds: tiles beyond the pixel size, the zoom or the position of any page are refused (%s)" % bad)
    bad = [k for k, v in (("type", mouse(a=3)), ("no click", mouse(d=0)), ("four clicks", mouse(d=4)),
                          ("no button", mouse(e=0)), ("middle button", mouse(e=2)), ("right button", mouse(e=4)),
                          ("position", mouse(x=1073741824)), ("wrapped position", mouse(y=4294967306)))
           if v != 400]
    check(not bad and mouse() == 200 and mouse(a=2, e=0) == 200,
          "bounds: mouse events of another kind, count, button or place than a click or move are refused (%s)" % bad)
    check(key(bo, 0xD83D)[0] == 400 and key(bo, 0x110000)[0] == 400 and key(bo, 0x1F600)[0] == 200,
          "bounds: half a surrogate pair and a number beyond Unicode are no characters")
    check(tile(bo)[0] == 200, "allowlist: the document is still fine after the refusals")
    # Several events in one request: applied in the order of its lines,
    # and only if every line is something the page sends.
    def batch(lines):
        return req("POST", bo + "/input", "\n".join(lines).encode(), hdr, port=port)[0]
    _, at = input_seen()
    st = batch(["t=k&a=0&b=97&c=0", "t=k&a=1&b=97&c=0", "", "t=k&a=0&b=98&c=0", "t=u&a=.uno%3ABold", "t=m&a=0&b=5&c=6&d=1&e=1&f=0"])
    got, at = input_seen(at)
    check(st == 200 and got == ["K 0 97 0", "K 1 97 0", "K 0 98 0", "U .uno:Bold", "M 0 5 6"],
          "input: the events of one request reach the worker in the order of its lines %s" % got)
    st = batch(["t=k&a=0&b=99&c=0", "t=k&a=0&b=0&c=%d" % (0x2000 | 66), "t=k&a=0&b=100&c=0"])
    got, at = input_seen(at)
    check(st == 400 and got == [], "input: one line the page would not send, and none of the request is applied %s" % got)
    st64 = batch(["t=k&a=0&b=101&c=0"] * 64)
    got64, at = input_seen(at)
    st65 = batch(["t=k&a=0&b=102&c=0"] * 65)
    got65, at = input_seen(at)
    check(st64 == 200 and len(got64) == 64 and st65 == 400 and got65 == [],
          "input: a request holds up to 64 events (%s %d, %s %d)" % (st64, len(got64), st65, len(got65)))
    # A worker that has been taken over puts a link where its saved
    # document belongs, to a file only the service may read, and says it
    # saved. The service opens what a worker wrote as a plain file or not
    # at all: nothing is uploaded.
    LOCKS["planted"] = ""
    bp, jp = open_loaded("planted")
    key(bp, LINK)
    st, h, body = req("POST", bp + "/save", b"", port=port)
    check(jp.get("ok") and st == 200 and json.loads(body) == {"ok": False, "why": "write"} and "planted" not in puts,
          "a link in place of the saved document: the save fails - nothing usable was written - and nothing is uploaded")
    st, h, body = req("POST", bp + "/save", b"", port=port)
    check(st == 200 and json.loads(body).get("ok") is True and b"SECRET" not in puts.get("planted", b"SECRET"),
          "the next save, of a real file, goes through")
    req("POST", bp + "/close", b"", port=port)
    req("POST", bo + "/close", b"", port=port)
    check(LOCKS.get("bystander") == "", "the bystander document's lock is released on close")

def tile_bands(body, cw, ch):
    """The answer to .../tile?...&z=... as the editor's page reads it
    (src/common/tile.h): the bands of the tile, for each its number (16
    hexadecimal digits) and its pixels - None for a band the asker was told
    it has. Raises ValueError for anything that is not exactly that."""
    n, at, out = body[0], 1, []
    if n != (ch + 31) // 32:
        raise ValueError("%d bands for %d rows" % (n, ch))
    for i in range(n):
        number, kind = body[at:at + 8].hex(), body[at + 8]
        at += 9
        if kind == 0:
            out.append((number, None))
            continue
        if kind != 1:
            raise ValueError("band %d: kind %d" % (i, kind))
        size = int.from_bytes(body[at:at + 4], "big")
        at += 4
        data, npx, px, k = body[at:at + size], cw * min(32, ch - 32 * i), bytearray(), 0
        if len(data) != size:
            raise ValueError("band %d: %d of %d bytes" % (i, len(data), size))
        while k < size:
            c = data[k]
            k += 1
            if c < 0x40:
                px += data[k:k + 4] * (c + 1)
                k += 4
            elif c < 0x80:
                px += b"\xff\xff\xff\xff" * (c - 0x3F)
            elif c < 0xC0:
                px += data[k:k + 4 * (c - 0x7F)]
                k += 4 * (c - 0x7F)
            else:
                for g in data[k:k + c - 0xBF]:
                    px += bytes((g, g, g, 255))
                k += c - 0xBF
        if k != size or len(px) != npx * 4:
            raise ValueError("band %d: %d pixels of %d, %d bytes of %d" % (i, len(px) // 4, npx, k, size))
        out.append((number, bytes(px)))
        at += size
    if at != len(body):
        raise ValueError("%d bytes after the last band" % (len(body) - at))
    return out

def docx_text_bytes(b):
    with zipfile.ZipFile(io.BytesIO(b)) as z:
        x = z.read("word/document.xml").decode("utf-8", "replace")
    return "".join(re.findall(r"<w:t[^>]*>([^<]*)</w:t>", x))

def deaf_checks(tmp):
    """The editor where LibreOffice tells the view the document was loaded
    with nothing, and no view which areas changed - which is what the first
    Windows server showed: what was typed was in the document, but on no
    page, and a save failed. The worker saves on an editor's view, and the
    service takes a change that was applied and not reported as one of the
    whole document; this worker (lokworker-deaf) drops all of that."""
    port = DEAF_PORT
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    LOCKS["realdeaf"] = ""
    st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc("realdeaf"), safe=""), form, hdr, port=port)
    m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
    b = "/oo/s/" + m.group(1).decode()
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])
    q = "/tile?part=0&x=0&y=0&tw=7680&th=7680&cw=512&ch=512"
    before = req("GET", b + q, port=port)[2]
    seen, gen = [], None
    for ch in "DEAF":
        for a in (0, 1):
            st, h, body = req("POST", b + "/input?vs=0", ("t=k&a=%d&b=%d&c=0" % (a, ord(ch))).encode(), hdr, port=port)
            if st == 200:
                jj = json.loads(body)
                seen.append(bool(jj.get("inval")))
                gen = jj.get("gen", gen)
    # LibreOffice reports late at times: the poll is where a page gets that
    for _ in range(10):
        if any(seen):
            break
        time.sleep(0.2)
        jj = json.loads(req("GET", b + "/events?vs=0", port=port)[2])
        seen.append(jj.get("gen") != gen)
    after = req("GET", b + q, port=port)[2]
    check(j.get("ok") and seen and all(seen[0::2]) and len(after) == len(before) and after != before
          and "LibreOffice reported no changed area after a change in Realdeaf.docx" in server_log(tmp),
          "LibreOffice as on Windows: every key that changes the document is answered as a change, the tile shows "
          "it, and the log says once why the editors paint all they show %s" % seen)
    st, h, body = req("POST", b + "/save", b"", port=port)
    saved = puts.get("realdeaf", b"")
    check(st == 200 and json.loads(body).get("ok") is True and saved[:2] == b"PK" and "DEAF" in docx_text_bytes(saved)
          and "LibreOffice did not say in 10 s that a save was done; the editor saved again and saves without "
              "asking from now on: Realdeaf.docx" in server_log(tmp),
          "LibreOffice as on Windows: a save is done though LibreOffice does not say so, it has what was typed, "
          "and the log says once that the editor saves directly %s" % body[:80])
    req("POST", b + "/close", b"", port=port)
    check(LOCKS.get("realdeaf") == "", "LibreOffice as on Windows: the lock is released on close")

def real_sheet_checks(tmp):
    """A workbook edited with the real worker and LibreOffice: the page of
    a spreadsheet, the cell cursor, the formula bar and the name box, the
    headers, typing into cells, the commands of its ribbon, cells pasted
    as text, and the save - and what is refused: a workbook of two sheets,
    a file that is not what its name says, a text's commands in a sheet and
    a sheet's in a text, and a formula that reads another file."""
    port = REAL_PORT
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    UP, DOWN, LEFT, RIGHT, ENTER, ESC, TAB, DEL, F2, SHIFT = 1025, 1024, 1026, 1027, 1280, 1281, 1282, 1286, 769, 0x1000

    def open_editor(fid, p=port):
        q = "WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe="")
        st, h, html = req("POST", "/oo/edit?" + q, form, hdr, port=p)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        return ("/oo/s/" + m.group(1).decode() if m else None), html

    def send(b, *lines, p=port):
        st, h, body = req("POST", b + "/input", "\n".join(lines).encode(), hdr, port=p)
        return st, (json.loads(body) if st == 200 else None)

    def keys(*codes):
        return ["t=k&a=0&b=0&c=%d" % c for c in codes]

    def typed(text):
        out = []
        for ch in text:
            out += ["t=k&a=0&b=%d&c=0" % ord(ch), "t=k&a=1&b=%d&c=0" % ord(ch)]
        return out

    def arg(what, value):
        return "t=a&a=%d&b=%s" % (what, urllib.parse.quote(value, safe=""))

    def until(b, pred, p=port, n=25):
        j = None
        for _ in range(n):
            j = json.loads(req("GET", b + "/events?vs=0", port=p)[2])
            if pred(j):
                return j
            time.sleep(0.15)
        return j

    def cell_text(b):
        return req("GET", b + "/seltext", port=port)[2].decode("utf-8")

    # the page of a spreadsheet, and the document: a sheet, with its name
    LOCKS["realsheet"] = ""
    b, html = open_editor("realsheet")
    check(b is not None and b'data-kind="sheet"' in html and b'id="fbar"' in html and b'id="colhdr"' in html
          and b'id="namebox"' in html and b"data-uno=\".uno:AutoSum\"" in html and b'id="f-style"' not in html,
          "spreadsheet: a workbook's editor has the page of a spreadsheet - formula bar, name box, headers, its ribbon")
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])
    check(j.get("ok") and j.get("kind") == "sheet" and j.get("sheet") == "Budget" and j.get("w", 0) > 0,
          "spreadsheet: LibreOffice opens the workbook, and the page is told it is one and the name of its sheet %s" % j)
    j = until(b, lambda j: j.get("addr") == "A1")
    check(j.get("cell", [0])[0] == 1 and j.get("cell")[1:3] == [0, 0] and j.get("cell")[3] > 500 and j.get("fx") == "Item"
          and j.get("fxro") is False,
          "spreadsheet: the cell cursor is on A1, its content is in the formula bar %s" % {k: j.get(k) for k in ("cell", "addr", "fx")})
    # the headers of the area in the window, at the zoom of the tiles
    st, h, body = req("POST", b + "/client?tpx=512&ttw=7680&x=0&y=0&w=15000&h=6000", b"", port=port)
    hj = json.loads(body) if st == 200 else {}
    c, r = hj.get("c", []), hj.get("r", [])
    check(st == 200 and c[:4] == [0, 0, "A", 64] and c[4:6] == ["B", 128] and r[:4] == [0, 0, "1", 17] and r[4] == "2"
          and len(c) >= 2 + 2 * 15 and len(r) >= 2 + 2 * 20,
          "spreadsheet: the headers name the columns and rows of the window and where each ends, in pixels of the tiles "
          "%s %s" % (c[:8], r[:8]))
    # at 200 %, a window from C3: columns and rows from there or before it
    # (LibreOffice begins where it last counted) to beyond its end
    st, h, body = req("POST", b + "/client?tpx=512&ttw=3840&x=1920&y=510&w=8000&h=3000", b"", port=port)
    hj = json.loads(body) if st == 200 else {}
    c, r = hj.get("c", [0, 0]), hj.get("r", [0, 0])
    lab = dict(zip(c[2::2], c[3::2]))
    check(st == 200 and c[1] <= 256 and c[-1] >= (1920 + 8000) * 512 // 3840 and r[1] <= 68 and r[-1] >= (510 + 3000) * 512 // 3840
          and lab.get("B") == 256 and lab.get("C") == 384,
          "spreadsheet: ... from where the window begins, at another zoom: in pixels of that zoom %s %s" % (c[:6], r[:6]))
    req("POST", b + "/client?tpx=512&ttw=7680&x=0&y=0&w=15000&h=6000", b"", port=port)
    bad = [q for q in ("tpx=512&ttw=7680&x=0&y=0&w=15000", "tpx=512&ttw=7680&x=0&y=0&w=0&h=10", "tpx=512&ttw=100&x=0&y=0&w=1&h=1",
                       "tpx=2048&ttw=30720&x=0&y=0&w=1&h=1", "tpx=512&ttw=7680&x=1073741823&y=0&w=1&h=1")
           if req("POST", b + "/client?" + q, b"", port=port)[0] != 400]
    check(not bad, "spreadsheet: a zoom no tile has, or an area beyond a document, is refused %s" % bad)
    # typing into a cell, Return, and what is in it
    st, j = send(b, *keys(RIGHT, RIGHT, RIGHT, DOWN))
    j = until(b, lambda j: j.get("addr") == "D2")
    st, j = send(b, *typed("42"))
    j = until(b, lambda j: j.get("fx") == "42" and j.get("cell", [1])[0] == 0)
    check(j.get("fx") == "42" and j.get("cell", [1])[0] == 0 and j.get("cur", [0])[0] == 1,
          "spreadsheet: typing edits the cell - its text cursor is shown, the cell cursor is not, the formula bar follows")
    st, j = send(b, *keys(ENTER))
    j = until(b, lambda j: j.get("addr") == "D3")
    check(j.get("addr") == "D3" and j.get("cell", [0])[0] == 1 and j.get("unsaved") is True,
          "spreadsheet: Return ends the editing and goes to the cell below; the workbook has unsaved changes")
    # the formula bar sets the cell at the cursor, which stays
    st, j = send(b, *keys(UP), arg(7, "=B2*2"))
    j = until(b, lambda j: j.get("addr") == "D2" and j.get("fx") == "=B2*2")
    check(st == 200 and j.get("fx") == "=B2*2" and cell_text(b).strip() == "20",
          "spreadsheet: what is typed into the formula bar is the cell's content - a formula, and what it comes to")
    # the name box goes where it is told, cells and ranges
    st, j = send(b, arg(8, "F5"))
    j = until(b, lambda j: j.get("addr") == "F5")
    check(j.get("addr") == "F5", "spreadsheet: the name box goes to a cell")
    # text of several cells, as copied from Excel, becomes cells
    st, h, body = req("POST", b + "/paste", "x1\t7\nx2\t8\n".encode(), {"Content-Type": "text/plain; charset=utf-8"}, port=port)
    send(b, arg(8, "F5:G6"))
    until(b, lambda j: j.get("addr") == "F5:G6")
    check(st == 200 and cell_text(b) == "x1\t7\nx2\t8\n",
          "spreadsheet: text with tabs and line breaks is pasted as rows and cells %r" % cell_text(b))
    send(b, arg(8, "H1"), "t=u&a=.uno%3ASelectAll")
    # the commands of the ribbon, and the values: each reaches LibreOffice
    send(b, arg(8, "B2:B3"))
    cmds = (".uno:Bold", ".uno:AlignHorizontalCenter", ".uno:WrapText", ".uno:NumberFormatCurrency",
            ".uno:NumberFormatIncDecimals", ".uno:AlignTop", ".uno:Strikeout", ".uno:Strikeout")
    sts = [send(b, "t=u&a=" + urllib.parse.quote(cmd, safe=""))[0] for cmd in cmds]
    sts += [send(b, arg(6, "16776960"))[0], send(b, arg(3, "255"))[0], send(b, arg(2, "14"))[0]]
    j = until(b, lambda j: j.get("st", {}).get("NumberFormatCurrency") == "true" and j.get("st", {}).get("BackgroundColor") == "16776960")
    stt = j.get("st", {})
    check(all(s == 200 for s in sts) and stt.get("Bold") == "true" and stt.get("AlignHorizontalCenter") == "true"
          and stt.get("WrapText") == "true" and stt.get("BackgroundColor") == "16776960" and stt.get("Color") == "255"
          and stt.get("FontHeight") == "14" and re.search(r"Sum: \D*42", stt.get("StateTableCell", "")),
          "spreadsheet: bold, centred, wrapped, currency, a fill, a font colour and size - each set, and said so "
          "%s" % {k: stt.get(k) for k in ("Bold", "AlignHorizontalCenter", "WrapText", "NumberFormatCurrency",
                                          "BackgroundColor", "Color", "FontHeight", "StateTableCell")})
    # merging: of cells of which only the first has content
    send(b, arg(8, "A7"), *typed("Title"), *keys(ENTER), arg(8, "A7:C7"), "t=u&a=.uno%3AToggleMergeCells")
    j = until(b, lambda j: j.get("st", {}).get("ToggleMergeCells") == "true")
    check(j.get("st", {}).get("ToggleMergeCells") == "true", "spreadsheet: cells of which only the first has content are merged")
    # rows and columns, AutoSum, sorting
    send(b, arg(8, "A2"), "t=u&a=.uno%3AInsertRowsBefore")
    send(b, arg(8, "A3"))
    j = until(b, lambda j: j.get("addr") == "A3" and j.get("fx") == "Alpha")
    check(j.get("fx") == "Alpha", "spreadsheet: a row is inserted above the cursor - Alpha is one row further down")
    send(b, arg(8, "A2"), "t=u&a=.uno%3ADeleteRows", arg(8, "A2"))
    j = until(b, lambda j: j.get("addr") == "A2" and j.get("fx") == "Alpha")
    check(j.get("fx") == "Alpha", "spreadsheet: ... and deleted again")
    send(b, arg(8, "B5"), "t=u&a=.uno%3AAutoSum")
    j = until(b, lambda j: (j.get("fx") or "").startswith("=SUM("))
    check((j.get("fx") or "").startswith("=SUM(B"), "spreadsheet: AutoSum proposes a sum of the numbers above %r" % j.get("fx"))
    send(b, *keys(ESC))
    # what a spreadsheet refuses: a text's commands and values, other keys
    refused = [what for what, line in (("bullets", "t=u&a=.uno%3ADefaultBullet"), ("superscript", "t=u&a=.uno%3ASuperScript"),
                                       ("paragraph style", arg(5, "Heading 1")), ("highlight", arg(4, "255")),
                                       ("F1", "t=k&a=0&b=0&c=768"), ("Ctrl+Return", "t=k&a=0&b=0&c=%d" % (ENTER | 0x2000)),
                                       ("a cell's content with a line break", arg(7, "a\nb")),
                                       ("a sheet's name to go to", arg(8, "Budget.A1")))
               if send(b, line)[0] != 400]
    accepted = [what for what, line in (("F2", "t=k&a=0&b=0&c=%d" % F2), ("Escape", "t=k&a=0&b=0&c=%d" % ESC),
                                        ("Shift+Tab", "t=k&a=0&b=0&c=%d" % (TAB | SHIFT)),
                                        ("Shift+Return", "t=k&a=0&b=0&c=%d" % (ENTER | SHIFT)),
                                        ("select the column", "t=u&a=.uno%3ASelectColumn"))
                if send(b, line)[0] == 200]
    check(not refused and len(accepted) == 5,
          "spreadsheet: a text's commands, values and the other function keys are refused; F2, Shift with Return and "
          "Tab, selecting a column are taken %s %s" % (refused, accepted))
    # A formula that names another file reads nothing from it (lo_profile.c).
    # Written as Excel writes such a reference - the editor reads formulas
    # in Excel's syntax -, in which LibreOffice without the profile's
    # setting reads the file (tried with 24.2).
    secret = os.path.join(tmp, "secret.xlsx")
    with open(secret, "wb") as f:
        f.write(xlsx_book([("Sheet1", [["TOPSECRET"]])]))
    ref = "'file://%s/[secret.xlsx]Sheet1'!A1" % tmp
    send(b, arg(8, "H2"), arg(7, "=" + ref), arg(8, "H3"), arg(7, '=INDIRECT("%s")' % ref), arg(8, "H2:H3"))
    until(b, lambda j: j.get("addr") == "H2:H3")
    time.sleep(1.0)
    leaked = cell_text(b)
    check("TOPSECRET" not in leaked and leaked.count("\n") == 2,
          "spreadsheet: a formula that refers to a file of the server, directly or through INDIRECT, reads nothing of it %r" % leaked)
    # the save: a workbook, with what was typed, set and pasted
    st, h, body = req("POST", b + "/save", b"", port=port)
    saved = puts.get("realsheet", b"")
    cells = xlsx_cells(saved) if saved[:2] == b"PK" else {}
    check(st == 200 and json.loads(body).get("ok") and cells.get("A1", (None,))[0] == "Item" and cells.get("D2", (None, None))[1] == "B2*2"
          and cells.get("D2", (None,))[0] == "20" and cells.get("F5", (None,))[0] == "x1" and cells.get("G6", (None,))[0] == "8"
          and cells.get("B4", (None, None))[1] == "SUM(B2:B3)" and cells.get("A7", (None,))[0] == "Title",
          "spreadsheet: the save PutFiles an xlsx with the typed formula and its value, the pasted cells, the old formula "
          "%s" % {k: cells.get(k) for k in ("A1", "D2", "F5", "G6", "B4", "A7")})
    lines = [l for l in server_log(tmp).splitlines() if b[6:] in l]
    check(not any("/client" in l for l in lines),
          "spreadsheet: the requests for the headers are routine, and are not written to the log one by one")
    req("POST", b + "/close", b"", port=port)
    check(LOCKS.get("realsheet") == "", "spreadsheet: the host lock is released on close")

    # Walking through a sheet changes nothing: Return, Tab, arrows, F2 and
    # Escape - the workbook is not saved back for that
    LOCKS["realsheetnav"] = ""
    b, html = open_editor("realsheetnav")
    json.loads(req("POST", b + "/load", b"", port=port)[2])
    st, j = send(b, *keys(ENTER, ENTER, TAB, TAB | SHIFT, ENTER | SHIFT, RIGHT, DOWN, F2, ESC, 1031, 1030))
    j = until(b, lambda j: j.get("addr") == "B3", n=10)
    check(st == 200 and j.get("addr") == "B3" and j.get("unsaved") is not True,
          "spreadsheet: walking through the cells with Return, Tab, the arrows and F2 leaves the workbook unchanged %s" % j.get("addr"))
    req("POST", b + "/close", b"", port=port)
    check("realsheetnav" not in puts and LOCKS.get("realsheetnav") == "",
          "spreadsheet: ... and it is not written back when the editor closes")

    # a workbook of more sheets than are edited is not, and nothing of it stays taken
    LOCKS["realsheets257"] = ""
    b, html = open_editor("realsheets257")
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])
    time.sleep(0.5)
    check(j == {"ok": False, "why": "sheets"} and LOCKS.get("realsheets257") == ""
          and "[INFO] not edited in the browser: Many sheets.xlsx: The workbook has 257 sheets; editing in the browser is "
              "available for workbooks of up to 256 sheets." in server_log(tmp),
          "spreadsheet: a workbook of 257 sheets is not edited - the page is told why, the lock is given back, the log "
          "says so as information %s" % j)
    sheets_checks(tmp, open_editor, send, keys, typed, arg, until, cell_text)
    # a text named .xlsx is not edited as a spreadsheet
    LOCKS["realsheetkind"] = ""
    b, html = open_editor("realsheetkind")
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])
    time.sleep(0.5)
    check(j == {"ok": False, "why": "kind"} and LOCKS.get("realsheetkind") == "",
          "spreadsheet: a text document named .xlsx is not edited - it is not what its name says %s" % j)
    # a text refuses a spreadsheet's commands and values
    LOCKS["realtextkind"] = ""
    b, html = open_editor("realtextkind")
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])
    refused = [what for what, line in (("AutoSum", "t=u&a=.uno%3AAutoSum"), ("sort", "t=u&a=.uno%3ASortAscending"),
                                       ("fill", arg(6, "255")), ("cell", arg(7, "x")), ("go to", arg(8, "A1")),
                                       ("F2", "t=k&a=0&b=0&c=%d" % F2))
               if send(b, line)[0] != 400]
    st = req("POST", b + "/client?tpx=512&ttw=7680&x=0&y=0&w=1&h=1", b"", port=port)[0]
    check(j.get("ok") and "kind" not in j and b'data-kind' not in html and not refused and st == 404,
          "spreadsheet: a text refuses a spreadsheet's commands, values, keys and headers %s %s" % (refused, st))
    req("POST", b + "/close", b"", port=port)

    # LibreOffice as on Windows (no changed areas said): a change of a cell
    # repaints all a page shows of the grid, beyond the sheet's size too
    port_d = DEAF_PORT
    LOCKS["realsheetdeaf"] = ""
    b, html = open_editor("realsheetdeaf", p=port_d)
    j = json.loads(req("POST", b + "/load", b"", port=port_d)[2])
    st, j = send(b, *typed("7"), *keys(ENTER), p=port_d)
    if j and not j.get("inval"):
        j = until(b, lambda j: bool(j.get("inval")), p=port_d)
    check(st == 200 and j and j.get("inval") == [0, 0, 1073741823, 1073741823],
          "LibreOffice as on Windows: a change of a cell has the page paint all of the grid it shows %s" % (j or {}).get("inval"))
    req("POST", b + "/close", b"", port=port_d)

    # "+" where LibreOffice adds no sheet the first way (0.30.650; the test
    # build does that, as "+" on the first Windows server did): the worker
    # sees no new sheet, and asks again with a name of its own
    LOCKS["realsheetdeaf"] = ""
    b, html = open_editor("realsheetdeaf", p=port_d)
    req("POST", b + "/load", b"", port=port_d)
    until(b, lambda j: "sheets" in j, p=port_d)
    t0 = time.time()
    st, _ = send(b, arg(10, "0:Budget"), p=port_d)
    dt = time.time() - t0
    j = until(b, lambda j: len(j.get("sheets", [])) == 2, p=port_d)
    log = server_log(tmp)
    check(st == 200 and [s[0] for s in j.get("sheets", [])] == ["Budget", "Sheet2"] and j.get("part") == 1 and
          j.get("unsaved") is True and "new sheet not added" not in log and dt < 5,
          "a new sheet LibreOffice does not add the first way is asked for once more, with the name LibreOffice "
          "would give it, and comes (%.1f s) %s" % (dt, j.get("sheets")))
    req("POST", b + "/close", b"", port=port_d)
    # and where it adds none at all: the page is told the sheets as they
    # are, the log says so with the file's name
    LOCKS["realsheetnone"] = ""
    b, html = open_editor("realsheetnone", p=port_d)
    req("POST", b + "/load", b"", port=port_d)
    until(b, lambda j: "sheets" in j, p=port_d)
    st, _ = send(b, arg(10, "0:No new sheets"), p=port_d)
    j = until(b, lambda j: True, p=port_d)
    log = server_log(tmp)
    check(st == 200 and [s[0] for s in j.get("sheets", [])] == ["No new sheets"] and
          "new sheet not added: Locked.xlsx: LibreOffice added none - asked with its own name, with one of the "
          "worker's and at the end. Is the structure of the workbook protected?" in log,
          "where LibreOffice adds no sheet by any of the three ways, the log says so, with the file's name %s"
          % j.get("sheets"))
    req("POST", b + "/close", b"", port=port_d)

def sheets_checks(tmp, open_editor, send, keys, typed, arg, until, cell_text):
    """A workbook of several sheets, one of them hidden: the page is told
    them; going to one, adding, renaming and deleting one, each by its
    place and its name; what a stale or a hidden one gets; two editors on
    two sheets; and the saved workbook."""
    port = REAL_PORT
    ENTER = 1280
    LOCKS["realsheets3"] = ""
    b, html = open_editor("realsheets3")
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])
    j = until(b, lambda j: "sheets" in j)
    check(j.get("part") == 0 and j.get("sheets") == [["Budget", 0], ["Hidden one", 1], ["Third", 0]] and j.get("addr") == "A1",
          "sheets: the page is told the workbook's sheets, which one is hidden, and which one it shows %s %s"
          % (j.get("part"), j.get("sheets")))
    send(b, arg(9, "2:Third"))
    j = until(b, lambda j: j.get("part") == 2 and j.get("fx") == "t")
    check(j.get("part") == 2 and j.get("fx") == "t" and j.get("unsaved") is not True,
          "sheets: a sheet is gone to by its place and name - its cell A1 is the cursor's - and that changes nothing")
    send(b, arg(9, "0:Wrong name"), arg(9, "1:Hidden one"))
    time.sleep(0.6)
    j = until(b, lambda j: True)
    refused = [v for v in ("a:Budget", "07:Budget", "256:Budget", "0:", "0:a\tb") if send(b, arg(9, v))[0] != 400]
    check(j.get("part") == 2 and not refused,
          "sheets: a place whose sheet has another name, or a hidden sheet, is not gone to; a reference that is none is refused %s"
          % refused)
    # Ctrl+Page Up: the sheet before - the hidden one is passed over
    send(b, "t=k&a=0&b=0&c=%d" % (1030 | 0x2000))
    j = until(b, lambda j: j.get("part") == 0)
    check(j.get("part") == 0, "sheets: Ctrl+Page Up goes to the sheet before, over the hidden one (%s)" % j.get("part"))
    # a new sheet after Third, named by LibreOffice, and shown
    send(b, arg(9, "2:Third"), arg(10, "2:Third"))
    j = until(b, lambda j: len(j.get("sheets", [])) == 4)
    names = [s[0] for s in j.get("sheets", [])]
    check(len(names) == 4 and names[:3] == ["Budget", "Hidden one", "Third"] and names[3] not in names[:3] and j.get("part") == 3
          and j.get("unsaved") is True,
          "sheets: a new sheet comes after the one named, with a name of its own, and is shown %s" % names)
    send(b, arg(11, "Plan 2027"))
    j = until(b, lambda j: [s[0] for s in j.get("sheets", [])][3:] == ["Plan 2027"])
    refused = [v for v in ("a:b", "x" * 32, "'quoted'", "", "a/b", "a[1]", "q?", "back\\slash", "tab\there")
               if send(b, arg(11, v))[0] != 400]
    check([s[0] for s in j.get("sheets", [])] == ["Budget", "Hidden one", "Third", "Plan 2027"] and not refused,
          "sheets: the sheet shown is renamed; a name Excel would not take is refused %s" % refused)
    send(b, *typed("42"), *keys(ENTER))
    send(b, arg(12, "3:Plan 2027"))
    j = until(b, lambda j: len(j.get("sheets", [])) == 3)
    check([s[0] for s in j.get("sheets", [])] == ["Budget", "Hidden one", "Third"] and j.get("part") in (0, 2),
          "sheets: a sheet is deleted by its place and name, and another one is shown %s %s" % (j.get("sheets"), j.get("part")))
    send(b, "t=u&a=.uno%3AUndo")
    j = until(b, lambda j: len(j.get("sheets", [])) == 4)
    check([s[0] for s in j.get("sheets", [])][3:] == ["Plan 2027"], "sheets: Undo brings a deleted sheet back")
    # a second editor, on another sheet: each types into its own
    b2, _ = open_editor("realsheets3")
    j2 = json.loads(req("POST", b2 + "/load", b"", port=port)[2])
    send(b, arg(9, "0:Budget"), arg(8, "C1"), *typed("from one"), *keys(ENTER))
    send(b2, arg(9, "2:Third"), arg(8, "C1"), arg(7, "=Budget!B2*3"))
    jb = until(b, lambda j: j.get("part") == 0 and j.get("addr") == "C2")
    jb2 = until(b2, lambda j: j.get("part") == 2 and j.get("fx") == "=Budget!B2*3")
    v2 = cell_text_of(b2)
    check(j2.get("ok") and jb.get("part") == 0 and jb2.get("part") == 2 and v2.strip() == "30",
          "sheets: two editors on two sheets - each is on its own, and a formula on one reads the other (%r)" % v2)
    check(jb.get("people") == [{"n": "Test User", "c": 0, "me": True}] and jb2_people(b2),
          "sheets: who is editing - the same user in two editors is listed once, and is \"me\" in both %s"
          % jb.get("people"))
    st, h, body = req("POST", b + "/save", b"", port=port)
    saved = puts.get("realsheets3", b"")
    got = xlsx_sheets(saved) if saved[:2] == b"PK" else []
    by = {n: (s, c) for n, s, c in got}
    check(st == 200 and [n for n, s, c in got] == ["Budget", "Hidden one", "Third", "Plan 2027"]
          and by["Hidden one"][0] == "hidden" and by["Budget"][1].get("C1", (None,))[0] == "from one"
          and by["Third"][1].get("C1", (None, None))[1] == "Budget!B2*3" and by["Plan 2027"][1].get("A1", (None,))[0] == "42",
          "sheets: the saved workbook has the four sheets in their order, the hidden one hidden, and what each editor did "
          "%s" % [(n, s, sorted(c.items())[:3]) for n, s, c in got])
    req("POST", b2 + "/close", b"", port=port)
    req("POST", b + "/close", b"", port=port)
    check(LOCKS.get("realsheets3") == "", "sheets: the lock is given back when both have left")

    # going from sheet to sheet changes nothing, and nothing is written back
    LOCKS["realsheetsnav"] = ""
    b, _ = open_editor("realsheetsnav")
    json.loads(req("POST", b + "/load", b"", port=port)[2])
    send(b, arg(9, "1:Two"), "t=k&a=0&b=0&c=%d" % (1030 | 0x2000), "t=k&a=0&b=0&c=%d" % (1031 | 0x2000))
    j = until(b, lambda j: j.get("part") == 1)
    req("POST", b + "/close", b"", port=port)
    check(j.get("part") == 1 and j.get("unsaved") is not True and "realsheetsnav" not in puts,
          "sheets: going from sheet to sheet leaves the workbook unchanged")
    # the last sheet shown is not deleted
    LOCKS["realsheetslast"] = ""
    b, _ = open_editor("realsheetslast")
    json.loads(req("POST", b + "/load", b"", port=port)[2])
    send(b, arg(12, "0:Shown"))
    time.sleep(0.8)
    j = until(b, lambda j: "sheets" in j)
    req("POST", b + "/close", b"", port=port)
    check(j.get("sheets") == [["Shown", 0], ["Kept back", 1]],
          "sheets: the last sheet shown is not deleted, though a hidden one is left %s" % j.get("sheets"))

def cell_text_of(b):
    return req("GET", b + "/seltext", port=REAL_PORT)[2].decode("utf-8")

def reading_checks(tmp):
    """The reading view (0.30.600): a text that is viewed is shown by a
    LibreOffice of the service's, as the editor shows it, and nothing of an
    editor's reaches it; Print is the PDF. Against the real worker."""
    port = READ_PORT
    data = os.path.join(tmp, "data-read").encode()

    def workers():
        # the workers of this server's documents: their profile is in its
        # data directory - started for the document or warm (serving_workers)
        return len(serving_workers(data))

    def workers_become(n, secs=15):
        t0 = time.time()
        while workers() != n and time.time() - t0 < secs:
            time.sleep(0.2)
        return workers()

    def frame(fid, mode="view", extra_q=""):
        q = "WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe="") + extra_q
        form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
        return req("POST", "/oo/%s?%s" % (mode, q), form, {"Content-Type": "application/x-www-form-urlencoded"},
                   port=port)

    def sid_of(html):
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        return m.group(1).decode() if m else None

    def call(method, sid, verb, body=b""):
        if method == "POST":
            return req("POST", "/oo/s/%s/%s" % (sid, verb), body, {"Content-Type": "application/x-www-form-urlencoded"},
                       port=port)
        return req(method, "/oo/s/%s/%s" % (sid, verb), port=port)

    def load(sid):
        st, _, b = call("POST", sid, "load")
        try:
            return st, json.loads(b)
        except ValueError:
            return st, None

    def reader(fid, mode="view"):
        st, h, html = frame(fid, mode)
        sid = sid_of(html)
        return st, h, html, sid

    # ---- the page
    st, h, html, sid = reader("readtext")
    check(st == 200 and sid and b'<body class="frame edit read"' in html and b'data-mode="read"' in html and
          b"<iframe" not in html and b'id="keys"' not in html and b'id="b-save"' not in html and
          b"Reading &lt;3&gt;.docx" in html and b"/editor.js" in html,
          "a text that is viewed has the reading view: the editor's page, read-only - no field for text, no Save, "
          "no PDF in a frame")
    check(('<a class="print" href="/oo/s/%s/view.pdf" target="_blank"' % sid).encode() in html and
          b">Print</a>" in html and b"Edit in browser" not in html and b'class="close"' in html,
          "its bar has Print, a link to the PDF in a tab of its own, and Close - no \"Edit in browser\" for a "
          "user who may not write")
    csp = h.get("Content-Security-Policy", "")
    check("script-src 'self'" in csp and "frame-ancestors 'self'" in csp, "the editor's CSP: its own script, no other")
    del wopi_seen[:]
    before = workers()
    t0 = time.time()
    st, j = load(sid)
    dt = time.time() - t0
    check(st == 200 and j and j.get("ok") is True and j.get("w", 0) > 0 and j.get("h", 0) > 0 and "kind" not in j and
          workers() == before + 1,
          "load: LibreOffice opens the text for this reader (%.1f s) %s" % (dt, j))
    posts = [f for m, f, _ in wopi_seen if m == "POST" and f == "readtext"]
    gets = [f for m, f, _ in wopi_seen if m == "GET" and f == "readtext"]
    check(not posts and gets, "... without a lock or anything else that writes: no POST to the host %s" % posts)
    st, _, b = call("GET", sid, "pages")
    pj = json.loads(b) if st == 200 else {}
    p = pj.get("p", [])
    check(st == 200 and len(p) == 12 and all(v > 0 for v in p[2::4] + p[3::4]) and p[1] < p[5] < p[9] and
          p[9] + p[11] <= j["h"] + 2000,
          "pages: where the three pages are, one below the other, in twips %s" % p)
    st, _, tile = call("GET", sid, "tile?part=0&x=0&y=0&tw=7680&th=7680&cw=512&ch=512")
    ink = sum(1 for i in range(0, len(tile), 4) if tile[i] < 128) if st == 200 else 0
    check(st == 200 and len(tile) == 512 * 512 * 4 and ink > 50,
          "a tile is painted by LibreOffice, with the text on it (%d dark pixels)" % ink)
    st, _, b = call("GET", sid, "events?vs=0")
    ev = json.loads(b) if st == 200 else {}
    check(st == 200 and "gen" in ev and "unsaved" not in ev and ev.get("doc", [0])[0] > 0,
          "the poll: the size of the document, nothing unsaved %s" % str(ev)[:120])
    refused = []
    for method, verb, body in (("POST", "paste?vs=0", b"text=Hacked"), ("GET", "lists", b""), ("POST", "save", b""),
                               ("POST", "client?tpx=256&ttw=3840&x=0&y=0&w=100&h=100", b"")):
        st, _, _ = call(method, sid, verb, body)
        refused.append(st)
    check(refused == [404] * 4 and workers() == before + 1,
          "paste, the lists, save and a spreadsheet's area do not exist for a reading view %s" % refused)
    # input: what selects, and nothing else - not a character, not the
    # mouse, not a command that changes the text, not a value, not a key
    # that moves the cursor without selecting
    refused = []
    for line in (b"t=k&a=0&b=65&c=0", b"t=m&a=0&b=2000&c=2000&d=1&e=1&f=0", b"t=u&a=.uno%3ABold",
                 b"t=a&a=1&b=Arial", b"t=k&a=0&b=0&c=1024", b"t=k&a=0&b=0&c=1283",
                 b"t=s&a=3&b=10&c=10", b"t=s&a=2&b=10", b"t=u&a=.uno%3ASelectAll\nt=k&a=0&b=88&c=0"):
        st, _, _ = call("POST", sid, "input?vs=0", line)
        refused.append(st)
    check(refused == [400] * 9, "typing, the mouse, a command, a value, a key that moves without Shift, Backspace, "
                                "a selection of a kind or with a point that is none - and a request with one of them "
                                "among selecting lines - are refused %s" % refused)
    # the text selected without the mouse, and copied
    x0, y0 = p[0] + 1440 + 10, p[1] + 1440 + 120
    st1, _, _ = call("POST", sid, "input?vs=0", ("t=s&a=2&b=%d&c=%d\nt=s&a=1&b=%d&c=%d" % (x0, y0, x0 + 900, y0)).encode())
    st2, _, part = call("GET", sid, "seltext")
    st3, _, _ = call("POST", sid, "input?vs=0", ("t=s&a=2&b=%d&c=%d\nt=u&a=.uno%%3ASelectWord" % (x0 + 300, y0)).encode())
    st4, _, word = call("GET", sid, "seltext")
    st5, _, _ = call("POST", sid, "input?vs=0", b"t=u&a=.uno%3ASelectSentence\nt=k&a=0&b=0&c=" + str(1024 | 0x1000).encode())
    st6, _, more = call("GET", sid, "seltext")
    st7, _, ev = call("POST", sid, "input?vs=0", b"t=u&a=.uno%3ASelectAll")
    st8, _, alltext = call("GET", sid, "seltext")
    evj = json.loads(ev) if st7 == 200 else {}
    check([st1, st2, st3, st4, st5, st6, st7, st8] == [200] * 8 and part.startswith(b"Page 1 te") and word == b"Page" and
          more.startswith(b"Page 1 text\n") and all(b"Page %d text" % i in alltext for i in (1, 2, 3)) and
          "unsaved" not in evj and evj.get("sel"),
          "a reading view selects text - from a point to a point, a word, a sentence, with Shift and a key, all of it "
          "- and copies it, and the document stays unchanged %s" % [part[:20], word, more[:20], alltext[:40]])
    t0 = time.time()
    st, h, pdf = call("GET", sid, "view.pdf")
    txt = pdf_text(pdf) if st == 200 else ""
    check(st == 200 and h.get("Content-Type") == "application/pdf" and "Page 1 text" in txt and "Page 3 text" in txt,
          "Print: the PDF of the document (%.1f s)" % (time.time() - t0))
    st, _, fp = call("GET", sid, "pdfview")
    check(st == 200 and ('<iframe src="/oo/s/%s/view.pdf"' % sid).encode() in fp and b"data-mode" not in fp,
          "pdfview: the PDF view of the same session, which the page turns into where it cannot show the text")
    # a second reader of the same version: the same LibreOffice, a view of his own
    st, _, _, sid2 = reader("readtext")
    st2, j2 = load(sid2)
    check(st2 == 200 and j2 and j2.get("ok") and j2.get("view") != j.get("view") and workers() == before + 1,
          "a second reader of the same version shares the LibreOffice, with a view of his own %s" % j2)
    # the file changes: whoever opens it now reads the new version
    FILES["readtext"]["version"] = 2
    st, _, _, sid3 = reader("readtext")
    st3, j3 = load(sid3)
    check(st3 == 200 and j3 and j3.get("ok") and workers() == before + 2,
          "a reader of a newer version has a LibreOffice of his own %s" % j3)
    # two loads of one session at once: one after the other, the second
    # finds the session attached - one view, one reference
    _, _, _, sid4 = reader("readtext")
    got = []
    ts = [threading.Thread(target=lambda: got.append(load(sid4))) for _ in range(2)]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    check(len(got) == 2 and all(st_ == 200 and j_ and j_.get("ok") for st_, j_ in got) and
          got[0][1].get("view") == got[1][1].get("view") and workers() == before + 2,
          "two loads of one reading view at once: both answered, with the same view %s" % [j_ for _, j_ in got])
    for s_ in (sid, sid2, sid3, sid4):
        call("POST", s_, "close")
    n = workers_become(before)
    log = server_log(tmp)
    check(n == before and "reading ended: Reading <3>.docx" in log,
          "closed by its last reader, the document's LibreOffice ends, and the log says \"reading ended\" (%d left)" % n)
    st, _, _ = call("GET", sid, "events?vs=0")
    check(st == 404, "a closed reading view's session has no document any more (%d)" % st)

    # the limit: three texts at once on this server, then the PDF
    sids = []
    for fid in ("readtext", "readrtf", "readnover"):
        _, _, _, s_ = reader(fid)
        sids.append((s_, load(s_)))
    st, _, pj2 = call("GET", sids[1][0], "pages")
    rtf_pages = len(json.loads(pj2).get("p", [])) // 4 if st == 200 else -1
    check(all(st_ == 200 and j_ and j_.get("ok") for _, (st_, j_) in sids) and rtf_pages == 1 and
          workers() == before + 3,
          "a .docx, an .rtf - a format that is not edited - and a text whose host names no version are read "
          "(%s, %d page of the RTF)" % ([j_ for _, (_, j_) in sids], rtf_pages))
    _, _, _, s4 = reader("readlimit")
    st, j4 = load(s4)
    log = server_log(tmp)
    check(st == 200 and j4 == {"ok": False, "why": "full"} and workers() == before + 3 and
          "reading view not opened, the PDF view is shown: One too many.docx: as many documents as "
          "ReadingViewDocuments allows are open in the reading view already" in log,
          "a fourth text is refused (ReadingViewDocuments 3), and the log says so with its name %s" % j4)
    st, _, fp = call("GET", s4, "pdfview")
    st2, _, pdf = call("GET", s4, "view.pdf")
    check(st == 200 and b"<iframe" in fp and st2 == 200 and pdf.startswith(b"%PDF-"),
          "... its page turns into the PDF view, which works")
    for s_, _ in sids:
        call("POST", s_, "close")
    call("POST", s4, "close")
    workers_become(before)
    # no version: nothing says two readers see the same file
    _, _, _, a = reader("readnover")
    _, _, _, b_ = reader("readnover")
    ja, jb = load(a)[1], load(b_)[1]
    check(ja and ja.get("ok") and jb and jb.get("ok") and workers() == before + 2,
          "where the host names no version, every reader has a LibreOffice of his own (%d)" % (workers() - before))
    call("POST", a, "close")
    call("POST", b_, "close")
    workers_become(before)
    # what LibreOffice finds is not a text: not shown here, and the log says why
    _, _, _, s_ = reader("readkind")
    st, jk = load(s_)
    log = server_log(tmp)
    check(st == 200 and jk == {"ok": False, "why": "kind"} and
          "reading view not opened, the PDF view is shown: The file is not what its name says" in log,
          "a workbook named .docx is not read as a text %s" % jk)
    call("POST", s_, "close")

    # where the reading view is not: embedded, a workbook, a file the host
    # restricts
    st, _, html = frame("readtext", extra_q="&embed=1")
    check(st == 200 and b"<iframe" in html and b"data-mode" not in html, "an embedded view stays the PDF")
    st, _, html = frame("readbook", extra_q="&embed=1")
    check(st == 200 and b"<iframe" in html and b"data-mode" not in html,
          "an embedded workbook stays the PDF (book_read_checks has the reading view of one)")
    st, _, html = frame("readsecret")
    check(st == 403, "a document whose host forbids printing is still refused (%d)" % st)
    # asked to edit what the user may not change: the reading view, saying why
    st, _, html, s_ = reader("readtext", mode="edit")
    check(st == 200 and b'data-mode="read"' in html and
          b'<span class="note">Read-only: the document library does not let you change this file' in html,
          "an edit launch that may not edit is the reading view, with the reason in its bar")
    st, _, html, s2_ = reader("readedit")
    check(st == 200 and b'data-mode="read"' in html and
          ('<a class="edit" href="http://127.0.0.1:%d/library/edit?doc=readedit" target="_top"' % MOCK_PORT).encode() in html,
          "a text the user may edit: \"Edit in browser\" in the reading view's bar")
    for s_x in (s_, s2_):
        call("POST", s_x, "close")


def leave_page(pg, port):
    """The session of a page of the reading view (or a meeting) closed, as
    the page does when it is left (pagehide) - which a browser context
    that is closed does not always get to: a document left open counts
    against ReadingViewDocuments of the server, and a later test would
    find its reading view full."""
    try:
        sid = pg.evaluate("document.body.dataset.sid")
    except Exception:
        sid = None
    if not sid:
        m = re.search(r"/oo/s/([A-Za-z0-9_-]{43})/", pg.url)
        sid = m.group(1) if m else None
    if sid:
        req("POST", "/oo/s/%s/close" % sid, b"", {"Content-Type": "application/x-www-form-urlencoded"}, port=port)


def slides_checks(tmp):
    """Presentations (0.30.640): viewed a slide at a time, painted by a
    LibreOffice of the service's - in the reading view, and in a meeting of
    Skype for Business, whose client shows a presentation as HTML5 and no
    PDF. The readers of a presentation share one LibreOffice and one view
    of it. Against the real worker."""
    port = READ_PORT
    data = os.path.join(tmp, "data-read").encode()
    FILES["deck"] = {"name": "Deck.pptx", "content": DECK}

    def workers():
        return len(serving_workers(data))

    def workers_become(n, secs=15):
        t0 = time.time()
        while workers() != n and time.time() - t0 < secs:
            time.sleep(0.2)
        return workers()

    def frame(fid, mode="view"):
        q = "WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe="")
        form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
        st, h, html = req("POST", "/oo/%s?%s" % (mode, q), form, {"Content-Type": "application/x-www-form-urlencoded"},
                          port=port)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        return st, h, html, (m.group(1).decode() if m else None)

    def call(method, sid, verb, body=b""):
        if method == "POST":
            return req("POST", "/oo/s/%s/%s" % (sid, verb), body, {"Content-Type": "application/x-www-form-urlencoded"},
                       port=port)
        return req(method, "/oo/s/%s/%s" % (sid, verb), port=port)

    def load(sid):
        st, _, b = call("POST", sid, "load")
        try:
            return st, json.loads(b)
        except ValueError:
            return st, None

    def near(a, b):
        return a is not None and all(abs(x - y) <= 6 for x, y in zip(a, b))

    print("== presentations: the reading view of slides, and the meeting in HTML5")
    st, h, html, sid = frame("deck")
    check(st == 200 and sid and b'<body class="frame edit read slides"' in html and b'data-kind="slides"' in html and
          b'data-mode="read"' in html and ('<script src="/oo/static/%s/slides.js" defer>' % VER).encode() in html and
          b'id="thumbs"' in html and b'<canvas id="slide"' in html and b"<iframe" not in html and
          b"/editor.js" not in html and b'id="ribbon"' not in html,
          "a presentation that is viewed has the reading view of slides: the slides beside the slide, slides.js, "
          "no PDF in a frame")
    check(h.get("X-UA-Compatible") == "IE=edge" and b'<meta http-equiv="X-UA-Compatible" content="IE=edge">' in html,
          "... and asks Internet Explorer's engine for its newest mode, in the header and in the page")
    check(('<a class="print" href="/oo/s/%s/view.pdf" target="_blank"' % sid).encode() in html,
          "its bar has Print, the PDF")
    before = workers()
    st, j = load(sid)
    w, hh = (j or {}).get("w", 0), (j or {}).get("h", 0)
    check(st == 200 and j and j.get("ok") is True and j.get("kind") == "slides" and j.get("parts") == 3 and
          abs(w - 19200) <= 20 and abs(hh - 10800) <= 20 and workers() == before + 1,
          "load: LibreOffice opens the presentation - three slides of 16:9, in twips %s" % j)

    def middle(s, part):
        # the slide, 64 by 36 pixels: the pixel in the middle of its lower
        # half is the slide's background (the title is above it)
        st, _, t = call("GET", s, "tile?part=%d&x=0&y=0&tw=%d&th=%d&cw=64&ch=36" % (part, w, hh))
        if st != 200 or len(t) != 64 * 36 * 4:
            return None
        i = (27 * 64 + 32) * 4
        return tuple(t[i:i + 3])
    colours = [middle(sid, k) for k in range(3)]
    check(all(near(c, DECK_COLOURS[k]) for k, c in enumerate(colours)),
          "each slide is painted as the part it is, on its own colour %s" % colours)
    st, _, z = call("GET", sid, "tile?part=1&x=0&y=0&tw=%d&th=%d&cw=64&ch=36&z=0" % (w, hh))
    check(st == 200 and z[:1] == b"\x02" and z[9] == 1 and len(z) < 64 * 36 * 4,
          "... and in bands, packed, as slides.js asks for it (%d bytes)" % len(z))
    st, _, t = call("GET", sid, "tile?part=0&x=%d&y=0&tw=7680&th=7680&cw=64&ch=64" % w)
    check(st == 200 and len(t) == 64 * 64 * 4 and all(t[i] == 0 for i in range(3, len(t), 4)),
          "what lies beside the slide is transparent, not black")
    st, _, _ = call("GET", sid, "tile?part=3&x=0&y=0&tw=%d&th=%d&cw=64&ch=36" % (w, hh))
    st2 = call("GET", sid, "events")[0]
    check(st == 500 and st2 == 200 and workers() == before + 1,
          "a slide beyond the last is refused, and LibreOffice goes on (%d, %d)" % (st, st2))
    refused = [call("GET", sid, "pages")[0], call("POST", sid, "input?vs=0", b"t=s&a=2&b=10&c=10")[0],
               call("GET", sid, "seltext")[0], call("POST", sid, "save")[0]]
    check(refused == [404] * 4, "a reader of a presentation sends nothing to its view: no pages, no input, no "
                                "selection, no save %s" % refused)
    # more readers, and a meeting: one LibreOffice, one view for all of them
    _, _, _, sid2 = frame("deck")
    st2, j2 = load(sid2)
    check(st2 == 200 and j2 and j2.get("ok") and j2.get("view") == j.get("view") and workers() == before + 1,
          "a second reader shares the LibreOffice and its view %s" % j2)
    st, h, htmlP, sidP = frame("deck", "present")
    check(st == 200 and sidP and b'<body class="frame edit read slides bcast"' in htmlP and
          b'data-role="presenter"' in htmlP and b"data-pdf" not in htmlP and
          ('<script src="/oo/static/%s/slides.js" defer>' % VER).encode() in htmlP and b"<iframe" not in htmlP and
          b'<canvas id="slide"' in htmlP and h.get("X-UA-Compatible") == "IE=edge" and
          b'<meta http-equiv="X-UA-Compatible" content="IE=edge">' in htmlP,
          "the presenter's page in a meeting: the slides on a canvas, slides.js, Internet Explorer's newest mode - "
          "no PDF")
    check("frame-src 'self'" in h.get("Content-Security-Policy", ""),
          "... with frame-src 'self' for the PDF, where the presentation cannot be opened")
    st, h, htmlA, sidA = frame("deck", "attend")
    check(st == 200 and sidA and b'data-role="attendee"' in htmlA, "the attendee's page")
    (stP, jP), (stA, jA) = load(sidP), load(sidA)
    check(stP == 200 and jP and jP.get("ok") and jP.get("view") == j.get("view") and
          stA == 200 and jA and jA.get("ok") and jA.get("view") == j.get("view") and workers() == before + 1,
          "presenter and attendee are readers of the same presentation: the same LibreOffice, the same view")
    check(near(middle(sidA, 2), DECK_COLOURS[2]), "an attendee is given the slides")
    s0 = json.loads(call("GET", sidA, "state")[2])
    okP = json.loads(call("POST", sidP, "slide?n=3")[2]).get("ok")
    okA = json.loads(call("POST", sidA, "slide?n=2")[2]).get("ok")
    s1 = json.loads(call("GET", sidA, "state")[2])
    sP = json.loads(call("GET", sidP, "state")[2])
    check(s0.get("slide") == 1 and okP is True and okA is False and s1.get("slide") == 3 and
          s1.get("gen") > s0.get("gen") and s1.get("presenter") is False and sP.get("presenter") is True,
          "the presenter shows slide 3, the attendee is told so and may not change it %s" % [s0, s1, sP])
    st = [call("GET", sidA, "state")[0] for _ in range(5)]
    log = server_log(tmp)
    check(st == [200] * 5 and "/state" not in "".join(l for l in log.splitlines() if sidA[:8] in l),
          "an attendee's questions are counted, not logged one by one")
    # one leaves: the view stays for the others
    call("POST", sid, "close")
    check(near(middle(sid2, 0), DECK_COLOURS[0]) and workers() == before + 1,
          "a reader who leaves does not close the view the others see")
    for s_ in (sid2, sidP, sidA):
        call("POST", s_, "close")
    n = workers_become(before)
    log = server_log(tmp)
    check(n == before and "reading ended: Deck.pptx" in log,
          "closed by the last of them, the presentation's LibreOffice ends (%d left)" % n)


def slides_browser_checks():
    """Presentations in Chromium (0.30.640): the reading view shows a slide
    at a time and goes from slide to slide by the keys, the buttons and the
    small pictures, has a slide show and Print; in a meeting the attendee's
    page follows the presenter's; where the presentation cannot be opened,
    the reading view turns into the PDF view and the meeting's page shows
    the PDF. (slides.js is written for Internet Explorer's engine as well,
    which Chromium is not: check_es5.py sees to the language.)"""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - skipped")
        return
    print("== presentations in Chromium")
    FILES["deck"] = {"name": "Deck.pptx", "content": DECK}
    FILES["decknot"] = {"name": "Not slides.pptx", "content": HELLO}

    def near(a, b):
        return a is not None and len(a) >= 3 and all(abs(x - y) <= 8 for x, y in zip(a, b))

    with sync_playwright() as p:
        b = p.chromium.launch()

        def open_page(fid, mode="view", before=None):
            """before(page): called before the page is loaded, to route
            what it will ask"""
            global EDIT_HOST_PAGE
            EDIT_HOST_PAGE = ("""<!DOCTYPE html><html><body><form id="f" method="post" action="http://127.0.0.1:%d/oo/%s?WOPISrc=%s">
<input type="hidden" name="access_token" value="%s"><input type="hidden" name="access_token_ttl" value="0"></form>
<script>document.getElementById('f').submit();</script></body></html>"""
                              % (READ_PORT, mode, urllib.parse.quote(wopisrc(fid), safe=""), TOKEN))
            c = b.new_context(viewport={"width": 1280, "height": 800})
            pg = c.new_page()
            errs, asked = [], []
            pg.on("pageerror", lambda e: errs.append(str(e)))
            c.on("request", lambda r: asked.append(r.url.split("/oo/s/")[-1][44:].split("?")[0]) if "/oo/s/" in r.url
                 else None)
            if before:
                before(pg)
            pg.goto("http://127.0.0.1:%d/edithost.html" % MOCK_PORT)
            pg.wait_for_url("**/oo/%s**" % mode, timeout=15000)
            return c, pg, errs, asked

        def wait_for(pg, pred, secs=15):
            t0 = time.time()
            while not pred() and time.time() - t0 < secs:
                pg.wait_for_timeout(100)
            return pred()

        # the pixel in the middle of the lower half of the slide shown, as
        # it is on the canvas
        PIXEL = """() => { var c = document.getElementById('slide');
            if (!c || c.hidden || !c.width) return null;
            return Array.prototype.slice.call(c.getContext('2d').getImageData(c.width >> 1, (c.height * 3) >> 2, 1, 1).data); }"""
        THUMBS = """() => Array.prototype.map.call(document.querySelectorAll('#thumbs .thumb canvas'), function (c) {
            return Array.prototype.slice.call(c.getContext('2d').getImageData(c.width >> 1, (c.height * 3) >> 2, 1, 1).data); })"""
        count = lambda pg: pg.evaluate("document.getElementById('s-slide').textContent")
        try:
            c, pg, errs, asked = open_page("deck")
            first = wait_for(pg, lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[0])) and count(pg) == "Slide 1 of 3"
            thumbs = wait_for(pg, lambda: all(near(t, DECK_COLOURS[k]) for k, t in enumerate(pg.evaluate(THUMBS))) and
                              len(pg.evaluate(THUMBS)) == 3)
            geo = pg.evaluate("""() => { var c = document.getElementById('slide'), s = document.getElementById('stage');
                var r = c.getBoundingClientRect(), q = s.getBoundingClientRect();
                return [Math.round(r.width), Math.round(r.height), Math.round(r.left - q.left), Math.round(q.right - r.right),
                        Math.round(r.top - q.top), Math.round(q.bottom - r.bottom)]; }""")
            check(first and thumbs and abs(geo[0] / geo[1] - 16 / 9) < 0.02 and
                  (min(geo[2], geo[3]) >= 15 and abs(geo[2] - geo[3]) <= 1 or min(geo[4], geo[5]) >= 15 and
                   abs(geo[4] - geo[5]) <= 1),
                  "the reading view shows the first slide, fitted into the window and in its middle, and the three "
                  "slides beside it %s" % geo)
            pg.keyboard.press("ArrowRight")
            second = wait_for(pg, lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[1])) and count(pg) == "Slide 2 of 3"
            marked = pg.evaluate("document.querySelector('#thumbs .thumb.on').title")
            pg.click("#thumbs .thumb:nth-child(3)")
            third = wait_for(pg, lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[2])) and count(pg) == "Slide 3 of 3"
            next_off = pg.evaluate("document.getElementById('b-next').disabled")
            pg.keyboard.press("ArrowRight")
            pg.wait_for_timeout(300)
            stays = count(pg) == "Slide 3 of 3"
            pg.keyboard.press("Home")
            home = wait_for(pg, lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[0]))
            pg.click("#b-next")
            button = wait_for(pg, lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[1]))
            pg.keyboard.press("PageUp")
            back = wait_for(pg, lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[0]))
            check(second and marked == "Slide 2" and third and next_off and stays and home and button and back,
                  "the arrows, a small picture, Home, the button and Page Up go from slide to slide, and past the "
                  "last there is none %s" % [second, marked, third, next_off, stays, home, button, back])
            pg.click("#b-show")
            pg.wait_for_timeout(500)
            show = pg.evaluate("""() => { var s = document.getElementById('stage').getBoundingClientRect(),
                c = document.getElementById('slide').getBoundingClientRect();
                return [document.body.className.indexOf(' show') >= 0, Math.round(s.width), Math.round(s.height),
                        Math.round(c.width), getComputedStyle(document.getElementById('stage')).backgroundColor]; }""")
            shown = wait_for(pg, lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[0]))
            pg.mouse.click(640, 400)
            clicked = wait_for(pg, lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[1]))
            pg.keyboard.press("Escape")
            pg.wait_for_timeout(500)
            if pg.evaluate("document.body.className.indexOf(' show') >= 0"):
                pg.keyboard.press("Escape")
                pg.wait_for_timeout(300)
            left = pg.evaluate("document.body.className.indexOf(' show') < 0")
            check(show[0] and show[1] == 1280 and show[2] == 800 and show[3] == 1280 and show[4] == "rgb(0, 0, 0)" and
                  shown and clicked and left,
                  "Slide show: the slide on the whole window, on black, a click goes on, Esc ends it %s" % show)
            with c.expect_page(timeout=10000) as pi:
                pg.keyboard.press("Control+p")
            printed = wait_for(pg, lambda: "view.pdf" in asked)
            pi.value.close()
            check(printed, "Ctrl+P opens the PDF, to print, in a tab of its own")
            check(not errs and not [a for a in asked if a in ("input", "pages", "seltext", "paste", "save")] and
                  "tile" in asked and "load" in asked,
                  "no error on the page, and it asks for slides and for nothing that reaches the view %s" %
                  (errs[:2] + sorted(set(asked))))
            leave_page(pg, READ_PORT)
            c.close()
        except Exception as e:
            check(False, "the reading view of a presentation in Chromium: %s" % str(e)[:300])
        # a slide the server does not paint (1.0.1650): the page stops
        # asking after twenty-one times, and asks again when somebody
        # comes to the slide - up to 1.0.1640 the slide kept its hole and
        # its small picture stayed empty until the window changed its size
        try:
            c, pg, errs, asked = open_page("deck")
            busy = []
            pg.route(re.compile(r"/tile\?part=1&"), lambda r: (busy.append(r.request.url.split("tile?")[1]),
                                                                  r.fulfill(status=503, body="busy")))
            first = wait_for(pg, lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[0]))
            # every tile of slide 2 - the slide's and its small picture's - is
            # asked for 21 times, longer apart every time: some 50 seconds
            tiles = lambda: len(set(busy))
            wait_for(pg, lambda: tiles() > 0 and len(busy) >= 21 * tiles(), 90)
            pg.wait_for_timeout(4000)
            gave_up = len(busy) == 21 * tiles() and tiles() >= 2
            pg.unroute(re.compile(r"/tile\?part=1&"))
            pg.keyboard.press("ArrowRight")
            again = wait_for(pg, lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[1]))
            small = wait_for(pg, lambda: near(pg.evaluate(THUMBS)[1], DECK_COLOURS[1]))
            check(first and gave_up and again and small and not errs,
                  "a slide the server did not paint is asked for 21 times a tile and then left - and asked for "
                  "again, with its small picture, when somebody comes to it %s" %
                  [first, len(busy), tiles(), again, small, errs[:1]])
            leave_page(pg, READ_PORT)
            c.close()
        except Exception as e:
            check(False, "a slide the server does not paint, in Chromium: %s" % str(e)[:300])
        # a meeting: the attendee follows the presenter
        try:
            cP, pP, errsP, askedP = open_page("deck", "present")
            okP = wait_for(pP, lambda: near(pP.evaluate(PIXEL), DECK_COLOURS[0]))
            cA, pA, errsA, askedA = open_page("deck", "attend")
            okA = wait_for(pA, lambda: near(pA.evaluate(PIXEL), DECK_COLOURS[0]))
            att = pA.evaluate("""() => [document.getElementById('thumbs').hidden,
                getComputedStyle(document.querySelector('#bar .nav')).display,
                document.getElementById('status').textContent]""")
            pP.keyboard.press("ArrowRight")
            pP.keyboard.press("ArrowRight")
            followed = wait_for(pA, lambda: near(pA.evaluate(PIXEL), DECK_COLOURS[2]) and count(pA) == "Slide 3 of 3")
            pA.keyboard.press("ArrowLeft")
            pA.wait_for_timeout(2000)
            kept = near(pA.evaluate(PIXEL), DECK_COLOURS[2])
            pP.keyboard.press("Home")
            back = wait_for(pA, lambda: near(pA.evaluate(PIXEL), DECK_COLOURS[0]))
            check(okP and okA and att == [True, "none", "Following the presenter"] and followed and kept and back and
                  not errsP and not errsA,
                  "in a meeting the attendee sees the slides on a canvas and follows the presenter - on and back - "
                  "and has nothing to click %s" % [okP, okA, att, followed, kept, back, (errsP + errsA)[:2]])
            # the presenter's word does not reach the server (1.0.1650): it is
            # said again until it does - up to 1.0.1640 it was dropped, and
            # the attendees stayed on the slide before
            lost = []

            def lose(route):
                if len(lost) < 2:
                    lost.append(route.request.url)
                    route.fulfill(status=503, body="busy")
                else:
                    route.continue_()
            pP.route(re.compile(r"/slide\?n="), lose)
            pP.keyboard.press("ArrowRight")
            retold = wait_for(pA, lambda: near(pA.evaluate(PIXEL), DECK_COLOURS[1]) and count(pA) == "Slide 2 of 3", 20)
            pP.unroute(re.compile(r"/slide\?n="))
            check(len(lost) == 2 and retold,
                  "a slide the server was not told (a busy proxy answered twice) is told again, and the attendee "
                  "comes to it %s" % [len(lost), retold])
            # the presenter's page loaded again goes on where the show is
            pP.keyboard.press("End")
            wait_for(pA, lambda: near(pA.evaluate(PIXEL), DECK_COLOURS[2]))
            leave_page(pP, READ_PORT)
            cP.close()
            cP, pP, errsP, _ = open_page("deck", "present")
            again = wait_for(pP, lambda: near(pP.evaluate(PIXEL), DECK_COLOURS[2]) and count(pP) == "Slide 3 of 3")
            pA.wait_for_timeout(2000)
            check(again and near(pA.evaluate(PIXEL), DECK_COLOURS[2]),
                  "a presenter who opens the page again goes on at the slide shown, and the attendees stay there")
            leave_page(pP, READ_PORT)
            cP.close()
            # ... and one who goes to a slide before the page has learnt where
            # the show is (1.0.1660: on a busy server that answer takes a
            # moment) stays there - up to 1.0.1650 the answer, when it came,
            # took the presenter and the attendees back to where the show was
            held = []
            cP, pP, errsP, _ = open_page("deck", "present", before=lambda pg: pg.route(
                re.compile(r"/state\?"), lambda r: held.append((r, r.fetch()))))
            first = wait_for(pP, lambda: len(held) == 1 and near(pP.evaluate(PIXEL), DECK_COLOURS[0]))
            pP.keyboard.press("ArrowRight")
            went = wait_for(pA, lambda: near(pA.evaluate(PIXEL), DECK_COLOURS[1]))
            said = json.loads(held[0][1].text()).get("slide") if held else None
            for r, answer in held:
                r.fulfill(response=answer)
            pP.unroute(re.compile(r"/state\?"))
            pP.wait_for_timeout(2500)
            check(first and went and said == 3 and count(pP) == "Slide 2 of 3" and
                  near(pP.evaluate(PIXEL), DECK_COLOURS[1]) and near(pA.evaluate(PIXEL), DECK_COLOURS[1]) and not errsP,
                  "a presenter who went on before the page had learnt where the show is stays on that slide, "
                  "and so do the attendees %s" % [first, went, said, count(pP), errsP[:1]])
            leave_page(pP, READ_PORT)
            cP.close()
            leave_page(pA, READ_PORT)
            cA.close()
        except Exception as e:
            check(False, "a meeting in Chromium: %s" % str(e)[:300])
        # what cannot be opened: the PDF
        try:
            c, pg, errs, _ = open_page("decknot")
            turned = wait_for(pg, lambda: pg.url.endswith("/pdfview"))
            leave_page(pg, READ_PORT)
            c.close()
            c, pg, errs, _ = open_page("decknot", "present")
            fr = lambda: pg.evaluate("(function () { var f = document.getElementById('pdf'); return f ? f.getAttribute('src') : null; })()")
            shows = wait_for(pg, lambda: (fr() or "").endswith("/view.pdf#page=1"))
            pg.keyboard.press("ArrowRight")
            on = wait_for(pg, lambda: (fr() or "").endswith("/view.pdf#page=2"))
            hidden = pg.evaluate("[document.getElementById('slide').hidden, document.getElementById('thumbs').hidden]")
            check(turned and shows and on and hidden == [True, True] and not errs,
                  "a presentation LibreOffice cannot open: the reading view turns into the PDF view, the meeting's "
                  "page shows the PDF and the presenter's slide in it %s" % [turned, fr(), hidden, errs[:1]])
            leave_page(pg, READ_PORT)
            c.close()
        except Exception as e:
            check(False, "the PDF where a presentation cannot be opened: %s" % str(e)[:300])
        b.close()


# four slides, the last hidden (0.53.0: the presentation editor)
DECK4 = pptx_deck([("Slide %d of the deck" % (i + 1), "%02X%02X%02X" % c) for i, c in enumerate(DECK_COLOURS)] +
                  [("Kept back", "808080", "hidden")])

def pptx_slides(data):
    """[(text of the slide, hidden)] of a saved presentation, in its order"""
    z = zipfile.ZipFile(io.BytesIO(data))
    pres = z.read("ppt/presentation.xml").decode("utf-8")
    rels = z.read("ppt/_rels/presentation.xml.rels").decode("utf-8")
    target = dict(re.findall(r'<Relationship [^>]*?Id="([^"]+)"[^>]*?Target="([^"]+)"', rels))
    target.update({k: v for v, k in re.findall(r'<Relationship [^>]*?Target="([^"]+)"[^>]*?Id="([^"]+)"', rels)})
    out = []
    for rid in re.findall(r'<p:sldId [^>]*?r:id="([^"]+)"', pres):
        x = z.read("ppt/" + target[rid]).decode("utf-8")
        out.append(("".join(re.findall(r"<a:t>([^<]*)</a:t>", x)), bool(re.search(r'<p:sld [^>]*show="0"', x))))
    return out

def real_deck_checks(tmp):
    """A presentation edited with the real worker and LibreOffice (0.53.0):
    the page of a presentation, a slide at a time and the slides beside it;
    going to a slide by its place and its name; typing into a shape, the
    frame of the selected shape and moving it with the keys; new, duplicated
    and deleted slides; two editors on two slides, the pictures of the
    slides painted without taking the other editor's selection; what counts
    as a change; and the save - and what is refused: the last slide's
    deletion, a presentation of too many slides, a file that is not what its
    name says, the commands of other documents."""
    port = REAL_PORT
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    RIGHT, ESC, F2, PGUP = 1027, 1281, 769, 1030
    caps = {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True, "SupportsGetLock": True}
    for fid, name, content in (("realdeck", "Deck.pptx", DECK4), ("realdecknav", "Walk.pptx", DECK4),
                               ("realdeckone", "One.pptx", pptx_deck([("Only", "C03030")])),
                               ("realdeck257", "Many slides.pptx", pptx_deck([("S%d" % i, "FFFFFF") for i in range(257)])),
                               ("realdeckkind", "Not slides.pptx", HELLO)):
        FILES[fid] = {"name": name, "content": content, "extra": caps}
        LOCKS[fid] = ""
    print("== edit: a presentation, with the REAL LibreOffice worker")

    def open_editor(fid):
        q = "WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe="")
        st, h, html = req("POST", "/oo/edit?" + q, form, hdr, port=port)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        return ("/oo/s/" + m.group(1).decode() if m else None), html

    def send(b, *lines):
        st, h, body = req("POST", b + "/input", "\n".join(lines).encode(), hdr, port=port)
        return st, (json.loads(body) if st == 200 else None)

    def typed(text):
        out = []
        for ch in text:
            out += ["t=k&a=0&b=%d&c=0" % ord(ch), "t=k&a=1&b=%d&c=0" % ord(ch)]
        return out

    def key(code):
        return "t=k&a=0&b=0&c=%d" % code

    def uno(cmd):
        return "t=u&a=" + urllib.parse.quote(cmd, safe="")

    def go(place, name):
        return "t=a&a=13&b=" + urllib.parse.quote("%d:%s" % (place, name), safe="")

    def click(x, y, n=1):
        return ["t=m&a=0&b=%d&c=%d&d=%d&e=1&f=0" % (x, y, n), "t=m&a=1&b=%d&c=%d&d=%d&e=1&f=0" % (x, y, n)]

    def until(b, pred, n=30):
        j = None
        for _ in range(n):
            j = json.loads(req("GET", b + "/events?vs=0", port=port)[2])
            if pred(j):
                return j
            time.sleep(0.15)
        return j

    def near(a, b_):
        return a is not None and all(abs(x - y) <= 6 for x, y in zip(a, b_))

    # the page of a presentation that is edited
    b, html = open_editor("realdeck")
    check(b is not None and b'data-kind="deck"' in html and b'id="thumbs"' in html and b'<canvas id="cv">' in html
          and b'data-uno=".uno:InsertPage"' in html and b'data-uno=".uno:DeletePage"' in html and b"New slide" in html
          and ('<script src="/oo/static/%s/editor.js" defer>' % VER).encode() in html and b"slides.js" not in html
          and b'id="fbar"' not in html and b'id="f-style"' not in html and b'data-mode="read"' not in html,
          "presentation: an editor of a presentation has the page of one - the slides beside the slide, its ribbon")
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])
    w, hh = j.get("w", 0), j.get("h", 0)
    check(j.get("ok") and j.get("kind") == "slides" and j.get("parts") == 4 and abs(w - 19200) <= 20 and abs(hh - 10800) <= 20,
          "presentation: LibreOffice opens it - four slides of 16:9 %s" % j)
    j = until(b, lambda j: len(j.get("slides", [])) == 4)
    sl = j.get("slides", [])
    check(j.get("part") == 0 and [x[1] for x in sl] == [0, 0, 0, 1] and all(isinstance(x[2], int) for x in sl)
          and len({x[0] for x in sl}) == 4 and "gsel" not in j,
          "presentation: the page is told the slides - which one is hidden - and the one it shows, and that no shape "
          "is selected %s" % sl)
    names = [x[0] for x in sl]

    def middle(sess, part):
        st, _, t = req("GET", sess + "/tile?part=%d&x=0&y=0&tw=%d&th=%d&cw=64&ch=36" % (part, w, hh), port=port)
        if st != 200 or len(t) != 64 * 36 * 4:
            return None
        i = (27 * 64 + 32) * 4
        return tuple(t[i:i + 3])
    colours = [middle(b, k) for k in range(3)]
    st = req("GET", b + "/tile?part=4&x=0&y=0&tw=%d&th=%d&cw=64&ch=36" % (w, hh), port=port)[0]
    check(all(near(c, DECK_COLOURS[k]) for k, c in enumerate(colours)) and st == 500,
          "presentation: the editor's slide and the others are painted as what they are, and a slide beyond the last "
          "is refused %s %s" % (colours, st))

    # typing into the title: the cursor, the frame of the shape, a change
    chg0 = sl[0][2]
    send(b, *click(1820, 2067))
    j = until(b, lambda j: j.get("cur", [0])[0] == 1 and "gsel" in j)
    g = j.get("gsel")
    check(j.get("cur", [0])[0] == 1 and g and abs(g[0] - 1320) <= 30 and abs(g[2] - 16560) <= 60 and j.get("unsaved") is not True,
          "presentation: a click into the title puts the cursor there, the page is told the frame of the shape - and "
          "nothing has changed %s" % g)
    # (lower case: "SHi" would be corrected - LibreOffice's AutoCorrect
    # of two initial capitals)
    send(b, *typed("xy "))
    j = until(b, lambda j: j.get("slides", [[0, 0, chg0]])[0][2] != chg0 and j.get("unsaved") is True)
    check(j.get("unsaved") is True and j.get("slides", [[0, 0, chg0]])[0][2] != chg0,
          "presentation: typing changes the presentation, and the slide's count of changes moves")
    send(b, key(ESC))
    j = until(b, lambda j: j.get("cur", [1])[0] == 0 and "gsel" in j)
    x0 = (j.get("gsel") or [0])[0]
    send(b, key(RIGHT))
    j = until(b, lambda j: (j.get("gsel") or [0])[0] > x0)
    x1 = (j.get("gsel") or [0])[0]
    check(j.get("cur", [1])[0] == 0 and x1 > x0,
          "presentation: Escape leaves the text with the shape selected, and an arrow moves the shape (%d -> %d)" % (x0, x1))

    # a second editor on another slide; the pictures it asks for leave the
    # first editor's selection alone (lokworker.c, g_thumb)
    b2, _ = open_editor("realdeck")
    j2 = json.loads(req("POST", b2 + "/load", b"", port=port)[2])
    send(b2, go(2, names[2]))
    j2 = until(b2, lambda j: j.get("part") == 2)
    pics = [middle(b2, k) for k in (0, 1, 3)]
    send(b, key(RIGHT))
    j = until(b, lambda j: (j.get("gsel") or [0])[0] > x1)
    check(j2.get("part") == 2 and all(pics) and (j.get("gsel") or [0])[0] > x1 and j.get("part") == 0,
          "presentation: a second editor goes to slide 3 and is painted the other slides - and the first editor's shape "
          "stays selected: the next arrow moves it again")
    chg2 = j.get("slides", [[0, 0, 0]] * 3)[2][2]
    send(b2, *click(1820, 2067))
    until(b2, lambda j: j.get("cur", [0])[0] == 1)
    send(b2, *typed("B2 "))
    j = until(b, lambda j: j.get("slides", [[0, 0, 0]] * 3)[2][2] != chg2)
    check(j.get("slides", [[0, 0, 0]] * 3)[2][2] != chg2 and j.get("part") == 0,
          "presentation: what the second editor types on slide 3 moves that slide's count for the first editor, who "
          "stays on slide 1")
    j = until(b, lambda j: True)
    check(j.get("cur", [1])[0] == 0 and "gsel" in j, "presentation: ... and the first editor's shape is still selected")
    # who is editing (1.0) is the edit document's, whatever it holds: the
    # second editor here is the same user, one entry for both
    check(j.get("people") == [{"n": "Test User", "c": 0, "me": True}] and jb2_people(b2),
          "presentation: who is editing - the same user in two editors is listed once, and is \"me\" in both %s"
          % j.get("people"))
    jb2 = until(b2, lambda j: j.get("cur", [0])[0] == 1)
    middle(b, 1), middle(b, 3)
    jb2 = until(b2, lambda j: True)
    check(jb2.get("cur", [0])[0] == 1, "presentation: the second editor's cursor is still shown after the first one's "
                                       "pictures were painted")

    # slides: new, duplicated, deleted
    send(b, uno(".uno:InsertPage"))
    j = until(b, lambda j: len(j.get("slides", [])) == 5)
    check(len(j.get("slides", [])) == 5 and j.get("part") == 1,
          "presentation: a new slide comes after the editor's, and the editor is on it %s" % j.get("part"))
    send(b, uno(".uno:DuplicatePage"))
    j = until(b, lambda j: len(j.get("slides", [])) == 6)
    check(len(j.get("slides", [])) == 6 and j.get("part") == 2, "presentation: the slide is duplicated %s" % j.get("part"))
    send(b, uno(".uno:DeletePage"))
    j = until(b, lambda j: len(j.get("slides", [])) == 5)
    check(len(j.get("slides", [])) == 5, "presentation: ... and the duplicate deleted")
    ok = [send(b, line)[0] for line in (key(F2), key(ESC), uno(".uno:Grow"), uno(".uno:Shrink"), uno(".uno:SetDefault"),
                                        "t=a&a=1&b=Liberation%20Sans", "t=a&a=4&b=65535")]
    refused = [what for what, line in (("F1", key(768)), ("reset attributes", uno(".uno:ResetAttributes")),
                                       ("a paragraph style", "t=a&a=5&b=Title"), ("a sheet", "t=a&a=9&b=0%3ABudget"),
                                       ("a cell", "t=a&a=8&b=A1"), ("a slide named badly", "t=a&a=13&b=a%3Ax"),
                                       ("a slide beyond 255", "t=a&a=13&b=256%3Ax"), ("a text selection", "t=s&a=2&b=10&c=10"),
                                       ("the slide sorter", uno(".uno:SlideSorter")))
               if send(b, line)[0] != 400]
    check(ok == [200] * 7 and not refused,
          "presentation: F2, Escape, its own commands and values are taken; a text's and a workbook's are refused %s %s"
          % (ok, refused))

    # the save: the slides in their order, what both typed, the hidden one
    st, h, body = req("POST", b + "/save", b"", port=port)
    saved = puts.get("realdeck", b"")
    slides = pptx_slides(saved) if saved[:2] == b"PK" else []
    check(st == 200 and json.loads(body).get("ok") and len(slides) == 5 and "xy" in slides[0][0]
          and any("B2" in t for t, hid in slides) and [hid for t, hid in slides].count(True) == 1 and slides[-1][1],
          "presentation: the save PutFiles a pptx of five slides, with what each editor typed and the hidden slide still "
          "hidden %s" % slides)
    req("POST", b2 + "/close", b"", port=port)
    req("POST", b + "/close", b"", port=port)
    check(LOCKS.get("realdeck") == "", "presentation: the lock is given back when both have left")

    # going from slide to slide, and a click, change nothing; a drag counts
    b, _ = open_editor("realdecknav")
    json.loads(req("POST", b + "/load", b"", port=port)[2])
    j = until(b, lambda j: len(j.get("slides", [])) == 4)
    nm = [x[0] for x in j.get("slides", [])]
    send(b, go(2, nm[2]))
    j = until(b, lambda j: j.get("part") == 2)
    send(b, go(0, "Not its name"))
    time.sleep(0.5)
    j2 = until(b, lambda j: True)
    send(b, key(PGUP))
    j3 = until(b, lambda j: j.get("part") == 1)
    send(b, *click(300, 9000))
    time.sleep(0.4)
    j4 = until(b, lambda j: True)
    check(j.get("part") == 2 and j2.get("part") == 2 and j3.get("part") == 1 and j4.get("unsaved") is not True,
          "presentation: a slide is gone to by its place and name, not by a name that is another's; Page Up goes to "
          "the one before; that and a click change nothing %s" % [j.get("part"), j2.get("part"), j3.get("part")])
    send(b, "t=m&a=0&b=300&c=9000&d=1&e=1&f=0", "t=m&a=2&b=2000&c=10000&d=1&e=1&f=0", "t=m&a=1&b=2000&c=10000&d=1&e=1&f=0")
    j = until(b, lambda j: j.get("unsaved") is True)
    check(j.get("unsaved") is True, "presentation: a drag with the mouse counts as a change - it may have moved a shape")
    req("POST", b + "/close", b"", port=port)

    # the last slide is not deleted
    b, _ = open_editor("realdeckone")
    json.loads(req("POST", b + "/load", b"", port=port)[2])
    st, _ = send(b, uno(".uno:DeletePage"))
    time.sleep(0.8)
    j = until(b, lambda j: "slides" in j)
    req("POST", b + "/close", b"", port=port)
    check(st == 200 and len(j.get("slides", [])) == 1, "presentation: its last slide is not deleted %s" % j.get("slides"))

    # too many slides; not a presentation
    b, _ = open_editor("realdeck257")
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])
    time.sleep(0.5)
    check(j == {"ok": False, "why": "slides"} and LOCKS.get("realdeck257") == ""
          and "[INFO] not edited in the browser: Many slides.pptx: The presentation has 257 slides; editing in the "
              "browser is available for presentations of up to 256 slides." in server_log(tmp),
          "presentation: one of 257 slides is not edited - the page and the log say why, and the lock is given back %s" % j)
    b, _ = open_editor("realdeckkind")
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])
    check(j == {"ok": False, "why": "kind"}, "presentation: a text named .pptx is not edited as a presentation %s" % j)

def tiny_png(w=8, h=6, rgb=(0x20, 0x80, 0xE0)):
    """A PNG of one colour, made here (zlib and the PNG chunks): a picture
    to insert into a slide (0.54.0)"""
    import zlib
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    raw = b"".join(b"\x00" + bytes(rgb) * w for _ in range(h))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))

def pptx_part(data, name):
    """the text of one part of a saved presentation, "" where there is none"""
    z = zipfile.ZipFile(io.BytesIO(data))
    return z.read(name).decode("utf-8") if name in z.namelist() else ""

def pptx_slide_parts(data):
    """the parts of the slides of a saved presentation, in their order"""
    z = zipfile.ZipFile(io.BytesIO(data))
    pres = z.read("ppt/presentation.xml").decode("utf-8")
    rels = z.read("ppt/_rels/presentation.xml.rels").decode("utf-8")
    target = dict(re.findall(r'<Relationship [^>]*?Id="([^"]+)"[^>]*?Target="([^"]+)"', rels))
    target.update({k: v for v, k in re.findall(r'<Relationship [^>]*?Target="([^"]+)"[^>]*?Id="([^"]+)"', rels)})
    return ["ppt/" + target[rid] for rid in re.findall(r'<p:sldId [^>]*?r:id="([^"]+)"', pres)]

def deck_ribbon_checks(tmp):
    """A presentation's ribbon (0.54.0) with the real worker and LibreOffice:
    shapes, a text box, a table and a picture inserted; the layout, the
    background, the size of the slides; a slide moved and hidden; the notes
    page; a transition with its duration and timing, for one slide and for
    all; animations added, set, reordered and removed - each looked for in
    the saved file. And what is refused: values of the wrong kind, a
    picture named by the page, an upload that is no picture."""
    port = REAL_PORT
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    ESC = 1281
    caps = {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True, "SupportsGetLock": True}
    deck3 = pptx_deck([("Slide %d of the deck" % (i + 1), "%02X%02X%02X" % c) for i, c in enumerate(DECK_COLOURS)])
    for fid, name in (("ribbon", "Ribbon.pptx"), ("ribbon2", "Ribbon two.pptx"), ("ribbon3", "Ribbon three.pptx")):
        FILES[fid] = {"name": name, "content": deck3, "extra": caps}
        LOCKS[fid] = ""
    print("== edit: a presentation's ribbon (0.54.0), with the REAL LibreOffice worker")

    def open_editor(fid):
        q = "WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe="")
        st, h, html = req("POST", "/oo/edit?" + q, form, hdr, port=port)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        b = "/oo/s/" + m.group(1).decode() if m else None
        if b:
            req("POST", b + "/load", b"", port=port)
        return b

    def send(b, *lines):
        st, h, body = req("POST", b + "/input", "\n".join(lines).encode(), hdr, port=port)
        return st, (json.loads(body) if st == 200 else None)

    def arg(what, value):
        return "t=a&a=%d&b=%s" % (what, urllib.parse.quote(value, safe=""))

    def typed(text):
        out = []
        for ch in text:
            out += ["t=k&a=0&b=%d&c=0" % ord(ch), "t=k&a=1&b=%d&c=0" % ord(ch)]
        return out

    def click(x, y, n=1):
        return ["t=m&a=0&b=%d&c=%d&d=%d&e=1&f=0" % (x, y, n), "t=m&a=1&b=%d&c=%d&d=%d&e=1&f=0" % (x, y, n)]

    def until(b, pred, n=30):
        j = None
        for _ in range(n):
            j = json.loads(req("GET", b + "/events?vs=0", port=port)[2])
            if pred(j):
                return j
            time.sleep(0.15)
        return j

    dumps = [0]

    def saved(b, fid):
        st, h, body = req("POST", b + "/save", b"", port=port)
        data = puts.get(fid, b"")
        if os.environ.get("WOPI_E2E_DUMP"):
            dumps[0] += 1
            with open(os.path.join(os.environ["WOPI_E2E_DUMP"], "%s-%d.pptx" % (fid, dumps[0])), "wb") as f:
                f.write(data)
        return data if st == 200 and data[:2] == b"PK" else b""

    # inserting: shapes, a text box with text, a table, a picture
    b = open_editor("ribbon")
    j = until(b, lambda j: len(j.get("slides", [])) == 3)
    check(j.get("slide") and abs(j["slide"][0] - 19200) <= 20 and "notes" not in j,
          "ribbon: the page is told the slides' own size, and that the view shows the slide %s" % j.get("slide"))
    sts = [send(b, arg(14, name))[0] for name in ("rectangle", "star5", "arrow")]
    st_box = send(b, arg(14, "textbox"))[0]
    time.sleep(0.4)
    send(b, *typed("boxed words"))
    send(b, "t=k&a=0&b=0&c=%d" % ESC, "t=k&a=0&b=0&c=%d" % ESC)
    st_table = send(b, arg(15, "3x2"))[0]
    send(b, "t=k&a=0&b=0&c=%d" % ESC, "t=k&a=0&b=0&c=%d" % ESC)
    pic = tiny_png()
    st_pic, _, body = req("POST", b + "/picture?n=0&done=1", pic, {"Content-Type": "application/octet-stream"}, port=port)
    pj = json.loads(body) if st_pic == 200 else {}
    data = saved(b, "ribbon")
    s1 = pptx_part(data, pptx_slide_parts(data)[0]) if data else ""
    media = [n for n in zipfile.ZipFile(io.BytesIO(data)).namelist() if n.startswith("ppt/media/")] if data else []
    check(sts == [200] * 3 and st_box == 200 and st_table == 200 and st_pic == 200 and pj.get("unsaved") is True and
          'prst="rect"' in s1 and 'prst="star5"' in s1 and 'prst="line"' in s1 and 'type="triangle"' in s1 and
          "boxed words" in s1.lower() and
          "<a:tbl>" in s1 and s1.count("<a:gridCol ") == 3 and s1.count("<a:tr ") == 2 and "<p:pic>" in s1 and
          any(n.endswith(".png") for n in media),
          "ribbon: a rectangle, a star, an arrow, a text box with its text, a table of 3 by 2 and a picture are on "
          "the slide when it is saved %s %s %s" % (sts, [st_box, st_table, st_pic], media))

    # the design of the slides: layout, background, size; hiding a slide
    send(b, arg(13, "1:" + j["slides"][1][0]))
    until(b, lambda j: j.get("part") == 1)
    st_layout = send(b, arg(16, "19"))[0]
    st_back = send(b, arg(18, "16711680"))[0]
    st_hide = send(b, "t=u&a=" + urllib.parse.quote(".uno:HideSlide", safe=""))[0]
    st_size = send(b, arg(17, "standard"))[0]
    j = until(b, lambda j: j.get("slide") and abs(j["slide"][0] - 14400) <= 30)
    data = saved(b, "ribbon")
    parts = pptx_slide_parts(data) if data else []
    s2 = pptx_part(data, parts[1]) if len(parts) > 1 else ""
    rel2 = pptx_part(data, parts[1].replace("slides/", "slides/_rels/") + ".rels") if parts else ""
    lay = re.search(r'Target="\.\./slideLayouts/([^"]+)"', rel2)
    lay_xml = pptx_part(data, "ppt/slideLayouts/" + lay.group(1)) if lay else ""
    pres = pptx_part(data, "ppt/presentation.xml") if data else ""
    check([st_layout, st_back, st_hide, st_size] == [200] * 4 and 'type="titleOnly"' in lay_xml and
          "<p:bg>" in s2 and 'val="ff0000"' in s2.split("<p:bg>")[1][:400].lower() and 'show="0"' in s2 and
          'cx="9144000"' in pres and abs(j.get("slide", [0])[0] - 14400) <= 30,
          "ribbon: the slide's layout is Title Only, its background red, it is hidden, and every slide is 4:3 - "
          "the page told the new size %s" % j.get("slide"))
    st_show = send(b, "t=u&a=" + urllib.parse.quote(".uno:ShowSlide", safe=""))[0]
    j = until(b, lambda j: j.get("slides") and j["slides"][1][1] == 0)
    check(st_show == 200 and j["slides"][1][1] == 0, "ribbon: ... and shown again")

    # moving a slide: the third to the front
    names = [x[0] for x in j["slides"]]
    st_move = send(b, arg(20, "0:2:" + names[2]))[0]
    time.sleep(0.5)
    st_bad = send(b, arg(20, "1:2:Not its name"))[0]
    time.sleep(0.4)
    j2 = until(b, lambda j: True)
    data = saved(b, "ribbon")
    order = [t for t, hid in pptx_slides(data)] if data else []
    # (LibreOffice names a slide that has no name of its own by its place:
    # the names move with the slides, and only the saved file tells which
    # slide went where)
    check(st_move == 200 and st_bad == 200 and len(j2["slides"]) == 3 and
          order and "Slide 3" in order[0] and "Slide 1" in order[1] and "Slide 2" in order[2],
          "ribbon: the third slide moved to the front - and a slide named wrongly is let go %s" % order)
    req("POST", b + "/close", b"", port=port)

    # the notes page
    b = open_editor("ribbon2")
    j = until(b, lambda j: len(j.get("slides", [])) == 3)
    st_notes = send(b, arg(21, "1"))[0]
    j = until(b, lambda j: j.get("notes") == 1 and j.get("doc", [0, 0])[1] > j.get("doc", [0, 0])[0])
    dw, dh = j.get("doc", [0, 0])
    sw = j.get("slide", [0, 0])
    st_tile = req("GET", b + "/tile?part=0&x=0&y=0&tw=%d&th=%d&cw=64&ch=84&notes=1" % (dw, dh), port=port)[0]
    send(b, *click(dw // 2, int(dh * 0.73)))
    time.sleep(0.4)
    send(b, *typed("spoken notes"))
    send(b, "t=k&a=0&b=0&c=%d" % ESC)
    st_back = send(b, arg(21, "0"))[0]
    j2 = until(b, lambda j: "notes" not in j and abs(j.get("doc", [0])[0] - 19200) <= 20)
    data = saved(b, "ribbon2")
    notes = [n for n in zipfile.ZipFile(io.BytesIO(data)).namelist() if n.startswith("ppt/notesSlides/notesSlide")] if data else []
    ntext = "".join(pptx_part(data, n) for n in notes)
    check(st_notes == 200 and dh > dw and abs(sw[0] - 19200) <= 20 and st_tile == 200 and "spoken notes" in ntext.lower() and
          st_back == 200 and abs(j2.get("doc", [0])[0] - 19200) <= 20,
          "ribbon: the notes page - its own size, the slides' still told -, typed into, saved with the slide; and "
          "back to the slide %s %s" % ([dw, dh], j2.get("doc")))

    # transitions
    st_t = send(b, arg(22, "13:2"))[0]
    st_d = send(b, arg(23, "150"))[0]
    st_a = send(b, arg(24, "300"))[0]
    data = saved(b, "ribbon2")
    parts = pptx_slide_parts(data) if data else []
    s1 = pptx_part(data, parts[0]) if parts else ""
    s2 = pptx_part(data, parts[1]) if len(parts) > 1 else ""
    # (LibreOffice writes an empty transition for a slide that has none)
    check([st_t, st_d, st_a] == [200] * 3 and "<p:push" in s1 and 'dur="1500"' in s1 and 'advTm="3000"' in s1 and
          "<p:push" not in s2 and 'advTm=' not in s2,
          "ribbon: the slide's transition is Push, of 1.5 s, and the next slide comes after 3 s - the other slides "
          "keep none %s" % re.findall(r"<p:transition.*?</p:transition>", s1)[:1])
    st_all = send(b, arg(25, "1"))[0]
    st_click = send(b, arg(24, "click"))[0]
    st_none = send(b, arg(22, "9:0"))[0]
    data = saved(b, "ribbon2")
    parts = pptx_slide_parts(data) if data else []
    xs = [pptx_part(data, p) for p in parts]
    check(st_all == 200 and st_click == 200 and st_none == 200 and all("<p:push" in x for x in xs[1:]) and
          "<p:fade" in xs[0] and 'advTm=' not in xs[0],
          "ribbon: Push for every slide; then this one fades, on a click")
    req("POST", b + "/close", b"", port=port)

    # animations: a shape selected, an animation added and set
    b = open_editor("ribbon3")
    j = until(b, lambda j: len(j.get("slides", [])) == 3)
    if os.environ.get("WOPI_E2E_DBG"):
        send(b, arg(32, "1"))
        send(b, *click(1820, 2067))
        time.sleep(0.4)
        send(b, "t=k&a=0&b=0&c=%d" % ESC)
        for _ in range(12):
            jj = json.loads(req("GET", b + "/events?vs=0", port=port)[2])
            print("       dbg gsel", jj.get("gsel"), (jj.get("anims") or {}).get("add"))
            time.sleep(0.25)
    send(b, *click(1820, 2067))
    until(b, lambda j: j.get("cur", [0])[0] == 1)
    send(b, "t=k&a=0&b=0&c=%d" % ESC)
    until(b, lambda j: "gsel" in j)
    st_add = send(b, arg(26, "2:2"))[0]
    j = until(b, lambda j: len((j.get("anims") or {}).get("list", [])) == 1)
    a1 = (j.get("anims") or {})
    st_opts = [send(b, arg(27, "2"))[0], send(b, arg(28, "150"))[0], send(b, arg(29, "50"))[0]]
    st_add2 = send(b, arg(26, "0:1"))[0]
    j = until(b, lambda j: len((j.get("anims") or {}).get("list", [])) == 2)
    a2 = (j.get("anims") or {})
    data = saved(b, "ribbon3")
    s1 = pptx_part(data, pptx_slide_parts(data)[0]) if data else ""
    check(st_add == 200 and a1.get("add") == 1 and len(a1.get("list", [])) == 1 and a1["list"][0][1] == 1 and
          st_opts == [200] * 3 and st_add2 == 200 and len(a2.get("list", [])) == 2 and
          'presetClass="exit"' in s1 and 'presetID="2"' in s1 and 'nodeType="afterEffect"' in s1 and
          'dur="1500"' in s1 and 'delay="500"' in s1 and 'presetClass="entr"' in s1,
          "ribbon: Fly Out added to the title, after the one before, 1.5 s, half a second late; then Appear - the "
          "page is told both %s" % a2.get("list"))
    st_pick = send(b, arg(30, "0"))[0]
    st_down = send(b, arg(31, "down"))[0]
    data = saved(b, "ribbon3")
    s1 = pptx_part(data, pptx_slide_parts(data)[0]) if data else ""
    first_entr = s1.find('presetClass="entr"') < s1.find('presetClass="exit"')
    st_rm = send(b, arg(31, "remove"))[0]
    j = until(b, lambda j: len((j.get("anims") or {}).get("list", [])) == 1)
    check(st_pick == 200 and st_down == 200 and first_entr and st_rm == 200 and len(j["anims"]["list"]) == 1,
          "ribbon: the first animation chosen and moved down - Appear comes first -, then removed")

    # what is refused
    refused = [what for what, line in (
        ("a picture named by the page", arg(19, "pic1.png")), ("a table of none", arg(15, "0x2")),
        ("a shape of no name", arg(14, ".uno:BasicShapes.rectangle")), ("a layout that is none", arg(16, "2")),
        ("a transition past the gallery", arg(22, "16:0")), ("a variant it has not", arg(22, "1:4")),
        ("a heading of the effects", arg(26, "0:0")), ("a start that is none", arg(27, "3")),
        ("an animation past the list", arg(30, "64")), ("no such deed", arg(31, "delete")),
        ("a time too long", arg(23, "6001")), ("the notes as words", arg(21, "yes")))
        if send(b, line)[0] != 400]
    st_txt = req("POST", b + "/picture?n=0&done=1", b"not a picture at all", {"Content-Type": "text/plain"}, port=port)[0]
    st_order = req("POST", b + "/picture?n=1", pic, {"Content-Type": "image/png"}, port=port)[0]
    check(not refused and st_txt == 400 and st_order == 400 and
          "picture refused" in server_log(tmp),
          "ribbon: values of the wrong kind refused, a picture the page names, an upload that is none (and the log "
          "says so), a part out of its order %s %s %s" % (refused, st_txt, st_order))
    req("POST", b + "/close", b"", port=port)
    if os.environ.get("WOPI_E2E_DUMP"):
        for line in server_log(tmp).splitlines():
            if "did not carry out" in line and "Ribbon" in line:
                print("       " + line)

def deck_browser_checks():
    """The editor of a presentation in Chromium (0.53.0): the slide fitted
    into the window, the slides beside it with their pictures - the hidden
    one marked -, going to a slide by its picture and the arrows of the
    status bar, typing into a shape, a new slide and its deletion."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - skipped")
        return
    print("== editing a presentation in Chromium")
    caps = {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True, "SupportsGetLock": True}
    FILES["deckpage"] = {"name": "Deck.pptx", "content": DECK4, "extra": caps}
    LOCKS["deckpage"] = ""
    GREY = (0x80, 0x80, 0x80)

    def near(a, b):
        return a is not None and len(a) >= 3 and all(abs(x - y) <= 8 for x, y in zip(a, b))

    PIXEL = """() => { var c = document.getElementById('cv');
        if (!c || !c.width) return null;
        return Array.prototype.slice.call(c.getContext('2d').getImageData(c.width >> 1, (c.height * 7) >> 3, 1, 1).data); }"""
    THUMBS = """() => Array.prototype.map.call(document.querySelectorAll('#thumbs .thumb canvas'), function (c) {
        return Array.prototype.slice.call(c.getContext('2d').getImageData(c.width >> 1, (c.height * 7) >> 3, 1, 1).data); })"""
    count = lambda pg: pg.evaluate("document.getElementById('s-page').textContent")
    with sync_playwright() as p:
        b = p.chromium.launch()
        try:
            global EDIT_HOST_PAGE
            EDIT_HOST_PAGE = ("""<!DOCTYPE html><html><body><form id="f" method="post" action="http://127.0.0.1:%d/oo/edit?WOPISrc=%s">
<input type="hidden" name="access_token" value="%s"><input type="hidden" name="access_token_ttl" value="0"></form>
<script>document.getElementById('f').submit();</script></body></html>"""
                              % (REAL_PORT, urllib.parse.quote(wopisrc("deckpage"), safe=""), TOKEN))
            c = b.new_context(viewport={"width": 1280, "height": 800})
            pg = c.new_page()
            errs, asked = [], []
            pg.on("pageerror", lambda e: errs.append(str(e)))
            c.on("request", lambda r: asked.append(r.url.split("/oo/s/")[-1][44:].split("?")[0]) if "/oo/s/" in r.url
                 else None)
            pg.goto("http://127.0.0.1:%d/edithost.html" % MOCK_PORT)
            pg.wait_for_url("**/oo/edit**", timeout=15000)

            def wait_for(pred, secs=20):
                t0 = time.time()
                while not pred() and time.time() - t0 < secs:
                    pg.wait_for_timeout(100)
                return pred()
            first = wait_for(lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[0]) and count(pg) == "Slide 1 of 4")
            pics = wait_for(lambda: len(pg.evaluate(THUMBS)) == 4 and
                            all(near(t, (list(DECK_COLOURS) + [GREY])[k]) for k, t in enumerate(pg.evaluate(THUMBS))))
            geo = pg.evaluate("""() => { var c = document.getElementById('cv'), s = document.getElementById('paper');
                var r = c.getBoundingClientRect(), q = s.getBoundingClientRect();
                return [Math.round(r.width), Math.round(r.height), Math.round(r.left - q.left), Math.round(q.right - r.right),
                        Math.round(r.top - q.top), Math.round(q.bottom - r.bottom)]; }""")
            hid = pg.evaluate("""() => { var t = document.querySelectorAll('#thumbs .thumb');
                return [t[3].className, t[3].title, t[0].getAttribute('aria-current')]; }""")
            check(first and pics and abs(geo[0] / geo[1] - 16 / 9) < 0.02 and geo[2] >= 15 and abs(geo[2] - geo[3]) <= 2
                  and geo[4] >= 15 and abs(geo[4] - geo[5]) <= 2 and hid == ["thumb hid", "Slide 4 (hidden)", "true"],
                  "the editor shows the first slide fitted into the window, in its middle, and the slides beside it - "
                  "the hidden one marked %s %s %s %s %s %s" % (first, pics, geo, hid, pg.evaluate(PIXEL), count(pg)))
            pg.click("#thumbs .thumb:nth-child(3)")
            third = wait_for(lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[2]) and count(pg) == "Slide 3 of 4")
            pg.click("#b-prev")
            second = wait_for(lambda: near(pg.evaluate(PIXEL), DECK_COLOURS[1]) and count(pg) == "Slide 2 of 4")
            marked = pg.evaluate("document.querySelector('#thumbs .thumb.on').title")
            check(third and second and marked == "Slide 2",
                  "a small picture and the arrow of the status bar go to a slide %s" % [third, second, marked])
            # a click into the title, typing: the presentation has changes
            r = pg.evaluate("() => { var r = document.getElementById('cv').getBoundingClientRect(); return [r.left, r.top, r.width]; }")
            k = r[2] / 19200.0
            pg.mouse.click(r[0] + 1820 * k, r[1] + 2067 * k)
            pg.wait_for_timeout(400)
            pg.keyboard.type("zq")
            typed = wait_for(lambda: pg.evaluate("document.getElementById('status').textContent") == "Unsaved changes")
            if SHOTS:
                os.makedirs(SHOTS, exist_ok=True)
                pg.wait_for_timeout(1500)
                pg.screenshot(path=os.path.join(SHOTS, "deck-typing.png"))
                pg.keyboard.press("Escape")
                pg.wait_for_timeout(1500)
                pg.screenshot(path=os.path.join(SHOTS, "deck-shape.png"))
            st, _, sel = req("GET", "/oo/s/%s/seltext" % pg.evaluate("document.body.dataset.sid"), port=REAL_PORT)
            pg.click("[data-uno='.uno:InsertPage']")
            added = wait_for(lambda: len(pg.evaluate(THUMBS)) == 5 and count(pg) == "Slide 3 of 5")
            pg.click("#b-delslide")
            gone = wait_for(lambda: len(pg.evaluate(THUMBS)) == 4)
            check(typed and added and gone,
                  "typing into a shape changes the presentation; New slide adds one after the slide and goes to it, "
                  "Delete slide deletes it %s" % [typed, added, gone])
            check(not errs and "pages" not in asked and "client" not in asked and "tile" in asked and "input" in asked,
                  "no error on the page, and it asks for nothing a presentation has not %s" % (errs[:2] + sorted(set(asked))))
            leave_page(pg, REAL_PORT)
            c.close()
        except Exception as e:
            check(False, "the editor of a presentation in Chromium: %s" % str(e)[:300])
        b.close()

def deck_ribbon_browser_checks():
    """A presentation's ribbon in Chromium (0.54.0): its tabs; a shape from
    the menu of shapes and a table from the grid; a picture from the file
    chooser; a transition and its variants; the animation pane; the slide
    sorter and a slide dragged in it; the notes page; the slide show,
    started and ended - and no error on the page."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - skipped")
        return
    print("== a presentation's ribbon in Chromium")
    caps = {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True, "SupportsGetLock": True}
    FILES["ribbonpage"] = {"name": "Ribbon page.pptx", "content": DECK4, "extra": caps}
    LOCKS["ribbonpage"] = ""
    pic = os.path.join(tempfile.mkdtemp(prefix="wopi-pic-"), "dot.png")
    with open(pic, "wb") as f:
        f.write(tiny_png(40, 30))
    count = lambda pg: pg.evaluate("document.getElementById('s-page').textContent")
    with sync_playwright() as p:
        b = p.chromium.launch()
        try:
            global EDIT_HOST_PAGE
            EDIT_HOST_PAGE = ("""<!DOCTYPE html><html><body><form id="f" method="post" action="http://127.0.0.1:%d/oo/edit?WOPISrc=%s">
<input type="hidden" name="access_token" value="%s"><input type="hidden" name="access_token_ttl" value="0"></form>
<script>document.getElementById('f').submit();</script></body></html>"""
                              % (REAL_PORT, urllib.parse.quote(wopisrc("ribbonpage"), safe=""), TOKEN))
            c = b.new_context(viewport={"width": 1280, "height": 800})
            pg = c.new_page()
            errs, lines = [], []
            pg.on("pageerror", lambda e: errs.append(str(e)))
            c.on("request", lambda r: lines.append(r.post_data or "") if "/input" in r.url else None)
            pg.goto("http://127.0.0.1:%d/edithost.html" % MOCK_PORT)
            pg.wait_for_url("**/oo/edit**", timeout=15000)

            def wait_for(pred, secs=20):
                t0 = time.time()
                while not pred() and time.time() - t0 < secs:
                    pg.wait_for_timeout(100)
                return pred()

            def sent(what):
                return any(("t=a&a=" + what) in l for l in lines)
            wait_for(lambda: count(pg) == "Slide 1 of 4")
            tabs = pg.evaluate("Array.prototype.map.call(document.querySelectorAll('#ribbon [role=tab]'), function (t) { return t.textContent; })")
            if SHOTS:
                os.makedirs(SHOTS, exist_ok=True)
            pg.click("#tab-insert")
            pg.click("[data-menu=shape]")
            menu = pg.evaluate("Array.prototype.map.call(document.querySelectorAll('#pal [data-pick]'), function (b) { return b.textContent; })")
            if SHOTS:
                pg.screenshot(path=os.path.join(SHOTS, "deck-shapes.png"))
            pg.click("#pal [data-pick='shape:star5']")
            pg.click("[data-menu=table]")
            pg.hover("#pal [data-pick='table:3x2']")
            label = pg.evaluate("document.querySelector('#pal p').textContent")
            if SHOTS:
                pg.screenshot(path=os.path.join(SHOTS, "deck-table.png"))
            pg.click("#pal [data-pick='table:3x2']")
            pg.keyboard.press("Escape")
            pg.set_input_files("#f-pic", pic)
            inserted = wait_for(lambda: sent("14&b=star5") and sent("15&b=3x2") and
                                pg.evaluate("document.getElementById('status').textContent") == "Unsaved changes")
            pics = wait_for(lambda: any("<p:pic>" in pptx_part(puts.get("ribbonpage", b"PK"), part)
                                        for part in ["ppt/slides/slide1.xml"]) if puts.get("ribbonpage", b"")[:2] == b"PK"
                            else False, 2)
            check(tabs == ["File", "Home", "Insert", "Design", "Transitions", "Animations", "Slide show", "View"] and
                  len(menu) == 15 and menu[10] == "Star" and label == "3 × 2 table" and inserted,
                  "the ribbon's tabs; a star from the menu of shapes, a table of 3 by 2 from the grid, a picture "
                  "from the file chooser %s %s %s" % (tabs, label, inserted))
            pg.click("#tab-trans")
            variant_off = pg.evaluate("document.getElementById('b-variant').disabled")
            # Under the load of a full run, two of these steps missed: the
            # menu of transitions was not open when its entry was clicked,
            # and the click that selects the title fell where the slide had
            # been before it was laid out beside the pane. A menu is opened
            # again if it is not there (menu_open), and a click on the slide
            # waits for the slide to keep its place (settled).
            def menu_open(button, entry):
                pg.click(button)
                if not wait_for(lambda: pg.evaluate("(function (p, e) { return !p.hidden && !!p.querySelector(e); })"
                                                    "(document.getElementById('pal'), %r)" % entry), 5):
                    pg.click(button)
                pg.click("#pal " + entry)

            def settled():
                """the slide's place once two looks a quarter second apart agree"""
                js = ("() => { var r = document.getElementById('cv').getBoundingClientRect(); "
                      "return [r.left, r.top, r.width]; }")
                last = None
                for _ in range(40):
                    cur = pg.evaluate(js)
                    if cur == last:
                        break
                    last = cur
                    pg.wait_for_timeout(250)
                return last

            menu_open("[data-menu=trans]", "[data-pick='trans:13']")
            pg.click("#b-variant")
            variants = pg.evaluate("Array.prototype.map.call(document.querySelectorAll('#pal [data-pick]'), function (b) { return b.textContent; })")
            if SHOTS:
                pg.screenshot(path=os.path.join(SHOTS, "deck-variants.png"))
            pg.click("#pal [data-pick='variant:1']")
            pg.fill("#t-dur", "1.5")
            pg.dispatch_event("#t-dur", "change")
            trans = wait_for(lambda: sent("22&b=13%3A0") and sent("22&b=13%3A1") and sent("23&b=150"))
            check(variant_off and variants == ["From Top", "From Right", "From Left", "From Bottom"] and trans and
                  pg.evaluate("document.getElementById('t-name').textContent") == "Push",
                  "Transitions: Push chosen, its variants offered and one taken, a duration %s" % variants)
            pg.click("#tab-anim")
            # nothing selected: a click on the slide where nothing is
            r = pg.evaluate("() => { var r = document.getElementById('cv').getBoundingClientRect(); return [r.left, r.top, r.width]; }")
            k = r[2] / 19200.0
            pg.mouse.click(r[0] + 600 * k, r[1] + 10000 * k)
            off = wait_for(lambda: pg.evaluate("document.getElementById('b-addanim').disabled"))
            pg.click("#b-apane")
            pane = wait_for(lambda: pg.evaluate("!document.getElementById('apane').hidden") and sent("32&b=1"))
            sid = pg.evaluate("document.body.dataset.sid")
            for attempt in range(2):
                r = settled()                     # the slide is laid out anew beside the pane
                k = r[2] / 19200.0
                pg.mouse.click(r[0] + 1820 * k, r[1] + 2067 * k)
                pg.wait_for_timeout(600)
                # the click selected the title, or put the cursor into its
                # text: then Escape leaves the text with the shape selected
                if json.loads(req("GET", "/oo/s/%s/events?vs=0" % sid, port=REAL_PORT)[2]).get("cur", [0])[0] == 1:
                    pg.keyboard.press("Escape")
                can = wait_for(lambda: not pg.evaluate("document.getElementById('b-addanim').disabled"))
                if can:
                    break
            pg.click("#b-addanim")
            pg.click("#pal [data-pick='anim:0:2']")
            listed = wait_for(lambda: pg.evaluate("document.querySelectorAll('#a-list li').length") == 1)
            if SHOTS:
                pg.screenshot(path=os.path.join(SHOTS, "deck-pane.png"))
            check(off and pane and can and listed and sent("26&b=0%3A2"),
                  "Animations: none without a selected shape; with one, Fly In added and listed in the pane %s"
                  % [off, pane, can, listed])
            pg.click("#tab-view")
            pg.click("#b-sorter")
            sorter = pg.evaluate("document.body.classList.contains('sorter')")
            if SHOTS:
                pg.screenshot(path=os.path.join(SHOTS, "deck-sorter.png"))
            pg.drag_and_drop("#thumbs .thumb:nth-child(1)", "#thumbs .thumb:nth-child(3)", target_position={"x": 200, "y": 10})
            moved = wait_for(lambda: sent("20&b="))
            pg.click("#b-normal")
            pg.click("#b-notes")
            # upright, and painted: the notes page is white where the slide's
            # picture is not
            notes = wait_for(lambda: pg.evaluate("""() => { var c = document.getElementById('cv');
                if (!(c.height > c.width)) return false;
                var d = c.getContext('2d').getImageData(c.width >> 1, c.height >> 1, 1, 1).data;
                return d[3] > 0; }"""))
            if SHOTS:
                pg.screenshot(path=os.path.join(SHOTS, "deck-notes.png"))
            pg.click("#b-normal")
            back_ = wait_for(lambda: pg.evaluate("() => { var c = document.getElementById('cv'); return c.width > c.height; }"))
            check(sorter and moved and notes and back_,
                  "View: the slide sorter, a slide dragged in it; the notes page, upright; back to the slide %s"
                  % [sorter, moved, notes, back_])
            pg.click("#tab-show")
            pg.click("[data-do=showfirst]")
            shown = wait_for(lambda: pg.evaluate("""() => { var c = document.getElementById('show-cv');
                if (document.getElementById('show').hidden || c.classList.contains('fade')) return false;
                var d = c.getContext('2d').getImageData(c.width >> 1, (c.height * 7) >> 3, 1, 1).data;
                return d[0] + d[1] + d[2] > 150; }"""))
            if SHOTS:
                os.makedirs(SHOTS, exist_ok=True)
                pg.screenshot(path=os.path.join(SHOTS, "deck-show.png"))
            pg.keyboard.press("Escape")
            ended_ = wait_for(lambda: pg.evaluate("document.getElementById('show').hidden"))
            check(shown and ended_, "Slide show: the first slide on the whole screen, Esc ends it %s" % [shown, ended_])
            check(not errs, "no error on the page %s" % errs[:2])
            leave_page(pg, REAL_PORT)
            c.close()
        except Exception as e:
            check(False, "a presentation's ribbon in Chromium: %s" % str(e)[:300])
        b.close()

def book_read_checks(tmp):
    """The reading view of a workbook (0.30.650): a workbook that is viewed
    is shown as its editor shows it - the grid, the headers, the formula
    bar, the sheets' tabs - by a LibreOffice of the service's, and its
    reader selects cells, copies them and goes from sheet to sheet. No
    click reaches LibreOffice and nothing changes a cell. Against the real
    worker, over HTTP and in Chromium."""
    port = READ_PORT
    data = os.path.join(tmp, "data-read").encode()
    FILES["readbook"] = {"name": "Book.xlsx", "content": BUDGET}
    FILES["readbook3"] = {"name": "Three sheets.xlsx",
                          "content": xlsx_book([("Budget", [["Item", "Amount"], ["Alpha", 10]]),
                                                ("Hidden one", [["h", 1]], "hidden"), ("Third", [["t", 3]])])}
    hdr_form = {"Content-Type": "application/x-www-form-urlencoded"}

    def workers():
        return len(serving_workers(data))

    def workers_become(n, secs=15):
        t0 = time.time()
        while workers() != n and time.time() - t0 < secs:
            time.sleep(0.2)
        return workers()

    def frame(fid):
        q = "WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe="")
        form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
        st, h, html = req("POST", "/oo/view?" + q, form, hdr_form, port=port)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        return st, h, html, (m.group(1).decode() if m else None)

    def call(method, sid, verb, body=b""):
        if method == "POST":
            return req("POST", "/oo/s/%s/%s" % (sid, verb), body, hdr_form, port=port)
        return req(method, "/oo/s/%s/%s" % (sid, verb), port=port)

    def send(sid, *lines):
        return call("POST", sid, "input?vs=0", "\n".join(lines).encode())[0]

    def until(sid, pred, n=30):
        j = {}
        for _ in range(n):
            st, _, b = call("GET", sid, "events?vs=0")
            j = json.loads(b) if st == 200 else {}
            if pred(j):
                return j
            time.sleep(0.15)
        return j

    def go(v):
        return "t=a&a=8&b=" + urllib.parse.quote(v, safe="")

    def key(code):
        return "t=k&a=0&b=0&c=%d" % code

    print("== workbooks in the reading view")
    st, h, html, sid = frame("readbook")
    check(st == 200 and sid and b'<body class="frame edit read"' in html and b'data-kind="sheet"' in html and
          b'data-mode="read"' in html and b'id="namebox"' in html and b'<input id="fx" type="text" readonly' in html and
          b'id="colhdr"' in html and b'id="s-sheets"' in html and b"/editor.js" in html and b"<iframe" not in html and
          b'id="b-addsheet"' not in html and b'id="keys"' not in html and b'id="b-save"' not in html and
          b".uno:AutoSum" not in html and b'data-do="copy"' in html,
          "a workbook that is viewed has the reading view: the spreadsheet's page with the formula bar to look at, the "
          "grid and the tabs - no field for typing, no Save, no \"+\", no commands that change cells")
    check(('<a class="print" href="/oo/s/%s/view.pdf" target="_blank"' % sid).encode() in html, "its bar has Print")
    del wopi_seen[:]
    before = workers()
    st, _, b = call("POST", sid, "load")
    j = json.loads(b) if st == 200 else {}
    view1 = j.get("view")
    check(st == 200 and j.get("ok") is True and j.get("kind") == "sheet" and j.get("sheet") == "Budget" and
          workers() == before + 1, "load: LibreOffice opens the workbook for this reader %s" % j)
    st, _, b = call("POST", sid, "client?tpx=512&ttw=7680&x=0&y=0&w=15000&h=6000")
    cj = json.loads(b) if st == 200 else {}
    check(st == 200 and "B" in cj.get("c", []) and "3" in cj.get("r", []), "the grid's headers, as for the editor")
    j = until(sid, lambda j: j.get("addr") == "A1")
    check(j.get("addr") == "A1" and j.get("fx") == "Item", "the cell cursor on A1, its content in the formula bar")
    # where to go, by name: a cell, a range
    st1 = send(sid, go("B3"))
    j = until(sid, lambda j: j.get("addr") == "B3")
    one = call("GET", sid, "seltext")[2]
    st2 = send(sid, go("A1:B2"))
    until(sid, lambda j: j.get("addr", "").startswith("A1"))
    rng = call("GET", sid, "seltext")[2]
    check(st1 == 200 and j.get("fx") == "32" and one.strip() == b"32" and st2 == 200 and
          rng.replace(b"\r", b"").startswith(b"Item\tAmount\nAlpha\t10"),
          "a cell and a range are gone to by name and copied %s" % [one, rng[:40]])
    # the keys: down, Return, Shift+Up, Ctrl+Home, Tab
    send(sid, go("B3"), key(1024))
    j1 = until(sid, lambda j: j.get("addr") == "B4")
    send(sid, key(1280))
    j2 = until(sid, lambda j: j.get("addr") == "B5")
    send(sid, key(1025 | 0x1000))
    j3 = until(sid, lambda j: ":" in j.get("addr", ""))
    send(sid, key(1028 | 0x2000), key(1282))
    j4 = until(sid, lambda j: j.get("addr") == "B1")
    check(j1.get("fx") == "=SUM(B2:B3)" and j2.get("addr") == "B5" and j3.get("addr") in ("B4:B5", "B5:B4") and
          j4.get("addr") == "B1",
          "the keys move the cell cursor - down, Return, Shift+Up selects, Ctrl+Home, Tab %s"
          % [j1.get("addr"), j1.get("fx"), j2.get("addr"), j3.get("addr"), j4.get("addr")])
    st = send(sid, go("B2"), "t=u&a=.uno%3ASelectColumn")
    until(sid, lambda j: True)
    col = call("GET", sid, "seltext")[2].replace(b"\r", b"")
    st2 = send(sid, "t=u&a=.uno%3ASelectAll")
    check(st == 200 and col.startswith(b"Amount\n10\n32\n42") and st2 == 200,
          "a column is selected and copied, and all cells %s" % col[:30])
    refused = [line for line in ("t=k&a=0&b=120&c=0", key(769), key(1286), key(1283), key(1281), key(1024 | 0x4000),
                                 "t=m&a=0&b=2000&c=600&d=1&e=1&f=0", "t=a&a=7&b=x", "t=a&a=10&b=0%3ABudget",
                                 "t=a&a=11&b=New", "t=a&a=12&b=0%3ABudget", "t=a&a=6&b=255", "t=u&a=.uno%3ABold",
                                 "t=u&a=.uno%3ASelectWord", "t=u&a=.uno%3AAutoSum", "t=s&a=2&b=10&c=10",
                                 go("B3") + "\n" + "t=k&a=0&b=120&c=0")
               if send(sid, line) != 400]
    check(not refused, "a character, F2, Delete, Backspace, Escape, Alt, the mouse, a cell's content, a new, "
                       "renamed or deleted sheet, a colour, a command that changes or is a text's, a text's "
                       "selection - and a request with one of them among what goes to a cell - are refused %s" % refused)
    gone = [call(m, sid, v)[0] for m, v in (("POST", "save"), ("POST", "paste?vs=0"), ("GET", "lists"), ("GET", "pages"))]
    j = until(sid, lambda j: True)
    posts = [f for m, f, _ in wopi_seen if m == "POST" and f == "readbook"]
    check(gone == [404] * 4 and "unsaved" not in j and not posts and workers() == before + 1,
          "save, paste, the lists and the pages do not exist for it; nothing is unsaved, nothing went to the host %s"
          % gone)
    # sheets: a tab, Ctrl+Page Up over the hidden one; and a second reader
    _, _, _, sid3 = frame("readbook3")
    call("POST", sid3, "load")
    j = until(sid3, lambda j: "sheets" in j)
    send(sid3, "t=a&a=9&b=" + urllib.parse.quote("2:Third", safe=""))
    j1 = until(sid3, lambda j: j.get("part") == 2 and j.get("fx") == "t")
    send(sid3, key(1030 | 0x2000))
    j2 = until(sid3, lambda j: j.get("part") == 0)
    check(j.get("sheets") == [["Budget", 0], ["Hidden one", 1], ["Third", 0]] and j1.get("part") == 2 and
          j2.get("part") == 0 and "unsaved" not in j2,
          "a reader goes to a sheet by its tab, and back with Ctrl+Page Up over the hidden one")
    _, _, _, sid2 = frame("readbook")
    st, _, b = call("POST", sid2, "load")
    j2 = json.loads(b) if st == 200 else {}
    check(j2.get("ok") and view1 is not None and j2.get("view") != view1 and workers() == before + 2,
          "a second reader of the same version shares the LibreOffice, with a view and a cell cursor of his own")
    for s_ in (sid, sid2, sid3):
        call("POST", s_, "close")
    n = workers_become(before)
    check(n == before and "reading ended: Book.xlsx" in server_log(tmp),
          "closed by the last reader, the workbook's LibreOffice ends")

    # in Chromium
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - skipped")
        return
    with sync_playwright() as p:
        br = p.chromium.launch()

        def open_page(fid):
            global EDIT_HOST_PAGE
            EDIT_HOST_PAGE = ("""<!DOCTYPE html><html><body><form id="f" method="post" action="http://127.0.0.1:%d/oo/view?WOPISrc=%s">
<input type="hidden" name="access_token" value="%s"><input type="hidden" name="access_token_ttl" value="0"></form>
<script>document.getElementById('f').submit();</script></body></html>"""
                              % (READ_PORT, urllib.parse.quote(wopisrc(fid), safe=""), TOKEN))
            c = br.new_context(viewport={"width": 1280, "height": 800})
            c.grant_permissions(["clipboard-read", "clipboard-write"], origin="http://127.0.0.1:%d" % READ_PORT)
            pg = c.new_page()
            errs, lines, bad, pdfs = [], [], [], []
            pg.on("pageerror", lambda e: errs.append(str(e)))

            def seen(r):
                if "/input" in r.url and r.post_data:
                    lines.extend(r.post_data.split("\n"))
                elif re.search(r"/(paste|lists|save|pages)\b", r.url):
                    bad.append(r.url)
                elif r.url.endswith("/view.pdf"):
                    pdfs.append(r.url)
            c.on("request", seen)

            # Every answer of 400 and above to the page is a finding but one:
            # 503 with Retry-After is the server's "busy" (edit_call: too
            # many of this document's requests wait for its worker already),
            # and the page asks again (editor.js: tiles, the poll; the
            # selection's text is fetched again by the copy). The ordinary
            # run never gets there; under ThreadSanitizer, which makes the
            # server several times slower, a repaint's tiles and the
            # selection's text do.
            def answered(r):
                if "/oo/s/" not in r.url or r.status < 400:
                    return
                if r.status == 503 and r.headers.get("retry-after"):
                    return
                bad.append((r.status, r.url))
            c.on("response", answered)
            pg.goto("http://127.0.0.1:%d/edithost.html" % MOCK_PORT)
            pg.wait_for_url("**/oo/view**", timeout=15000)
            pg.wait_for_selector("#wait", state="hidden", timeout=30000)
            return c, pg, errs, lines, bad, pdfs

        def wait_for(pg, pred, secs=10):
            t0 = time.time()
            while not pred() and time.time() - t0 < secs:
                pg.wait_for_timeout(100)
            return pred()

        try:
            c, pg, errs, lines, bad, pdfs = open_page("readbook")
            name = lambda: pg.input_value("#namebox")
            fx = lambda: pg.input_value("#fx")
            first = wait_for(pg, lambda: name() == "A1" and fx() == "Item")
            # where the cells are: the headers of the window, at 100 %
            # (15 twips a pixel - which tiles of 7680 twips and 512 pixels
            # are), from the session of the page
            sid = pg.evaluate("document.body.dataset.sid")
            # Asked again while the server says "busy" (503 with
            # Retry-After), as the page asks again: the page's own tiles
            # are on their way to the same worker, and on a small machine
            # four requests are all that may wait for one document. In one
            # full run of 1.0.1930 this call was not answered with 200, and
            # all the test said was that the answer had no "c" - which
            # answer it was, it says now.
            asked = time.time()
            st, h, b = call("POST", sid, "client?tpx=512&ttw=7680&x=0&y=0&w=15000&h=6000")
            while st == 503 and h.get("Retry-After") and time.time() - asked < 20:
                pg.wait_for_timeout(250)
                st, h, b = call("POST", sid, "client?tpx=512&ttw=7680&x=0&y=0&w=15000&h=6000")
            if st != 200:
                raise RuntimeError("the headers of the window were answered with %d %r" % (st, b[:60]))
            cj = json.loads(b)

            def mid(a, label):
                # [first, start, label, end, label, end, ...]
                start = a[1]
                for i in range(2, len(a) - 1, 2):
                    if a[i] == label:
                        return (start + a[i + 1]) / 2
                    start = a[i + 1]
                return None
            box = pg.evaluate("(function () { var b = document.getElementById('sheet').getBoundingClientRect(); "
                              "return [b.left, b.top]; })()")
            at = lambda col, row: (box[0] + mid(cj["c"], col), box[1] + mid(cj["r"], row))
            pg.mouse.click(*at("B", "3"))
            clicked = wait_for(pg, lambda: name() == "B3" and fx() == "32")
            pg.keyboard.down("Shift")
            pg.mouse.click(*at("A", "1"))
            pg.keyboard.up("Shift")
            ranged = wait_for(pg, lambda: name() in ("A1:B3", "B3:A1"))
            pg.wait_for_timeout(400)
            pg.keyboard.press("Control+c")
            copied = wait_for(pg, lambda: pg.evaluate("navigator.clipboard.readText()").replace("\r", "")
                              .startswith("Item\tAmount\nAlpha\t10\nBeta\t32"))
            check(first and clicked and ranged and copied,
                  "in Chromium: a click goes to the cell, Shift and a click select a range, Ctrl+C copies it %s"
                  % [name(), fx(), pg.evaluate("navigator.clipboard.readText()")[:30]])
            pg.mouse.click(*at("B", "3"))
            wait_for(pg, lambda: name() == "B3")
            pg.keyboard.press("ArrowDown")
            down = wait_for(pg, lambda: name() == "B4" and fx() == "=SUM(B2:B3)")
            pg.keyboard.type("x")
            pg.keyboard.press("Delete")
            pg.keyboard.press("F2")
            pg.keyboard.press("Backspace")
            pg.mouse.dblclick(*at("B", "4"))
            pg.mouse.move(*at("A", "1"))
            pg.mouse.down()
            pg.mouse.move(*at("B", "2"), steps=4)
            pg.mouse.up()
            dragged = wait_for(pg, lambda: name() in ("A1:B2", "B2:A1"))
            pg.mouse.click(*at("B", "4"))
            same = wait_for(pg, lambda: name() == "B4" and fx() == "=SUM(B2:B3)")
            pg.wait_for_selector("#colhdr", state="visible", timeout=30000)
            pg.click("#colhdr", position={"x": mid(cj["c"], "B"), "y": 5})
            column = wait_for(pg, lambda: name().startswith("B1:B") or name().startswith("B:B"))
            allowed = re.compile(r"^(t=k&a=[01]&b=0&c=\d+|t=u&a=\.uno%3A(SelectAll|SelectColumn|SelectRow)|t=a&a=[89]&b=.+)$")
            stray = [l for l in lines if not allowed.match(l)]
            check(down and dragged and same and column and not stray and not bad and not errs,
                  "the arrows move the cell cursor; typing, Delete, F2, Backspace and a double click change nothing; a "
                  "drag selects, a header its column - and the page sends nothing but where to go, keys that move "
                  "and what selects %s" % [name(), fx(), stray[:3], bad[:2], errs[:1]])
            pg.keyboard.press("Control+p")
            printed = wait_for(pg, lambda: len(pdfs) >= 1)
            check(printed, "Ctrl+P opens the PDF of the workbook")
            leave_page(pg, READ_PORT)
            c.close()
            c, pg, errs, lines, bad, pdfs = open_page("readbook3")
            tabs = lambda: pg.evaluate("Array.prototype.map.call(document.querySelectorAll('#s-sheets button'), "
                                       "function (b) { return b.textContent + (b.getAttribute('aria-selected') === 'true' ? '*' : ''); })")
            shown = wait_for(pg, lambda: tabs() == ["Budget*", "Third"])
            # wait for the tab element itself before clicking it: under
            # concurrent load the workbook can still be opening when we get
            # here, and a bare click would sit on a 30s selector timeout
            pg.wait_for_selector("#s-sheets button[data-i='2']", state="visible", timeout=30000)
            pg.click("#s-sheets button[data-i='2']")
            went = wait_for(pg, lambda: tabs() == ["Budget", "Third*"] and pg.input_value("#fx") == "t")
            pg.dblclick("#s-sheets button[data-i='2']")
            pg.wait_for_timeout(300)
            no_rename = pg.evaluate("document.querySelector('#s-sheets input') === null")
            check(shown and went and no_rename and not pg.query_selector("#b-addsheet") and not errs and not bad,
                  "the tabs of the sheets that are not hidden: a click shows a sheet, a double click renames none, "
                  "and there is no \"+\" %s" % [tabs(), errs[:1], bad[:2]])
            leave_page(pg, READ_PORT)
            c.close()
        except Exception as e:
            check(False, "the reading view of a workbook in Chromium: %s" % str(e)[:300])
        br.close()


def blank_checks(tmp):
    """Workbooks where LibreOffice draws none - LibreOffice 25.8 and later on
    Windows, whose every tile of a spreadsheet is black but for its first
    pixel (lokworker.c, sheet_drawn; the test worker lokworker-blank paints
    them that way). The workbook is not edited, the page and the log say
    why, and a text is edited all the same. And WorkbookLibreOfficeProgramDir:
    the LibreOffice that edits workbooks, and nothing else."""
    caps = {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True, "SupportsGetLock": True}
    FILES["blankbook"] = {"name": "Black.xlsx", "content": BUDGET, "extra": dict(caps)}
    FILES["blanktext"] = {"name": "Still drawn.docx", "content": HELLO, "extra": dict(caps)}
    FILES["dirbook"] = {"name": "Own LibreOffice.xlsx", "content": BUDGET, "extra": dict(caps)}
    FILES["dirtext"] = {"name": "Usual LibreOffice.docx", "content": HELLO, "extra": dict(caps)}
    FILES["blankdeck"] = {"name": "Black slides.pptx", "content": DECK}
    for fid in ("blankbook", "blanktext", "dirbook", "dirtext"):
        LOCKS[fid] = ""
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}

    def start(name, **over):
        data = os.path.join(tmp, "data-" + name)
        env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(BLANK_PORT), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % BLANK_PORT,
                   WOPI_DATA_DIR=data, WOPI_EDITING="1")
        env.update(over)
        os.makedirs(data, exist_ok=True)
        path = os.path.join(tmp, "%s.log" % name)
        lf = open(path, "w")
        p = server_start(name, env, lf, path)
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", BLANK_PORT), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        return p, lf, path, data.encode()

    def open_view(fid, mode="view"):
        # a presentation that is viewed (0.30.640): its page, and its load
        st, h, html = req("POST", "/oo/%s?WOPISrc=%s" % (mode, urllib.parse.quote(wopisrc(fid), safe="")), form, hdr,
                          port=BLANK_PORT)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        b = "/oo/s/" + m.group(1).decode() if m else "/oo/s/none"
        st, _, body = req("POST", b + "/load", b"", hdr, port=BLANK_PORT)
        try:
            return b, json.loads(body), html
        except ValueError:
            return b, None, html

    def open_edit(fid):
        st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe=""), form, hdr,
                          port=BLANK_PORT)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        b = "/oo/s/" + m.group(1).decode() if m else "/oo/s/none"
        st, _, body = req("POST", b + "/load", b"", hdr, port=BLANK_PORT)
        try:
            return b, json.loads(body)
        except ValueError:
            return b, None

    def lodirs(data):
        # the LibreOffice directory each worker of a document was given:
        # "lokworker <lodir> <profile> edit <input>", the profile in its data
        # - or "... warm -" (serving_workers), its document the in.<ext> of
        # its job directory, where the service put it (app.c, doc_start)
        out = []
        for pid in serving_workers(data):
            try:
                with open("/proc/%d/cmdline" % pid, "rb") as f:
                    a = f.read().split(b"\0")
            except OSError:
                continue
            doc = a[4]
            if a[3] == b"warm":
                job = os.path.dirname(a[2])
                ins = [n for n in os.listdir(job) if n.startswith(b"in.")] if os.path.isdir(job) else []
                doc = ins[0] if ins else b""
            out.append((doc.rsplit(b".", 1)[-1].decode(), a[1].decode()))
        return sorted(out)

    p, lf, path, _ = start("workbooks-black", WOPI_WORKER=os.path.join(BUILD, "lokworker-blank"), WOPI_READING="2")
    try:
        b, j = open_edit("blankbook")
        t0 = time.time()
        while LOCKS.get("blankbook") and time.time() - t0 < 10:
            time.sleep(0.1)
        with open(path, encoding="utf-8", errors="replace") as f:
            log = f.read()
        check(j == {"ok": False, "why": "draw"} and LOCKS.get("blankbook") == "" and
              "edit open failed: LibreOffice draws no workbook" in log and "tdf#174143" in log and
              "The LibreOffice used was the one in /usr/lib/libreoffice/program (LibreOfficeProgramDir; "
              "WorkbookLibreOfficeProgramDir is not set)" in log and "25.2.7" in log,
              "a workbook LibreOffice draws black is not edited: the page is told why, the lock goes back, and the "
              "log names the defect, the LibreOffice that was used and the remedy %s" % j)
        req("POST", b + "/close", b"", hdr, port=BLANK_PORT)
        # a presentation whose slides LibreOffice draws black: the PDF
        b, j, _ = open_view("blankdeck")
        with open(path, encoding="utf-8", errors="replace") as f:
            log = f.read()
        st, _, pdf = req("GET", b + "/view.pdf", port=BLANK_PORT)
        check(j == {"ok": False, "why": "draw"} and
              "reading view not opened, the PDF view is shown: LibreOffice draws no slide" in log and
              "Presentations are shown by the LibreOffice of WorkbookLibreOfficeProgramDir where that is set" in log and
              st == 200 and pdf.startswith(b"%PDF-"),
              "a presentation LibreOffice draws black is not shown on slides: the log says why and what helps, and "
              "the PDF is there instead %s" % j)
        req("POST", b + "/close", b"", hdr, port=BLANK_PORT)
    finally:
        server_stop(p)
        lf.close()
    # the same with WorkbookLibreOfficeProgramDir set to a LibreOffice that
    # draws black too - LibreOffice 26.2 on the first Windows server: the
    # log names that one
    p, lf, path, _ = start("workbooks-black-own", WOPI_WORKER=os.path.join(BUILD, "lokworker-blank"),
                           WOPI_BOOK_LO_DIR="/usr/lib/libreoffice/program")
    try:
        LOCKS["blankbook"] = ""
        b, j = open_edit("blankbook")
        with open(path, encoding="utf-8", errors="replace") as f:
            log = f.read()
        check(j == {"ok": False, "why": "draw"} and
              "The LibreOffice used was the one in /usr/lib/libreoffice/program (WorkbookLibreOfficeProgramDir)" in log,
              "... and where WorkbookLibreOfficeProgramDir names a LibreOffice that draws black as well, the log says "
              "it was that one %s" % j)
        req("POST", b + "/close", b"", hdr, port=BLANK_PORT)
        b, j = open_edit("blanktext")
        check(j and j.get("ok") is True, "... and a text on the same server is edited %s" % j)
        req("POST", b + "/close", b"", hdr, port=BLANK_PORT)
    finally:
        server_stop(p)
        lf.close()
    # a LibreOffice of their own for workbooks: a directory of another name
    # with the same LibreOffice in it, so that the two can be told apart
    books = os.path.join(tmp, "lo-for-workbooks")
    os.symlink("/usr/lib/libreoffice/program", books)
    p, lf, path, data = start("workbooks-own-lo", WOPI_BOOK_LO_DIR=books, WOPI_READING="2")
    try:
        b1, j1 = open_edit("dirbook")
        b2, j2 = open_edit("dirtext")
        b3, j3, _ = open_view("blankdeck")
        dirs = lodirs(data)
        check(j1 and j1.get("ok") is True and j1.get("kind") == "sheet" and j2 and j2.get("ok") is True and
              j3 and j3.get("ok") is True and j3.get("kind") == "slides" and
              dirs == [("docx", "/usr/lib/libreoffice/program"), ("pptx", books), ("xlsx", books)],
              "WorkbookLibreOfficeProgramDir: a workbook is edited and a presentation shown with that LibreOffice, "
              "a text edited with the usual one %s" % dirs)
        for b in (b1, b2, b3):
            req("POST", b + "/close", b"", hdr, port=BLANK_PORT)
    finally:
        server_stop(p)
        lf.close()
    # a server without the reading view (ReadingViewDocuments 0): no
    # LibreOffice of its own shows presentations - viewed, they are the
    # PDF, and a meeting's page shows the PDF in a frame, as before 0.30.640
    p, lf, path, data = start("no-reading", WOPI_READING="0", WOPI_BROADCAST="1")
    try:
        st, h, html = req("POST", "/oo/view?WOPISrc=" + urllib.parse.quote(wopisrc("blankdeck"), safe=""), form, hdr,
                          port=BLANK_PORT)
        b, j, htmlP = open_view("blankdeck", "present")
        check(st == 200 and b"<iframe" in html and b"slides.js" not in html and
              b'data-role="presenter"' in htmlP and b'data-pdf="1"' in htmlP and b"slides.js" in htmlP and
              j is None,
              "without the reading view a presentation is the PDF, and a meeting's page is told to show the PDF "
              "(load does not exist for it) %s" % j)
        req("POST", b + "/close", b"", hdr, port=BLANK_PORT)
    finally:
        server_stop(p)
        lf.close()


def deaf_read_checks():
    """A text of three pages in the reading view of a LibreOffice as on
    Windows (lokworker-deaf): at its load it has laid out part of the text
    and says nothing of the rest to anybody, and what is not a page comes
    out of it opaque black. The page is told the whole size at its first
    poll, and between the pages and beside them the tiles are transparent."""
    FILES["deafread"] = {"name": "Three pages.docx", "content": THREE_PAGES}
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    st, h, html = req("POST", "/oo/view?WOPISrc=" + urllib.parse.quote(wopisrc("deafread"), safe=""), form, hdr,
                      port=DEAF_PORT)
    m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
    b = "/oo/s/" + (m.group(1).decode() if m else "none")
    j = json.loads(req("POST", b + "/load", b"", hdr, port=DEAF_PORT)[2] or b"{}")
    ev = json.loads(req("GET", b + "/events?vs=0", port=DEAF_PORT)[2] or b"{}")
    st, _, body = req("GET", b + "/pages", port=DEAF_PORT)
    p = json.loads(body).get("p", []) if st == 200 else []
    loaded_h, polled_h = j.get("h", 0), (ev.get("doc") or [0, 0])[1]
    check(b'data-mode="read"' in html and j.get("ok") and len(p) == 12 and polled_h >= p[9] + p[11] and
          loaded_h < p[9] and ev.get("inval"),
          "a text laid out late, as on Windows: the first poll has the size of all three pages, and has it all "
          "painted again %s" % [loaded_h, polled_h, len(p) // 4])
    # a tile across the gap between the first two pages and the margin
    # beside them, at 100 %: 15 twips to a pixel
    y0 = p[1] + p[3] - 15 * 20
    st, _, tile = req("GET", b + "/tile?part=0&x=0&y=%d&tw=3840&th=3840&cw=256&ch=256" % y0, port=DEAF_PORT)
    alpha = lambda col, row: tile[(row * 256 + col) * 4 + 3]
    gap = range(22, 22 + (p[5] - (p[1] + p[3])) // 15 - 2)       # rows wholly between the pages
    margin = range(0, p[0] // 15 - 1)                           # columns wholly left of them
    check(st == 200 and len(tile) == 256 * 256 * 4 and all(alpha(c, r) == 0 for r in gap for c in range(256)) and
          all(alpha(c, r) == 0 for r in range(0, 18) for c in margin) and alpha(100, 10) == 255,
          "between the pages and beside them the tile is transparent, not black; the page is opaque")
    req("POST", b + "/close", b"", hdr, port=DEAF_PORT)


def real_docm_checks(port=REAL_PORT, fid="realdocm", how="real worker"):
    """A macro-enabled document edited with the real LibreOffice: what was
    typed is saved, in the same format, and the macro project with every
    one of its streams as it was. Also with the worker that is not told
    when a save is done (DEAF_PORT): its direct save has to keep the
    macros as well."""
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    LOCKS[fid] = ""
    st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe=""), form, hdr, port=port)
    m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
    check(st == 200 and m is not None, "%s: a macro-enabled document opens in the editor" % how)
    if not m:
        return
    b = "/oo/s/" + m.group(1).decode()
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])
    for ch in "MACRO ":
        for a in (0, 1):
            req("POST", b + "/input", ("t=k&a=%d&b=%d&c=0" % (a, ord(ch))).encode(), hdr, port=port)
    st, h, body = req("POST", b + "/save", b"", port=port)
    saved = puts.get(fid, b"")
    streams, ctype, text = {}, b"", ""
    try:
        with zipfile.ZipFile(io.BytesIO(saved)) as z:
            ctype = z.read("[Content_Types].xml")
            streams = cfb_streams(z.read("word/vbaProject.bin"))
        text = docx_text_bytes(saved)
    except Exception as e:
        text = "(%s)" % e
    check(j.get("ok") and st == 200 and json.loads(body).get("ok") is True and b"macroEnabled" in ctype
          and streams == cfb_streams(VBA_PROJECT) and "MACRO" in text,
          "%s: a .docm is saved as a .docm with the typed text and its macro project, stream for stream "
          "(%s, %s)" % (how, sorted(streams), text[:40]))
    req("POST", b + "/close", b"", port=port)
    check(LOCKS.get(fid) == "", "%s: the lock of the macro-enabled document is released on close" % how)

def real_edit_checks():
    # the same HTTP flow as edit_checks/coauth_checks, but against the REAL
    # lokworker and LibreOffice, with assertions on real outcomes
    port = REAL_PORT
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}

    def open_editor(fid):
        q = "WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe="")
        st, h, html = req("POST", "/oo/edit?" + q, form, hdr, port=port)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        return "/oo/s/" + m.group(1).decode() if m else None

    def key(b, ch, up=True):
        req("POST", b + "/input", ("t=k&a=0&b=%d&c=0" % ord(ch)).encode(), hdr, port=port)   # press
        if up:
            req("POST", b + "/input", ("t=k&a=1&b=%d&c=0" % ord(ch)).encode(), hdr, port=port)  # release

    def text_of(fid):
        saved = puts.get(fid, b"")
        return docx_text_bytes(saved) if saved[:2] == b"PK" else ""

    LOCKS["realedit"] = ""
    b = open_editor("realedit")
    check(b is not None, "real worker: the editor frame opens")
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])
    check(j.get("ok") and j.get("w", 0) > 0 and j.get("h", 0) > 0 and (j.get("w"), j.get("h")) != (12000, 15000),
          "real worker: LibreOffice loads the document (%sx%s twips)" % (j.get("w"), j.get("h")))
    # the request that ended the real worker before tiles had bounds: one
    # twip on 4096 x 4096 pixels. It no longer reaches LibreOffice.
    st = req("GET", b + "/tile?part=0&x=0&y=0&tw=1&th=1&cw=4096&ch=4096", port=port)[0]
    check(st == 400, "real worker: a tile request far beyond any zoom is refused (%s) ..." % st)
    st, h, px = req("GET", b + "/tile?part=0&x=0&y=0&tw=3840&th=3840&cw=256&ch=256", port=port)
    dark = sum(1 for i in range(0, len(px) - 3, 4)
               if px[i + 3] == 255 and px[i] < 100 and px[i + 1] < 100 and px[i + 2] < 100)
    check(st == 200 and len(px) == 256 * 256 * 4 and dark > 50,
          "real worker: the tile shows rendered text as straight RGBA (%d dark pixels)" % dark)
    for ch in "REALEDIT":
        key(b, ch)
    st, h, body = req("POST", b + "/save", b"", port=port)
    check(st == 200 and json.loads(body).get("ok") and puts.get("realedit", b"")[:2] == b"PK",
          "real worker: save PutFiles a real docx")
    check("REALEDIT" in text_of("realedit"), "real worker: the typed text is in the saved document")
    # an allowed command passes both allowlists (service and worker) and is
    # acknowledged by real LibreOffice; a refused one never reaches it
    st = req("POST", b + "/input", b"t=u&a=.uno%3ABold", hdr, port=port)[0]
    check(st == 200, "real worker: an allowlisted UNO command is accepted end to end")
    st = req("POST", b + "/input", b"t=u&a=.uno%3AOpen", hdr, port=port)[0]
    check(st == 400, "real worker: a command outside the allowlist is refused")
    # the worst case: a save arriving between a key's press and its release
    key(b, "Q", up=False)
    req("POST", b + "/save", b"", port=port)
    check("REALEDITQ" in text_of("realedit"), "real worker: a save between key press and release keeps that key")
    req("POST", b + "/close", b"", port=port)
    check(LOCKS.get("realedit") == "", "real worker: the host lock is released on close")

    # The key codes of the editor page, taken from the script as the server
    # delivers it and sent to LibreOffice: each key must do what its name says.
    # (Up and Down were once swapped in that table; nothing but LibreOffice
    # itself can tell.) The document has two one-line paragraphs and the
    # cursor starts at the very beginning.
    st, h, js = req("GET", "/oo/static/%s/editor.js" % VER, port=port)
    m = re.search(rb"var KEY = \{([^}]*)\}", js)
    K = {k.decode(): int(v) for k, v in re.findall(rb"(\w+): (\d+)", m.group(1))} if m else {}
    names = ("Enter", "Escape", "Tab", "Backspace", "Delete", "ArrowLeft", "ArrowRight", "ArrowUp",
             "ArrowDown", "Home", "End", "PageUp", "PageDown")
    check(st == 200 and all(n in K for n in names), "real worker: editor.js carries a code for every navigation key")
    LOCKS["realkeys"] = ""
    b = open_editor("realkeys")
    json.loads(req("POST", b + "/load", b"", port=port)[2])

    def nav(name, times=1):
        for _ in range(times):
            req("POST", b + "/input", ("t=k&a=0&b=0&c=%d" % K.get(name, 0)).encode(), hdr, port=port)

    def saved_paras():
        req("POST", b + "/save", b"", port=port)
        saved = puts.get("realkeys", b"")
        if saved[:2] != b"PK":
            return [], ""
        x = zipfile.ZipFile(io.BytesIO(saved)).read("word/document.xml").decode("utf-8", "replace")
        return ["".join(re.findall(r"<w:t[^>]*>([^<]*)</w:t>", p)) for p in re.findall(r"<w:p[ >].*?</w:p>", x, flags=re.S)], x

    nav("End"); key(b, "1")
    nav("Home"); key(b, "2")
    nav("ArrowRight"); key(b, "3")
    nav("ArrowLeft", 2); key(b, "4")
    p, x = saved_paras()
    p1 = p[0] if p else ""
    check(p1.endswith("end-to-end1"), "real worker: End moves to the end of the line (%r)" % p1)
    check(p1.startswith("2"), "real worker: Home moves to the start of the line")
    check("H3ello" in p1, "real worker: ArrowRight moves one character to the right")
    check(p1.startswith("24H3"), "real worker: ArrowLeft moves one character to the left")
    nav("ArrowDown"); key(b, "5")
    nav("ArrowUp"); key(b, "6")
    p, x = saved_paras()
    check(len(p) == 2 and "5" in p[1] and "5" not in p[0], "real worker: ArrowDown moves to the next line (%r)" % p)
    check(len(p) == 2 and "6" in p[0] and "6" not in p[1], "real worker: ArrowUp moves to the previous line")
    key(b, "7"); key(b, "8"); nav("Backspace")
    nav("Home"); nav("Delete")
    nav("Tab")
    nav("Enter")
    p, x = saved_paras()
    whole = "".join(p)
    check("7" in whole and "8" not in whole, "real worker: Backspace deletes the character before the cursor")
    check(len(p) == 3 and p[1].startswith("4H"), "real worker: Delete deletes the character after the cursor (%r)" % p)
    check(x.count("<w:tab/>") == 1, "real worker: Tab inserts a tab")
    check(len(p) == 3, "real worker: Enter starts a new paragraph")
    # these three have no effect that this document could show (one page,
    # nothing to cancel); at least they must be LibreOffice's codes
    check((K.get("PageUp"), K.get("PageDown"), K.get("Escape")) == (1030, 1031, 1281),
          "real worker: PageUp, PageDown and Escape carry the awt.Key codes")
    req("POST", b + "/close", b"", port=port)

    # co-authoring with two real LibreOffice views
    LOCKS["realco"] = ""
    ba, bb = open_editor("realco"), open_editor("realco")
    ja = json.loads(req("POST", ba + "/load", b"", port=port)[2])
    jb = json.loads(req("POST", bb + "/load", b"", port=port)[2])
    check(ja.get("ok") and jb.get("ok") and ja.get("view") != jb.get("view"),
          "real worker: two editors get separate LibreOffice views")
    for ch in "ALPHA":
        key(ba, ch)
    for ch in "BRAVO":
        key(bb, ch)
    req("POST", bb + "/save", b"", port=port)
    t = text_of("realco")
    check("ALPHA" in t and "BRAVO" in t, "real worker: one save carries both editors' text (%r)" % t[:40])
    req("POST", ba + "/close", b"", port=port)
    req("POST", bb + "/close", b"", port=port)
    check(LOCKS.get("realco") == "", "real worker: the co-authoring lock is released when both leave")

    # -- what the page of 0.30 is told and can ask for, from LibreOffice itself
    LOCKS["realnew"] = ""
    b = open_editor("realnew")
    j0 = json.loads(req("POST", b + "/load", b"", port=port)[2])

    def inp(lines, vs=0):
        st, h, body = req("POST", b + "/input?vs=%d" % vs, "\n".join(lines).encode(), hdr, port=port)
        return json.loads(body) if st == 200 else {"status": st}

    def press(code):
        return inp(["t=k&a=0&b=0&c=%d" % code])

    def typed(text):
        return inp([l for ch in text for l in ("t=k&a=0&b=%d&c=0" % ord(ch), "t=k&a=1&b=%d&c=0" % ord(ch))])

    def state(want, limit=8.0):
        """the view's state once LibreOffice has reported what is waited for:
        it reports the states of the commands from a timer, up to a second
        and more after the input"""
        t0 = time.time()
        while True:
            j = json.loads(req("GET", b + "/events?vs=0", port=port)[2])
            if want(j.get("st", {})) or time.time() - t0 > limit:
                return j
            time.sleep(0.15)

    def seltext():
        return req("GET", b + "/seltext", port=port)[2].decode("utf-8", "replace")

    j = state(lambda st: "CharFontName" in st and "StatePageNumber" in st and "Undo" in st)
    st0 = j.get("st", {})
    check(j.get("cur", [0])[0] == 1 and j.get("cur")[4] > 100 and j.get("doc") == [j0.get("w"), j0.get("h")] and j.get("sel") == []
          and st0.get("Bold") == "false" and st0.get("CharFontName") and st0.get("FontHeight") not in (None, "", "0")
          and st0.get("StatePageNumber", "").startswith("Page 1 of 1") and st0.get("Undo") == "disabled"
          and "unsaved" not in j,
          "real worker: a view is told its cursor, the document's size and the states of the commands, and an opened "
          "document is not unsaved %s" % {k: st0.get(k) for k in ("CharFontName", "FontHeight", "StatePageNumber", "Undo")})
    c0 = j.get("cur")
    j = press(1029)                                      # End
    c1 = j.get("cur")
    j = typed("xyz")
    c2 = j.get("cur")
    check(c1 and c2 and c1[1] > c0[1] and c1[2] == c0[2] and c2[1] > c1[1] and j.get("unsaved") is True and len(j.get("inval", [])) >= 4,
          "real worker: the cursor comes back with the answer to the input that moved it (%s %s %s)" % (c0[1:3], c1[1:3], c2[1:3]))
    j = press(1026 | 0x1000)                             # Shift+Left
    j = press(1026 | 0x1000)
    check(len(j.get("sel", [])) == 4 and j["sel"][2] > 50 and seltext() == "yz",
          "real worker: Shift with a cursor key selects, and the selected text can be fetched (%r)" % seltext())
    inp(["t=u&a=.uno%3ABold"])
    j = state(lambda st: st.get("Bold") == "true" and st.get("Undo") == "enabled")
    check(j.get("st", {}).get("Bold") == "true" and j["st"].get("Undo") == "enabled",
          "real worker: Bold on the selection is reported as the state of the command, and Undo as possible")
    font = "Liberation Serif"
    vals = inp(["t=a&a=1&b=" + urllib.parse.quote(font), "t=a&a=2&b=18", "t=a&a=3&b=255", "t=a&a=4&b=16776960"])
    j = state(lambda st: st.get("CharFontName") == font and st.get("FontHeight") == "18" and st.get("Color") == "255"
              and st.get("CharBackColor") == "16776960")
    got = {k: j.get("st", {}).get(k) for k in ("CharFontName", "FontHeight", "Color", "CharBackColor")}
    check("status" not in vals and got == {"CharFontName": font, "FontHeight": "18", "Color": "255", "CharBackColor": "16776960"},
          "real worker: font, size, colour and highlight are applied to the selection %s" % got)
    inp(["t=a&a=5&b=Heading%201"])
    j = state(lambda st: st.get("StyleApply") == "Heading 1")
    check(j.get("st", {}).get("StyleApply") == "Heading 1", "real worker: a paragraph style is applied (%r)" % j.get("st", {}).get("StyleApply"))
    lists = json.loads(req("GET", b + "/lists", port=port)[2])
    check(font in lists.get("fonts", []) and len(lists["fonts"]) > 3 and "Heading 1" in lists.get("styles", [])
          and all(isinstance(x, str) and x for x in lists["fonts"] + lists["styles"]),
          "real worker: the lists have LibreOffice's fonts (%d) and the document's paragraph styles (%d)"
          % (len(lists.get("fonts", [])), len(lists.get("styles", []))))
    # text in as one piece - with what no key event carries - and out again
    press(1029 | 0x2000)                                 # Ctrl+End
    st, h, body = req("POST", b + "/paste", " PASTED ä\U0001F600 here".encode(), {"Content-Type": "text/plain; charset=utf-8"}, port=port)
    inp(["t=u&a=.uno%3ASelectAll"])
    whole = seltext()
    check(st == 200 and " PASTED ä\U0001F600 here" in whole and "Hello WOPI" in whole,
          "real worker: pasted text is in the document, and \"select all\" gives the text of all of it (%r)" % whole[-30:])
    # words by Ctrl, and the document's ends
    press(1028 | 0x2000)                                 # Ctrl+Home
    j = press(1027 | 0x2000 | 0x1000)                    # Ctrl+Shift+Right: a word
    word = seltext()
    j2 = press(1029 | 0x2000)                            # Ctrl+End
    check(word.strip() == "Hello" and j2.get("cur", [0, 0, 0])[2] > j.get("cur", [0, 0, 0])[2],
          "real worker: Ctrl moves by a word and to the ends of the document (%r)" % word)
    # tiles in bands: what LibreOffice painted, and nothing twice
    q = "/tile?part=0&x=0&y=0&tw=7680&th=7680&cw=512&ch=512"
    raw = req("GET", b + q, port=port)[2]
    st, h, body = req("GET", b + q + "&z=0", port=port)
    bands = tile_bands(body, 512, 512) if st == 200 else []
    numbers = "".join(n for n, px in bands)
    again = req("GET", b + q + "&z=" + numbers, port=port)[2]
    check(len(bands) == 16 and b"".join(px for n, px in bands) == raw and len(body) < len(raw) // 6 and len(again) == 145,
          "real worker: a tile of text comes in bands, packed to %d bytes of %d, and in %d bytes when asked for again"
          % (len(body), len(raw), len(again)))
    press(1028 | 0x2000)
    typed("Q")
    raw2 = req("GET", b + q, port=port)[2]
    st, h, body = req("GET", b + q + "&z=" + numbers, port=port)
    bands2 = tile_bands(body, 512, 512) if st == 200 else []
    changed = [px is not None for n, px in bands2].count(True)
    merged = b"".join(px2 if px2 is not None else px for (n, px), (n2, px2) in zip(bands, bands2))
    check(1 <= changed <= 4 and merged == raw2 and raw2 != raw and len(body) < 40000,
          "real worker: a typed letter changes %d of the tile's 16 bands, which is what is sent (%d bytes)" % (changed, len(body)))
    # a page break: the document is longer, and says so
    press(1029 | 0x2000)
    inp(["t=u&a=.uno%3AInsertPagebreak"])
    j = state(lambda st: "2" in st.get("StatePageNumber", ""))
    check(j.get("doc", [0, 0])[1] > j0.get("h", 0) * 1.5 and "of 2" in j.get("st", {}).get("StatePageNumber", ""),
          "real worker: a page break makes the document longer, and the page is told (%s, %r)"
          % (j.get("doc"), j.get("st", {}).get("StatePageNumber")))
    req("POST", b + "/save", b"", port=port)
    saved = puts.get("realnew", b"")
    xml = zipfile.ZipFile(io.BytesIO(saved)).read("word/document.xml").decode("utf-8", "replace") if saved[:2] == b"PK" else ""
    check("PASTED ä\U0001F600 here" in docx_text_bytes(saved) and font in xml and "Heading1" in xml.replace(" ", ""),
          "real worker: the saved document has the pasted text, the font and the style")
    req("POST", b + "/close", b"", port=port)

# ---------------------------------------------------------------- soak
def proc_stat(pid):
    """(name, parent, processor seconds) of a process, or None if gone."""
    try:
        with open("/proc/%d/stat" % pid) as f:
            s = f.read()
    except OSError:
        return None
    # "pid (name) state ppid ... utime stime ..." - the name may hold blanks
    name = s[s.index("(") + 1:s.rindex(")")]
    rest = s[s.rindex(")") + 2:].split()
    if rest[0] == "Z":
        return None                              # ended, not yet collected
    return name, int(rest[1]), (int(rest[11]) + int(rest[12])) / os.sysconf("SC_CLK_TCK")

def proc_mem_mb(pid):
    """What the process holds of the memory the worker's limit is on:
    VmData, the private writable memory (zones, LibreOffice's heap)."""
    try:
        with open("/proc/%d/status" % pid) as f:
            for line in f:
                if line.startswith("VmData:"):
                    return int(line.split()[1]) / 1024.0
    except OSError:
        pass
    return None

def soak_checks(tmp):
    """A long editing session against the real worker, under the limits
    production puts on a worker.

    Two defects of the edit worker got through every test because no test
    was long enough and the test platform had no limits (posix_plat.c,
    worker_limits): it never freed a tile, and on Windows it ran under the
    converter's limit on processor time. Both end the worker in the middle
    of a session, and with it everybody's unsaved changes.

    This server gives a worker little: a conversion may use LIMIT_S seconds
    of processor time, an edit worker MEM_MB of memory. The session then
    pushes three times MEM_MB of tiles through one worker and keeps it busy
    for longer than LIMIT_S of processor time. A worker that keeps what it
    allocates runs into the memory limit; an edit worker that is treated
    like a conversion is ended by the processor-time limit."""
    print("== edit: a long session under production's limits (REAL worker)")
    LIMIT_S, MEM_MB, SIDE = 5, 256, 1024    # 5 s: the least ConversionTimeoutSec
    TILE_MB = SIDE * SIDE * 4 / 1048576.0
    port = SOAK_PORT
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    env = dict(BASE_ENV, WOPI_LISTEN_PORT=str(port), WOPI_EXTERNAL_URL="http://127.0.0.1:%d" % port,
               WOPI_DATA_DIR=os.path.join(tmp, "data-soak"), WOPI_EDITING="1",
               WOPI_TIMEOUT_S=str(LIMIT_S), WOPI_EDIT_MEM_MB=str(MEM_MB))
    os.makedirs(env["WOPI_DATA_DIR"])
    logpath = os.path.join(tmp, "soak.log")
    lf = open(logpath, "w")
    p = server_start("long session", env, lf, logpath)
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        FILES["soak"] = {"name": "Soak.docx", "content": HELLO,
                         "extra": {"UserCanWrite": True, "SupportsUpdate": True,
                                   "SupportsLocks": True, "SupportsGetLock": True}}
        LOCKS["soak"] = ""
        st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc("soak"), safe=""), form, hdr, port=port)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        b = "/oo/s/" + m.group(1).decode() if m else None
        j = json.loads(req("POST", b + "/load", b"", port=port)[2]) if b else {}
        if not check(bool(j.get("ok")), "the document is open in the editor"):
            return
        workers = [w for w in serving_workers(env["WOPI_DATA_DIR"].encode())
                   if (proc_stat(w) or ("", 0, 0))[:2] == ("lokworker", p.pid)]
        if not check(len(workers) == 1, "one worker process serves it (%s)" % workers):
            return
        w = workers[0]

        def tile(i):
            # another part of the page each time, at a zoom that fills the tile
            x, y = (i % 4) * 2000, ((i // 4) % 4) * 2000
            return req("GET", b + "/tile?part=0&x=%d&y=%d&tw=7680&th=7680&cw=%d&ch=%d" % (x, y, SIDE, SIDE), port=port)

        def key(ch):
            return [req("POST", b + "/input", ("t=k&a=%d&b=%d&c=0" % (a, ord(ch))).encode(), hdr, port=port)[0]
                    for a in (0, 1)]

        def alive():
            return proc_stat(w) is not None

        # The first tiles and keys make LibreOffice set up what it keeps:
        # fonts, caches, the layout. What the worker holds after them is
        # what it should still hold when the tiles are through.
        bad = []
        for i in range(16):
            st, h, px = tile(i)
            if st != 200 or len(px) != SIDE * SIDE * 4:
                bad.append("tile %d: %s" % (i, st))
        key("a")
        # 1. Memory: three times the worker's limit in tiles, a key now and
        # then so that what is painted has changed.
        need = int(3 * MEM_MB / TILE_MB)
        mem0, t0, tiles, keys = proc_mem_mb(w), time.time(), 0, 0
        while not bad and tiles < need:
            st, h, px = tile(tiles)
            tiles += 1
            if st != 200 or len(px) != SIDE * SIDE * 4:
                bad.append("tile %d: %s" % (tiles, st))
            elif tiles % 8 == 0:
                keys += 1
                if key("abcdefghij "[keys % 11]) != [200, 200]:
                    bad.append("key %d refused" % keys)
        mem1 = proc_mem_mb(w)
        print("       %d tiles of %d x %d, %.0f MB, in %.0f s: the worker held %s MB before and %s MB after"
              % (tiles, SIDE, SIDE, tiles * TILE_MB, time.time() - t0, mem0 and round(mem0), mem1 and round(mem1)))
        check(not bad and alive(), "every tile is answered, by the worker that opened the document%s"
              % (bad and ": NOT - " + bad[0] or ""))
        check(tiles * TILE_MB >= 3 * MEM_MB and mem0 is not None and mem1 is not None and mem1 - mem0 < 32,
              "%.0f MB of tiles went through a worker that may have %d MB: it holds %+.0f MB"
              % (tiles * TILE_MB, MEM_MB, (mem1 or 0) - (mem0 or 0)))
        # 2. Processor time: typing, until the worker has used more of it
        # than a conversion is allowed.
        t0, typed = time.time(), 0
        while not bad and alive() and proc_stat(w)[2] <= LIMIT_S + 1 and time.time() - t0 < 300:
            for _ in range(50):
                typed += 1
                if key("abcdefghij "[typed % 11]) != [200, 200]:
                    bad.append("key %d refused" % typed)
                    break
        cpu = proc_stat(w)
        print("       %d more keys in %.0f s: the worker has used %.1f s of processor time"
              % (typed, time.time() - t0, cpu[2] if cpu else -1))
        check(not bad and cpu is not None and cpu[2] > LIMIT_S,
              "the worker has used more processor time than a conversion may (%.1f s, limit %d s) and still answers%s"
              % (cpu[2] if cpu else -1, LIMIT_S, bad and ": NOT - " + bad[0] or ""))
        st, h, body = req("POST", b + "/save", b"", port=port)
        check(st == 200 and json.loads(body).get("ok") and puts.get("soak", b"")[:2] == b"PK",
              "after all that the document is saved to the host")
        req("POST", b + "/close", b"", port=port)
        check(LOCKS.get("soak") == "", "and the session ends in order: the host lock is released")
    finally:
        server_stop(p)
        lf.close()

def bcast_checks():
    port = EDIT_PORT
    # discovery advertises present/attend for PowerPoint when broadcast is on
    st, h, body = req("GET", "/hosting/discovery", port=port)
    apps = ET.fromstring(body).findall("net-zone/app")
    acts_ppt = {a.get("name") for ap in apps if ap.get("name") == "PowerPoint"
                for a in ap.findall("action")}
    acts_doc = {a.get("name") for ap in apps if ap.get("name") == "Word"
                for a in ap.findall("action")}
    check("present" in acts_ppt and "attend" in acts_ppt,
          "discovery lists present/attend for PowerPoint when broadcast is on")
    check("present" not in acts_doc and "attend" not in acts_doc,
          "present/attend are not offered for non-PowerPoint apps")
    pres = [a for ap in apps if ap.get("name") == "PowerPoint" for a in ap.findall("action")
            if a.get("name") == "present"]
    check(pres and pres[0].get("urlsrc").startswith("http://127.0.0.1:%d/oo/present?" % port),
          "present urlsrc points at /oo/present")

    q = "WOPISrc=" + urllib.parse.quote(wopisrc("talk"), safe="")
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}

    def open_role(path):
        st, h, html = req("POST", path + "?" + q, form, hdr, port=port)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        rl = re.search(rb'data-role="(presenter|attendee)"', html)
        return st, h, html, (m.group(1).decode() if m else None), (rl.group(1).decode() if rl else None)

    # the presenter opens the show first and so drives it
    stP, hP, htmlP, sidP, roleP = open_role("/oo/present")
    check(stP == 200 and sidP and roleP == "presenter", "POST /oo/present serves the presenter frame")
    check(b'<script src="/oo/static/%s/slides.js" defer>' % VER.encode() in htmlP and b'<canvas id="slide"' in htmlP
          and b'data-pdf="1"' in htmlP,
          "broadcast frame loads slides.js (0.30.640) - told to show the PDF on this server, which has no reading "
          "view (slides_checks has the slides)")
    csp = hP.get("Content-Security-Policy", "")
    check("frame-src 'self'" in csp and "script-src 'self'" in csp,
          "broadcast CSP allows the PDF iframe (the fallback) and its own script")
    # the script is served, and the one of the meetings up to 0.30.630 is gone
    st_js, h_js, js = req("GET", "/oo/static/%s/slides.js" % VER, port=port)
    with open(os.path.join(HERE, "..", "web", "slides.js"), "rb") as f:
        same = f.read() == js
    check(st_js == 200 and same and h_js.get("Content-Type", "").startswith("text/javascript") and
          req("GET", "/oo/static/%s/bcast.js" % VER, port=port)[0] == 404,
          "slides.js is served as it is in web/; bcast.js is no more")

    # an attendee joins the same show
    stA, hA, htmlA, sidA, roleA = open_role("/oo/attend")
    check(stA == 200 and sidA and roleA == "attendee", "POST /oo/attend serves the attendee frame")

    bP, bA = "/oo/s/" + sidP, "/oo/s/" + sidA
    # the attendee follows the presenter's slide
    j0 = json.loads(req("GET", bA + "/state", port=port)[2])
    check(j0.get("slide") == 1 and j0.get("presenter") is False, "attendee starts on slide 1 and is not the presenter")

    st, h, b = req("POST", bP + "/slide?n=4", b"", port=port)
    check(st == 200 and json.loads(b).get("ok"), "presenter advances to slide 4")
    j1 = json.loads(req("GET", bA + "/state", port=port)[2])
    check(j1.get("slide") == 4 and j1.get("gen") > j0.get("gen"),
          "attendee's state follows the presenter to slide 4 (generation advanced)")

    # an attendee may not drive the show
    st, h, b = req("POST", bA + "/slide?n=9", b"", port=port)
    check(st == 200 and json.loads(b).get("ok") is False, "an attendee cannot change the slide")
    j2 = json.loads(req("GET", bA + "/state", port=port)[2])
    check(j2.get("slide") == 4, "the slide is unchanged after a non-presenter tries to set it")

    jP = json.loads(req("GET", bP + "/state", port=port)[2])
    check(jP.get("presenter") is True, "the presenter session reports itself as presenter")

    # a presenter who arrives later - the same one, whose page was loaded
    # again - drives the show from then on (0.30.640), at the slide shown
    st2, _, _, sidP2, _ = open_role("/oo/present")
    bP2 = "/oo/s/" + sidP2
    jP2 = json.loads(req("GET", bP2 + "/state", port=port)[2])
    old = json.loads(req("POST", bP + "/slide?n=2", b"", port=port)[2]).get("ok")
    new = json.loads(req("POST", bP2 + "/slide?n=5", b"", port=port)[2]).get("ok")
    j3 = json.loads(req("GET", bA + "/state", port=port)[2])
    check(st2 == 200 and jP2.get("slide") == 4 and jP2.get("presenter") is True and old is False and new is True and
          j3.get("slide") == 5,
          "a presenter who arrives later drives the show, from the slide it is at; the earlier one no more %s"
          % [jP2, old, new, j3])
    # a meeting's page that is left leaves the show: its state is gone
    req("POST", bA + "/close", b"", port=port)
    check(req("GET", bA + "/state", port=port)[0] == 404, "an attendee's page that is left has left the show")

    req("POST", bP + "/close", b"", port=port)
    req("POST", bP2 + "/close", b"", port=port)

def jb2_people(b):
    """whether the editor at b is given the list of who is editing with
    the test's user once, as itself - the same user as another editor"""
    j = json.loads(req("GET", b + "/events", port=REAL_PORT)[2])
    return j.get("people") == [{"n": "Test User", "c": 0, "me": True}]

def coauth_checks():
    port = EDIT_PORT
    q = "WOPISrc=" + urllib.parse.quote(wopisrc("coauth"), safe="")
    LOCKS["coauth"] = ""

    # the second editor is another user of the host: who is editing
    tokB, tokE = TOKEN + "-anna", TOKEN + "-beat"
    USER_TOKENS[tokB] = ("u2", 'Anna "Q" Muster\u0007')
    USER_TOKENS[tokE] = ("u3", "Beat Meier")

    def open_editor(tok=TOKEN):
        f = urllib.parse.urlencode({"access_token": tok, "access_token_ttl": "0"}).encode()
        st, h, html = req("POST", "/oo/edit?" + q, f,
                          {"Content-Type": "application/x-www-form-urlencoded"}, port=port)
        m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
        open_editor.html = html
        return st, (m.group(1).decode() if m else None)

    stA, sidA = open_editor()
    stB, sidB = open_editor(tokB)
    check(stA == 200 and stB == 200 and sidA and sidB and sidA != sidB,
          "two editors get separate sessions on the same document")
    bA, bB = "/oo/s/" + sidA, "/oo/s/" + sidB
    jA = json.loads(req("POST", bA + "/load", b"", port=port)[2])
    jB = json.loads(req("POST", bB + "/load", b"", port=port)[2])
    check(jA.get("ok") and jB.get("ok"), "both editors open the shared document")
    check(jA.get("view") != jB.get("view"), "each editor gets its own LibreOffice view")
    check(bool(LOCKS.get("coauth")), "the document is locked once on the host (shared lock)")

    # who is editing (1.0): each page is given the list with its poll - the
    # names as the host gave them (a control character replaced, the
    # quotation marks escaped), a colour each, in the order they came, its
    # own entry marked - and again only when it changed (pg)
    ev = lambda b, extra="": json.loads(req("GET", b + "/events" + extra, port=port)[2])
    eA, eB = ev(bA), ev(bB)
    anna = 'Anna "Q" Muster?'
    check(b'id="people" class="people" hidden' in open_editor.html and
          eA.get("people") == [{"n": "Test User", "c": 0, "me": True}, {"n": anna, "c": 1}] and
          eB.get("people") == [{"n": "Test User", "c": 0}, {"n": anna, "c": 1, "me": True}] and
          isinstance(eA.get("pg"), int) and eA.get("pg") == eB.get("pg"),
          "who is editing: each page is given the list - names, a colour each, its own marked %s %s"
          % (eA.get("people"), eB.get("people")))
    same = ev(bA, "?pg=%d" % eA["pg"])
    check(same.get("pg") == eA["pg"] and "people" not in same,
          "... and not again while it is the same (the page names the list it has) %s" % sorted(same))
    # the same person in a second tab: once in the list, both tabs "me"
    stC, sidC = open_editor()
    bC = "/oo/s/" + sidC
    req("POST", bC + "/load", b"", port=port)
    eA2, eC = ev(bA, "?pg=%d" % eA["pg"]), ev(bC)
    check(eA2.get("people") == eA["people"] and eA2.get("pg") != eA["pg"] and
          eC.get("people") == [{"n": "Test User", "c": 0, "me": True}, {"n": anna, "c": 1}],
          "the same user in a second tab is listed once, and both tabs are \"me\" %s %s"
          % (eA2.get("people"), eC.get("people")))
    # a third person comes and goes: the next colour - the second tab has
    # its user's, not one of its own - then gone
    stE, sidE = open_editor(tokE)
    bE = "/oo/s/" + sidE
    req("POST", bE + "/load", b"", port=port)
    eA3 = ev(bA)
    req("POST", bC + "/close", b"", port=port)
    req("POST", bE + "/close", b"", port=port)
    eA4 = ev(bA, "?pg=%d" % eA3["pg"])
    check(eA3.get("people") == [{"n": "Test User", "c": 0, "me": True}, {"n": anna, "c": 1},
                                {"n": "Beat Meier", "c": 2}] and
          eA4.get("people") == [{"n": "Test User", "c": 0, "me": True}, {"n": anna, "c": 1}],
          "a third editor gets the next colour, and is gone from the others' lists when the page is closed "
          "%s %s" % (eA3.get("people"), eA4.get("people")))

    g0 = json.loads(req("GET", bB + "/events", port=port)[2])["gen"]
    req("POST", bA + "/input", b"t=u&a=.uno%3ABold",
        {"Content-Type": "application/x-www-form-urlencoded"}, port=port)
    g1 = json.loads(req("GET", bB + "/events", port=port)[2])["gen"]
    check(g1 > g0, "one editor's change advances the generation the other polls")

    check(json.loads(req("POST", bB + "/save", b"", port=port)[2]).get("ok"),
          "the second editor saves under the shared lock")
    check(puts.get("coauth") == b"SAVED-BY-MOCKWORKER", "the shared document was PutFile'd under the lock")

    req("POST", bA + "/close", b"", port=port)
    check(bool(LOCKS.get("coauth")), "the lock is held while a second editor remains")
    req("POST", bB + "/close", b"", port=port)
    check(LOCKS.get("coauth") == "", "the lock is released when the last editor leaves")

def edit_checks(tmp):
    port = EDIT_PORT
    # discovery advertises the edit action when editing is enabled
    st, h, body = req("GET", "/hosting/discovery", port=port)
    acts = {a.get("name") for a in ET.fromstring(body).findall("net-zone/app/action")}
    check(st == 200 and "edit" in acts, "discovery lists the edit action when editing is on")
    docx = [a for a in ET.fromstring(body).findall("net-zone/app/action")
            if a.get("ext") == "docx" and a.get("name") == "edit"]
    check(docx and docx[0].get("urlsrc").startswith("http://127.0.0.1:%d/oo/edit?" % port),
          "edit urlsrc points at /oo/edit")
    alla = ET.fromstring(body).findall("net-zone/app/action")
    check(all((a.get("requires") == "locks,update") == (a.get("name") == "edit") for a in alla),
          "edit, and only edit, requires the host's locks and update operations")
    # Editing is offered for the formats it works for, and for no other: a
    # listed action that cannot do its job is a broken button in every
    # library. (It was listed for 23 extensions when 6 could be saved.)
    zone = ET.fromstring(body).find("net-zone")
    offered = sorted(a.get("ext") for a in zone.findall("app/action") if a.get("name") == "edit")
    check(offered == ["docm", "docx", "odp", "ods", "odt", "pptx", "xlsx"],
          "discovery offers edit for the text formats, the workbooks and (0.53.0) the presentations that can be saved, "
          "nothing else %s" % offered)
    # A host that asks for more - from a discovery it read when the list
    # was longer - gets the document to read: the viewer, no editor, and
    # no lock on the host.
    FILES["oldlist"] = {"name": "Old list.rtf", "content": RTF_HELLO,
                        "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True}}
    LOCKS["oldlist"] = ""
    st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc("oldlist"), safe=""),
                      urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode(),
                      {"Content-Type": "application/x-www-form-urlencoded"}, port=port)
    check(st == 200 and b"editor.js" not in html and b"data-sid" not in html and LOCKS.get("oldlist") == "",
          "the edit address with a format that is not offered opens the viewer: no editor, no lock (%s)" % st)

    # the host opens the editor frame (POST with the access token)
    q = "WOPISrc=" + urllib.parse.quote(wopisrc("editdoc"), safe="")
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    st, h, html = req("POST", "/oo/edit?" + q, form,
                      {"Content-Type": "application/x-www-form-urlencoded"}, port=port)
    check(st == 200 and b'<script src="/oo/static/%s/editor.js" defer>' % VER.encode() in html,
          "POST /oo/edit serves the editor frame")
    csp = h.get("Content-Security-Policy", "")
    check("script-src 'self'" in csp and "connect-src 'self'" in csp, "editor CSP allows its own script and fetches")
    m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
    check(m is not None, "editor frame carries the session id")
    sid = m.group(1).decode()
    b = "/oo/s/" + sid

    # the browser opens the document: the server locks it and loads it
    st, h, body = req("POST", b + "/load", b"", port=port)
    j = json.loads(body)
    check(st == 200 and j.get("ok") and j.get("w") == 12000 and j.get("h") == 15000,
          "load opens the document and returns its size")
    check(LOCKS.get("editdoc"), "the server took a WOPI lock on the host for editing")

    # a tile comes back as raw RGBA of exactly the requested pixel size
    st, h, body = req("GET", b + "/tile?part=0&x=0&y=0&tw=3000&th=3000&cw=64&ch=64", port=port)
    check(st == 200 and len(body) == 64 * 64 * 4 and body[0] == 0x80, "tile returns raw RGBA of the requested size")

    # an edit (Bold) is accepted and the invalidations come back
    st, h, body = req("POST", b + "/input", b"t=u&a=.uno%3ABold",
                      {"Content-Type": "application/x-www-form-urlencoded"}, port=port)
    check(st == 200 and "inval" in json.loads(body), "input is accepted and returns the invalidated areas")

    # A command LibreOffice says it did not carry out (the mock answers
    # Strikeout so, as the Windows server's LibreOffice answered every
    # command of the ribbon): taken - the page goes on -, and the log says
    # it, with LibreOffice's words, once for the document
    refused = [req("POST", b + "/input", b"t=u&a=.uno%3AStrikeout",
                   {"Content-Type": "application/x-www-form-urlencoded"}, port=port) for _ in range(2)]
    said = [l for l in server_log(tmp).splitlines() if "did not carry out" in l]
    check(all(st == 200 and "inval" in json.loads(body) for st, h, body in refused) and len(said) == 1
          and "LibreOffice did not carry out an editor's command: Edit.docx (said once per document); "
              "LibreOffice said: Failed to dispatch .uno:Strikeout" in said[0],
          "a command LibreOffice did not carry out is taken, and the log says so once per document, with its words %s"
          % said[:2])

    # save: the worker writes the document, the server PutFiles it under the lock
    st, h, body = req("POST", b + "/save", b"", port=port)
    check(st == 200 and json.loads(body).get("ok"), "save succeeds")
    check(puts.get("editdoc") == b"SAVED-BY-MOCKWORKER", "the edited document was PutFile'd under the lock")

    # close releases the host lock
    st, h, body = req("POST", b + "/close", b"", port=port)
    check(st == 200 and json.loads(body).get("ok"), "close releases the session")
    check(LOCKS.get("editdoc") == "", "the host lock was released on close")

def protocol_checks():
    """What the editor's page of 0.30 says to the server and is told, against
    the mock worker - whose answers are fixed, so that each can be compared
    with what it must be: the state of a view (cursor, selection, commands),
    commands with a value, text in and out, the lists of the ribbon, tiles in
    bands, and what makes a document unsaved."""
    port = EDIT_PORT
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    text = {"Content-Type": "text/plain; charset=utf-8"}
    LOCKS["proto"] = ""
    st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc("proto"), safe=""), form, hdr, port=port)
    # the page: its bar from the server, the rest from web/editor.html
    check(st == 200 and b'href="/oo/static/%s/editor.css"' % VER.encode() in html and b'id="ribbon"' in html
          and b'id="b-save"' in html and b'id="b-bold"' in html and b'data-product="Open Office Online Server ' in html
          and b"style=" not in html and b"<script>" not in html,
          "protocol: the editor's page has its ribbon and its own style sheet, no inline style and no inline script")
    b = "/oo/s/" + re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html).group(1).decode()
    for name, kind in (("editor.css", "text/css"), ("editor.js", "text/javascript")):
        st, h, body = req("GET", "/oo/static/%s/%s" % (VER, name), port=port)
        with open(os.path.join(HERE, "..", "web", name), "rb") as f:
            same = f.read() == body
        check(st == 200 and h.get("Content-Type", "").startswith(kind) and same,
              "protocol: %s is served as the file in web/ is, %d bytes" % (name, len(body)))
    j = json.loads(req("POST", b + "/load", b"", port=port)[2])

    def inp(line, vs=0):
        st, h, body = req("POST", b + "/input?vs=%d" % vs, line.encode(), hdr, port=port)
        return st, (json.loads(body) if st == 200 else {})

    def events(vs=0):
        return json.loads(req("GET", b + "/events?vs=%d" % vs, port=port)[2])

    # -- the state of the view comes with the answer to input
    st, j = inp("t=m&a=0&b=10&c=10&d=1&e=1&f=0")
    cmd = j.get("st", {})
    check(st == 200 and j.get("doc") == [12000, 15000] and j.get("cur") == [1, 1000, 1000, 0, 300] and j.get("sel") == []
          and isinstance(j.get("vs"), int) and isinstance(j.get("inval"), list)
          and cmd.get("Bold") == "false" and cmd.get("CharFontName") == "Mock Sans" and cmd.get("FontHeight") == "11"
          and cmd.get("StyleApply") == "Default Paragraph Style" and cmd.get("StatePageNumber") == "Page 1 of 1",
          "protocol: input is answered with the document's size, the cursor, the selection and the states of the commands %s"
          % sorted(j))
    e_same, e_new = events(j.get("vs", 0)), events(0)
    check("cur" not in e_same and "st" not in e_same and e_same.get("vs") == j.get("vs") and e_new.get("cur") == j.get("cur")
          and "gen" in e_same and "was" in e_same,
          "protocol: the poll brings the state of the view to a page that does not have it, and to no other")
    # -- keys that move the cursor take Shift and Ctrl; nothing else does
    _, at = input_seen()
    st, j = inp("t=k&a=0&b=0&c=%d" % (1026 | 0x1000))
    st2 = req("GET", b + "/seltext", port=port)
    st3, j3 = inp("t=k&a=0&b=0&c=%d" % (1027 | 0x2000))
    st4, j4 = inp("t=k&a=0&b=0&c=%d" % (1028 | 0x1000 | 0x2000))
    st5, j5 = inp("t=k&a=0&b=0&c=1027")
    got, at = input_seen(at)
    check((st, st3, st4, st5) == (200, 200, 200, 200) and j.get("sel") == [1000, 1000, 600, 300] and j3.get("sel") == []
          and st2[0] == 200 and st2[2] == b"mock selection" and st2[1].get("Content-Type", "").startswith("text/plain")
          and got == ["K 0 0 5122", "K 0 0 9219", "K 0 0 13316", "K 0 0 1027"]
          and req("GET", b + "/seltext", port=port)[2] == b"",
          "protocol: Shift and Ctrl go with the keys that move the cursor, and the selected text can be fetched %s" % got)
    bad = [c for c in (0x2000 | 1280, 0x3000 | 1282, 0x1000 | 1283, 0x2000 | 1283, 0x4000 | 1026, 0x8000 | 1026, 0x1000 | 65,
                       0x3000 | 1032, 0x1000 | 1023, 769, 768)
           if inp("t=k&a=0&b=0&c=%d" % c)[0] != 400]
    bad += ["a character with Shift+Left"] if inp("t=k&a=0&b=97&c=%d" % (0x1000 | 1026))[0] != 400 else []
    check(not bad and input_seen(at)[0] == [],
          "protocol: Shift or Ctrl with any other key - but Shift with Return and Tab -, Alt and Cmd with any key, and "
          "the function keys in a text are refused %s" % bad)
    st, j = inp("t=m&a=0&b=20&c=30&d=2&e=1&f=4096")
    got, at = input_seen(at)
    check(st == 200 and got == ["M 0 20 30 x2 mod 4096"] and inp("t=m&a=0&b=20&c=30&d=1&e=1&f=12288")[0] == 400,
          "protocol: a click takes Shift and up to three clicks, and no other modifier %s" % got)
    # -- what makes a document unsaved: input that can change it
    st, j = inp("t=u&a=.uno%3ASelectAll")
    check(st == 200 and "unsaved" not in j and "unsaved" not in events(),
          "protocol: clicks, keys that move the cursor and \"select all\" leave the document as saved as it was")
    st, j = inp("t=k&a=0&b=120&c=0")
    check(st == 200 and j.get("unsaved") is True and events().get("unsaved") is True and j.get("cur") == [1, 1150, 1000, 0, 300],
          "protocol: a typed character makes it unsaved, and the answer says so at once")
    # a change the worker has taken stays unsaved whatever comes after it in
    # the same request: here the worker refuses the second key (the mock's
    # 0xE006), and the request fails - after the first one was applied
    st = req("POST", b + "/save", b"", port=port)[0]
    clean = "unsaved" not in events()
    st2, j2 = inp("t=k&a=0&b=%d&c=0\nt=k&a=0&b=%d&c=0" % (0xE007, 0xE006))
    check(st == 200 and clean and st2 == 500 and events().get("unsaved") is True,
          "protocol: a request that fails after the worker took a change leaves the document unsaved, not as saved (%d, %d)"
          % (st, st2))
    # -- commands with a value
    _, at = input_seen()
    vals = [(1, "Mock Serif", "CharFontName"), (2, "10.5", "FontHeight"), (3, "255", "Color"), (3, "-1", "Color"),
            (4, "16776960", "CharBackColor"), (5, "Heading 1", "StyleApply"), (1, "Sch\u00f6n & \"gut\"", "CharFontName")]
    okv = []
    for what, v, name in vals:
        st, j = inp("t=a&a=%d&b=%s" % (what, urllib.parse.quote(v, safe="")))
        okv.append(st == 200 and j.get("st", {}).get(name) == v and j.get("unsaved") is True)
    got, at = input_seen(at)
    check(all(okv) and got == ["A %d %s" % (w, v) for w, v, n in vals],
          "protocol: a font, a size, a colour, a highlight and a style are set, and come back as the state %s" % okv)
    bad = [(w, v) for w, v in ((1, ""), (1, "a\x01b"), (1, "x" * 101), (1, "a\x7f"), (2, "0"), (2, "05"), (2, "1000"),
                               (2, "12.55"), (2, "12."), (2, "abc"), (2, "-3"), (3, "16777216"), (3, "-2"), (3, "0x10"),
                               (3, "007"), (3, ""), (4, "red"), (5, "y" * 101), (5, "a\nb"), (0, "x"), (6, "x"), (256, "x"),
                               (1, "\xff"))
           if req("POST", b + "/input", b"t=a&a=%d&b=" % w + urllib.parse.quote_from_bytes(v.encode("latin-1")).encode(),
                  hdr, port=port)[0] != 400]
    check(not bad and input_seen(at)[0] == [], "protocol: a value that is none for its command is refused, as is a command that is none %s" % bad)
    # -- text into the document
    st, h, body = req("POST", b + "/paste", "pasted \u00e4 \U0001F600\ttext".encode(), text, port=port)
    got, at = input_seen(at)
    check(st == 200 and json.loads(body).get("unsaved") is True and "cur" in json.loads(body)
          and got == ["P pasted \u00e4 \U0001F600\ttext"],
          "protocol: pasted text reaches the document as one piece, with characters no key event carries %s" % got)
    bad = [name for name, v in (("nothing", b""), ("not UTF-8", b"a\xff\xfeb"), ("a NUL", b"a\x00b"), ("an escape", b"a\x1bb"),
                                ("a carriage return", b"a\rb"), ("65536 bytes", b"a" * 65536), ("too much", b"a" * 70000))
           if req("POST", b + "/paste", v, text, port=port)[0] != 400]
    st = req("POST", b + "/paste", b"a" * 65535, text, port=port)[0]
    check(not bad and st == 200, "protocol: text that is none, has control characters or is longer than 65535 bytes is not pasted %s" % bad)
    # -- the lists of the ribbon
    st, h, body = req("GET", b + "/lists", port=port)
    j = json.loads(body) if st == 200 else {}
    check(j.get("fonts") == ["Mock Sans", "Mock Serif", 'Mock "Quoted" <b>']
          and j.get("styles") == ["Default Paragraph Style", "Heading 1", "Heading 2"],
          "protocol: the fonts and the styles come as two lists of names, whatever is in a name %s" % j)
    # -- tiles in bands: what the page has is not sent again
    q = "/tile?part=0&x=0&y=0&tw=7680&th=7680&cw=512&ch=512"
    raw = req("GET", b + q, port=port)[2]
    st, h, body = req("GET", b + q + "&z=0", port=port)
    bands = tile_bands(body, 512, 512) if st == 200 else []
    check(len(bands) == 16 and all(px is not None for n, px in bands) and b"".join(px for n, px in bands) == raw
          and len(body) < len(raw) // 20,
          "protocol: a tile comes in 16 bands whose packed pixels are the tile's (%d bytes for %d)" % (len(body), len(raw)))
    numbers = "".join(n for n, px in bands)
    st, h, body = req("GET", b + q + "&z=" + numbers, port=port)
    again = tile_bands(body, 512, 512) if st == 200 else [(None, b"")]
    check(len(body) == 1 + 16 * 9 and [n for n, px in again] == [n for n, px in bands] and not [1 for n, px in again if px is not None],
          "protocol: asked for again with the numbers of its bands, the answer is the numbers and no pixels (%d bytes)" % len(body))
    inp("t=k&a=0&b=121&c=0")                                   # the mock paints one row for it
    raw2 = req("GET", b + q, port=port)[2]
    st, h, body = req("GET", b + q + "&z=" + numbers, port=port)
    bands2 = tile_bands(body, 512, 512) if st == 200 else []
    merged = b"".join(px2 if px2 is not None else px for (n, px), (n2, px2) in zip(bands, bands2))
    check(raw2 != raw and [px is not None for n, px in bands2].count(True) == 1 and merged == raw2,
          "protocol: after a typed character the answer has the one band that changed, %d bytes" % len(body))
    st, h, body = req("GET", b + "/tile?part=0&x=0&y=0&tw=1500&th=1050&cw=100&ch=70&z=0", port=port)
    odd = tile_bands(body, 100, 70) if st == 200 else []
    check([len(px) for n, px in odd] == [100 * 32 * 4, 100 * 32 * 4, 100 * 6 * 4],
          "protocol: a tile whose height is no multiple of a band ends with a lower one")
    full = [z for z in ("xyz", numbers[:-1], numbers.upper() if numbers.upper() != numbers else "G" * 16, "0" * 16 * 33, "")
            if req("GET", b + q + "&z=" + z, port=port)[0] != 200]
    check(not full, "protocol: numbers that are none are taken as \"the page has nothing\": all bands are sent %s" % full)
    # -- the document grows: the page is told its new size
    st, j = inp("t=k&a=0&b=%d&c=0" % 0xE005)
    check(st == 200 and j.get("doc") == [12000, 60000], "protocol: a document that grows says so with its new size %s" % j.get("doc"))
    # -- the new addresses belong to a session like the others
    gone = "/oo/s/" + "A" * 43
    sts = [req("GET", gone + "/lists", port=port)[0], req("GET", gone + "/seltext", port=port)[0],
           req("POST", gone + "/paste", b"x", text, port=port)[0],
           req("POST", b + "/lists", b"", hdr, port=port)[0], req("GET", b + "/paste", port=port)[0]]
    check(all(x in (404, 405) for x in sts), "protocol: lists, selected text and paste answer to their session and their method only %s" % sts)
    req("POST", b + "/close", b"", port=port)
    check(LOCKS.get("proto") == "", "protocol: the document's lock is released on close")

def host_edit_checks(tmp):
    """A view offers "Edit in browser" - the host's edit page, from
    HostEditUrl - where the edit launch would edit, and nowhere else; and a
    request to edit that is served as a view says why, on the page and in
    the log."""
    def bar(fid, port=EDIT_PORT, extra_q="", action="view"):
        q = "WOPISrc=" + urllib.parse.quote(wopisrc(fid), safe="") + extra_q
        form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
        st, h, html = req("POST", "/oo/%s?" % action + q, form, {"Content-Type": "application/x-www-form-urlencoded"},
                          port=port)
        m = re.search(rb'<a class="edit" href="([^"]*)" target="_top" rel="noopener noreferrer"', html)
        return st, (m.group(1).decode() if m else None), html
    st, link, html = bar("hostedit")
    want = "http://127.0.0.1:%d/library/edit?doc=hostedit&amp;x=1" % MOCK_PORT
    check(st == 200 and link == want and html.index(b'class="edit"') < html.index(b'class="close"')
          and b"Edit in browser" in html,
          "a view of a document this user may edit here offers the host's edit page, before Close %r" % link)
    st_m, link_m, _ = bar("hostedit-docm")
    check(st_m == 200 and link_m == "http://127.0.0.1:%d/library/edit?doc=hostedit-docm&amp;x=1" % MOCK_PORT,
          "a macro-enabled Word document can be edited: its view offers the edit page %r" % link_m)
    st_x, link_x, _ = bar("hostedit-xlsx")
    check(st_x == 200 and link_x == "http://127.0.0.1:%d/library/edit?doc=hostedit-xlsx&amp;x=1" % MOCK_PORT,
          "a workbook can be edited: its view offers the edit page %r" % link_x)
    st_p, link_p, _ = bar("hostedit-pptx")
    check(st_p == 200 and link_p == "http://127.0.0.1:%d/library/edit?doc=hostedit-pptx&amp;x=1" % MOCK_PORT,
          "a presentation can be edited (0.53.0): its view offers the edit page %r" % link_p)
    none = [fid for fid in ("hostedit-ro", "hostedit-noweb", "hostedit-nolocks", "hostedit-pptm",
                            "hostedit-js", "hostedit-far", "hostedit-none") if bar(fid)[1] is not None or bar(fid)[0] != 200]
    check(not none, "no edit offer without write rights, with WebEditingDisabled, without locks, for a format "
                    "that is not edited, or to an address that is no page of an allowed host %s" % none)
    st, link, _ = bar("hostedit", port=SRV_PORT)
    st2, link2, _ = bar("hostedit", extra_q="&embed=1")
    check(st == 200 and link is None and st2 == 200 and link2 is None,
          "no edit offer from a server with editing off, nor in a view embedded in another page")

    def note(html):
        m = re.search(rb'<span class="note">Read-only: ([^<]*)</span>', html)
        return m.group(1).decode() if m else None
    cases = (("hostedit-ro", EDIT_PORT, "the document library does not let you change this file",
              "(UserCanWrite=0 ReadOnly=0 WebEditingDisabled=0 SupportsLocks=1 SupportsUpdate=1)"),
             ("hostedit-pptm", EDIT_PORT, "this server does not edit this file type",
              "(UserCanWrite=1 ReadOnly=0 WebEditingDisabled=0 SupportsLocks=1 SupportsUpdate=1)"),
             ("hostedit-nolocks", EDIT_PORT, "the document library does not offer locks for it",
              "(UserCanWrite=1 ReadOnly=0 WebEditingDisabled=0 SupportsLocks=0 SupportsUpdate=1)"),
             ("hostedit", SRV_PORT, "editing is not enabled on this server",
              "(UserCanWrite=1 ReadOnly=0 WebEditingDisabled=0 SupportsLocks=1 SupportsUpdate=1)"))
    bad = []
    for fid, port, why, caps in cases:
        st, link, html = bar(fid, port=port, action="edit")
        if not (st == 200 and note(html) == why and b"/view.pdf" in html and b'id="ribbon"' not in html
                and link is None and "edit asked for, view served: %s %s [ref " % (why, caps) in server_log(tmp)):
            bad.append((fid, st, note(html)))
    viewed = [fid for fid, port, why, caps in cases if note(bar(fid, port=port)[2]) is not None]
    log = server_log(tmp)
    told = ['view without "Edit in browser": the document library does not let you change this file '
            '(UserCanWrite=0 ReadOnly=0 WebEditingDisabled=0 SupportsLocks=1 SupportsUpdate=1) [ref ' in log,
            'view without "Edit in browser": the document library named no edit page (no HostEditUrl) '
            '(UserCanWrite=1 ReadOnly=0 WebEditingDisabled=0 SupportsLocks=1 SupportsUpdate=1) [ref ' in log,
            'view without "Edit in browser": the document library\'s edit page is no address of an allowed host' in log]
    check(all(told), "a view of a document of an edited format, on a server that edits, without the offer: "
                     "the log says why %s" % told)

    # an editor's routine requests are counted, not logged one by one
    form = urllib.parse.urlencode({"access_token": TOKEN, "access_token_ttl": "0"}).encode()
    hdr = {"Content-Type": "application/x-www-form-urlencoded"}
    st, h, html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc("hostedit"), safe=""), form, hdr,
                      port=EDIT_PORT)
    sid = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html).group(1).decode()
    b = "/oo/s/" + sid
    req("POST", b + "/load", b"", port=EDIT_PORT)
    for _ in range(3):
        req("GET", b + "/events?vs=0", port=EDIT_PORT)
    tile = req("GET", b + "/tile?part=0&x=0&y=0&tw=7680&th=7680&cw=512&ch=512&z=0", port=EDIT_PORT)[2]
    req("POST", b + "/input?vs=0", b"t=k&a=0&b=97&c=0", hdr, port=EDIT_PORT)
    refused = req("POST", b + "/input?vs=0", b"t=k&a=0&b=97&c=99999", hdr, port=EDIT_PORT)[0]
    req("POST", b + "/close", b"", port=EDIT_PORT)
    time.sleep(0.3)
    lines = [l for l in server_log(tmp).splitlines() if ("/oo/s/" + sid[:6] + "...") in l]
    summary = [l for l in server_log(tmp).splitlines() if "editing ended: HostEdit.docx, 0 min: 3 polls, 1 tiles (%d KB), "
               "1 input, 0 selections" % ((len(tile) + 1023) // 1024) in l]
    check(refused == 400 and len(summary) == 1 and not [l for l in lines if "/events " in l or "/tile " in l or "/input 200" in l]
          and [l for l in lines if "POST /oo/s/" + sid[:6] + ".../input 400 " in l]
          and [l for l in lines if "POST /oo/s/" + sid[:6] + ".../load 200 " in l],
          "an editor's polls, tiles and input are counted and summed up when it leaves; a request that failed, and "
          "the others, have their lines - which say what was asked %s %s" % (summary, lines[:6]))
    check(not bad and not viewed,
          "a request to edit that is served as a view says why - in the bar, and in the log with the host's values "
          "- and a request to view says nothing of the kind %s %s" % (bad, viewed))
    for fid in ("hostedit", "hostedit-ro"):
        LOCKS.pop(fid, None)

def write_checks(tmp):
    # drive the real wopi.c write calls (twrite) against the mock host and
    # check both the client's view (the transcript) and what the host saw
    newc = os.path.join(tmp, "edited.bin")
    with open(newc, "wb") as fh:
        fh.write(b"EDITED-" + os.urandom(24))
    with open(newc, "rb") as fh:
        newbytes = fh.read()
    LOCKS["edit"] = ""
    env = dict(os.environ, WOPI_TEST_KEYS=KDIR, WOPI_ALLOW_LOOPBACK="1",
               WOPI_LO_DIR="/usr/lib/libreoffice/program", WOPI_DATA_DIR=os.path.join(tmp, "data"),
               WOPI_WORKER=os.path.join(BUILD, "lokworker"), VRT_VM_CHECK=BASE_ENV["VRT_VM_CHECK"])
    p = subprocess.run([os.path.join(BUILD, "twrite"), wopisrc("edit"), TOKEN, newc],
                       env=env, capture_output=True, timeout=60)
    kv = {}
    for line in p.stdout.decode().splitlines():
        d = {}
        for t in line.split():
            if "=" in t:
                k, v = t.split("=", 1)
                d[k] = v
        if line.split():
            kv[line.split()[0].split("=")[0]] = d
    st = lambda n: kv.get(n, {}).get("status")
    cur = lambda n: kv.get(n, {}).get("cur")
    check(p.returncode == 0, "twrite ran (rc=%d) %s" % (p.returncode, p.stderr.decode()[:200]))
    check(kv.get("cfi", {}).get("can_write") == "1" and kv["cfi"].get("supports_locks") == "1" and
          kv["cfi"].get("supports_update") == "1" and kv["cfi"].get("supports_get_lock") == "1",
          "CheckFileInfo write flags parsed (UserCanWrite/SupportsUpdate/SupportsLocks/SupportsGetLock)")
    check(cur("getlock0") == "", "GetLock on a fresh file: no lock")
    check(st("lock1") == "200", "Lock a new file: 200")
    check(st("lock1_again") == "200", "Lock again, same id: 200 (refresh)")
    check(cur("getlock1") == "LOCK-1", "GetLock returns the held lock")
    check(st("lock_conflict") == "409" and cur("lock_conflict") == "LOCK-1",
          "Lock with a different id: 409 + current lock in X-WOPI-Lock")
    check(st("put_ok") == "200", "PutFile under the held lock: 200")
    check(st("put_conflict") == "409" and cur("put_conflict") == "LOCK-1",
          "PutFile under a wrong lock: 409 + current lock")
    check(st("refresh") == "200", "RefreshLock under the held lock: 200")
    check(st("relock") == "200", "UnlockAndRelock swaps the lock id: 200")
    check(st("unlock") == "200", "Unlock releases the lock: 200")
    check(cur("getlock_end") == "", "GetLock after Unlock: no lock")
    check(LOCKS.get("edit") == "", "the host sees the file unlocked at the end")
    check(puts.get("edit") == newbytes, "PutFile stored exactly the uploaded bytes on the host")

def viewer_checks():
    print("== start page")
    st, h, html = req("GET", "/")
    check(st == 200 and h.get("Content-Type", "").startswith("text/html"), "GET / serves the start page")
    check(h.get("Content-Security-Policy") == "default-src 'none'; style-src 'self'; script-src 'self'; "
          "img-src 'self'; form-action 'self'; base-uri 'none'; frame-ancestors 'none'",
          "start page CSP: own script and images only, never framed")
    check(b"<title>Open Office Online Server</title>" in html and b'class="product">Open Office Online Server<' in html,
          "named Open Office Online Server")
    check(b'<img class="brand" src="/oo/static/%s/systime-logo.png"' % VER.encode() in html and
          b'<link rel="icon" href="/oo/static/%s/favicon.ico"' % VER.encode() in html,
          "start page carries the Systime logo and favicon")
    # which build answers must be readable off the server; the page is
    # public, so it names the version and not the commit
    with open(os.path.join(HERE, "..", "src", "common", "version.h")) as f:
        vh = f.read()
    ver = re.search(r'#define\s+WOPI_VERSION_STR\s+"([^"]+)"', vh).group(1)
    commit = re.search(r'#define\s+WOPI_BUILD_COMMIT\s+"([^"]+)"', vh).group(1)
    check(("<footer>Open Office Online Server %s%s &#183;" % (ver, LABEL)).encode() in html,
          "the footer names the version and the release's label (%s%s)" % (ver, LABEL))
    check(("(%s)" % commit).encode() not in html, "... and not the commit")
    check(b'<form method="get" action="/">' in html and
          b'<script src="/oo/static/%s/start.js" defer>' % VER.encode() in html and
          b'class="result"' not in html, "form and script; no result without an address")
    check(b"docx, dot" in html and b"<b>PowerPoint</b>" in html and b"pptx" in html, "file types from the server's own table")
    for path in ("/op/generate.aspx", "/OP/Generate.aspx"):
        st, _, h2 = req("GET", path)
        check(st == 200 and b"Open documents in a web browser" in h2, "%s: the same page (case-insensitive)" % path)
    st, h, js = req("GET", "/oo/static/%s/start.js" % VER)
    check(st == 200 and h.get("Content-Type", "").startswith("text/javascript") and b"clipboard" in js, "start.js")
    # Scripts and style sheet are addressed with the version of the build,
    # so that an upgrade is not served from yesterday's cache. The files of
    # a developer build (commit "dev": they all call themselves 0.30.0) are
    # asked for again every time; a pipeline build, which has a version of
    # its own, marks them as never changing (asset_cache in app.c).
    want = "no-cache" if commit == "dev" else "public, max-age=31536000, immutable"
    check(h.get("Cache-Control") == want,
          "static files under the address of this build (%s): Cache-Control %s" % (commit, h.get("Cache-Control")))
    st1, h1, js1 = req("GET", "/oo/static/start.js")
    st2, h2, js2 = req("GET", "/oo/static/9.9.9/start.js")
    check(st1 == 200 and st2 == 200 and js1 == js and js2 == js and
          h1.get("Cache-Control") == "no-cache" and h2.get("Cache-Control") == "no-cache",
          "an address without, or with another, version gets the current file and may not keep it")
    st, _, _ = req("GET", "/oo/static/%s/nothing.js" % VER)
    check(st == 404, "no other file below /oo/static")
    # the embedded brand assets: served with the right type and real image bytes
    st, h, png = req("GET", "/oo/static/%s/systime-logo.png" % VER)
    check(st == 200 and h.get("Content-Type") == "image/png" and png[:8] == b"\x89PNG\r\n\x1a\n",
          "Systime logo served as a PNG")
    st, h, ico = req("GET", "/favicon.ico")
    check(st == 200 and h.get("Content-Type") == "image/x-icon" and ico[:4] == b"\x00\x00\x01\x00",
          "favicon served as an ICO")

    src = pub("Report Q3.docx")
    st, _, html = req("GET", "/?src=" + urllib.parse.quote_plus(src))
    link = "http://127.0.0.1:%d/op/view.aspx?src=%s" % (SRV_PORT, q(src))
    check(('id="link" type="text" readonly aria-label="Link" value="%s"' % link).encode() in html,
          "link built for an http address (%s)" % link)
    check(('href="%s" target="_blank"' % link).encode() in html, "Test this link")
    m = re.search(rb'<textarea id="code"[^>]*>(.*?)</textarea>', html, re.S)
    code = html_unescape(m.group(1).decode()) if m else ""
    check(code.startswith('<iframe src="http://127.0.0.1:%d/op/embed.aspx?src=%s" width="476px" height="288px"'
                          % (SRV_PORT, q(src))) and 'title="Report Q3.docx"' in code, "embed code")
    check(html.count(b'class="copy" data-copy=') == 2 and b' hidden>Copy to clipboard' in html,
          "copy buttons hidden until the script shows them")
    st, _, html = req("GET", "/?src=" + urllib.parse.quote_plus('  "\\\\fileserver\\public\\Projects\\Plan 2026.docx" '))
    check(("value=\"http://127.0.0.1:%d/op/view.aspx?src=%s\"" % (SRV_PORT, q("\\\\fileserver\\public\\Projects\\Plan 2026.docx"))).encode() in html,
          "UNC path: blanks and Explorer's quotes trimmed, link built")
    typed = "http://127.0.0.1:%d/pub/Report Q3.docx" % MOCK_PORT
    st, _, html = req("GET", "/?src=" + urllib.parse.quote_plus(typed))
    check(('value="%s"' % link).encode() in html and ('value="%s"' % typed).encode() in html,
          "blanks in a typed URL: the field keeps them, the link has %20")
    st, _, html = viewer(typed)
    check(st == 200 and b"<title>Report Q3.docx</title>" in html, "view.aspx with blanks in the address")
    st, _, html = req("GET", "/?src=" + urllib.parse.quote_plus("https://evil.example.com/x.docx"))
    check(b'class="error"' in html and b"does not open documents from this location" in html and b'class="result"' not in html,
          "host not allowed: message, no link")
    st, _, html = req("GET", "/?src=" + urllib.parse.quote_plus('"><script>alert(1)</script>'))
    check(b"<script>alert" not in html and b"&lt;script&gt;alert(1)&lt;/script&gt;" in html and b'class="error"' in html,
          "markup in the address is escaped")
    st, _, html = req("GET", "/?src=" + urllib.parse.quote_plus(pub("tool.exe")))
    check(b"This type of file cannot be displayed" in html, "unsupported type: message")

    print("== Online Viewers")
    pub_requests.clear()
    st, h, html = viewer(src)
    check(st == 200 and b"<title>Report Q3.docx</title>" in html and b'<span class="brand">127.0.0.1</span>' in html,
          "view.aspx: frame page with file name and source host")
    check("frame-ancestors 'self' https://127.0.0.1 http://127.0.0.1:* https://127.0.0.1 http://127.0.0.1:* https://fileserver"
          in h.get("Content-Security-Policy", ""), "viewer frame-ancestors include the viewer hosts")
    st, h, pdf = req("GET", doc_path(html))
    check(st == 200 and pdf.startswith(b"%PDF-") and "Hello WOPI end-to-end" in pdf_text(pdf), "document fetched and rendered")
    check(len(pub_requests) == 1, "fetched once (%d requests)" % len(pub_requests))
    path, hdrs = pub_requests[0] if pub_requests else ("", {})
    bad = [k for k in hdrs if k.lower() in ("authorization", "cookie") or k.lower().startswith("x-wopi")]
    check(path == "/pub/Report%20Q3.docx" and not bad, "anonymous GET: no token, no proof, no credentials (%s %s)" % (path, bad))
    st, h, html = viewer(src, embed=True)
    check(st == 200 and b'class="frame embed"' in html and b"<header>" not in html, "embed.aspx: no header")
    st, _, html = viewer(pub("a+b.docx"))
    check(st == 200 and b"<title>a+b.docx</title>" in html, "'+' in a link is a plus sign")
    st, _, html = viewer(pub("Budget.xlsx"))
    st, _, pdf = req("GET", doc_path(html))
    check(pdf.startswith(b"%PDF-") and "Alpha" in pdf_text(pdf), "xlsx from a web server")

    unc = "\\\\fileserver\\public\\Projects\\Plan 2026.docx"
    st, h, html = viewer(unc)
    check(st == 200 and b"<title>Plan 2026.docx</title>" in html and b'class="brand">fileserver<' in html, "UNC: frame page")
    st, _, pdf = req("GET", doc_path(html))
    check(pdf.startswith(b"%PDF-") and "Umlauten" in pdf_text(pdf), "UNC: document read from the share and rendered")

    for what, src2, msg in (
            ("missing file on the web server", pub("gone.docx"), b"not found at its address"),
            ("redirect", pub("moved.docx"), b"forwards to another location"),
            ("401 from the web server", pub("private.docx"), b"may not read the document"),
            ("HTML named .docx", pub("page.docx"), b"does not match its type"),
            ("missing file on the share", "\\\\fileserver\\public\\nope.docx", b"not found at its address"),
            ("symbolic link on the share", "\\\\fileserver\\public\\link.docx", b"could not be loaded")):
        st, _, html = viewer(src2)
        p = doc_path(html)
        st, h, body = req("GET", p) if p else (0, {}, b"")
        check(h.get("Content-Type", "").startswith("text/html") and msg in body, "%s: message in the frame" % what)

    for what, path, want in (
            ("host not allowed", "/op/view.aspx?src=" + q("http://localhost:%d/pub/Report.docx" % MOCK_PORT), 403),
            ("unsupported type", "/op/view.aspx?src=" + q(pub("x.exe")), 415),
            ("'..' in a UNC path", "/op/view.aspx?src=" + q("\\\\fileserver\\public\\..\\x.docx"), 400),
            ("device path", "/op/view.aspx?src=" + q("\\\\?\\C:\\x.docx"), 400),
            ("administrative share", "/op/view.aspx?src=" + q("\\\\fileserver\\C$\\x.docx"), 400),
            ("file: URL", "/op/view.aspx?src=" + q("file:///etc/passwd.docx"), 400),
            ("no src", "/op/view.aspx", 400),
            ("two different src", "/op/view.aspx?src=" + q(src) + "&src=" + q(pub("Report.docx")), 400)):
        st, _, _ = req("GET", path)
        check(st == want, "%s: %d (%d)" % (what, want, st))

    print("== Online Viewers turned off")
    st, h, html = req("GET", "/", port=OFF_PORT)
    check(st == 200 and b"turned off on this server" in html and b"<form" not in html and b"start.js" not in html,
          "start page without form or script")
    st, _, _ = req("GET", "/op/view.aspx?src=" + q(src), port=OFF_PORT)
    check(st == 404, "view.aspx: 404")
    st, _, html = req("GET", "/?src=" + q(src), port=OFF_PORT)
    check(b'class="result"' not in html, "no links built")

def browser_checks():
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("       playwright not available - skipped")
        return
    global HOST_PAGE
    HOST_PAGE = HOST_PAGE % (SRV_PORT, urllib.parse.quote(wopisrc("hello"), safe=""), TOKEN)
    with sync_playwright() as p:
        b = p.chromium.launch()
        pg = b.new_page()
        msgs, pdf_reqs = [], []
        pg.on("console", lambda m: msgs.append(m.text))
        pg.on("response", lambda r: pdf_reqs.append(r.status) if r.url.endswith("/view.pdf") else None)
        pg.goto("http://127.0.0.1:%d/host.html" % MOCK_PORT)
        pg.wait_for_timeout(6000)
        fr = [f for f in pg.frames if "/oo/view" in f.url]
        check(len(fr) == 1 and "Hello W" in fr[0].content(), "allowed host can embed the frame (form POST into iframe)")
        check(200 in pdf_reqs, "the frame loads the PDF")
        try:
            look = fr[0].evaluate("""() => { var h = document.querySelector('header'), i = h.querySelector('img.logo'),
                c = getComputedStyle(h), r = i.getBoundingClientRect();
                return [c.backgroundColor, c.borderBottomColor, c.borderBottomWidth, i.complete && i.naturalWidth,
                        Math.round(r.height), Math.round(r.width), Math.round(r.left), getComputedStyle(i).opacity,
                        getComputedStyle(h.querySelector('.doc')).color]; }""")
        except Exception as e:
            look = [str(e)]
        check(look == ["rgb(255, 255, 255)", "rgb(0, 140, 149)", "3px", 101, 34, 36, 16, "1", "rgb(31, 31, 31)"],
              "in Chromium the bar is white over a line in Pantone 321 C, and the logo is loaded and shown in "
              "it, 34 pixels high, in its own colours %s" % look)
        if SHOTS:
            os.makedirs(SHOTS, exist_ok=True)
            pg.set_viewport_size({"width": 1000, "height": 520})
            pg.screenshot(path=os.path.join(SHOTS, "view.png"))
        check(not [m for m in msgs if "Content Security Policy" in m], "no CSP violations")
        # the same page from an origin that is not allowed: localhost != 127.0.0.1
        msgs.clear()
        pg.goto("http://localhost:%d/host.html" % MOCK_PORT)
        pg.wait_for_timeout(4000)
        check(any("frame-ancestors" in m for m in msgs), "a host that is not allowed cannot embed the frame (frame-ancestors)")

        # the start page: build a link, copy it with the button
        ctx = b.new_context(viewport={"width": 1100, "height": 900})
        ctx.grant_permissions(["clipboard-read", "clipboard-write"], origin="http://127.0.0.1:%d" % SRV_PORT)
        sp = ctx.new_page()
        msgs = []
        sp.on("console", lambda m: msgs.append(m.text))
        sp.goto("http://127.0.0.1:%d/" % SRV_PORT)
        sp.fill("#src", pub("Report Q3.docx"))
        sp.click("button[type=submit]")
        sp.wait_for_selector("#link")
        link = sp.input_value("#link")
        check(link == "http://127.0.0.1:%d/op/view.aspx?src=%s" % (SRV_PORT, q(pub("Report Q3.docx"))), "start page in Chromium: link")
        # start.js un-hides the buttons, and it is loaded after the page: the
        # buttons are waited for, not looked at in the same instant - a
        # server built with ThreadSanitizer delivers the script later than
        # the browser gets here
        try:
            for which in ("link", "code"):
                sp.wait_for_selector("button[data-copy=%s]" % which, state="visible", timeout=10000)
            shown = True
        except Exception:
            shown = False
        check(shown, "the script shows the copy buttons")
        sp.click("button[data-copy=link]")
        sp.wait_for_timeout(300)
        check(sp.evaluate("navigator.clipboard.readText()") == link and sp.inner_text("button[data-copy=link]") == "Copied",
              "Copy to clipboard copies the link")
        sp.click("button[data-copy=code]")
        sp.wait_for_timeout(300)
        check(sp.evaluate("navigator.clipboard.readText()") == sp.input_value("#code"), "... and the embed code")
        check(not [m for m in msgs if "Content Security Policy" in m], "start page: no CSP violations")
        if SHOTS:
            sp.screenshot(path=os.path.join(SHOTS, "start.png"))
            # a page that has something to say instead of a document
            mp = ctx.new_page()
            mp.goto("http://127.0.0.1:%d/op/view.aspx?src=%s" % (SRV_PORT, q("http://not-listed.example/x.docx")))
            mp.screenshot(path=os.path.join(SHOTS, "message.png"))
            mp.close()
        # the embed code in a page on a viewer host works; the same page elsewhere does not
        global EMBED_PAGE
        EMBED_PAGE = "<!DOCTYPE html><html><body><h1>Intranet</h1>%s</body></html>" % sp.input_value("#code")
        ep = ctx.new_page()
        msgs2, pdfs = [], []
        ep.on("console", lambda m: msgs2.append(m.text))
        ep.on("response", lambda r: pdfs.append(r.status) if r.url.endswith("/view.pdf") else None)
        ep.goto("http://127.0.0.1:%d/embed.html" % MOCK_PORT)
        ep.wait_for_timeout(5000)
        check(200 in pdfs and not [m for m in msgs2 if "frame-ancestors" in m], "embed code works in a page on a viewer host")
        msgs2.clear()
        ep.goto("http://localhost:%d/embed.html" % MOCK_PORT)
        ep.wait_for_timeout(3000)
        check(any("frame-ancestors" in m for m in msgs2), "... and is refused in a page elsewhere")
        # The editor page in a browser, against the mock worker. Everything
        # else about editing is tested by sending the page's requests; this
        # is the page's script itself: that it runs, shows the document and
        # what the server says about the cursor, sends what is typed, clicked
        # and chosen, says what is unsaved, and says so when its session is
        # gone - instead of taking a 404 for "nothing happened".
        global EDIT_HOST_PAGE
        FILES["inbrowser"] = {"name": "In browser.docx", "content": HELLO,
                              "extra": {"UserCanWrite": True, "SupportsUpdate": True, "SupportsLocks": True,
                                        "SupportsGetLock": True}}
        LOCKS["inbrowser"] = ""
        EDIT_HOST_PAGE = ("""<!DOCTYPE html><html><body>
<form id="f" target="frame" method="post" action="http://127.0.0.1:%d/oo/edit?WOPISrc=%s">
<input type="hidden" name="access_token" value="%s"><input type="hidden" name="access_token_ttl" value="0"></form>
<iframe name="frame" id="frame" style="width:900px;height:700px"></iframe>
<script>document.getElementById('f').submit();</script></body></html>"""
                          % (EDIT_PORT, urllib.parse.quote(wopisrc("inbrowser"), safe=""), TOKEN))
        ed = ctx.new_page()
        thrown = []
        ed.on("pageerror", lambda e: thrown.append(str(e)))
        ed.goto("http://127.0.0.1:%d/edithost.html" % MOCK_PORT)
        fr = None
        for _ in range(50):
            fr = ed.frame(name="frame")
            if fr and "/oo/edit" in fr.url:
                break
            ed.wait_for_timeout(100)
        status = lambda: fr.evaluate("document.getElementById('status').textContent")
        # (asked for by evaluate: wait_for_function would have the page
        # compile a string, which the editor's policy - no eval - forbids)
        value = lambda sel: fr.evaluate("document.querySelector(%r).value" % sel)
        attr = lambda sel, name: fr.evaluate("document.querySelector(%r).getAttribute(%r)" % (sel, name))
        shown = lambda sel: fr.evaluate("(function(e){return !!e && !e.hidden && e.offsetWidth > 0})(document.querySelector(%r))" % sel)

        def wait_for(what, limit=8.0):
            t0 = time.time()
            while not what() and time.time() - t0 < limit:
                ed.wait_for_timeout(50)
            return what()

        def wait_status(text, limit=8.0):
            wait_for(lambda: status() == text, limit)
            return status()
        try:
            fr.wait_for_selector("#wait", state="hidden", timeout=10000)
            opened = fr.evaluate("document.getElementById('cv').width") > 0
        except Exception as e:
            opened = False
        check(opened and not thrown and LOCKS.get("inbrowser"),
              "editor page: its script runs, the document is loaded and shown %s" % thrown[:1])
        # the ribbon: what the server says about the place of the cursor,
        # and the lists the server has
        wait_for(lambda: value("#f-name") == "Mock Sans" and value("#f-style") != "")
        nfonts = fr.evaluate("document.getElementById('f-name').options.length")
        check(value("#f-name") == "Mock Sans" and value("#f-size") == "11" and value("#f-style") == "Default Paragraph Style"
              and nfonts == 3 and fr.evaluate("document.getElementById('s-page').textContent") == "Page 1 of 1"
              and attr("#b-bold", "aria-pressed") == "false" and status() == "",
              "editor page: the ribbon shows font, size and style at the cursor, the status bar the page, and nothing is unsaved (%r %r %d)"
              % (value("#f-name"), value("#f-style"), nfonts))
        if SHOTS:
            ed.screenshot(path=os.path.join(SHOTS, "edit.png"))
        fr.click("#paper")
        check(fr.evaluate("document.activeElement.id") == "keys" and status() == "",
              "editor page: a click into the document gives the keyboard to it, and changes nothing (%r)" % status())
        ed.keyboard.type("x")
        check(wait_status("Unsaved changes") == "Unsaved changes",
              "editor page: a typed key reaches the document, and the page says it is unsaved (%r)" % status())
        # Save is clicked while the key's release may still be on its way:
        # the save takes its turn after it
        fr.click("#b-save")
        check(wait_status("Saved") == "Saved" and "inbrowser" in puts, "editor page: Save saves (%r)" % status())
        ed.wait_for_timeout(1800)                # a poll later
        check(status() in ("Saved", "All changes saved"),
              "editor page: and nothing typed before the click was left unsaved (%r)" % status())

        # who is editing (1.0): another user opens the same document - the
        # page shows that person's circle in its bar (initials, colour) by
        # its next poll, the circle opens the list of everyone, and the
        # circle is gone again when that person has left. Alone, nothing.
        alone = not shown("#people")
        tokP = TOKEN + "-petra"
        USER_TOKENS[tokP] = ("u7", "Petra von Allmen")
        fP = urllib.parse.urlencode({"access_token": tokP, "access_token_ttl": "0"}).encode()
        stP, _, htmlP = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc("inbrowser"), safe=""), fP,
                            {"Content-Type": "application/x-www-form-urlencoded"}, port=EDIT_PORT)
        mP = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', htmlP)
        sidP = mP.group(1).decode() if mP else ""
        req("POST", "/oo/s/" + sidP + "/load", b"", port=EDIT_PORT)
        came = wait_for(lambda: shown("#people .av"), 6.0)
        circles = fr.evaluate("""() => Array.prototype.map.call(document.querySelectorAll('#people .pp .av'),
            function (a) { return [a.textContent, a.className, getComputedStyle(a).backgroundColor]; })""")
        tip = attr("#people .pp", "title")
        fr.click("#people .pp")
        listed = fr.evaluate("""() => { var l = document.querySelector('#people .plist');
            return l && !l.hidden ? Array.prototype.map.call(l.querySelectorAll('li'),
                function (i) { return i.textContent; }) : null; }""")
        expanded = attr("#people .pp", "aria-expanded")
        if SHOTS:
            ed.screenshot(path=os.path.join(SHOTS, "edit-people.png"))
        ed.keyboard.press("Escape")
        closed = fr.evaluate("(function(l){return !l || l.hidden})(document.querySelector('#people .plist'))")
        check(alone and stP == 200 and came and circles == [["PA", "av p1", "rgb(180, 0, 158)"]]
              and tip == "Petra von Allmen is also editing" and expanded == "true"
              and listed == ["TUTest User (you)", "PAPetra von Allmen"] and closed and not thrown,
              "editor page: another user's circle shows in the bar, in that person's colour, and opens the list of "
              "who is editing %s %r %s" % (circles, tip, listed))
        req("POST", "/oo/s/" + sidP + "/close", b"", port=EDIT_PORT)
        gone = wait_for(lambda: not shown("#people"), 6.0)
        check(gone and not thrown, "editor page: ... and is gone when that person has left")
        # the circle had the keyboard: back to the document, as a click into
        # it would (a click would also move its cursor, which the checks
        # after this one count)
        fr.evaluate("document.getElementById('keys').focus()")

        def pressed(at, n, limit=10.0):
            """what reached the document since line at - keys pressed, commands,
            values, pasted text - once n of them are there"""
            t0 = time.time()
            while True:
                got, nxt = input_seen(at)
                ev = [l for l in got if l.startswith(("K 0 ", "U ", "A ", "P "))]
                if len(ev) >= n or time.time() - t0 > limit:
                    return ev, nxt
                ed.wait_for_timeout(50)

        # A change costs what it changed. After a key the page asks for the
        # tiles it shows again - the server calls every one of them changed,
        # as LibreOffice does - and is sent the band of pixels that is
        # another now; the mock worker paints one row for a character and
        # none for a command. (Every key used to fetch every tile of the
        # document, a quarter of a megabyte each, and the poll after it
        # fetched them all again.)
        tiles = []
        ed.on("response", lambda r: tiles.append((r.status, int(r.headers.get("content-length", "0"))))
              if "/tile?" in r.url else None)
        ed.wait_for_timeout(2000)
        del tiles[:]
        ed.keyboard.type("y")
        ed.wait_for_timeout(2500)                # ... and a poll or two later
        asked, sent = len(tiles), [n for st, n in tiles if n > 145]
        del tiles[:]
        fr.click("#b-bold")
        ed.wait_for_timeout(1500)
        asked2, sent2 = len(tiles), [n for st, n in tiles if n > 145]
        check(asked >= 2 and len(sent) == 1 and sent[0] < 4000 and asked2 >= 2 and not sent2,
              "editor page: after a key it asks for its %d tiles again and is sent one band (%s bytes); "
              "after a command that changes no pixel, for %d and none is sent %s" % (asked, sent, asked2, sent2))
        check(attr("#b-bold", "aria-pressed") == "true" and fr.evaluate("document.activeElement.id") == "keys",
              "editor page: the Bold button shows that bold is on, and the keyboard stays with the document")
        # fast typing arrives in the order it was typed
        text = "The quick brown fox jumps over the lazy dog 0123456789"
        _, at = input_seen()
        ed.keyboard.type(text, delay=0)
        ev, at = pressed(at, len(text))
        check("".join(chr(int(l.split()[2])) for l in ev if l.startswith("K 0 ")) == text,
              "editor page: %d keys typed without a pause reach the document in order" % len(text))
        # Ctrl with a letter is a command or nothing, never the letter
        ed.wait_for_timeout(300)
        _, at = input_seen()
        del puts["inbrowser"]
        ed.keyboard.press("Control+b")
        ed.keyboard.press("Control+i")
        ed.keyboard.press("Control+z")
        ed.keyboard.press("Control+a")
        ed.keyboard.press("Control+Shift+z")
        ed.keyboard.press("Control+e")
        ed.keyboard.press("Control+s")
        ev, at = pressed(at, 5)
        check(ev == ["U .uno:Bold", "U .uno:Italic", "U .uno:Undo", "U .uno:SelectAll", "U .uno:Redo"]
              and wait_status("Saved") == "Saved" and "inbrowser" in puts,
              "editor page: Ctrl+B, I, Z, A, Shift+Z are commands, Ctrl+S saves, and no letter is typed for any of them %s" % ev)
        # the keys that move the cursor go with Shift and Ctrl; Shift+Tab
        # is the browser's - the way out of the document by keyboard
        ed.keyboard.press("Shift+ArrowLeft")
        ed.keyboard.press("Control+ArrowRight")
        ed.keyboard.press("Control+Shift+End")
        ed.keyboard.press("Home")
        ed.keyboard.press("Shift+Tab")
        ed.wait_for_timeout(300)
        away = fr.evaluate("document.activeElement.id")
        ev, at = pressed(at, 4)
        check(ev == ["K 0 0 5122", "K 0 0 9219", "K 0 0 13317", "K 0 0 1028"] and away != "keys",
              "editor page: Shift and Ctrl travel with the keys that move the cursor; Shift+Tab leaves the document %s" % ev)
        fr.click("#paper")
        # text that no single key produces: a composed letter arrives as a
        # key, a character that needs two units of UTF-16 as pasted text
        ed.wait_for_timeout(300)
        _, at = input_seen()
        ed.keyboard.insert_text("é")
        ed.keyboard.insert_text("\U0001F600")
        ed.keyboard.insert_text("ü")
        ev, at = pressed(at, 3)
        ed.wait_for_timeout(300)
        more, at = input_seen(at)
        check(ev == ["K 0 233 0", "P \U0001F600", "K 0 252 0"] and not [l for l in more if l.startswith(("K 0 ", "P "))]
              and not thrown,
              "editor page: a composed letter arrives as a key, a character beyond one key event as text, in their order %s" % ev)
        # An input method shows a draft and changes it before it is done:
        # the document gets the draft as it stands, and what changes is
        # taken back and typed again. (Chromium's own way of driving one.)
        try:
            cdp = ctx.new_cdp_session(ed)        # the page's: the frame is in its process, and has the keyboard
            for draft in ("n", "ni", "nih"):
                cdp.send("Input.imeSetComposition", {"text": draft, "selectionStart": len(draft), "selectionEnd": len(draft)})
                ed.wait_for_timeout(120)
            cdp.send("Input.insertText", {"text": "你"})
            ev, at = pressed(at, 7)
            ed.wait_for_timeout(300)
            more, at = input_seen(at)
            check(ev == ["K 0 110 0", "K 0 105 0", "K 0 104 0", "K 0 0 1283", "K 0 0 1283", "K 0 0 1283", "K 0 20320 0"]
                  and not [l for l in more if l.startswith("K 0 ")] and value("#keys") == " ",
                  "editor page: a composition is typed as it grows, and taken back for what it becomes %s" % ev)
        except Exception as e:
            print("       composition not driven here - skipped (%s)" % str(e)[:60])
        # copy, cut and paste by their keys: text out of the document and into it
        ed.keyboard.press("Shift+ArrowLeft")     # the mock worker has a selection now
        wait_for(lambda: not fr.evaluate("document.querySelector('[data-able=Copy]').disabled"))
        ed.wait_for_timeout(700)                 # ... and the page has its text
        _, at = input_seen()
        ed.keyboard.press("Control+c")
        ed.keyboard.press("ArrowRight")
        ed.keyboard.press("Control+v")
        ev, at = pressed(at, 2)
        ed.keyboard.press("Shift+ArrowLeft")
        ed.wait_for_timeout(900)
        ed.keyboard.press("Control+x")
        ev2, at = pressed(at, 2)
        check(ev == ["K 0 0 1027", "P mock selection"] and ev2 == ["K 0 0 5122", "K 0 0 1286"],
              "editor page: Ctrl+C takes the selected text, Ctrl+V pastes it, Ctrl+X takes it and deletes it %s %s" % (ev, ev2))
        # the lists and the palettes of the ribbon
        fr.select_option("#f-name", "Mock Serif")
        fr.select_option("#f-size", "18")
        fr.select_option("#f-style", "Heading 2")
        fr.click("[data-pal=color]")
        palette = shown("#pal")
        fr.click("#pal button[data-rgb='1e88e5']")
        fr.click("[data-do=mark]")
        fr.click("[data-pal=mark]")
        fr.click("#pal button.none")
        fr.click("[data-uno='.uno:CenterPara']")
        ev, at = pressed(at, 7)
        wait_for(lambda: value("#f-name") == "Mock Serif")
        check(ev == ["A 1 Mock Serif", "A 2 18", "A 5 Heading 2", "A 3 2001125", "A 4 16776960", "A 4 -1", "U .uno:CenterPara"]
              and palette and not shown("#pal") and value("#f-name") == "Mock Serif" and value("#f-size") == "18"
              and value("#f-style") == "Heading 2" and fr.evaluate("document.activeElement.id") == "keys",
              "editor page: font, size, style, colours and alignment are chosen in the ribbon, which then shows them %s" % ev)
        # the mouse: two clicks select a word, Shift extends, a drag selects
        box = fr.locator("#cv").bounding_box()
        ed.wait_for_timeout(300)
        _, at = input_seen()
        ed.mouse.dblclick(box["x"] + 100, box["y"] + 100)
        ed.keyboard.down("Shift")
        ed.mouse.click(box["x"] + 200, box["y"] + 100)
        ed.keyboard.up("Shift")
        ed.mouse.move(box["x"] + 50, box["y"] + 50)
        ed.mouse.down()
        ed.mouse.move(box["x"] + 150, box["y"] + 80, steps=4)
        ed.mouse.up()
        ed.wait_for_timeout(800)
        got, at = input_seen(at)
        m = [l for l in got if l.startswith("M ")]
        check(m[:6] == ["M 0 1500 1500", "M 1 1500 1500", "M 0 1500 1500 x2 mod 0", "M 1 1500 1500 x2 mod 0",
                        "M 0 3000 1500 x1 mod 4096", "M 1 3000 1500"]
              and m[6:7] == ["M 0 750 750"] and m[-1:] == ["M 1 2250 1200"] and 1 <= len([l for l in m[7:-1] if l.startswith("M 2 ")]) <= 4,
              "editor page: a double click, a click with Shift and a drag reach the document as what they are %s" % m)
        # the tabs, the zoom, and what the program is
        fr.click("#tab-view")
        tabs = (shown("#p-view"), shown("#p-home"))
        del tiles[:]
        fr.click("#p-view [data-do=zoomin]")
        wait_for(lambda: fr.evaluate("document.getElementById('z-val').textContent") == "110 %")
        ed.wait_for_timeout(1200)
        zoomed = (fr.evaluate("document.getElementById('z-val').textContent"), len([1 for st, n in tiles if n > 145]),
                  fr.evaluate("document.getElementById('sheet').offsetWidth"))
        fr.click("#p-view [data-do=zoom100]")
        fr.click("#tab-file")
        about = fr.evaluate("document.getElementById('about').textContent")
        fr.click("#tab-home")
        check(tabs == (True, False) and zoomed[0] == "110 %" and zoomed[1] >= 2 and 878 <= zoomed[2] <= 882
              and about == "Open Office Online Server " + VER + LABEL and shown("#p-home") and not thrown,
              "editor page: the tabs change the row of commands, the zoom the size of the document and its tiles %s %r" % (zoomed, about))
        if SHOTS:
            ed.screenshot(path=os.path.join(SHOTS, "edit-used.png"))
        # the session goes away under the page, as when it expires - while
        # somebody else edits too, whose circle goes with it: who else is
        # editing is not known any more
        stP, _, htmlP = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc("inbrowser"), safe=""), fP,
                            {"Content-Type": "application/x-www-form-urlencoded"}, port=EDIT_PORT)
        mP = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', htmlP)
        sidP = mP.group(1).decode() if mP else ""
        req("POST", "/oo/s/" + sidP + "/load", b"", port=EDIT_PORT)
        before = wait_for(lambda: shown("#people .av"), 6.0)
        sid = fr.evaluate("document.querySelector('[data-sid]').getAttribute('data-sid')")
        req("POST", "/oo/s/" + sid + "/close", b"", port=EDIT_PORT)
        try:
            fr.wait_for_selector("#ended:not([hidden])", timeout=6000)
        except Exception:
            pass
        text = fr.evaluate("document.getElementById('ended').hidden ? '' : document.getElementById('ended').textContent")
        check("session has ended" in text and before and not shown("#people") and not thrown,
              "editor page: when its session is gone it says so and stops, and shows nobody else editing (%r)" % text[:60])
        req("POST", "/oo/s/" + sidP + "/close", b"", port=EDIT_PORT)

        # The same page in the window of a phone, opened as a page of its own:
        # the document as wide as the window, the commands in one row that
        # opens into several, a tap where a click was.
        def top_page(port, fid, **kw):
            global EDIT_HOST_PAGE
            EDIT_HOST_PAGE = ("""<!DOCTYPE html><html><body><form id="f" method="post" action="http://127.0.0.1:%d/oo/edit?WOPISrc=%s">
<input type="hidden" name="access_token" value="%s"><input type="hidden" name="access_token_ttl" value="0"></form>
<script>document.getElementById('f').submit();</script></body></html>"""
                              % (port, urllib.parse.quote(wopisrc(fid), safe=""), TOKEN))
            c = b.new_context(**kw)
            pg = c.new_page()
            errs = []
            pg.on("pageerror", lambda e: errs.append(str(e)))
            pg.goto("http://127.0.0.1:%d/edithost.html" % MOCK_PORT)
            pg.wait_for_url("**/oo/edit**", timeout=15000)
            try:
                pg.wait_for_selector("#wait", state="hidden", timeout=30000)
            except Exception:
                raise AssertionError("the document did not open: %r %s" % (pg.evaluate("document.getElementById('wait').textContent"), errs[:2]))
            return c, pg, errs
        # (not a copy of the document above: the host has what was saved
        # there by now, which the mock worker wrote and no editor opens)
        FILES["inphone"] = {"name": "On a phone.docx", "content": HELLO, "extra": dict(FILES["inbrowser"]["extra"])}
        LOCKS["inphone"] = ""
        try:
            pc, ph, errs = top_page(EDIT_PORT, "inphone", viewport={"width": 390, "height": 800}, device_scale_factor=3,
                                    is_mobile=True, has_touch=True)
            ph.wait_for_timeout(1500)
            ev_js = lambda js: ph.evaluate(js)
            fit = (ev_js("document.getElementById('cv').getBoundingClientRect().width"), ev_js("document.getElementById('cv').width"),
                   ev_js("document.documentElement.scrollWidth"), ev_js("document.getElementById('z-val').textContent"))
            more = ev_js("!document.getElementById('b-more').hidden")
            _, at = input_seen()
            box = ph.locator("#cv").bounding_box()
            ph.touchscreen.tap(box["x"] + 195, box["y"] + 100)
            ph.wait_for_timeout(500)
            focus = ev_js("document.activeElement.id")
            ph.keyboard.type("p")
            ph.tap("#b-more")
            ph.wait_for_timeout(300)
            rows = ev_js("document.getElementById('p-home').offsetHeight")
            ph.tap("[data-uno='.uno:JustifyPara']")
            ph.wait_for_timeout(800)
            got, at = input_seen(at)
            if SHOTS:
                ph.screenshot(path=os.path.join(SHOTS, "edit-phone.png"))
            check(abs(fit[0] - 390) < 1 and fit[1] == 780 and fit[2] == 390 and fit[3] == "49 %" and more and rows > 100
                  and focus == "keys" and got == ["M 0 6000 3077", "M 1 6000 3077", "K 0 112 0", "K 1 112 0", "U .uno:JustifyPara"]
                  and not errs,
                  "editor page on a phone: the document is as wide as the window, a tap is a click, the commands open into rows %s %s" % (fit, got))
            # four others edit it too: one circle and "+3" fit in the bar
            # beside the name, the status, Save and Close, and their list in
            # the window; turned, the window is wide enough for three
            others = []
            for k, nm in enumerate(("Anna Muster", "Beat Meier", "Carla Rossi", "Dario Keller")):
                tk = TOKEN + "-phone%d" % k
                USER_TOKENS[tk] = ("p%d" % k, nm)
                f = urllib.parse.urlencode({"access_token": tk, "access_token_ttl": "0"}).encode()
                html = req("POST", "/oo/edit?WOPISrc=" + urllib.parse.quote(wopisrc("inphone"), safe=""), f,
                           {"Content-Type": "application/x-www-form-urlencoded"}, port=EDIT_PORT)[2]
                m = re.search(rb'data-sid="([A-Za-z0-9_-]{43})"', html)
                others.append(m.group(1).decode() if m else "")
                req("POST", "/oo/s/" + others[-1] + "/load", b"", port=EDIT_PORT)
            t0 = time.time()
            while ev_js("document.querySelectorAll('#people .plist li').length") != 5 and time.time() - t0 < 6:
                ph.wait_for_timeout(100)
            bar_js = """(function () { var h = document.querySelector('header'), r = function (s) {
                var b = document.querySelector(s).getBoundingClientRect(); return [Math.round(b.left), Math.round(b.right)]; };
                return [h.scrollWidth <= h.clientWidth, document.documentElement.scrollWidth,
                        Array.prototype.map.call(document.querySelectorAll('#people .pp .av'), function (a) { return a.textContent; }),
                        r('header .doc'), r('#status'), r('#people .pp'), r('#b-save'), r('header .close')]; })()"""
            bar = ev_js(bar_js)
            # (in the bar's order: the name, the circles, the status, Save, Close)
            apart = lambda b: all(b[k][1] <= b[n][0] for k, n in ((3, 5), (5, 4), (4, 6), (6, 7))) and b[7][1] <= b[1]
            ph.tap("#people .pp")
            ph.wait_for_timeout(300)
            lst = ev_js("""(function () { var l = document.querySelector('#people .plist'), b = l.getBoundingClientRect();
                return [!l.hidden, Math.round(b.left), Math.round(b.right), l.querySelectorAll('li').length]; })()""")
            if SHOTS:
                ph.screenshot(path=os.path.join(SHOTS, "edit-phone-people.png"))
            ph.set_viewport_size({"width": 800, "height": 390})
            t0 = time.time()
            while ev_js("document.querySelectorAll('#people .pp .av').length") != 4 and time.time() - t0 < 3:
                ph.wait_for_timeout(100)
            wide = ev_js(bar_js)
            check(bar[0] and bar[1] == 390 and bar[2] == ["AM", "+3"] and apart(bar) and bar[3][1] - bar[3][0] >= 40
                  and lst[0] and lst[1] >= 0 and lst[2] <= 390 and lst[3] == 5
                  and wide[1] == 800 and wide[2] == ["AM", "BM", "CR", "+1"] and apart(wide) and not errs,
                  "editor page on a phone: four others - one circle and +3 fit in the bar beside the name, the status, "
                  "Save and Close, their list in the window; turned, three and +1 %s %s %s" % (bar, lst, wide))
            for sid in others:
                req("POST", "/oo/s/" + sid + "/close", b"", port=EDIT_PORT)
            pc.close()
        except Exception as e:
            check(False, "editor page on a phone: %s" % str(e)[:200])

        # ... and with LibreOffice behind it: what is typed is painted, the
        # ribbon says what LibreOffice says, and the document that is saved
        # has the text.
        LOCKS["realpage"] = ""
        try:
            rc, rp, errs = top_page(REAL_PORT, "realpage", viewport={"width": 1280, "height": 800})
            got_tiles = []
            rp.on("response", lambda r: got_tiles.append((r.status, int(r.headers.get("content-length", "0"))))
                  if "/tile?" in r.url else None)
            rv = lambda js: rp.evaluate(js)
            t0 = time.time()
            while (rv("document.getElementById('f-name').value") == "" or rv("document.getElementById('s-page').textContent") == "") \
                    and time.time() - t0 < 15:
                rp.wait_for_timeout(100)
            ribbon_says = (rv("document.getElementById('f-name').value"), rv("document.getElementById('f-size').value"),
                           rv("document.getElementById('s-page').textContent"), rv("document.getElementById('f-name').options.length"),
                           rv("document.getElementById('status').textContent"))
            rp.wait_for_timeout(1500)
            del got_tiles[:]
            rp.keyboard.type("Typed in the page. ")
            t0 = time.time()
            while rv("document.getElementById('status').textContent") != "Unsaved changes" and time.time() - t0 < 10:
                rp.wait_for_timeout(100)
            rp.wait_for_timeout(2500)
            painted = [n for st, n in got_tiles if n > 145]
            if SHOTS:
                rp.screenshot(path=os.path.join(SHOTS, "edit-libreoffice.png"))
            # the typed line selected, and another font chosen from the
            # ribbon's list: the font box is what a user changes the font
            # with, and nothing had tried it with LibreOffice behind it
            rp.keyboard.press("Shift+Home")
            rp.wait_for_timeout(500)
            fonts = rv("Array.prototype.map.call(document.getElementById('f-name').options, function (o) { return o.value; })")
            chosen = ([f for f in fonts if f == "DejaVu Serif"] + [f for f in fonts if f != ribbon_says[0]] + [""])[0]
            rp.select_option("#f-name", chosen)
            t0 = time.time()
            while rv("document.getElementById('f-name').value") != chosen and time.time() - t0 < 10:
                rp.wait_for_timeout(100)
            shown = rv("document.getElementById('f-name').value")
            rp.click("#b-save")
            t0 = time.time()
            while rv("document.getElementById('status').textContent") != "Saved" and time.time() - t0 < 30:
                rp.wait_for_timeout(100)
            saved = puts.get("realpage", b"")
            with zipfile.ZipFile(io.BytesIO(saved)) as z:
                fonts_saved = set(re.findall(r'w:ascii="([^"]*)"', z.read("word/document.xml").decode("utf-8", "replace")))
            check(chosen != "" and shown == chosen and chosen in fonts_saved,
                  "editor page with LibreOffice: a font chosen in the ribbon is applied to the selected text - the ribbon "
                  "says it, and the saved document has it (%r, %r, %s)" % (chosen, shown, sorted(fonts_saved)))
            check(ribbon_says[0] != "" and ribbon_says[1] not in ("", "0") and ribbon_says[2].startswith("Page 1 of") and ribbon_says[3] > 3
                  and ribbon_says[4] == "" and painted and max(painted) < 100000 and len(got_tiles) > len(painted)
                  and saved[:2] == b"PK" and "Typed in the page. " in docx_text_bytes(saved) and not errs,
                  "editor page with LibreOffice: the ribbon shows its font and page, typing is painted in bands "
                  "(%d tiles asked, %s bytes sent), and the saved document has the text %s" % (len(got_tiles), painted, ribbon_says))
            rc.close()
        except Exception as e:
            check(False, "editor page with LibreOffice: %s" % str(e)[:200])
        # ... and with a LibreOffice that names no changed area, as on the
        # first Windows server: what is typed is painted all the same
        LOCKS["realpagedeaf"] = ""
        try:
            rc, rp, errs = top_page(DEAF_PORT, "realpagedeaf", viewport={"width": 1280, "height": 800})
            got_tiles = []
            rp.on("response", lambda r: got_tiles.append((r.status, int(r.headers.get("content-length", "0"))))
                  if "/tile?" in r.url else None)
            rv = lambda js: rp.evaluate(js)
            # the document is open when the status bar names its page, as
            # the check above waits for the ribbon: a fixed wait alone was
            # too short once in about forty runs on a busy machine - the
            # keys came before the document, and no tile was asked for
            t0 = time.time()
            while not rv("document.getElementById('s-page').textContent").startswith("Page 1 of") \
                    and time.time() - t0 < 15:
                rp.wait_for_timeout(100)
            rp.wait_for_timeout(1500)
            del got_tiles[:]
            rp.keyboard.type("Seen on Windows. ")
            t0 = time.time()
            while rv("document.getElementById('status').textContent") != "Unsaved changes" and time.time() - t0 < 10:
                rp.wait_for_timeout(100)
            rp.wait_for_timeout(2500)
            painted = [n for st, n in got_tiles if n > 145]
            if SHOTS:
                rp.screenshot(path=os.path.join(SHOTS, "edit-libreoffice-as-on-windows.png"))
            rp.click("#b-save")
            t0 = time.time()
            while rv("document.getElementById('status').textContent") != "Saved" and time.time() - t0 < 30:
                rp.wait_for_timeout(100)
            saved = puts.get("realpagedeaf", b"")
            check(painted and saved[:2] == b"PK" and "Seen on Windows. " in docx_text_bytes(saved) and not errs,
                  "editor page with a LibreOffice that names no changed area: typing is painted all the same "
                  "(%d tiles asked, %d with pixels), and the save has the text" % (len(got_tiles), len(painted)))
            rc.close()
        except Exception as e:
            check(False, "editor page with a LibreOffice that names no changed area: %s" % str(e)[:200])
        # ... and a workbook, in the page of a spreadsheet: the headers, the
        # cell cursor, clicks, typing, the formula bar and the name box
        LOCKS["realsheetpage"] = ""
        try:
            rc, rp, errs = top_page(REAL_PORT, "realsheetpage", viewport={"width": 1280, "height": 800})
            sent = []
            rp.on("request", lambda r: sent.append((r.url.split("/")[-1][:50], (r.post_data or "")[:120]))
                  if "/input" in r.url else None)
            rv = lambda js: rp.evaluate(js)
            val = lambda i: rv("document.getElementById('%s').value" % i)

            def wait_for(pred, secs=10):
                t0 = time.time()
                while not pred() and time.time() - t0 < secs:
                    rp.wait_for_timeout(100)
                return pred()
            opened = wait_for(lambda: val("namebox") == "A1" and val("fx") == "Item")
            rp.wait_for_timeout(800)
            # the headers are drawn: letters and digits in dark grey on their canvases
            inked = rv("""() => ['colhdr', 'rowhdr'].map(function (id) {
                var c = document.getElementById(id), d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data, n = 0, i;
                for (i = 0; i < d.length; i += 4) if (d[i] < 120 && d[i + 1] < 120 && d[i + 2] < 120) n++;
                return n; })""")
            wait_for(lambda: rv("document.querySelectorAll('#s-sheets button').length") == 1)
            tab = rv("document.querySelector('#s-sheets button') ? document.querySelector('#s-sheets button').textContent : ''")
            # a click on B3: 960 + 480 twips across, 510 + 127 down, at 100 %
            box = rp.locator("#cv").bounding_box()
            rp.mouse.click(box["x"] + 1440 / 15, box["y"] + 637 / 15)
            # (where the click lands, if it is not B3: a sheet that opened scrolled sideways sent it to C3)
            clicked = wait_for(lambda: val("namebox") == "B3" and val("fx") == "32") or (val("namebox"), val("fx"))
            rp.keyboard.type("77")
            rp.keyboard.press("Enter")
            typed = wait_for(lambda: val("namebox") == "B4" and
                             rv("document.getElementById('status').textContent") == "Unsaved changes")
            # the formula bar: into B4, what is typed there, Return
            rp.click("#fx")
            rp.keyboard.press("Control+A")
            rp.keyboard.type("=B3+1")
            rp.keyboard.press("Enter")
            fx_went = wait_for(lambda: val("namebox") == "B5")
            rp.keyboard.press("ArrowUp")
            fx_shows = wait_for(lambda: val("namebox") == "B4" and val("fx") == "=B3+1")
            # the name box, and a column's header
            rp.click("#namebox")
            rp.keyboard.type("D10")
            rp.keyboard.press("Enter")
            went = wait_for(lambda: val("namebox") == "D10")
            hb = rp.locator("#colhdr").bounding_box()
            rp.mouse.click(hb["x"] + (2 * 960 + 480) / 15, hb["y"] + 10)
            # (in Excel's syntax, which the workers' LibreOffice reads formulas in, a column is "C:C")
            column = wait_for(lambda: val("namebox") in ("C1:C1048576", "C:C")) or (val("namebox"), hb, sent[-5:])
            if SHOTS:
                rp.screenshot(path=os.path.join(SHOTS, "edit-sheet.png"))
            # the sheets' tabs: "+" adds one and shows it, a click goes back,
            # a double click renames, the menu deletes - after its question
            tabs = lambda: rv("Array.from(document.querySelectorAll('#s-sheets button')).map(function (b) { "
                              "return [b.textContent, b.getAttribute('aria-selected')]; })")
            rp.click("#b-addsheet")
            added = wait_for(lambda: len(tabs()) == 2 and tabs()[1][1] == "true" and val("namebox") == "A1")
            new_name = tabs()[1][0] if len(tabs()) == 2 else ""
            rp.click("#s-sheets button[data-i='0']")
            # back on the first sheet, where its cursor was (LibreOffice keeps a sheet's cell cursor)
            back_on = wait_for(lambda: tabs()[0][1] == "true" and val("namebox") in ("C10", "C1:C1048576", "C:C")) or (val("namebox"),)
            rp.dblclick("#s-sheets button[data-i='0']")
            rp.wait_for_selector("#s-sheets input", timeout=5000)
            rp.keyboard.press("Control+A")
            rp.keyboard.type("Costs 2027")
            rp.keyboard.press("Enter")
            renamed = wait_for(lambda: [t[0] for t in tabs()] == ["Costs 2027", new_name])
            rp.click("#s-sheets button[data-i='1']", button="right")
            rp.click("#pal button[data-act=ask]")
            asked = rv("document.querySelector('#pal p') ? document.querySelector('#pal p').textContent : ''")
            rp.click("#pal button[data-act=del]")
            deleted = wait_for(lambda: [t[0] for t in tabs()] == ["Costs 2027"])
            # (a click on a sheet's tab once switched off the ribbon's row: the
            # status bar listens for the ribbon's buttons as well)
            ribbon_kept = rv("!document.getElementById('p-home').hidden && "
                             "document.getElementById('tab-home').getAttribute('aria-selected') === 'true'")
            if SHOTS:
                rp.screenshot(path=os.path.join(SHOTS, "edit-sheet-tabs.png"))
            # the grid goes on beyond the cells that have content: scrolled to
            # its end, it is longer
            heights = []
            for _ in range(3):
                heights.append(rv("(function () { var p = document.getElementById('paper'); p.scrollTop = p.scrollHeight; "
                                  "return document.getElementById('sheet').getBoundingClientRect().height; })()"))
                rp.wait_for_timeout(400)
            far, grown = heights[0], heights[-1]
            rp.click("#b-save")
            wait_for(lambda: rv("document.getElementById('status').textContent") == "Saved", 30)
            saved = puts.get("realsheetpage", b"")
            cells = xlsx_cells(saved) if saved[:2] == b"PK" else {}
            check(added and back_on is True and renamed and ribbon_kept and new_name not in ("", "Costs 2027") and ("Delete the sheet \"%s\"" % new_name) in asked
                  and deleted,
                  "editor page with a workbook: + adds a sheet and shows it, a tab goes to its sheet, a double click renames "
                  "it, its menu deletes it after a question, and the ribbon stays as it was %s"
                  % [added, new_name, back_on, renamed, asked, deleted, ribbon_kept, tabs()])
            check(opened and tab == "Budget" and min(inked) > 20 and clicked is True and typed and fx_went and fx_shows and went
                  and column is True and grown > far + 600
                  and cells.get("B3", (None,))[0] == "77" and cells.get("B4", (None, None))[1] == "B3+1" and not errs,
                  "editor page with a workbook: the headers are drawn, a click selects a cell, what is typed goes into it, the "
                  "formula bar and the name box work, a header selects its column, the grid goes on, and the save has it all "
                  "%s" % [opened, tab, inked, clicked, typed, fx_went, fx_shows, went, column, far, grown,
                          {k: cells.get(k) for k in ("B3", "B4")}, errs[:1]])
            rc.close()
        except Exception as e:
            check(False, "editor page with a workbook: %s" % str(e)[:200])
        # The reading view in Chromium, with LibreOffice: a text that is
        # viewed looks like the editor and edits nothing. The page shows the
        # document and which page is in the window, scrolls by the keys,
        # sends no input whatever is clicked or typed, prints the PDF - and
        # turns into the PDF view where the text cannot be shown.
        def read_page(fid):
            global EDIT_HOST_PAGE
            EDIT_HOST_PAGE = ("""<!DOCTYPE html><html><body><form id="f" method="post" action="http://127.0.0.1:%d/oo/view?WOPISrc=%s">
<input type="hidden" name="access_token" value="%s"><input type="hidden" name="access_token_ttl" value="0"></form>
<script>document.getElementById('f').submit();</script></body></html>"""
                              % (READ_PORT, urllib.parse.quote(wopisrc(fid), safe=""), TOKEN))
            c = b.new_context(viewport={"width": 1280, "height": 800})
            pg = c.new_page()
            pg.goto("http://127.0.0.1:%d/edithost.html" % MOCK_PORT)
            pg.wait_for_url("**/oo/view**", timeout=15000)
            return c, pg
        try:
            rc, rp, errs, msgs, sent, pdfs = None, None, [], [], [], []
            rc, rp = read_page("readpage")
            rp.on("pageerror", lambda e: errs.append(str(e)))
            rp.on("console", lambda m: msgs.append(m.text))
            rc.grant_permissions(["clipboard-read", "clipboard-write"], origin="http://127.0.0.1:%d" % READ_PORT)
            rc.on("request", lambda r: sent.append((r.url.split("/")[-1].split("?")[0], r.post_data or ""))
                  if re.search(r"/(input|paste|lists|save|client)\b", r.url)
                  else pdfs.append(r.url) if r.url.endswith("/view.pdf") else None)
            rp.wait_for_selector("#wait", state="hidden", timeout=30000)
            rv = lambda js: rp.evaluate(js)

            def wait_for(pred, secs=10):
                t0 = time.time()
                while not pred() and time.time() - t0 < secs:
                    rp.wait_for_timeout(100)
                return pred()
            page_of = lambda: rv("document.getElementById('s-page').textContent")
            first = wait_for(lambda: page_of() == "Page 1 of 3") and page_of()
            rp.wait_for_timeout(1500)
            ink = rv("(function () { var c = document.getElementById('cv'), d = c.getContext('2d')"
                     ".getImageData(0, 0, c.width, c.height).data, n = 0; for (var i = 0; i < d.length; i += 4) "
                     "if (d[i] < 100) n++; return n; })()")
            look = rv("[document.getElementById('tab-view').getAttribute('aria-selected'), "
                      "!document.getElementById('p-view').hidden, !!document.getElementById('keys'), "
                      "getComputedStyle(document.getElementById('paper')).cursor]")
            if SHOTS:
                rp.screenshot(path=os.path.join(SHOTS, "read.png"))
            # a click, a double click and typing in the document: what is
            # sent selects, and nothing else
            box = rp.locator("#cv").bounding_box()
            rp.mouse.click(box["x"] + 300, box["y"] + 150)
            rp.mouse.dblclick(box["x"] + 300, box["y"] + 150)
            rp.keyboard.type("x")
            rp.keyboard.press("Control+b")
            focus = rv("document.activeElement.id")
            # the first line selected with the mouse, and copied with the keys
            # (at 100 %: 15 twips to a pixel; the text begins an inch into the
            # page, which begins 284 twips into the document)
            at = rv("(function () { var b = document.getElementById('sheet').getBoundingClientRect(); "
                    "return [b.left, b.top, document.getElementById('z-val').textContent]; })()")
            x0, y0 = at[0] + (284 + 1440 + 10) / 15.0, at[1] + (284 + 1440 + 120) / 15.0
            rp.mouse.move(x0, y0)
            rp.mouse.down()
            rp.mouse.move(x0 + 60, y0, steps=6)
            rp.mouse.up()
            rp.wait_for_timeout(1200)
            rp.keyboard.press("Control+c")
            rp.wait_for_timeout(300)
            by_keys_copy = rv("navigator.clipboard.readText()")
            # all of it, with the ribbon's buttons
            rp.click("[data-do=selectall]")
            rp.wait_for_timeout(1500)
            rp.click("[data-do=copy]")
            rp.wait_for_timeout(300)
            by_button_copy = rv("navigator.clipboard.readText()")
            said = rv("document.getElementById('status').textContent")
            rp.focus("#paper")
            # the keys that scroll scroll the document; at its end, its last page
            rp.keyboard.press("End")
            last = wait_for(lambda: page_of() == "Page 3 of 3") and page_of()
            if not last:
                last = (page_of(), rv("[document.activeElement.id, document.getElementById('paper').scrollTop, "
                                      "document.getElementById('paper').scrollHeight]"))
            rp.keyboard.press("Home")
            back_up = wait_for(lambda: page_of() == "Page 1 of 3")
            # Print, and Ctrl+P: the PDF, in a tab of its own
            del pdfs[:]
            with rc.expect_page() as pop:
                rp.keyboard.press("Control+p")
            pop.value.close()
            by_keys = wait_for(lambda: len(pdfs) >= 1)
            rp.click("#tab-file")
            with rc.expect_page() as pop:
                rp.click("#p-file [data-do=print]")
            pop.value.close()
            by_button = wait_for(lambda: len(pdfs) >= 2)
            with rc.expect_page() as pop:
                rp.click("header a.print")
            pop.value.close()
            by_link = wait_for(lambda: len(pdfs) >= 3)
            rp.wait_for_timeout(1000)
            check(first == "Page 1 of 3" and ink > 200 and look == ["true", True, False, "text"] and not errs and
                  not [m for m in msgs if "Content Security Policy" in m],
                  "reading view in Chromium: the document is painted, the status bar says \"Page 1 of 3\", the View tab "
                  "is open, there is no field for text %s" % [first, ink, look, errs[:1]])
            lines = [l for verb, body in sent for l in body.split("\n") if verb == "input" and l]
            selecting = re.compile(r"^t=(s&a=[012]&b=\d+&c=\d+|u&a=\.uno%3ASelect(All|Word|Sentence)|k&a=0&b=0&c=\d+)$")
            check(focus == "paper" and last == "Page 3 of 3" and back_up and lines and
                  all(selecting.match(l) for l in lines) and not [v for v, _ in sent if v != "input"],
                  "reading view in Chromium: a click, a double click or typing sends what selects and nothing else, "
                  "End and Home scroll to the last page and back %s" % [focus, last, back_up, lines[:4]])
            check(by_keys_copy.startswith("Page 1 te") and "Page 3 text" in by_button_copy and said == "Copied",
                  "reading view in Chromium: text selected with the mouse is copied with Ctrl+C, all of it with Select "
                  "all and Copy %s" % [by_keys_copy[:20], by_button_copy[:40], said])
            check(by_keys and by_button and by_link and all("/oo/s/" in u for u in pdfs),
                  "reading view in Chromium: Ctrl+P, Print in the ribbon and Print in the bar open the PDF in a tab of "
                  "its own %s" % pdfs)
            rc.close()
        except Exception as e:
            check(False, "reading view in Chromium: %s" % str(e)[:200])
            if rc:
                rc.close()
        try:
            rc, rp = read_page("readkind")
            rp.wait_for_url("**/pdfview", timeout=30000)
            shown = rp.evaluate("!!document.querySelector('iframe[src$=\"/view.pdf\"]')")
            check(shown, "reading view in Chromium: a text that cannot be read here turns into the PDF view")
            rc.close()
        except Exception as e:
            check(False, "reading view in Chromium, the PDF instead: %s" % str(e)[:200])
        ctx.close()
        b.close()

if __name__ == "__main__":
    main()
