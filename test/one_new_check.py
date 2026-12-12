#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# one_new_check.py - what is inside the request that makes a new section
# (onepkg.c, one_pkg_new_section; one_new_test writes it): applied as a host
# applies a Put Changes (one_pack.cobalt_apply), the file the host then holds
# must be the section [MS-ONESTORE] 2.7 and [MS-ONE] describe -
#   the storage manifest (2.7.1): a section's schema GUID; the header cell's
#     root {1A5A319C..}, 1 naming the cell {84DEFAB9..}, 1 / {111E4CF3..}, 1;
#     the data root {84DEFAB9..}, 2 naming the default context and the root
#     object space;
#   the storage index: the manifest, two cells, two revisions - each mapped
#     to a data element of the right type that the package holds, and
#     nothing else;
#   the header cell (2.7.2): one object {B4760B1A..}, 1 of one partition,
#     its property set FileIdentityGuid (a GUID), FileAncestorIdentityGuid
#     (zero), FileLastCodeVersionThatWroteToIt (0x2A, 2.3.1) and FileNameCRC
#     (the CRC-32 of the name with a null character, in UTF-16); its revision
#     and object group derived from them as 2.7.2 says;
#   the root object space ([MS-ONE] 2.1.14): one revision, built on none,
#     whose root of role 1 is a jcidSectionNode (NotebookManagementEntityGuid,
#     TopologyCreationTimeStamp = the time given) and of role 2 a
#     jcidSectionMetaData (NotebookColor = the colour given, both schema
#     revisions 0x28); no object references either; no page series;
#   serial numbers on every data element and mapping, under one GUID, none
#     twice;
# - and the same request sent again, once the file exists, is a coherency
# failure (flag A: no mapping may exist yet). The section is written to OUT
# for the C reader to open (Makefile, check-one-new).
#
#   python3 -I one_new_check.py REQUEST OUT NAME CREATED COLOUR
import struct, sys, uuid, zlib

sys.path.insert(0, __import__("os").path.dirname(__import__("os").path.abspath(__file__)))
import one_pack as op

fails = 0

def check(cond, what):
    global fails
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        fails += 1

def xg(b):
    """an Extended GUID's bytes -> (guid, n)"""
    x = b[0]
    if x == 0:
        return (bytes(16), 0)
    if x & 7 == 4:
        return (b[1:17], x >> 3)
    if x & 0x3F == 0x20:
        return (b[2:18], int.from_bytes(b[0:2], "little") >> 6)
    if x & 0x7F == 0x40:
        return (b[3:19], int.from_bytes(b[0:3], "little") >> 7)
    return (b[5:21], int.from_bytes(b[1:5], "little"))

def xor(a, b):
    return (bytes(p ^ q for p, q in zip(a[0], b[0])), a[1] ^ b[1])

def serial(raw):
    """a data element's serial number: (guid, number) or None"""
    _, _, n, _, j = op._hdr(raw, 0)
    _, k = op._xguid(raw, j)
    return (raw[k + 1:k + 17], int.from_bytes(raw[k + 17:k + 25], "little")) if raw[k] == 0x80 else None

def objects(raw):
    """an object group's objects: {key: {partition: data}}"""
    _, _, j = op._elem(raw)
    decls = datas = []
    for o in op._objects(raw, j)[0]:
        _, typ, n, _, k = op._hdr(o, 0)
        if typ == 0x1D:
            decls = op._objects(o, k + n)[0]
        elif typ == 0x1E:
            datas = op._objects(o, k + n)[0]
    out = {}
    for d, v in zip(decls, datas):
        _, _, _, _, k = op._hdr(d, 0)
        key, p = op._xguid(d, k)
        part, p = op._cu64(d, p)
        _, _, _, _, k2 = op._hdr(v, 0)
        nref, q = op._cu64(v, k2)
        ncell, q = op._cu64(v, q)
        ln, q = op._cu64(v, q)
        out.setdefault(xg(key), {})[part] = (nref, ncell, v[q:q + ln])
    return out

def props(pset):
    """an ObjectSpaceObjectPropSet with no references: {property ID: value}"""
    hdr = struct.unpack_from("<I", pset, 0)[0]
    if hdr != 0x80000000:
        return None
    cnt = struct.unpack_from("<H", pset, 4)[0]
    ids = struct.unpack_from("<%dI" % cnt, pset, 6)
    q, out = 6 + 4 * cnt, {}
    for i in ids:
        t = (i >> 26) & 0x1F
        if t == 5:
            out[i] = struct.unpack_from("<I", pset, q)[0]; q += 4
        elif t == 6:
            out[i] = struct.unpack_from("<Q", pset, q)[0]; q += 8
        elif t == 7:
            cb = struct.unpack_from("<I", pset, q)[0]; out[i] = pset[q + 4:q + 4 + cb]; q += 4 + cb
        else:
            return None
    return out if q == len(pset) else None

def main(argv):
    req = open(argv[1], "rb").read()
    out, name, created, colour = argv[2], argv[3], int(argv[4]), int(argv[5], 0)
    print("== what a new section's request makes (one_new_check.py)")
    how, sec = op.cobalt_apply(None, req)
    check(how == "applied", "applied to a folder that has no such file, the request makes one (%s)" % how)
    if how != "applied":
        return 1
    sid, schema, elems = op._packaging(sec)
    by = {}
    for e in elems:
        gid, t, _ = op._elem(e)
        by[xg(gid)] = (t, e)
    ctx1, header_space = (op.DEFAULT_CTX, 1), (op.HEADER_OSID, 1)

    # the storage manifest
    sms = [e for t, e in by.values() if t == 2]
    roots, sm_schema = {}, None
    if len(sms) == 1:
        _, _, j = op._elem(sms[0])
        for o in op._objects(sms[0], j)[0]:
            _, typ, n, _, k = op._hdr(o, 0)
            if typ == 0x0C:
                sm_schema = o[k:k + 16]
            elif typ == 0x07:
                r, p = op._xguid(o, k); a, p = op._xguid(o, p); b, p = op._xguid(o, p)
                roots[xg(r)] = (xg(a), xg(b))
    space = roots.get((op.DEFAULT_CTX, 2), (None, None))[1]
    check(len(sms) == 1 and sm_schema == op.SCHEMA_ONE and len(roots) == 2 and
          roots.get((op.ROOT_HEADER, 1)) == (ctx1, header_space) and
          roots.get((op.DEFAULT_CTX, 2), (None,))[0] == ctx1 and space not in (None, header_space),
          "one storage manifest: a section's schema, the header cell's root and the data root naming the default "
          "context and the root object space (MS-ONESTORE 2.7.1)")

    # the storage index
    sis = [e for g, (t, e) in by.items() if t == 1 and g == xg(sid)]
    cells, revs, mans, other = {}, {}, [], []
    for key, m in (op._mappings(sis[0]) if len(sis) == 1 else []):
        _, typ, n, _, k = op._hdr(m, 0)
        if typ == 0x0E:
            a, p = op._xguid(m, k); b, p = op._xguid(m, p); c, p = op._xguid(m, p)
            cells[(xg(a), xg(b))] = xg(c)
        elif typ == 0x0D:
            a, p = op._xguid(m, k); b, p = op._xguid(m, p)
            revs[xg(a)] = xg(b)
        elif typ == 0x11:
            mans.append(xg(op._xguid(m, k)[0]))
        else:
            other.append(typ)
    check(len(sis) == 1 and mans == [xg(op._elem(sms[0])[0])] and not other and
          set(cells) == {(ctx1, header_space), (ctx1, space)} and len(revs) == 2 and
          all(by.get(v, (0,))[0] == 3 for v in cells.values()) and all(by.get(v, (0,))[0] == 4 for v in revs.values()),
          "the storage index maps the storage manifest, the two cells to cell manifests and the two revisions to "
          "revision manifests the package holds, and nothing else")

    def cell(c):
        """a cell's current revision, its root objects by role and its objects"""
        cm = by[cells[c]][1]
        _, _, j = op._elem(cm)
        o = op._objects(cm, j)[0][0]
        _, _, n, _, k = op._hdr(o, 0)
        rev = xg(op._xguid(o, k)[0])
        rm = by[revs[rev]][1]
        _, _, j = op._elem(rm)
        base, rts, groups = None, {}, []
        for o in op._objects(rm, j)[0]:
            _, typ, n, _, k = op._hdr(o, 0)
            if typ == 0x1A:
                r, p = op._xguid(o, k); base = xg(op._xguid(o, p)[0])
            elif typ == 0x0A:
                r, p = op._xguid(o, k); rts[xg(r)] = xg(op._xguid(o, p)[0])
            elif typ == 0x19:
                groups.append(xg(op._xguid(o, k)[0]))
        objs = {}
        for g in groups:
            if by.get(g, (0,))[0] == 5:
                objs.update(objects(by[g][1]))
        return rev, base, rts, groups, objs

    # the header cell
    rev, base, rts, groups, objs = cell((ctx1, header_space))
    hkey = (op.HEADER_ROOT, 1)
    hp = props(objs.get(hkey, {}).get(1, (0, 0, b""))[2]) or {}
    crc = zlib.crc32((name + "\0").encode("utf-16-le")) & 0xFFFFFFFF
    check(rts == {(op.REV_ROOT, 1): hkey} and list(objs) == [hkey] and list(objs[hkey]) == [1] and
          objs[hkey][1][:2] == (0, 0) and base == (bytes(16), 0),
          "the header cell: one revision built on none, its root of role 1 the object {B4760B1A..}, 1, of one "
          "partition (its property set) and no references (2.7.2)")
    check(set(hp) == {0x1C001D94, 0x1C001D95, 0x14001D99, 0x14001D93} and len(hp[0x1C001D94]) == 16 and
          hp[0x1C001D94] != bytes(16) and hp[0x1C001D95] == bytes(16) and hp[0x14001D99] == 0x2A and
          hp[0x14001D93] == crc,
          "... its properties: FileIdentityGuid a GUID, FileAncestorIdentityGuid zero, "
          "FileLastCodeVersionThatWroteToIt 0x2A, FileNameCRC the CRC-32 of %r with a null character in UTF-16 "
          "(0x%08x)" % (name, crc))
    f5 = (uuid.UUID("F5367D2F-F167-4830-A9C3-68F8336A2A09").bytes_le, 0)
    g26 = (uuid.UUID("26402DF1-68C7-43C0-A37C-04B9100893CE").bytes_le, 0x80000000)
    want = xor(xor((hp.get(0x1C001D94, bytes(16)), crc), (bytes(16), 0x2A)), f5) if hp else None
    check(rev == want and groups == [xor(rev, g26)],
          "... its revision {guidFile, crcName} XOR {guidAncestor, ffv} XOR {F5367D2F.., 0}, its object group that "
          "XOR {26402DF1.., 0x80000000} (2.7.2)")

    # the root object space
    rev, base, rts, groups, objs = cell((ctx1, space))
    node, meta = rts.get((op.REV_ROOT, 1)), rts.get((op.REV_ROOT, 2))
    np = props(objs.get(node, {}).get(1, (0, 0, b""))[2]) or {}
    mp = props(objs.get(meta, {}).get(1, (0, 0, b""))[2]) or {}
    jc = lambda k: struct.unpack("<I", objs[k][4][2])[0] if k in objs and 4 in objs[k] else None
    check(base == (bytes(16), 0) and set(rts) == {(op.REV_ROOT, 1), (op.REV_ROOT, 2)} and len(groups) == 1 and
          set(objs) == {node, meta} and jc(node) == 0x00060007 and jc(meta) == 0x00020031 and
          all(objs[k][p][:2] == (0, 0) for k in objs for p in objs[k]),
          "the root object space: one revision built on none; role 1 a jcidSectionNode, role 2 a jcidSectionMetaData; "
          "no other object, no references (MS-ONE 2.1.14)")
    check(set(np) == {0x1C001C30, 0x18001C65} and len(np[0x1C001C30]) == 16 and np[0x1C001C30] != bytes(16) and
          np[0x18001C65] == created,
          "... the section node: NotebookManagementEntityGuid a GUID, TopologyCreationTimeStamp the time given; no "
          "page series (MS-ONE 2.2.17, 2.2.48)")
    check(mp == {0x14001CBE: colour, 0x14001D82: 0x28, 0x1400348B: 0x28},
          "... the metadata: NotebookColor the colour given (0x%06x), both schema revisions 0x28 (MS-ONE 2.2.31)"
          % colour)

    # serial numbers
    sers = [serial(e) for e in elems]
    maps = [m for _, m in op._mappings(sis[0])] if len(sis) == 1 else []
    mser = []
    for m in maps:
        tail = m[-25:]
        mser.append((tail[1:17], int.from_bytes(tail[17:25], "little")) if tail[0] == 0x80 else None)
    allser = sers + mser
    check(all(allser) and len({s[0] for s in allser}) == 1 and len(set(allser)) == len(allser),
          "every data element and every mapping has a serial number, under one GUID, none twice")

    again, _ = op.cobalt_apply(sec, req)
    check(again == "coherency",
          "sent again once the file exists: a coherency failure - flag A, no mapping may exist yet (%s)" % again)
    with open(out, "wb") as f:
        f.write(sec)
    print("       wrote %s" % out)
    print("%d check(s) FAILED" % fails if fails else "ALL CHECKS PASSED")
    return 1 if fails else 0

if __name__ == "__main__":
    sys.exit(main(sys.argv))
