#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# one_pack.py - a OneNote section (.one, as the desktop program writes it)
# re-written in the server packaging that SharePoint keeps
# ([MS-ONESTORE] 2.7 and 2.8 over [MS-FSSHTTPB] 2.2.1). A test tool.
#
#   python3 -I one_pack.py [--shuffle] [--extras] [--split] [form ...] in.one out.one
#   python3 -I one_pack.py --sample [the same options] out.one
#
# Why it exists. src/one/onepkg.c reads the packaging, and SharePoint gives no
# way to download a section in it by hand. This tool makes such a file from a
# desktop section, by the same specification the reader is written from, so
# that the two forms of one section can be rendered and compared: the HTML of
# the packaged file must be the HTML of the desktop file. A mistake in reading
# the specification would be made the same way here and there, so this does
# not replace a file from SharePoint; what it does test is everything else -
# the walk of the stream objects, the tables, the revision chains, the
# pairing of declarations and data, the references, the pictures, the order
# of the pages - and it gives the fuzzers and the end-to-end test a packaged
# section to start from.
#
# What it writes, per [MS-ONESTORE] 2.7: every object space of the section a
# cell (Cell ID: the default context, the object space's identity); every
# revision of the space's current chain a revision manifest, its base the
# revision it depends on; every object group of a revision an object group
# data element; every object a JCID (partition 4) and an
# ObjectSpaceObjectPropSet (partition 1), its references - the CompactIDs of
# its OIDs stream resolved through the group's global id table - as the
# Extended GUID array of its data, the object spaces it references as Cell
# IDs; a file data object a property set with FileDataObject_GUID and
# FileDataObject_Extension, and its bytes an Object Data BLOB (partition 2).
# Plus the header cell, the storage manifest and the storage index.
#
# --shuffle  writes the data elements in a random (but repeatable) order:
#            nothing in the format orders them, so the reader must not care
# --extras   adds what the reader must pass over: a data element hash and
#            object metadata in each object group, a data element fragment,
#            serial numbers of both forms
# --split    gives each revision of the chain one object group per group of
#            the desktop file and, where a space has one revision, splits it
#            into a base and a revision on it, so a chain is always read
# What it writes is what SharePoint writes, as far as a section copied from
# a SharePoint 2019 library (WebDAV) shows it: an Object Data BLOB's bytes
# as a Binary Item (a compact length, then the bytes), and each page's
# space with a second cell in a context of its own - the version history,
# which a reader does not show - holding a page "Old version" that must not
# appear. The forms a picture may take otherwise, each for a reader that
# must take any of them (the specification allows the first two; the other
# three are what a writer could do that the reader must still survive and
# show):
# --fragment cuts every Object Data BLOB data element into Data Element
#            Fragments of 64 KiB ([MS-FSSHTTPB] 2.2.1.12.7)
# --wrap     sends a picture's FileDataStoreObject ([MS-ONESTORE] 2.6.13)
#            as its BLOB, not the bare file
# --blobref-null  names the BLOB in the BLOB declaration only, the
#            reference's BLOB identity left null
# --no-guid  leaves FileDataObject_GUID out of a picture's property set
# --bare     writes a BLOB's bytes without the length in front
# --ext-open leaves the null out that ends a picture's extension, as this
#            server did from 1.0.1220 to 1.0.1540: OneNote for Windows does
#            not find such a picture's bytes (onemodel.h, image_lost)
# --sample   writes a small section of its own instead, which needs no
#            desktop file: two pages - the first with a title, a paragraph
#            that its second revision replaces, and a picture; the second, a
#            subpage of the first (its metadata says level 2), with a title
#            and a paragraph in one-byte text (TextExtendedAscii, as a page
#            made in a browser has it) - the page spaces listed before the
#            section's, so that the reader has to find the order; a third
#            page's space that no page series names, as SharePoint keeps the
#            space of a page that was deleted, which must not be shown; and
#            the section's colour in its metadata. No one's notebook is in it,
#            so the end-to-end test and the fuzzer can start from it in every
#            run (make check).
# --history  gives the sample's first page a version history, as SharePoint
#            keeps one: two versions, each a page of its own in a context of
#            the page's space, listed by the space's history context
# --kept     gives the sample what a section SharePoint keeps has for each
#            of its pages, and what a change of a page's level writes anew
#            (onepkg.c, one_pkg_page_level): a NotebookManagementEntityGuid
#            and the level in each page's own metadata, and in the page
#            series - which has a GUID and a time of its own - a copy of
#            each page's metadata, kept in the section's space. And what
#            such sections also have: a third page, a subpage too, of whose
#            metadata the series lists two copies - an earlier one, with
#            another title, before the current one -, and a copy of the
#            metadata of a page the series names no more
# --nested   gives the sample's first page an outline as OneNote writes one
#            with paragraphs below another: the element of "Parent" names
#            the elements below it before its own text, one of them two
#            levels in (OutlineElementChildLevel)
# A notebook's index as SharePoint keeps it (toc_file, for the end-to-end
# test): a desktop index of no entries - a 1216-byte shell - followed by the
# entries in the packaging, the way every index of a SharePoint 2019 library
# copied out by WebDAV is made.
import hashlib, random, struct, sys, urllib.parse, uuid, zlib

# ---- constants ---------------------------------------------------------------

def gbytes(text):
    """a GUID as its 16 bytes are stored ([MS-DTYP]: first three groups
    little-endian)"""
    return uuid.UUID(text).bytes_le

PKG_FORMAT  = gbytes("638DE92F-A6D4-4bc1-9A36-B3FC2511A5B7")
GUID_TOC    = gbytes("43FF2FA1-EFD9-4C76-9EE2-10EA5722765F")
DESKTOP_FMT = gbytes("109ADD3F-911B-49F5-A5D0-1791EDC8AED8")
SCHEMA_ONE  = gbytes("1F937CB4-B26F-445F-B9F8-17E20160E461")
ROOT_HEADER = gbytes("1A5A319C-C26B-41AA-B9C5-9BD8C44E07D4")
DEFAULT_CTX = gbytes("84DEFAB9-AAA3-4A0D-A3A8-520C77AC7073")
# the context of a page's version history ([MS-ONE] 2.1.8): its root lists
# the page's versions, each in a context of its own
HISTORY_CTX = gbytes("7111497F-1B6B-4209-9491-C98B04CF4C5A")
HEADER_OSID = gbytes("111E4CF3-7FEF-4087-AF6A-B9544ACD334D")
HEADER_ROOT = gbytes("B4760B1A-FBDF-4AE3-9D08-53219D8A8D21")
REV_ROOT    = gbytes("4A3717F8-1C14-49E7-9526-81D942DE1741")
GUID_ONE    = gbytes("7B5C52E4-D88C-4DA7-AEB1-5378D02996D3")
ZERO = bytes(16)

PRID_FDO_GUID = 0x1C00343E
PRID_FDO_EXT  = 0x1C003424

# ---- the desktop file -----------------------------------------------------------

def u16(d, o): return struct.unpack_from("<H", d, o)[0]
def u32(d, o): return struct.unpack_from("<I", d, o)[0]
def u64(d, o): return struct.unpack_from("<Q", d, o)[0]

def ref(d, off, stpfmt, cbfmt):
    """a file node's chunk reference ([MS-ONESTORE] 2.2.4): (stp, cb, bytes used)"""
    if stpfmt == 0: stp, k = u64(d, off), 8
    elif stpfmt == 1: stp, k = u32(d, off), 4
    elif stpfmt == 2: stp, k = u16(d, off) * 8, 2
    else: stp, k = u32(d, off) * 8, 4
    o = off + k
    if cbfmt == 0: cb, j = u32(d, o), 4
    elif cbfmt == 1: cb, j = u64(d, o), 8
    elif cbfmt == 2: cb, j = d[o] * 8, 1
    else: cb, j = u16(d, o) * 8, 2
    return stp, cb, k + j

def nodes(d, stp, cb):
    """the file nodes of the list that begins with the fragment at stp:
    (id, base_type, fnd_off, fnd_len, child (stp, cb) or None, bytes the
    reference takes)"""
    out = []
    while cb and stp != 0xFFFFFFFFFFFFFFFF and stp + cb <= len(d):
        end = stp + cb - 20
        off = stp + 16
        while off + 4 <= end:
            h = u32(d, off)
            nid = h & 0x3FF
            if nid == 0 or nid == 0xFF:
                break
            size = (h >> 10) & 0x1FFF
            stpfmt, cbfmt, base = (h >> 23) & 3, (h >> 25) & 3, (h >> 27) & 0xF
            child, used = None, 0
            if base in (1, 2):
                s2, c2, used = ref(d, off + 4, stpfmt, cbfmt)
                child = (s2, c2)
            out.append((nid, base, off + 4, size - 4, child, used))
            off += size
        stp, cb = u64(d, end), u32(d, end + 8)
    return out

def exguid(d, o):
    return (bytes(d[o:o + 16]), u32(d, o + 16))

def parse_ifndf(text):
    """the GUID of an "<ifndf>{GUID}" file data reference, or None"""
    if not text.startswith("<ifndf>{"):
        return None
    return gbytes(text[8:44])

def utf16(d, o, cch):
    return bytes(d[o:o + cch * 2]).decode("utf-16-le", "replace")

class Section:
    """what the packaging needs of a desktop section: its object spaces in
    file order, each with its live revisions (oldest first), each revision's
    roots and object groups, each group's objects"""

    def __init__(self, d):
        self.d = d
        self.root_osid = None
        self.spaces = []            # [(osid, [revision])]
        self.files = {}             # GUID -> (offset, length) of a file's bytes
        root = (u64(d, 0xAC), u32(d, 0xB4))
        for nid, base, fo, fl, child, used in nodes(d, *root):
            if nid == 0x004:
                self.root_osid = exguid(d, fo)
            elif nid == 0x090:
                for n2 in nodes(d, *child):
                    if n2[0] == 0x094:
                        s2, c2 = n2[4]
                        g = bytes(d[n2[2] + n2[5]:n2[2] + n2[5] + 16])
                        self.files[g] = (s2 + 36, u64(d, s2 + 16))
            elif nid == 0x008:
                osid = exguid(d, fo + used)
                lists = [n2[4] for n2 in nodes(d, *child) if n2[0] == 0x010]
                if lists:
                    self.spaces.append((osid, self.revisions(lists[-1])))

    def revisions(self, rlist):
        """the live revisions of a revision manifest list: the one the
        default context's role 1 names, and those it depends on"""
        d = self.d
        revs, active, cur = [], None, None
        for nid, base, fo, fl, child, used in nodes(d, *rlist):
            if nid in (0x01B, 0x01E, 0x01F):
                cur = {"rid": exguid(d, fo), "dep": exguid(d, fo + 20), "roots": [], "groups": []}
                revs.append(cur)
                role_off = 48 if nid == 0x01B else 40
                if u32(d, fo + role_off) == 1 and (nid != 0x01F or d[fo + 46:fo + 66] == bytes(20)):
                    active = cur["rid"]
            elif nid == 0x05C and u32(d, fo + 20) == 1:
                active = exguid(d, fo)
            elif nid == 0x05D and u32(d, fo + 20) == 1 and d[fo + 24:fo + 44] == bytes(20):
                active = exguid(d, fo)
            elif nid == 0x05A and cur is not None:
                cur["roots"].append((exguid(d, fo), u32(d, fo + 20)))
            elif nid == 0x0B0 and cur is not None:
                cur["groups"].append(self.group(child))
            elif nid == 0x01C:
                cur = None
        byid = {r["rid"]: r for r in revs}
        chain, r = [], byid.get(active, revs[0] if revs else None)
        while r is not None and r not in chain:
            chain.append(r)
            r = byid.get(r["dep"])
        return list(reversed(chain))

    def group(self, glist):
        """an object group: [(oid, jcid, pset bytes or None, refs, osids, ctxids, file)]"""
        d = self.d
        gid, objs = {}, []
        for nid, base, fo, fl, child, used in nodes(d, *glist):
            if nid in (0x021, 0x022):
                gid = {}
            elif nid == 0x024:
                gid[u32(d, fo)] = bytes(d[fo + 4:fo + 20])
            elif nid in (0x0A4, 0x0A5, 0x0C4, 0x0C5):
                # 0x0C4/0x0C5: the read-only forms - the same node and an
                # MD5 after it ([MS-ONESTORE] 2.5.29/2.5.30); OneNote
                # declares a paragraph's style and a stroke's pen so
                body = fo + used
                oid, jcid = u32(d, body), u32(d, body + 4)
                ps, pc = child
                objs.append(self.obj(gid, oid, jcid, ps, pc))
            elif nid in (0x072, 0x073):
                oid, jcid = u32(d, fo), u32(d, fo + 4)
                p = fo + 8 + (1 if nid == 0x072 else 4)
                cch = u32(d, p)
                name = utf16(d, p + 4, cch)
                p += 4 + cch * 2
                ext = utf16(d, p + 4, u32(d, p))
                objs.append((self.cid(gid, oid), jcid, None, [], [], [], (name, ext)))
            elif nid in (0x02D, 0x02E):
                raise SystemExit("one_pack: ObjectDeclarationWithRefCountFND is not written by this tool")
        return objs

    @staticmethod
    def cid(gid, c):
        """a CompactID through the global id table; None if it names no entry"""
        if (c >> 8) not in gid:
            return None
        return (gid[c >> 8], c & 0xFF)

    def obj(self, gid, oid, jcid, ps, pc):
        d = self.d
        o, end = ps, ps + pc
        streams = []
        h = u32(d, o)
        ext, no_osids = (h >> 30) & 1, (h >> 31) & 1
        ids = [u32(d, o + 4 + 4 * i) for i in range(h & 0xFFFFFF)]
        o += 4 + 4 * len(ids)
        streams.append(ids)
        osids, ctxids = [], []
        if not no_osids:
            h = u32(d, o)
            osids = [u32(d, o + 4 + 4 * i) for i in range(h & 0xFFFFFF)]
            o += 4 + 4 * len(osids)
            ext = (h >> 30) & 1
        if ext:
            h = u32(d, o)
            ctxids = [u32(d, o + 4 + 4 * i) for i in range(h & 0xFFFFFF)]
        return (self.cid(gid, oid), jcid, bytes(d[ps:end]),
                [self.cid(gid, c) for c in ids], [self.cid(gid, c) for c in osids],
                [self.cid(gid, c) for c in ctxids], None)

# ---- the packaging -----------------------------------------------------------------

def cu64(v):
    """a compact unsigned 64-bit integer ([MS-FSSHTTPB] 2.2.1.1)"""
    if v == 0:
        return b"\x00"
    for k in range(1, 8):
        if v < (1 << (7 * k)):
            return ((v << k) | (1 << (k - 1))).to_bytes(k, "little")
    return b"\x80" + v.to_bytes(8, "little")

def xg(g):
    """an Extended GUID ([MS-FSSHTTPB] 2.2.1.7); None or (zero GUID, 0) is the
    null one"""
    if g is None or (g[0] == ZERO and g[1] == 0):
        return b"\x00"
    guid, n = g
    if n < 0x20:
        return bytes([(n << 3) | 4]) + guid
    if n < 0x400:
        return ((n << 6) | 0x20).to_bytes(2, "little") + guid
    if n < 0x20000:
        return ((n << 7) | 0x40).to_bytes(3, "little") + guid
    return b"\x80" + n.to_bytes(4, "little") + guid

def start(typ, payload, compound=False, wide=False):
    """a stream object start header and its own data ([MS-FSSHTTPB] 2.2.1.5.1,
    2.2.1.5.2): 16-bit where type and length fit, else 32-bit, with a
    compact length after it from 32767 bytes on"""
    n = len(payload)
    c = 1 if compound else 0
    if typ <= 0x3F and n <= 127 and not wide:
        return ((c << 2) | (typ << 3) | (n << 9)).to_bytes(2, "little") + payload
    if n >= 32767:
        return (2 | (c << 2) | (typ << 3) | (32767 << 17)).to_bytes(4, "little") + cu64(n) + payload
    return (2 | (c << 2) | (typ << 3) | (n << 17)).to_bytes(4, "little") + payload

def end(typ, wide=False):
    """an end header: 8-bit where the type fits in 6 bits, else 16-bit"""
    if typ <= 0x3F and not wide:
        return bytes([(typ << 2) | 1])
    return ((typ << 2) | 3).to_bytes(2, "little")

class Packer:
    def __init__(self, sec, rnd, extras, split, forms=()):
        self.sec, self.rnd, self.extras, self.split = sec, rnd, extras, split
        self.forms = set(forms)
        self.k = 0
        self.elements = []          # bytes of each data element
        self.cells = []             # (cell, cell manifest id)
        self.revmaps = []           # (revision id, revision manifest id)

    def newid(self):
        """a fresh Extended GUID: GUIDs from a counter, numbers spread over
        the four widths of the encoding"""
        self.k += 1
        g = hashlib.md5(b"one_pack %d" % self.k).digest()
        n = [1, 7, 31, 32, 1023, 1024, 131071, 131072, 0xFFFFFFFF][self.k % 9]
        return (g, n)

    def serial(self):
        if self.extras and self.k % 2:
            return b"\x80" + hashlib.md5(b"serial %d" % self.k).digest() + self.k.to_bytes(8, "little")
        return b"\x00"

    def element(self, etype, body):
        eid = self.newid()
        own = xg(eid) + self.serial() + cu64(etype)
        self.elements.append(start(0x01, own, compound=True) + body + end(0x01))
        return eid

    def blob(self, data):
        if "wrap" in self.forms:
            pad = (8 - len(data) % 8) % 8
            data = (gbytes("BDE316E7-2665-4511-A4C4-8D4D0B7A9EAC") + struct.pack("<QIQ", len(data), 0, 0) +
                    data + bytes(pad) + gbytes("71FBA722-0F79-4A0B-BB13-899256426B24"))
        if "bare" not in self.forms:
            data = cu64(len(data)) + data
        if "fragment" not in self.forms:
            return self.element(0x0A, start(0x02, data))
        # the whole BLOB data element, serialized, then cut into pieces, each
        # a fragment data element naming it, its size and the piece's place
        eid = self.newid()
        whole = start(0x01, xg(eid) + self.serial() + cu64(0x0A), compound=True) + start(0x02, data) + end(0x01)
        for off in range(0, len(whole), 65536):
            piece = whole[off:off + 65536]
            self.element(0x06, start(0x6A, xg(eid) + cu64(len(whole)) + cu64(off) + cu64(len(piece)) + piece,
                                     wide=True))
        return eid

    def group(self, objs, osid):
        decls, datas = b"", b""
        d = self.sec.d
        for (oid, jcid, pset, refs, osids, ctxids, filedata) in objs:
            if oid is None:
                continue
            if filedata is not None:
                name, ext = filedata
                g = parse_ifndf(name)
                # with its null, as OneNote and its host write it
                e16 = (ext + ("" if "ext-open" in self.forms else "\0")).encode("utf-16-le")
                if "no-guid" in self.forms:
                    pset = (struct.pack("<I", 0x80000000) + struct.pack("<H", 1) + struct.pack("<I", PRID_FDO_EXT) +
                            struct.pack("<I", len(e16)) + e16)
                else:
                    pset = (struct.pack("<I", 0x80000000) + struct.pack("<H", 2) +
                            struct.pack("<II", PRID_FDO_GUID, PRID_FDO_EXT) +
                            struct.pack("<I", 16) + (g or ZERO) + struct.pack("<I", len(e16)) + e16)
                refs, osids, ctxids = [], [], []
            jb = struct.pack("<I", jcid)
            decls += start(0x18, xg(oid) + cu64(4) + cu64(4) + cu64(0) + cu64(0))
            datas += start(0x16, cu64(0) + cu64(0) + cu64(4) + jb)
            arr = cu64(len(refs)) + b"".join(xg(r) for r in refs)
            cells = [((DEFAULT_CTX, 1), o) for o in osids] + [(c, osid) for c in ctxids]
            carr = cu64(len(cells)) + b"".join(xg(a) + xg(b) for a, b in cells)
            decls += start(0x18, xg(oid) + cu64(1) + cu64(len(pset)) + cu64(len(refs)) + cu64(len(cells)))
            datas += start(0x16, arr + carr + cu64(len(pset)) + pset)
            if filedata is not None and g in self.sec.files:
                off, ln = self.sec.files[g]
                bid = self.blob(bytes(d[off:off + ln]))
                decls += start(0x05, xg(oid) + xg(bid) + cu64(2) + cu64(0) + cu64(0))
                datas += start(0x1C, cu64(0) + cu64(0) + xg(None if "blobref-null" in self.forms else bid))
        body = b""
        if self.extras:
            body += start(0x06, cu64(1) + cu64(20) + bytes(20))
        body += start(0x1D, b"", compound=True) + decls + end(0x1D)
        if self.extras:
            meta = b"".join(start(0x78, cu64(2), wide=True) for _ in range(3))
            body += start(0x79, b"", compound=True, wide=True) + meta + end(0x79, wide=True)
        body += start(0x1E, b"", compound=True) + datas + end(0x1E)
        return self.element(0x05, body)

    def revision(self, rid, base, roots, groups):
        body = start(0x1A, xg(rid) + xg(base))
        for (oid, role) in roots:
            body += start(0x0A, xg((REV_ROOT, role)) + xg(oid))
        for g in groups:
            body += start(0x19, xg(g))
        mid = self.element(0x04, body)
        self.revmaps.append((rid, mid))
        return mid

    def cell(self, cell, current):
        cid = self.element(0x03, start(0x0B, xg(current)))
        self.cells.append((cell, cid))

    def space(self, osid, revs):
        chain = []
        for r in revs:
            gids = [self.group(g, osid) for g in r["groups"]]
            chain.append((r["rid"], r["dep"], r["roots"], gids))
        if self.split and len(chain) == 1 and len(chain[0][3]) > 1:
            # one revision made two: the first group in a base, the rest in a
            # revision built on it
            rid, dep, roots, gids = chain[0]
            base = self.newid()
            chain = [(base, None, roots, gids[:1]), (rid, base, roots, gids[1:])]
        prev = None
        for rid, dep, roots, gids in chain:
            self.revision(rid, prev, roots, gids)
            prev = rid
        if chain:
            self.cell(((DEFAULT_CTX, 1), osid), chain[-1][0])
        if osid != self.sec.root_osid:
            self.version(osid)
            self.history(osid)

    def history(self, osid):
        """the page's version history, where the section has one for it
        (Sample: --history), as SharePoint keeps it: each version's page in
        a cell of the page's space in a context of its own, and the space's
        cell in the history's context, whose root (jcidVersionHistoryContent)
        lists the versions - each a jcidVersionProxy with the time it was
        made (the FILETIME Office Online Server lists it under, and a
        Time32), its author object and the version's context"""
        versions = getattr(self.sec, "history", {}).get(osid)
        if not versions:
            return
        gp = hashlib.md5(b"history" + osid[0]).digest()
        kids, objs = [], []
        for k, (ctx, when, who, page) in enumerate(versions):
            gid = self.group(page, osid)
            rid = self.newid()
            self.revision(rid, None, [(page[0][0], 1)], [gid])
            self.cell((ctx, osid), rid)
            name = (who + "\0").encode("utf-16-le")
            proxy, author = (gp, 10 + 2 * k), (gp, 11 + 2 * k)
            objs.append((proxy, 0x0006003D,
                         history_pset(1, 1, [(0x14001D09, struct.pack("<I", time32(when))),
                                             (0x18001D77, struct.pack("<Q", when)), (0x20001D79, b""),
                                             (0x3400347B, struct.pack("<I", 1))]),
                         [author], [], [ctx], None))
            objs.append((author, 0x00120001,
                         sample_pset(0, 0, [(0x1C001D75, struct.pack("<I", len(name)) + name)]), [], [], [], None))
            kids.append(proxy)
        root = ((HISTORY_CTX, 2), 0x0006003C,
                sample_pset(len(kids), 0, [(0x24001C20, struct.pack("<I", len(kids)))]), kids, [], [], None)
        gid = self.group([root] + objs, osid)
        rid = self.newid()
        self.revision(rid, None, [((HISTORY_CTX, 2), 1)], [gid])
        self.cell(((HISTORY_CTX, 1), osid), rid)

    def version(self, osid):
        """the space's cell in a context of its own, as SharePoint keeps a
        page's version history: a page "Old version" that the reader must not
        show - it reads the default context's cell of a space, whatever
        context a reference names"""
        ctx = (hashlib.md5(b"version context").digest(), 1)
        g = hashlib.md5(b"old version" + osid[0]).digest()
        text = "Old version".encode("utf-16-le")
        objs = [((g, 2), 0x0006000B, struct.pack("<I", 0x80000001) + struct.pack("<I", 1 << 8) +
                 struct.pack("<H", 1) + struct.pack("<I", 0x24001C1F) + struct.pack("<I", 1), [(g, 3)], [], [], None),
                ((g, 3), 0x0006000E, struct.pack("<I", 0x80000000) + struct.pack("<H", 1) +
                 struct.pack("<I", 0x1C001C22) + struct.pack("<I", len(text)) + text, [], [], [], None)]
        gid = self.group(objs, osid)
        rid = self.newid()
        self.revision(rid, None, [((g, 2), 1)], [gid])
        self.cell((ctx, osid), rid)

    def header(self):
        pset = struct.pack("<I", 0x80000000) + struct.pack("<H", 0)
        decls = start(0x18, xg((HEADER_ROOT, 1)) + cu64(1) + cu64(len(pset)) + cu64(0) + cu64(0))
        datas = start(0x16, cu64(0) + cu64(0) + cu64(len(pset)) + pset)
        g = self.element(0x05, start(0x1D, b"", compound=True) + decls + end(0x1D) +
                         start(0x1E, b"", compound=True) + datas + end(0x1E))
        rid = self.newid()
        self.revision(rid, None, [((HEADER_ROOT, 1), 1)], [g])
        cell = ((DEFAULT_CTX, 1), (HEADER_OSID, 1))
        self.cell(cell, rid)
        return cell

    def write(self, shuffle):
        for osid, revs in self.sec.spaces:
            self.space(osid, revs)
        hcell = self.header()
        if self.extras:
            self.element(0x06, start(0x6A, xg(self.newid()) + cu64(10) + cu64(0) + cu64(0) + bytes(10),
                                     wide=True))
        si = b""
        for (a, b), cid in self.cells:
            si += start(0x0E, xg(a) + xg(b) + xg(cid) + self.serial())
        for rid, mid in self.revmaps:
            si += start(0x0D, xg(rid) + xg(mid) + self.serial())
        si += start(0x11, xg(self.newid()) + self.serial())
        sm = start(0x0C, SCHEMA_ONE)
        sm += start(0x07, xg((ROOT_HEADER, 1)) + xg(hcell[0]) + xg(hcell[1]))
        sm += start(0x07, xg((DEFAULT_CTX, 2)) + xg((DEFAULT_CTX, 1)) + xg(self.sec.root_osid))
        tail = self.elements
        self.elements = []
        sid = self.element(0x01, si)
        self.element(0x02, sm)
        elements = self.elements + tail
        if shuffle:
            self.rnd.shuffle(elements)
        d = self.sec.d
        out = GUID_ONE + bytes(d[0x10:0x20]) + hashlib.md5(b"legacy").digest() + PKG_FORMAT + bytes(4)
        out += start(0x7A, xg(sid) + SCHEMA_ONE, compound=True, wide=True)
        out += start(0x15, b"\x00", compound=True) + b"".join(elements) + end(0x15)
        out += end(0x7A)
        return out

# ---- the same section through cobalt (MS-FSSHTTP) ------------------------------

# the signature of an answer ([MS-FSSHTTPB] 2.2.3), as its bytes are stored
RESPONSE_SIG = bytes.fromhex("9dcf29f33994069b")
# Error Type GUIDs of a Response Error (2.2.3.2) and the stream object type
# of each kind's code
COBALT_ERRORS = {
    "cell": (uuid.UUID("5A66A756-87CE-4290-A38B-C61C5BA05A67").bytes_le, 0x066),
    "protocol": (uuid.UUID("7AFEAEBF-033D-4828-9C31-3977AFE58249").bytes_le, 0x04B),
    "win32": (uuid.UUID("32C39011-6E39-46C4-AB78-DB41929D679E").bytes_le, 0x049),
    "hresult": (uuid.UUID("8454C8F2-E401-405A-A198-A10B6991B56E").bytes_le, 0x052),
}

def cobalt_error(kind_code):
    """a Response Error ([MS-FSSHTTPB] 2.2.3.2): its kind (of COBALT_ERRORS)
    and its code"""
    guid, typ = COBALT_ERRORS[kind_code[0]]
    return (start(0x4D, guid, compound=True, wide=True) + start(typ, struct.pack("<I", kind_code[1]), wide=True) +
            end(0x4D, wide=True))

def cobalt_answer(pkg, partial=False, error=None, sub_error=None, request=(1, 2), package=True):
    """What a host answers to the cobalt Query Changes the server sends for a
    whole section ([MS-FSSHTTPB] 2.2.3), made from the same section in the
    packaging: its storage index's Extended GUID (Packaging Start's) in the
    Query Changes answer, and its data element package as it is. error or
    sub_error (a kind of COBALT_ERRORS and a code) make the whole answer or
    the sub-response report an error instead; partial sets Partial; request
    is the Request ID and Type the sub-response answers; package=False
    leaves the data elements out."""
    hdr = struct.unpack_from("<I", pkg, 68)[0]
    assert hdr & 3 == 2 and (hdr >> 3) & 0x3FFF == 0x7A, "not a packaging made here"
    n = hdr >> 17
    own = pkg[72:72 + n]
    # the data element package: its start, its elements and its end - found
    # by walking it, for a file from SharePoint has bytes after the
    # packaging's end (zeros, up to a size of its own)
    kind, typ, m, comp, j = _hdr(pkg, 72 + n)
    assert (kind, typ, comp) == ("start", 0x15, 1), "no data element package"
    _, stop = _objects(pkg, j + m)
    stop += len(end(0x15))
    sid, elements = own[:-16], pkg[72 + n:stop]
    err = cobalt_error
    out = struct.pack("<HH", 12, 11) + RESPONSE_SIG
    if error:
        return out + start(0x62, b"\x01", compound=True, wide=True) + err(error) + end(0x62, wide=True)
    out += start(0x62, b"\x00", compound=True, wide=True)
    if package:
        out += elements
    out += start(0x41, cu64(request[0]) + cu64(request[1]) + (b"\x01" if sub_error else b"\x00"), compound=True,
                 wide=True)
    if sub_error:
        out += err(sub_error)
    else:
        out += start(0x5F, sid + bytes([1 if partial else 0]), wide=True)
        out += start(0x10, b"", compound=True) + end(0x10)
    return out + end(0x41, wide=True) + end(0x62, wide=True)

# ---- what a cobalt host does with a Put Changes ------------------------------
#
# The test host keeps a section in the packaging and applies a Put Changes to
# it as [MS-FSSHTTPB] 2.2.2.1.4 and its example (4.3) describe it: the
# expected storage index must be in the request's package (else Cell Error
# 16) and must be the host's current one (else Cell Error 12, coherency
# failure - here compared whole: the identity and every byte); then the new
# data elements are added and the request's storage index - which holds only
# the mappings that change - is merged into the current one, mapping by
# mapping (a cell's by its Cell ID, a revision's by its identity), and the
# result is the section's storage index from then on. What the server reads
# back after its save is that section.

def _cu64(b, i):
    """a compact unsigned 64-bit integer at i (2.2.1.1): (value, next)"""
    x = b[i]
    if x == 0:
        return 0, i + 1
    n = 1
    while n < 8 and not (x >> (n - 1)) & 1:
        n += 1
    if n == 8:
        return int.from_bytes(b[i + 1:i + 9], "little"), i + 9
    return int.from_bytes(b[i:i + n], "little") >> n, i + n

def _xguid(b, i):
    """an Extended GUID at i (2.2.1.7): (its bytes, next)"""
    x = b[i]
    if x == 0:
        n = 1
    elif x & 7 == 4:
        n = 17
    elif x & 0x3F == 0x20:
        n = 18
    elif x & 0x7F == 0x40:
        n = 19
    elif x == 0x80:
        n = 21
    else:
        raise ValueError("not an Extended GUID at %d" % i)
    return bytes(b[i:i + n]), i + n

def _hdr(b, i):
    """a stream object header at i (2.2.1.5): (kind, type, length, compound,
    next) - kind "start" or "end"; a start's next is its own data"""
    x = b[i]
    if x & 3 == 0:
        v = int.from_bytes(b[i:i + 2], "little")
        return "start", (v >> 3) & 0x3F, v >> 9, (v >> 2) & 1, i + 2
    if x & 3 == 2:
        v = int.from_bytes(b[i:i + 4], "little")
        n, j = v >> 17, i + 4
        if n == 32767:
            n, j = _cu64(b, j)
        return "start", (v >> 3) & 0x3FFF, n, (v >> 2) & 1, j
    if x & 3 == 1:
        return "end", x >> 2, 0, 0, i + 1
    v = int.from_bytes(b[i:i + 2], "little")
    return "end", v >> 2, 0, 0, i + 2

def _skip(b, i):
    """where the stream object at i ends - a compound one with all it holds"""
    kind, typ, n, comp, j = _hdr(b, i)
    if kind != "start":
        raise ValueError("an end where a start was expected at %d" % i)
    if not comp:
        return j + n
    j += n
    while True:
        k2, t2, _, _, j2 = _hdr(b, j)
        if k2 == "end":
            if t2 != typ:
                raise ValueError("end of 0x%x closes 0x%x at %d" % (t2, typ, j))
            return j2
        j = _skip(b, j)

def _objects(b, j):
    """the stream objects from j to the end header that closes them: (their
    bytes, where that end header is)"""
    out = []
    while True:
        if _hdr(b, j)[0] == "end":
            return out, j
        e = _skip(b, j)
        out.append(bytes(b[j:e]))
        j = e

def _elem(raw):
    """a data element's own fields (2.2.1.12.1): (identity, type, where its
    body begins)"""
    _, _, n, _, j = _hdr(raw, 0)
    gid, k = _xguid(raw, j)
    k += 25 if raw[k] == 0x80 else 1
    t, k = _cu64(raw, k)
    return gid, t, j + n

def _packaging(pkg):
    """a packaging made here: (its storage index's Extended GUID, its cell
    schema, its data elements)"""
    hdr = struct.unpack_from("<I", pkg, 68)[0]
    assert hdr & 3 == 2 and (hdr >> 3) & 0x3FFF == 0x7A, "not a packaging made here"
    n = hdr >> 17
    own = pkg[72:72 + n]
    _, typ, ln, _, j = _hdr(pkg, 72 + n)
    assert typ == 0x15
    elems, _ = _objects(pkg, j + ln)
    return own[:-16], own[-16:], elems

def _mappings(raw):
    """a storage index's mappings (2.2.1.12.2), in order: (key, its bytes) -
    a cell mapping keyed by its Cell ID, a revision mapping by its revision"""
    _, _, j = _elem(raw)
    out = []
    for m in _objects(raw, j)[0]:
        _, typ, n, _, k = _hdr(m, 0)
        if typ == 0x0E:
            _, p = _xguid(m, k)
            _, p = _xguid(m, p)
            key = ("cell", m[k:p])
        elif typ == 0x0D:
            _, p = _xguid(m, k)
            key = ("revision", m[k:p])
        elif typ == 0x11:
            key = ("manifest",)
        else:
            key = ("other", m)
        out.append((key, m))
    return out

def _put_request(request):
    """A Put Changes request (after the 50 bytes of versions, signature,
    Request Start and User Agent, which the caller checks), taken apart:
    (the storage index it names, the expected one - b"\\x00" for none -,
    its flags, the data elements of its package), or None for a request
    this host cannot read"""
    try:
        kind, typ, n, comp, j = _hdr(request, 50)
        rid, p = _cu64(request, j)
        rtype, p = _cu64(request, p)
        if (kind, typ, comp, rid, rtype) != ("start", 0x42, 1, 1, 5):
            return None
        kind, typ, n, comp, j = _hdr(request, j + n)
        if (kind, typ) != ("start", 0x5A):
            return None
        new_si, p = _xguid(request, j)
        exp_si, p = _xguid(request, p)
        if p + 1 != j + n:
            return None
        flags = request[p]
        kind, typ, _, _, i = _hdr(request, j + n)
        if (kind, typ) != ("end", 0x42):
            return None
        kind, typ, n, comp, j = _hdr(request, i)
        if (kind, typ, comp) != ("start", 0x15, 1):
            return None
        sent, at = _objects(request, j + n)
        if _hdr(request, at)[:2] != ("end", 0x15) or request[at + 1:] != end(0x40):
            return None
    except (ValueError, IndexError):
        return None
    return new_si, exp_si, flags, sent

def cobalt_apply(pkg, request):
    """A Put Changes request applied as a host applies it ([MS-FSSHTTPB]
    2.2.2.1.4) to the section pkg - None where the file does not exist yet:
    ("applied", the section the host then has), or ("coherency" |
    "expected" | "bad", pkg) - Cell Error 12, Cell Error 16, or a request
    this host cannot read. With an expected storage index, its mappings must
    be the host's current ones; with none and flag A (Imply Null Expected if
    No Mapping), no key may have a mapping yet - so a file that exists is a
    coherency failure, and one that does not is made of what the package
    holds (a new section, onepkg.c, one_pkg_new_section)."""
    parsed = _put_request(request)
    if parsed is None:
        return "bad", pkg
    new_si, exp_si, flags, sent = parsed
    delta = [e for e in sent if _elem(e)[:2] == (new_si, 1)]
    if len(delta) != 1:
        return "bad", pkg
    if exp_si == b"\x00":
        if not flags & 1:
            return "bad", pkg      # a change without any check: not made here
        if pkg is not None:
            return "coherency", pkg
        if not [e for e in sent if _elem(e)[1] == 2]:
            return "bad", pkg      # no storage manifest: not a file
        guid = hashlib.md5(b"created " + new_si).digest()
        out = GUID_ONE + guid + ZERO + PKG_FORMAT + bytes(4)
        out += start(0x7A, new_si + SCHEMA_ONE, compound=True, wide=True)
        out += start(0x15, b"\x00", compound=True) + b"".join(sent) + end(0x15)
        return "applied", out + end(0x7A)
    if pkg is None:
        return "expected", pkg
    sid, schema, elems = _packaging(pkg)
    current = [e for e in elems if _elem(e)[:2] == (sid, 1)]
    expected = [e for e in sent if _elem(e)[:2] == (exp_si, 1)]
    if not expected:
        return "expected", pkg
    if exp_si != sid or expected[0] != current[0]:
        return "coherency", pkg
    if new_si == sid:
        return "bad", pkg
    merged = _mappings(current[0])
    for key, m in _mappings(delta[0]):
        at = [k for k, (k2, _) in enumerate(merged) if k2 == key]
        if at:
            merged[at[0]] = (key, m)
        else:
            merged.append((key, m))
    index = delta[0][:_elem(delta[0])[2]] + b"".join(m for _, m in merged) + end(0x01)
    have = set(_elem(e)[0] for e in elems)
    added = [e for e in sent if e is not expected[0] and e is not delta[0] and _elem(e)[0] not in have]
    kept = [e for e in elems if e is not current[0]]
    out = pkg[:68] + start(0x7A, new_si + schema, compound=True, wide=True)
    out += start(0x15, b"\x00", compound=True) + b"".join(kept + added + [index]) + end(0x15)
    return "applied", out + end(0x7A)

# ---- the objects a request writes, for the checks ----------------------------
#
# What onepkg.c writes into an object group, read back so that a check can
# look at the objects themselves - their JCIDs, what they reference, their
# properties - and not only at what the view makes of them (who wrote a
# paragraph, for one, the view does not show).

def xguid_parts(raw):
    """an Extended GUID's bytes (as _xguid hands them on) as (its GUID's 16
    bytes as stored, its number) - (b"", 0) for the null one"""
    x = raw[0]
    if raw == b"\x00":
        return (b"", 0)
    if x & 7 == 4:
        return (raw[1:17], x >> 3)
    if x & 0x3F == 0x20:
        return (raw[2:18], int.from_bytes(raw[0:2], "little") >> 6)
    if x & 0x7F == 0x40:
        return (raw[3:19], int.from_bytes(raw[0:3], "little") >> 7)
    return (raw[5:21], int.from_bytes(raw[1:5], "little"))

def group_objects(raw):
    """an object group data element's objects, in their order: {identity (an
    Extended GUID's bytes): {"jcid", "refs" (Extended GUIDs' bytes), "pset",
    "cells" (the object spaces it references: (context, space) pairs)}}
    - a declaration (0x18) paired with its data (0x16): the JCID's partition
    and the property set's; the BLOBs' are left out"""
    _, _, j = _elem(raw)
    decls, datas = [], []
    for o in _objects(raw, j)[0]:
        _, typ, n, _, k = _hdr(o, 0)
        if typ == 0x1D:
            decls = _objects(o, k + n)[0]
        elif typ == 0x1E:
            datas = _objects(o, k + n)[0]
    out = {}
    for d, v in zip(decls, datas):
        _, dt, _, _, k = _hdr(d, 0)
        if dt != 0x18:
            continue
        key, p = _xguid(d, k)
        part, p = _cu64(d, p)
        _, _, _, _, q = _hdr(v, 0)
        nref, q = _cu64(v, q)
        refs = []
        for _ in range(nref):
            x, q = _xguid(v, q)
            refs.append(x)
        ncell, q = _cu64(v, q)
        cells = []
        for _ in range(ncell):
            ca, q = _xguid(v, q)
            cb, q = _xguid(v, q)
            cells.append((ca, cb))
        ln, q = _cu64(v, q)
        data = bytes(v[q:q + ln])
        o = out.setdefault(key, {})
        if part == 4:
            o["jcid"] = struct.unpack_from("<I", data, 0)[0]
        elif part == 1:
            o["refs"], o["pset"], o["cells"] = refs, data, cells
    return out

def request_objects(request):
    """the objects of every object group a Put Changes request carries, in
    their order: as group_objects, one dict for all of them"""
    parsed = _put_request(request)
    out = {}
    for e in (parsed[3] if parsed else []):
        if _elem(e)[1] == 5:
            out.update(group_objects(e))
    return out

def section_objects(pkg):
    """the objects of every object group of a packaged section (a section a
    host holds after cobalt_apply): as group_objects"""
    out = {}
    for e in _packaging(pkg)[2]:
        if _elem(e)[1] == 5:
            out.update(group_objects(e))
    return out

def object_props(o):
    """an object's properties ([MS-ONESTORE] 2.6.1, 2.6.7): {PropertyID:
    value} - a number, the bytes of a length-prefixed value, a boolean, the
    Extended GUID (bytes) an ObjectID references, a list of them for an
    array, a list of such dictionaries for an array of property sets
    (2.6.9: a note tag's state); None for a set this reader does not follow
    (a property that is a set by itself)"""
    pset, refs = o.get("pset", b""), o.get("refs", [])
    if len(pset) < 6:
        return None
    h = struct.unpack_from("<I", pset, 0)[0]
    q = 4 + 4 * (h & 0xFFFFFF)
    ext = (h >> 30) & 1
    if not (h >> 31) & 1:
        h2 = struct.unpack_from("<I", pset, q)[0]
        q += 4 + 4 * (h2 & 0xFFFFFF)
        ext = (h2 >> 30) & 1
    if ext:
        h3 = struct.unpack_from("<I", pset, q)[0]
        q += 4 + 4 * (h3 & 0xFFFFFF)
    try:
        return props_at(pset, q, refs, 0)[0]
    except ValueError:
        return None

def props_at(pset, q, refs, ri):
    """the PropertySet at q of pset, its references from the ri-th of refs
    on: its properties (object_props), where it ends and how many of refs
    are taken then. ValueError for a property it does not follow"""
    cnt = struct.unpack_from("<H", pset, q)[0]
    ids = struct.unpack_from("<%dI" % cnt, pset, q + 2)
    q += 2 + 4 * cnt
    out = {}
    for prid in ids:
        t = (prid >> 26) & 0x1F
        if t in (1, 0xA, 0xC):
            v = None
        elif t == 2:
            v = bool(prid >> 31)
        elif t in (3, 4, 5, 6):
            n = {3: 1, 4: 2, 5: 4, 6: 8}[t]
            v = int.from_bytes(pset[q:q + n], "little")
            q += n
        elif t == 7:
            n = struct.unpack_from("<I", pset, q)[0]
            v = pset[q + 4:q + 4 + n]
            q += 4 + n
        elif t == 8:
            v = refs[ri] if ri < len(refs) else None
            ri += 1
        elif t == 9:
            n = struct.unpack_from("<I", pset, q)[0]
            v = refs[ri:ri + n]
            ri += n
            q += 4
        elif t in (0xB, 0xD):
            v = struct.unpack_from("<I", pset, q)[0]
            q += 4
        elif t == 0x10:
            n = struct.unpack_from("<I", pset, q)[0]
            # the ID every set comes under, where there is any
            q += 8 if n else 4
            v = []
            for _ in range(n):
                one, q, ri = props_at(pset, q, refs, ri)
                v.append(one)
        else:
            raise ValueError("a property this reader does not follow")
        out[prid & 0x7FFFFFFF] = v
    return out, q, ri

JCID_ELEMENT = 0x0006000D          # jcidOutlineElementNode
JCID_AUTHOR = 0x00120001           # the author object a paragraph references
PRID_AUTHOR = 0x1C001D75           # Author: the name, UTF-16 with its null
PRID_AUTHOR_FIRST = 0x20001D78     # AuthorOriginal
PRID_AUTHOR_LAST = 0x20001D79      # AuthorMostRecent
PRID_CREATED = 0x14001D09          # CreationTimeStamp (Time32)
PRID_MODIFIED = 0x14001D7A         # LastModifiedTime (Time32)

def author_name(o):
    """the name an author object holds, or None for any other object"""
    props = object_props(o) if o.get("jcid") == JCID_AUTHOR else None
    v = props.get(PRID_AUTHOR) if props else None
    return v[:-2].decode("utf-16-le") if v and v[-2:] == b"\0\0" else None

def time32(filetime):
    """a FILETIME as LastModifiedTime and CreationTimeStamp keep it: seconds
    since 1980-01-01 ([MS-ONE] 2.3.1)"""
    return filetime // 10000000 - 11960006400

def cobalt_put_answer(sub_error=None):
    """What a host answers to a Put Changes (2.2.3.1.3): its Put Changes
    Response and an empty knowledge, or sub_error (a kind of COBALT_ERRORS
    and a code) in the sub-response"""
    out = struct.pack("<HH", 12, 11) + RESPONSE_SIG + start(0x62, b"\x00", compound=True, wide=True)
    out += start(0x41, cu64(1) + cu64(5) + (b"\x01" if sub_error else b"\x00"), compound=True, wide=True)
    if sub_error:
        out += cobalt_error(sub_error)
    else:
        out += start(0x87, b"", wide=True) + start(0x10, b"", compound=True) + end(0x10)
    return out + end(0x41, wide=True) + end(0x62, wide=True)

# ---- the XML of MS-FSSHTTP around it --------------------------------------------
#
# MS-WOPI: the body of a cobalt request is "content that conforms to the Body
# element specified in [MS-FSSHTTP] section 2.2.2.1", and the answer's the
# Body element of 2.2.2.2. The binary above travels inside: base64 text in
# SubRequestData and SubResponseData (as the examples of [MS-FSSHTTP] 4 carry
# it), or, in an answer, a MIME part that an xop:Include names. The server
# writes the request (wopi.c, wopi_cobalt_body) and reads the answer in any
# of its forms (src/one/fsshttp.c); the mock host reads the one and writes
# the others with these.

FSSHTTP_NS = "http://schemas.microsoft.com/sharepoint/soap/"
SOAP_NS = "http://schemas.xmlsoap.org/soap/envelope/"
XOP_NS = "http://www.w3.org/2004/08/xop/include"

def fsshttp_request(body):
    """The binary request in a cobalt request's body: (binary, fields) - the
    fields being the correlation id, the Url and the BinaryDataSize as sent -
    or (None, why) where the body is not the Body element's content the
    server writes: a RequestVersion of version 2.0, a RequestCollection with a
    CorrelationId, one Request with a Url (a full address without a query)
    and a RequestToken, one Cell SubRequest whose SubRequestData holds base64
    of BinaryDataSize bytes"""
    import base64, re, xml.etree.ElementTree as ET
    try:
        root = ET.fromstring(b"<Body>" + body + b"</Body>")
    except ET.ParseError as e:
        return None, "not XML: %s" % e
    q = lambda n: "{%s}%s" % (FSSHTTP_NS, n)
    kids = list(root)
    if [k.tag for k in kids] != [q("RequestVersion"), q("RequestCollection")]:
        return None, "not RequestVersion and RequestCollection: %r" % [k.tag for k in kids]
    ver, coll = kids
    if ver.get("Version") != "2" or ver.get("MinorVersion") != "0":
        return None, "version %r.%r" % (ver.get("Version"), ver.get("MinorVersion"))
    corr = coll.get("CorrelationId") or ""
    if not re.fullmatch(r"\{[0-9A-F]{8}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{12}\}", corr):
        return None, "CorrelationId %r" % corr
    reqs = list(coll)
    if len(reqs) != 1 or reqs[0].tag != q("Request") or not reqs[0].get("Url") or not reqs[0].get("RequestToken"):
        return None, "not one Request with Url and RequestToken"
    # the file's full address, as the server sends it (wopi_cobalt_body):
    # scheme, host and path, never a query - the access token goes in the
    # request's query alone, and a host may log Url
    u = urllib.parse.urlsplit(reqs[0].get("Url"))
    if u.scheme not in ("http", "https") or not u.netloc or not u.path.startswith("/") or u.query or u.fragment:
        return None, "Url %r is not a full address without a query" % reqs[0].get("Url")
    subs = list(reqs[0])
    if len(subs) != 1 or subs[0].tag != q("SubRequest") or subs[0].get("Type") != "Cell" or \
            not subs[0].get("SubRequestToken"):
        return None, "not one Cell SubRequest with a SubRequestToken"
    data = list(subs[0])
    if len(data) != 1 or data[0].tag != q("SubRequestData"):
        return None, "no SubRequestData"
    try:
        binary = base64.b64decode(data[0].text or "", validate=True)
    except ValueError as e:
        return None, "SubRequestData not base64: %s" % e
    size = data[0].get("BinaryDataSize")
    if size != str(len(binary)):
        return None, "BinaryDataSize %r for %d bytes" % (size, len(binary))
    return binary, {"corr": corr, "url": reqs[0].get("Url"), "size": size}

def fsshttp_answer(binary, form="body", error=None, url="http://host/wopi/files/x"):
    """A host's answer around a binary response: form "body" (the Body
    element's content, as MS-WOPI says), "envelope" (the same in a SOAP
    envelope), "xop" (the envelope as the first part of a MIME multipart body
    whose second part is the binary, named by an xop:Include - with its cid
    written with %HH escapes, as RFC 2392 allows), "message" (that multipart
    body as a whole MIME message: its own Content-Type header, which names
    the boundary, first - as SharePoint Server 2019 answers), "message2" (the
    same with a MIME-Version, the Content-Type folded over two lines, the
    boundary quoted with a backslash escape, padding after the delimiters and
    a preamble before the first), or "fault" (a SOAP fault whose detail's
    ErrorCode is error). With error and another form, the sub-response
    carries that ErrorCode and no data."""
    import base64
    from xml.sax.saxutils import quoteattr
    if form == "fault":
        return ('<s:Envelope xmlns:s="%s"><s:Body><s:Fault><faultcode>s:Server</faultcode>'
                '<faultstring>refused</faultstring><detail><ErrorCode xmlns="%s">%s</ErrorCode>'
                '</detail></s:Fault></s:Body></s:Envelope>' % (SOAP_NS, FSSHTTP_NS, error)).encode()
    cid = "http://tempuri.org/1/6390"
    if error:
        sub = '<SubResponse SubRequestToken="1" ErrorCode=%s HResult="2147500037"/>' % quoteattr(error)
    elif form in ("xop", "message", "message2"):
        sub = ('<SubResponse SubRequestToken="1" ErrorCode="Success" HResult="0"><SubResponseData>'
               '<xop:Include href="cid:%s" xmlns:xop="%s"/></SubResponseData></SubResponse>'
               % (cid.replace(":", "%3A").replace("/", "%2F"), XOP_NS))
    else:
        sub = ('<SubResponse SubRequestToken="1" ErrorCode="Success" HResult="0"><SubResponseData>%s'
               '</SubResponseData></SubResponse>' % base64.b64encode(binary).decode())
    xml = ('<ResponseVersion Version="2" MinorVersion="0" xmlns="%s"/><ResponseCollection WebUrl=%s '
           'WebUrlIsEncoded="false" xmlns="%s"><Response Url=%s UrlIsEncoded="false" RequestToken="1" '
           'HealthScore="0">%s</Response></ResponseCollection>'
           % (FSSHTTP_NS, quoteattr(url), FSSHTTP_NS, quoteattr(url), sub)).encode()
    if form == "body":
        return xml
    env = ('<s:Envelope xmlns:s="%s"><s:Body>' % SOAP_NS).encode() + xml + b"</s:Body></s:Envelope>"
    if form == "envelope":
        return env
    name = b"uuid:2a4b6c8d-0e1f-4a3b-8c5d-6e7f8a9b0c1d+id=1"
    pad = b" \t" if form == "message2" else b""
    bound = b"--" + name
    multi = (bound + pad + b"\r\nContent-ID: <http://tempuri.org/0>\r\nContent-Transfer-Encoding: 8bit\r\n"
             b"Content-Type: application/xop+xml;charset=utf-8;type=\"text/xml\"\r\n\r\n" + env + b"\r\n" +
             bound + pad + b"\r\nContent-ID: <" + cid.encode() + b">\r\nContent-Transfer-Encoding: binary\r\n"
             b"Content-Type: application/octet-stream\r\n\r\n" + binary + b"\r\n" + bound + b"--\r\n")
    if form == "message":
        return (b'Content-Type: multipart/related;type="application/xop+xml";boundary="' + name +
                b'";start="<http://tempuri.org/0>";start-info="text/xml"\r\n\r\n' + multi)
    if form == "message2":
        return (b"MIME-Version: 1.0\r\ncontent-type: Multipart/Related; type=\"application/xop+xml\";\r\n"
                b'\tBOUNDARY="' + name.replace(b"+", b"\\+") + b'"; start="<http://tempuri.org/0>"\r\n\r\n'
                b"This is a multipart message (a preamble, not read).\r\n" + multi)
    return multi

# ---- a section of its own (--sample) ---------------------------------------------

# JCIDs ([MS-ONE] 2.1.13) and properties ([MS-ONE] 2.1.12) of the objects
# the sample is made of. Which property holds a reference does not matter to
# the reader (every reference of an object is a child to the model), only
# that each property has the type its value is laid out by - but it does to
# the writer, which changes a node's children (onepkg.c, w_set_children:
# ElementChildNodes), so the sample has them where OneNote has them: a
# section's page series, a page's outlines and ink, an outline's and a
# title's paragraphs in ElementChildNodes; a page's title in
# StructureElementChildNodes; a paragraph's content in ContentChildNodes.
J_SECTION, J_SERIES, J_PAGE, J_OUTLINE = 0x00060007, 0x00060008, 0x0006000B, 0x0006000C
J_ELEMENT, J_RICH, J_IMAGE, J_TITLE = 0x0006000D, 0x0006000E, 0x00060011, 0x0006002C
J_PICTURE = 0x00080039                       # jcidPictureContainer14: IsFileData
P_CHILDREN = 0x24001C1F                      # ContentChildNodes: an array of object IDs
P_ELEMENTS = 0x24001C20                      # ElementChildNodes
P_STEP = 0x0C001C03                          # OutlineElementChildLevel (1 byte)
P_STRUCTURE = 0x24001D5F                     # StructureElementChildNodes: a page's title
P_SPACES = 0x2C001D63                        # an array of object space IDs
P_TEXT = 0x1C001C22                          # RichEditTextUnicode
P_ASCII = 0x1C003498                         # TextExtendedAscii
P_Y = 0x14001C15                             # OffsetFromParentVert (4 bytes)
P_X = 0x14001C14                             # OffsetFromParentHoriz (4 bytes)
P_MARGIN_X, P_MARGIN_Y = 0x14001D0F, 0x14001D10   # PageMarginOriginX/Y (4 bytes)
# ink (onemodel.h, one_stroke - [MS-ONE] does not describe it): a container
# refers to an ink data object, which lists the strokes; a stroke has a path
# and refers to its pen
J_INK, J_INK_DATA, J_STROKE, J_PEN = 0x00060014, 0x0002003B, 0x00020047, 0x00120048
# a page's metadata and its level; the section's metadata and its colour
J_PAGE_META, J_SECTION_META = 0x00020030, 0x00020031
P_PAGE_LEVEL, P_COLOUR = 0x14001DFF, 0x14001CBE
# what names a page, or a page series, across object spaces; a series' time;
# the copies of its pages' metadata a series lists; a page's title as its
# metadata keeps it
P_ENTITY, P_TOPOLOGY = 0x1C001C30, 0x18001C65
P_COPIES, P_CACHED_TITLE = 0x24003442, 0x1C001CF3
P_REF = 0x20003409                           # an object reference (one ID, no data)
P_STROKES = 0x24003416                       # the strokes: an array of object IDs
P_INK_PATH, P_INK_DIMS = 0x1C00340B, 0x1C00340A
P_INK_W, P_INK_H, P_INK_COLOUR = 0x1400340C, 0x1400340D, 0x1400340F
P_INK_TIP, P_INK_TRANSP = 0x0C003412, 0x0C003414

def sample_pset(nrefs, ncells, props):
    """an ObjectSpaceObjectPropSet ([MS-ONESTORE] 2.6.1): the OIDs stream (and
    the OSIDs stream when there are cells), then the property set. The
    CompactIDs are only counted - in the packaging the identities are the
    data's arrays, in order (2.7.8)."""
    out = struct.pack("<I", nrefs | (0 if ncells else 0x80000000))
    out += b"".join(struct.pack("<I", (k + 1) << 8) for k in range(nrefs))
    if ncells:
        out += struct.pack("<I", ncells) + b"".join(struct.pack("<I", (k + 1) << 8) for k in range(ncells))
    out += struct.pack("<H", len(props)) + b"".join(struct.pack("<I", p) for p, v in props)
    return out + b"".join(v for p, v in props)

def history_pset(nrefs, nctx, props):
    """a property set that references contexts (2.6.1): the OIDs stream, an
    OSIDs stream of none that says the extended streams follow, the
    ContextIDs stream, then the property set - as a version proxy's is"""
    out = struct.pack("<I", nrefs) + b"".join(struct.pack("<I", (k + 1) << 8) for k in range(nrefs))
    out += struct.pack("<I", 0x40000000)
    out += struct.pack("<I", nctx) + b"".join(struct.pack("<I", (k + 1) << 8) for k in range(nctx))
    out += struct.pack("<H", len(props)) + b"".join(struct.pack("<I", p) for p, v in props)
    return out + b"".join(v for p, v in props)

def sample_text(t):
    b = t.encode("utf-16-le")
    return (P_TEXT, struct.pack("<I", len(b)) + b)

def sample_ascii(t):
    """text as OneNote writes it for a page made in a browser: one byte a
    character ([MS-ONE] 2.2.89), here Windows-1252"""
    b = t.encode("cp1252")
    return (P_ASCII, struct.pack("<I", len(b)) + b)

def ink_path(points):
    """a stroke's path: the count of the numbers that follow, then every x
    and then every y, each the difference from the one before; each number
    seven bits a byte, low first, the top bit saying another byte follows,
    its sign in its lowest bit"""
    def deltas(a):
        return [v - p for p, v in zip([0] + a[:-1], a)]
    seq = [2 * len(points)] + deltas([x for x, y in points]) + deltas([y for x, y in points])
    out = bytearray()
    for v in seq:
        u = ((-v) << 1) | 1 if v < 0 else v << 1
        while u >= 0x80:
            out.append((u & 0x7F) | 0x80)
            u >>= 7
        out.append(u)
    return (P_INK_PATH, struct.pack("<I", len(out)) + bytes(out))

def ink_dims():
    """the path's dimensions: X and Y in centimetres at 1000 - HIMETRIC, as
    every real file has them"""
    def dim(g):
        return gbytes(g) + struct.pack("<iiIf", -0x80000000, 0x7FFFFFFF, 2, 1000.0)
    b = dim("598A6A8F-52C0-4BA0-93AF-AF357411A561") + dim("B53F9F75-04E0-4498-A7EE-C30DBB5A9011")
    return (P_INK_DIMS, struct.pack("<I", len(b)) + b)

def sample_png():
    """a 2x2 picture (red, green / blue, white), written here so that the
    sample needs no file: each row a filter byte 0 and three RGB pixels' worth
    of bytes"""
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    rows = b"\x00" + b"\xff\x00\x00" + b"\x00\xff\x00" + b"\x00" + b"\x00\x00\xff" + b"\xff\xff\xff"
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))

class Sample:
    """the same shape as Section, made up; colour is the section's (a
    COLORREF, 0x00BBGGRR), OneNote's green-grey unless another is asked for"""

    def __init__(self, colour=0x00AEBA91, nested=False, history=False, kept=False):
        png = sample_png()
        self.d = bytes(16) + hashlib.md5(b"sample file").digest() + png
        picture = gbytes("5A0D2C14-8E2B-4B64-9F13-6A1B2C3D4E5F")
        self.files = {picture: (32, len(png))}
        gs, g1, g2 = (hashlib.md5(t).digest() for t in (b"section", b"page one", b"page two"))
        self.root_osid = (gs, 1)
        def obj(g, n, jcid, refs=(), cells=(), props=(), filedata=None):
            refs = [(g, r) for r in refs]
            return ((g, n), jcid, None if filedata else sample_pset(len(refs), len(cells), list(props)),
                    refs, list(cells), [], filedata)
        f32 = lambda v: struct.pack("<f", v)
        # page one: its own margin (the title block begins there); page
        # two: none (the view's default), an outline at an offset, and ink
        p1 = [obj(g1, 2, J_PAGE, refs=[3, 6], props=[(P_STRUCTURE, struct.pack("<I", 1)),
                                                     (P_ELEMENTS, struct.pack("<I", 1)),
                                                     (P_MARGIN_X, f32(2.0)), (P_MARGIN_Y, f32(1.0))]),
              obj(g1, 3, J_TITLE, refs=[4], props=[(P_ELEMENTS, struct.pack("<I", 1))]),
              obj(g1, 4, J_ELEMENT, refs=[5], props=[(P_CHILDREN, struct.pack("<I", 1))]),
              obj(g1, 5, J_RICH, props=[sample_text("Read from SharePoint")]),
              obj(g1, 6, J_OUTLINE, refs=[7, 9], props=[(P_ELEMENTS, struct.pack("<I", 2)), (P_Y, f32(2.0))]),
              obj(g1, 7, J_ELEMENT, refs=[8], props=[(P_CHILDREN, struct.pack("<I", 1))]),
              obj(g1, 8, J_RICH, props=[sample_text("Text of the first revision.")]),
              obj(g1, 9, J_ELEMENT, refs=[10], props=[(P_CHILDREN, struct.pack("<I", 1))]),
              obj(g1, 10, J_IMAGE, refs=[11], props=[(P_CHILDREN, struct.pack("<I", 1))]),
              obj(g1, 11, J_PICTURE, filedata=("<ifndf>{5A0D2C14-8E2B-4B64-9F13-6A1B2C3D4E5F}", ".png"))]
        if nested:
            # the paragraphs below "Parent" named before its text, as in
            # every element OneNote writes that has both
            one, two = struct.pack("<I", 1), struct.pack("<I", 2)
            step = lambda n: (P_STEP, bytes([n]))
            p1[0] = obj(g1, 2, J_PAGE, refs=[3, 6, 20], props=[(P_STRUCTURE, one), (P_ELEMENTS, two),
                                                               (P_MARGIN_X, f32(2.0)), (P_MARGIN_Y, f32(1.0))])
            p1 += [obj(g1, 20, J_OUTLINE, refs=[21, 28], props=[(P_ELEMENTS, two), (P_X, f32(2.0)), (P_Y, f32(20.0))]),
                   obj(g1, 21, J_ELEMENT, refs=[26, 23, 22], props=[(P_ELEMENTS, two), step(1), (P_CHILDREN, one)]),
                   obj(g1, 22, J_RICH, props=[sample_text("Parent")]),
                   obj(g1, 23, J_ELEMENT, refs=[24], props=[step(1), (P_CHILDREN, one)]),
                   obj(g1, 24, J_RICH, props=[sample_text("Below it")]),
                   obj(g1, 26, J_ELEMENT, refs=[27], props=[step(2), (P_CHILDREN, one)]),
                   obj(g1, 27, J_RICH, props=[sample_text("Two levels below")]),
                   obj(g1, 28, J_ELEMENT, refs=[29], props=[step(1), (P_CHILDREN, one)]),
                   obj(g1, 29, J_RICH, props=[sample_text("After it")])]
        p1b = [obj(g1, 8, J_RICH, props=[sample_text("Text of the second revision, which replaces the first.")])]
        if history:
            # page one's earlier states ([MS-ONE] 2.1.8; Packer.history):
            # two versions, the newer first, each a page of its own with
            # the identities of the page itself - a reader that put them
            # into one table with the page would lose one of the two -
            # and its time as a FILETIME: 17 and 12 May 2016
            one4 = struct.pack("<I", 1)
            def earlier(title, text):
                return [obj(g1, 2, J_PAGE, refs=[3, 6], props=[(P_STRUCTURE, one4), (P_ELEMENTS, one4),
                                                               (P_MARGIN_X, f32(2.0)), (P_MARGIN_Y, f32(1.0))]),
                        obj(g1, 3, J_TITLE, refs=[4], props=[(P_ELEMENTS, one4)]),
                        obj(g1, 4, J_ELEMENT, refs=[5], props=[(P_CHILDREN, one4)]),
                        obj(g1, 5, J_RICH, props=[sample_text(title)]),
                        obj(g1, 6, J_OUTLINE, refs=[7], props=[(P_ELEMENTS, one4), (P_Y, f32(2.0))]),
                        obj(g1, 7, J_ELEMENT, refs=[8], props=[(P_CHILDREN, one4)]),
                        obj(g1, 8, J_RICH, props=[sample_text(text)])]
            self.history = {(g1, 1): [
                ((hashlib.md5(b"version two").digest(), 1), 131079527870000000, "Ada <Example>",
                 earlier("Read from SharePoint", "Text of the newer version.")),
                ((hashlib.md5(b"version one").digest(), 1), 131075289900000000, "Ben Example",
                 earlier("First title", "Text of the oldest version."))]}
        u8 = lambda v: bytes([v])
        p2 = [obj(g2, 2, J_PAGE, refs=[3, 6, 9], props=[(P_STRUCTURE, struct.pack("<I", 1)),
                                                        (P_ELEMENTS, struct.pack("<I", 2))]),
              obj(g2, 3, J_TITLE, refs=[4], props=[(P_ELEMENTS, struct.pack("<I", 1))]),
              obj(g2, 4, J_ELEMENT, refs=[5], props=[(P_CHILDREN, struct.pack("<I", 1))]),
              obj(g2, 5, J_RICH, props=[sample_text("Second page")]),
              obj(g2, 6, J_OUTLINE, refs=[7], props=[(P_ELEMENTS, struct.pack("<I", 1)),
                                                     (P_X, f32(3.0)), (P_Y, f32(4.0))]),
              obj(g2, 7, J_ELEMENT, refs=[8], props=[(P_CHILDREN, struct.pack("<I", 1))]),
              obj(g2, 8, J_RICH, props=[sample_ascii("Plain text on the second page: K\u00e4se for \u20ac 5.")]),
              # ink at offset 0: a blue line, a dot with the same pen (pens
              # are shared), a yellow highlighter stroke, and a stroke whose
              # path is cut short - not drawn, and the page says so
              obj(g2, 9, J_INK, refs=[10], props=[(P_REF, b""), (P_X, f32(0.0)), (P_Y, f32(0.0))]),
              obj(g2, 10, J_INK_DATA, refs=[11, 12, 15, 16], props=[(P_STROKES, struct.pack("<I", 4))]),
              obj(g2, 11, J_STROKE, refs=[13], props=[(P_REF, b""), ink_path([(2540, 2540), (5080, 2540)])]),
              obj(g2, 12, J_STROKE, refs=[13], props=[(P_REF, b""), ink_path([(7620, 5080)])]),
              obj(g2, 13, J_PEN, props=[(P_INK_W, f32(100.0)), (P_INK_H, f32(100.0)),
                                        (P_INK_COLOUR, struct.pack("<I", 0x00FF0000)), ink_dims()]),
              obj(g2, 14, J_PEN, props=[(P_INK_TIP, u8(1)), (P_INK_TRANSP, u8(127)), (P_INK_W, f32(500.0)),
                                        (P_INK_H, f32(70.0)), (P_INK_COLOUR, struct.pack("<I", 0x0020F3FA)),
                                        ink_dims()]),
              obj(g2, 15, J_STROKE, refs=[14], props=[(P_REF, b""), ink_path([(2540, 7620), (7620, 7620)])]),
              obj(g2, 16, J_STROKE, refs=[13], props=[(P_REF, b""),
                                                      (P_INK_PATH, struct.pack("<I", 2) + bytes([0xC8, 0x01]))]),
              # its metadata: a subpage of the page before it
              obj(g2, 17, J_PAGE_META, props=[(P_PAGE_LEVEL, struct.pack("<I", 2))])]
        # a page that was deleted: its space is still in the package, and no
        # page series names it
        g3 = hashlib.md5(b"page deleted").digest()
        p3 = [obj(g3, 2, J_PAGE, refs=[3], props=[(P_STRUCTURE, struct.pack("<I", 1))]),
              obj(g3, 3, J_TITLE, refs=[4], props=[(P_ELEMENTS, struct.pack("<I", 1))]),
              obj(g3, 4, J_ELEMENT, refs=[5], props=[(P_CHILDREN, struct.pack("<I", 1))]),
              obj(g3, 5, J_RICH, props=[sample_text("Deleted page")])]
        # the section: its page series names the two pages; its metadata
        # gives its colour (a COLORREF, 0x00BBGGRR)
        sec = [obj(gs, 2, J_SECTION, refs=[3], props=[(P_ELEMENTS, struct.pack("<I", 1))]),
               obj(gs, 3, J_SERIES, cells=[(g1, 1), (g2, 1)], props=[(P_SPACES, struct.pack("<I", 2))]),
               obj(gs, 4, J_SECTION_META, props=[(P_COLOUR, struct.pack("<I", colour))])]
        g4 = hashlib.md5(b"page three").digest()
        p4 = []
        if kept:
            # as a section SharePoint keeps (--kept, above): the metadata of
            # each page with its GUID, its level and its title; the series
            # with its own GUID, its time and the copies - of page one, an
            # earlier one of page three (it had another title then), of page
            # two, of page three, and of a page the series names no more
            four = lambda v: struct.pack("<I", v)
            data = lambda prid, b: (prid, four(len(b)) + b)
            e1, e2, e4, e9, es = (hashlib.md5(t).digest() for t in (b"entity one", b"entity two", b"entity three",
                                                                    b"entity gone", b"entity series"))
            meta = lambda e, level, title: [data(P_CACHED_TITLE, title.encode("utf-16-le")), data(P_ENTITY, e),
                                            (P_PAGE_LEVEL, four(level))]
            p1.append(obj(g1, 12, J_PAGE_META, props=meta(e1, 1, "Read from SharePoint")))
            p2[-1] = obj(g2, 17, J_PAGE_META, props=meta(e2, 2, "Second page"))
            p4 = [obj(g4, 2, J_PAGE, refs=[3], props=[(P_STRUCTURE, four(1))]),
                  obj(g4, 3, J_TITLE, refs=[4], props=[(P_ELEMENTS, four(1))]),
                  obj(g4, 4, J_ELEMENT, refs=[5], props=[(P_CHILDREN, four(1))]),
                  obj(g4, 5, J_RICH, props=[sample_text("Third page")]),
                  obj(g4, 6, J_PAGE_META, props=meta(e4, 2, "Third page"))]
            sec[1] = obj(gs, 3, J_SERIES, refs=[10, 11, 12, 13, 14], cells=[(g1, 1), (g2, 1), (g4, 1)],
                         props=[(P_SPACES, four(3)), data(P_ENTITY, es),
                                (P_TOPOLOGY, struct.pack("<Q", 131079527870000000)), (P_COPIES, four(5))])
            sec += [obj(gs, 10, J_PAGE_META, props=meta(e1, 1, "Read from SharePoint")),
                    obj(gs, 11, J_PAGE_META, props=meta(e4, 2, "Third")),
                    obj(gs, 12, J_PAGE_META, props=meta(e2, 2, "Second page")),
                    obj(gs, 13, J_PAGE_META, props=meta(e4, 2, "Third page")),
                    obj(gs, 14, J_PAGE_META, props=meta(e9, 1, "Gone"))]
        def rev(tag, dep, root, groups):
            return {"rid": (hashlib.md5(tag).digest(), 1), "dep": dep, "roots": [(root, 1)], "groups": groups}
        r1 = rev(b"page one base", None, (g1, 2), [p1])
        r2 = rev(b"page one second", r1["rid"], (g1, 2), [p1b])
        # the pages' spaces before the section's: the order must come from
        # the section, not from the package
        self.spaces = [((g2, 1), [rev(b"page two", None, (g2, 2), [p2])]),
                       ((g3, 1), [rev(b"page deleted", None, (g3, 2), [p3])]),
                       ((g1, 1), [r1, r2]),
                       ((gs, 1), [rev(b"section", None, (gs, 2), [sec])])]
        if kept:
            self.spaces.insert(0, ((g4, 1), [rev(b"page three", None, (g4, 2), [p4])]))

# ---- a notebook's index as SharePoint keeps it ---------------------------------

def toc_shell():
    """the 1216 bytes in front of the packaging of an index SharePoint keeps:
    a desktop index ([MS-ONESTORE] 2.3) of one object space without a
    revision - the header, the root file node list (the space's manifest
    list reference, the root), the space's manifest list (its start only)
    and a transaction log of one transaction that commits the two lists"""
    gosid = hashlib.md5(b"toc space").digest() + struct.pack("<I", 1)
    def frag(list_id, nodes, size):
        body = struct.pack("<QII", 0xA4567AB1F5F7F4C4, list_id, 0) + b"".join(nodes)
        body += bytes(size - 20 - len(body))
        return body + struct.pack("<QI", 0xFFFFFFFFFFFFFFFF, 0) + struct.pack("<Q", 0x8BC215C38233BA4B)
    def node(fid, payload, stp_cb=0, base=0):
        # FileNodeID 10 bits, Size 13, StpFormat/CbFormat 2 each (0: 8 and 4
        # bytes uncompressed), BaseType 4
        return struct.pack("<I", fid | ((4 + len(payload)) << 10) | (base << 27)) + payload
    root = frag(0x10, [node(0x008, struct.pack("<QI", 1120, 60) + gosid, base=2), node(0x004, gosid)], 96)
    osml = frag(0x11, [node(0x00C, gosid)], 60)
    log = struct.pack("<II", 0x10, 2) + struct.pack("<II", 0x11, 1) + struct.pack("<II", 1, 0)
    log += struct.pack("<QI", 0xFFFFFFFFFFFFFFFF, 0)
    hdr = bytearray(1024)
    hdr[0:16] = GUID_TOC
    hdr[16:32] = hashlib.md5(b"toc file").digest()
    hdr[48:64] = DESKTOP_FMT
    struct.pack_into("<I", hdr, 0x60, 1)                     # cTransactionsInLog
    struct.pack_into("<QI", hdr, 0xA0, 1180, 36)             # fcrTransactionLog
    struct.pack_into("<QI", hdr, 0xAC, 1024, 96)             # fcrFileNodeListRoot
    struct.pack_into("<QI", hdr, 0x94, 0xFFFFFFFFFFFFFFFF, 0)  # fcrHashedChunkList: none
    struct.pack_into("<QI", hdr, 0xB8, 0xFFFFFFFFFFFFFFFF, 0)  # fcrFreeChunkList: none
    out = bytes(hdr) + root + osml + log
    assert len(out) == 1216
    return out

class TocSample:
    """the entries of a notebook's or a group's index, in the shape Sample has:
    entries are (name, order, colour or None, listed) - a section's name ends
    in ".one", a group's is its folder's; one not listed is in the package but
    not named by the index's own object, as SharePoint keeps the entries of
    sections deleted long ago"""

    def __init__(self, entries):
        self.d = bytes(16) + hashlib.md5(b"toc").digest()
        self.files = {}
        g = hashlib.md5(b"toc space").digest()
        self.root_osid = (g, 1)
        objs, kids = [], []
        for k, (name, order, colour, listed) in enumerate(entries):
            n = 10 + k
            fname = (name + "\0").encode("utf-16-le")
            props = [(0x1C001D94, struct.pack("<I", 16) + hashlib.md5(name.encode() + b"%d" % k).digest()),
                     (0x14001CB9, struct.pack("<I", order)),
                     (0x1C001D6B, struct.pack("<I", len(fname)) + fname)]
            if colour is not None:
                props.append((0x14001CBE, struct.pack("<I", colour)))
            objs.append(((g, n), 0x00020001, sample_pset(0, 0, props), [], [], [], None))
            if listed:
                kids.append((g, n))
        root = ((g, 1), 0x00020001, sample_pset(len(kids), 0, [(0x24001CF6, struct.pack("<I", len(kids))),
                                                                (0x14001CBE, struct.pack("<I", 0x0069D8FF))]),
                kids, [], [], None)
        self.spaces = [((g, 1), [{"rid": (hashlib.md5(b"toc revision").digest(), 1), "dep": None,
                                  "roots": [((g, 1), 1)], "groups": [[root] + objs]}])]

def toc_file(entries):
    """an index as SharePoint keeps it: toc_shell, then the packaging"""
    return toc_shell() + Packer(TocSample(entries), random.Random(1), False, False).write(False)

def main(argv):
    flags = [a for a in argv if a.startswith("--")]
    args = [a for a in argv if not a.startswith("--")]
    sample = "--sample" in flags
    forms = ("--fragment", "--wrap", "--blobref-null", "--no-guid", "--bare", "--ext-open")
    if len(args) != (1 if sample else 2) or ("--nested" in flags and not sample) or \
       ("--history" in flags and not sample) or ("--kept" in flags and not sample) or \
       any(f not in ("--shuffle", "--extras", "--split", "--sample", "--nested", "--history", "--kept") + forms
           for f in flags):
        sys.stderr.write("usage: one_pack.py [--shuffle] [--extras] [--split] [--fragment] [--wrap]\n"
                         "                   [--blobref-null] [--no-guid] [--bare] [--ext-open] in.one out.one\n"
                         "       one_pack.py --sample [--nested] [--history] [--kept] [the same options] out.one\n")
        return 2
    if sample:
        sec = Sample(nested="--nested" in flags, history="--history" in flags, kept="--kept" in flags)
    else:
        with open(args[0], "rb") as f:
            d = f.read()
        if d[:16] != GUID_ONE:
            sys.stderr.write("one_pack: not a .one section\n")
            return 1
        sec = Section(d)
    p = Packer(sec, random.Random(1), "--extras" in flags, "--split" in flags,
               [f[2:] for f in flags if f in forms])
    out = p.write("--shuffle" in flags)
    with open(args[-1], "wb") as f:
        f.write(out)
    return 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
