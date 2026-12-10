#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# one_pkg_check.py - check the shape of a packaged section that the
# packaging writer (src/one/onepkg.c, one_pkg_append) saved, against the
# section it was saved from. A test tool.
#
#   python3 -I one_pkg_check.py source.one saved.one
#
# Why it exists. one_pkg_edit_test reads the saved image back through the
# reader, which shows that the edits are there and nothing else changed on
# the pages. It does not show that the file keeps the rules the reader does
# not need but SharePoint and OneNote may: that every part of the source is
# still there byte for byte, that the storage index is the old one but for
# the edited cells, that each new revision is built on the cell's current
# revision, that serial numbers do not repeat. This script parses both files
# on its own - by [MS-FSSHTTPB] 2.2.1 and [MS-ONESTORE] 2.7/2.8, without the
# C code - and checks:
#
#   - the header (file type, identity, legacy version, format) is the source's;
#   - nothing follows Packaging End;
#   - every data element of the source is in the saved file, byte for byte
#     and in the same order, except the storage index the source's Packaging
#     Start named and the cell manifests the new index no longer names;
#   - Packaging Start names the new storage index, and there is one of it;
#   - the new index holds the old one's mappings in their order, each byte
#     for byte except an edited cell's, which keeps its Cell ID and names a
#     new cell manifest; after them one revision mapping per new revision;
#   - each new cell manifest names a new revision whose manifest has the old
#     cell's current revision as its base, declares no root objects and
#     refers to one new object group;
#   - in each new object group the declarations and data pair up, each
#     object has a JCID (partition 4) and a property set (partition 1), and
#     a declaration's size is its datum's length;
#   - no serial number (GUID and number) is given twice, among the data
#     elements or among the mappings;
#   - every stream object header and compact number the writer made takes
#     its shortest form.
import struct, sys, uuid, collections

def g2s(b):
    return str(uuid.UUID(bytes_le=bytes(b)))

class Bad(Exception):
    pass

class Cur:
    def __init__(self, d, o, end):
        self.d, self.o, self.end = d, o, end

    def need(self, n):
        if self.o + n > self.end:
            raise Bad("read past the end at %d" % self.o)

    def take(self, n):
        self.need(n)
        v = self.d[self.o:self.o + n]
        self.o += n
        return v

    def cu64(self, minimal=False):
        self.need(1)
        b = self.d[self.o]
        if b == 0:
            self.o += 1
            return 0
        if b == 0x80:
            v = struct.unpack_from('<Q', self.take(9), 1)[0]
            if minimal and v < (1 << 49):
                raise Bad("a compact number in a longer form than it needs at %d" % (self.o - 9))
            return v
        k = 1
        while not (b >> (k - 1)) & 1:
            k += 1
        v = int.from_bytes(self.take(k), 'little') >> k
        if minimal and k > 1 and v < (1 << (7 * (k - 1))):
            raise Bad("a compact number in a longer form than it needs at %d" % (self.o - k))
        return v

    def xg(self):
        self.need(1)
        b = self.d[self.o]
        if b == 0:
            self.o += 1
            return None
        if b & 7 == 4:
            n = b >> 3; self.o += 1
        elif b & 0x3F == 0x20:
            n = struct.unpack_from('<H', self.take(2))[0] >> 6
        elif b & 0x7F == 0x40:
            n = int.from_bytes(self.take(3), 'little') >> 7
        elif b == 0x80:
            n = struct.unpack_from('<I', self.take(5), 1)[0]
        else:
            raise Bad('bad extended GUID %02x at %d' % (b, self.o))
        return (g2s(self.take(16)), n)

    def serial(self):
        self.need(1)
        b = self.d[self.o]
        if b == 0:
            self.o += 1
            return None
        if b != 0x80:
            raise Bad('bad serial number %02x at %d' % (b, self.o))
        t = self.take(25)
        return (g2s(t[1:17]), struct.unpack_from('<Q', t, 17)[0])

    def header(self, minimal=False):
        """('start', type, length, compound, at) or ('end', type, at)"""
        at = self.o
        self.need(1)
        b = self.d[self.o]
        if b & 3 == 0:
            h = struct.unpack_from('<H', self.take(2))[0]
            return ('start', (h >> 3) & 0x3F, h >> 9, (h >> 2) & 1, at)
        if b & 3 == 2:
            h = struct.unpack_from('<I', self.take(4))[0]
            t, n = (h >> 3) & 0x3FFF, h >> 17
            if n == 32767:
                n = self.cu64(minimal)
            if minimal and t <= 0x3F and n <= 127:
                raise Bad("a 32-bit header where 16 bits hold it at %d" % at)
            if minimal and n >= 32767 and (h >> 17) != 32767:
                raise Bad("a large length not marked at %d" % at)
            return ('start', t, n, (h >> 2) & 1, at)
        if b & 3 == 1:
            self.o += 1
            return ('end', b >> 2, at)
        h = struct.unpack_from('<H', self.take(2))[0]
        if minimal and (h >> 2) <= 0x3F:
            raise Bad("a 16-bit end where 8 bits hold it at %d" % at)
        return ('end', h >> 2, at)

def parts(d, o, end_type, minimal=False):
    """the stream objects from o up to the end header of end_type, each as
    (type, own-data offset, own-data length, compound, header offset,
    offset after it); compound ones are skipped whole"""
    c = Cur(d, o, len(d))
    out = []
    while True:
        h = c.header(minimal)
        if h[0] == 'end':
            if h[1] != end_type:
                raise Bad("end of %#x where %#x was open" % (h[1], end_type))
            return out, c.o
        own = c.o
        c.o += h[2]
        if h[3]:
            _, c.o = parts(d, c.o, h[1], minimal)
        out.append((h[1], own, h[2], h[3], h[4], c.o))

class Pkg:
    def __init__(self, path, minimal_from=None):
        self.d = d = open(path, 'rb').read()
        if len(d) < 0x44:
            raise Bad('%s: too short' % path)
        self.head = d[:0x44]
        c = Cur(d, 0x44, len(d))
        h = c.header()
        if h[0] != 'start' or h[1] != 0x7A or not h[3]:
            raise Bad('%s: no Packaging Start' % path)
        self.si = c.xg()
        self.schema = c.take(16)
        h = c.header()
        if h[0] != 'start' or h[1] != 0x15 or not h[3]:
            raise Bad('%s: no data element package' % path)
        c.o += h[2]
        if h[2] == 0 and d[c.o] == 0:
            c.o += 1
        self.elements = []           # (id, serial, type, bytes, body offset, at)
        while True:
            at = c.o
            h = c.header()
            if h[0] == 'end':
                if h[1] != 0x15:
                    raise Bad('%s: the package ends wrongly' % path)
                break
            own = c.o
            cc = Cur(d, own, own + h[2])
            if h[1] == 0x01 and h[3]:
                eid = cc.xg(); ser = cc.serial(); etype = cc.cu64()
            else:
                eid = ser = etype = None
            c.o = own + h[2]
            if h[3]:
                _, c.o = parts(d, c.o, h[1])
            self.elements.append((eid, ser, etype, d[at:c.o], own + h[2], at))
        h = c.header()
        if h[0] != 'end' or h[1] != 0x7A:
            raise Bad('%s: no Packaging End' % path)
        self.end = c.o
        self.by_id = collections.defaultdict(list)
        for e in self.elements:
            if e[0] is not None:
                self.by_id[(e[0], e[2])].append(e)

    def one(self, eid, etype):
        v = self.by_id.get((eid, etype), [])
        if len(v) != 1:
            raise Bad('%d data elements %s of type %d' % (len(v), eid, etype))
        return v[0]

    def body(self, e, minimal=False):
        return parts(self.d, e[4], 0x01, minimal)[0]

    def index(self):
        """the named storage index: its mappings, in order, as
        (type, raw bytes, cell, target, serial)"""
        e = self.one(self.si, 1)
        out = []
        for t, own, n, comp, at, after in self.body(e):
            c = Cur(self.d, own, own + n)
            cell = target = ser = None
            if t == 0x0E:
                cell = (c.xg(), c.xg()); target = c.xg(); ser = c.serial()
            elif t == 0x0D:
                cell = c.xg(); target = c.xg(); ser = c.serial()
            elif t == 0x11:
                target = c.xg(); ser = c.serial()
            out.append((t, self.d[at:after], cell, target, ser))
        return out

    def current(self, cm_id):
        for t, own, n, comp, at, after in self.body(self.one(cm_id, 3)):
            if t == 0x0B:
                return Cur(self.d, own, own + n).xg()
        return None

    def revision(self, rm_id):
        info = {'roots': [], 'groups': []}
        for t, own, n, comp, at, after in self.body(self.one(rm_id, 4)):
            c = Cur(self.d, own, own + n)
            if t == 0x1A:
                info['rid'] = c.xg(); info['base'] = c.xg()
            elif t == 0x0A:
                info['roots'].append((c.xg(), c.xg()))
            elif t == 0x19:
                info['groups'].append(c.xg())
        return info

def check(src, dst):
    a, b = Pkg(src), Pkg(dst)
    errors = []
    def need(cond, what):
        if not cond:
            errors.append(what)

    need(b.head == a.head, "the header is not the source's")
    need(b.end == len(b.d), "%d bytes follow Packaging End" % (len(b.d) - b.end))
    need(b.schema == a.schema, "the cell schema changed")
    need(b.si != a.si, "Packaging Start still names the old storage index")
    b.one(b.si, 1)

    old_index, new_index = a.index(), b.index()
    old_cms = set(m[3] for m in old_index if m[0] == 0x0E)
    new_cms = set(m[3] for m in new_index if m[0] == 0x0E)
    gone = {(a.si, 1)} | set((cm, 3) for cm in old_cms - new_cms)

    # the source's elements, in order, byte for byte
    raw_new = [e[3] for e in b.elements]
    pos, kept = 0, 0
    for e in a.elements:
        if (e[0], e[2]) in gone:
            continue
        try:
            pos = raw_new.index(e[3], pos) + 1
            kept += 1
        except ValueError:
            errors.append("a data element of the source is missing or changed: %s type %s" % (e[0], e[2]))
    old_raw = set(e[3] for e in a.elements)
    new_elems = [e for e in b.elements if e[3] not in old_raw]
    types = collections.Counter(e[2] for e in new_elems)
    k = types.get(5, 0)
    need(k >= 1 and types == collections.Counter({5: k, 4: k, 3: k, 1: 1}),
         "the new data elements are not k object groups, revision manifests and cell manifests and one storage index: %s" % dict(types))

    # the new index: the old mappings in order, the edited cells' replaced
    i = 0
    replaced = 0
    for m in old_index:
        if i >= len(new_index):
            errors.append("the new storage index is shorter than the old one")
            break
        n = new_index[i]
        i += 1
        if n[1] == m[1]:
            continue
        need(m[0] == 0x0E and n[0] == 0x0E and n[2] == m[2], "a mapping of the old index changed other than an edited cell's")
        if m[0] != 0x0E or n[0] != 0x0E:
            continue
        replaced += 1
        # the edited cell: its Cell ID bytes as they were
        ho, hn = Cur(m[1], 0, len(m[1])), Cur(n[1], 0, len(n[1]))
        ho.header(); hn.header()
        own_old, own_new = m[1][ho.o:], n[1][hn.o:]
        c = Cur(own_old, 0, len(own_old)); c.xg(); c.xg(); cid_len = c.o
        need(own_old[:cid_len] == own_new[:cid_len], "an edited cell's Cell ID was not copied as it was")
        need(n[2][0] == ('84defab9-aaa3-4a0d-a3a8-520c77ac7073', 1), "an edited cell is not in the default context")
        # the new cell manifest -> the new revision -> built on the old current
        rid = b.current(n[3])
        base_cur = a.current(m[3])
        revmaps = [x for x in new_index if x[0] == 0x0D and x[2] == rid]
        need(len(revmaps) == 1, "the new revision has %d mappings" % len(revmaps))
        if revmaps:
            info = b.revision(revmaps[0][3])
            need(info.get('rid') == rid, "the new revision manifest names another revision")
            need(info.get('base') == base_cur, "the new revision is not built on the cell's current revision")
            need(info['roots'] == [], "the new revision declares root objects")
            need(len(info['groups']) == 1, "the new revision has %d object groups" % len(info['groups']))
            for g in info['groups']:
                ge = b.one(g, 5)
                need(ge[3] not in old_raw, "the new revision's group is an old one")
                check_group(b, ge, need)
    tail = new_index[i:]
    need(replaced == k, "%d cells replaced for %d new revisions" % (replaced, k))
    need(len(tail) == k and all(x[0] == 0x0D for x in tail), "the new index does not end with one revision mapping per new revision")

    # serial numbers
    sers = [e[1] for e in b.elements if e[1] is not None]
    need(len(sers) == len(set(sers)), "a serial number is given to two data elements")
    msers = [m[4] for m in new_index if m[4] is not None]
    need(len(msers) == len(set(msers)), "a serial number is given to two mappings")
    if a.elements and a.one(a.si, 1)[1] is not None:
        need(all(e[1] is not None for e in new_elems), "a new data element has no serial number")

    # the writer's own stream objects: shortest forms
    for e in new_elems:
        try:
            ce = Cur(b.d, e[5], len(b.d))
            ce.header(True); ce.xg(); ce.serial(); ce.cu64(True)
            # parts() walks compound objects whole, with the same check
            parts(b.d, e[4], 0x01, True)
        except Bad as x:
            errors.append("a new data element: %s" % x)
    return errors, k, kept, len(new_elems)

def check_group(b, ge, need):
    decls, datas = [], []
    for t, own, n, comp, at, after in b.body(ge):
        if t == 0x1D and comp:
            for tt, o2, n2, c2, a2, f2 in parts(b.d, own + n, 0x1D)[0]:
                c = Cur(b.d, o2, o2 + n2)
                if tt == 0x18:
                    decls.append((c.xg(), c.cu64(), c.cu64(), c.cu64(), c.cu64()))
                elif tt == 0x05:
                    key = c.xg(); c.xg()
                    decls.append((key, c.cu64(), None, c.cu64(), c.cu64()))
        elif t == 0x1E and comp:
            for tt, o2, n2, c2, a2, f2 in parts(b.d, own + n, 0x1E)[0]:
                c = Cur(b.d, o2, o2 + n2)
                refs = c.cu64(); [c.xg() for _ in range(refs)]
                cells = c.cu64(); [(c.xg(), c.xg()) for _ in range(cells)]
                if tt == 0x16:
                    ln = c.cu64(); datas.append(ln); c.take(ln)
                else:
                    datas.append(None)
    need(len(decls) == len(datas) and decls, "a new object group's declarations and data do not pair up")
    keys = collections.defaultdict(set)
    for dcl, ln in zip(decls, datas):
        keys[dcl[0]].add(dcl[1])
        if dcl[2] is not None:
            need(dcl[2] == ln, "a declaration's size is not its datum's length")
    for key, ps in keys.items():
        need(1 in ps and 4 in ps, "an object of a new group lacks its JCID or its property set")

def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: one_pkg_check.py source.one saved.one\n")
        return 2
    try:
        errors, k, kept, new = check(sys.argv[1], sys.argv[2])
    except Bad as x:
        print("one_pkg_check: FAIL %s" % x)
        return 1
    for e in errors:
        print("one_pkg_check: FAIL %s" % e)
    if errors:
        return 1
    print("one_pkg_check: ok - %d new revision(s), %d data elements of the source kept byte for byte, %d new" % (k, kept, new))
    return 0

if __name__ == '__main__':
    sys.exit(main())
