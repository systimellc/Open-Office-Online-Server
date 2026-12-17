#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# XMSS and XMSS^MT in Python, transliterated from the reference
# implementation of RFC 8391's authors (xmss-reference: hash.c, wots.c,
# xmss_commons.c, xmss_core.c - read, not run) for one purpose: vectors of
# the XMSS^MT sets, which have no published ones, for mk_pqc_vectors.py
# --vendor. It shares no code with xmss.c and is shaped like the reference,
# not like the C code: lists of words for the addresses, recursion-free
# treehash on Python lists, whole byte strings hashed at once. The single-
# tree sets are checked against Botan's published vectors instead.
#
# Usable as a module (keypair, sign, P) or as a filter: lines "func n h d
# param seedhex msghex idx..." in, "MKG" and "MSG" lines out.
import hashlib, sys
class P:
    def __init__(s, func, n, h, d):
        s.func, s.n, s.full, s.d = func, n, h, d
        s.th = h // d; s.pad = 4 if n == 24 else n
        s.len1 = 2 * n; s.len2 = 3; s.len = s.len1 + 3
        s.idxb = 4 if d == 1 else (h + 7) // 8
def core(p, b):
    if p.func == 0: return (hashlib.sha256(b).digest() if p.n <= 32 else hashlib.sha512(b).digest())[:p.n]
    if p.func == 1: return hashlib.shake_128(b).digest(p.n)
    return hashlib.shake_256(b).digest(p.n)
def tb(x, l): return x.to_bytes(l, 'big')
def ab(a): return b''.join(tb(w, 4) for w in a)
def prf(p, inp, key): return core(p, tb(3, p.pad) + key + inp)
def prf_keygen(p, inp, key): return core(p, tb(4, p.pad) + key + inp)
def thash_f(p, m, seed, a):
    a[7] = 0; key = prf(p, ab(a), seed); a[7] = 1; bm = prf(p, ab(a), seed)
    return core(p, tb(0, p.pad) + key + bytes(x ^ y for x, y in zip(m, bm)))
def thash_h(p, m, seed, a):
    a[7] = 0; key = prf(p, ab(a), seed); a[7] = 1; bm = prf(p, ab(a), seed); a[7] = 2; bm += prf(p, ab(a), seed)
    return core(p, tb(1, p.pad) + key + bytes(x ^ y for x, y in zip(m, bm)))
def expand_seed(p, inseed, seed, a):
    a[6] = 0; a[7] = 0; out = []
    for i in range(p.len):
        a[5] = i; out.append(prf_keygen(p, seed + ab(a), inseed))
    return out
def gen_chain(p, x, start, steps, seed, a):
    for i in range(start, min(start + steps, 16)):
        a[6] = i; x = thash_f(p, x, seed, a)
    return x
def base_w(m, outlen):
    out = []
    for b in m:
        out += [b >> 4, b & 15]
    return out[:outlen]
def lengths(p, m):
    l = base_w(m, p.len1); cs = sum(15 - x for x in l) << 4
    return l + base_w(tb(cs, 2), 3)
def wots_pkgen(p, sk_seed, seed, a):
    xs = expand_seed(p, sk_seed, seed, a)
    return [ (a.__setitem__(5, i), gen_chain(p, xs[i], 0, 15, seed, a))[1] for i in range(p.len)]
def wots_sign(p, m, sk_seed, seed, a):
    ls = lengths(p, m); xs = expand_seed(p, sk_seed, seed, a); out = b''
    for i in range(p.len):
        a[5] = i; out += gen_chain(p, xs[i], 0, ls[i], seed, a)
    return out
def wots_pk_from_sig(p, sig, m, seed, a):
    ls = lengths(p, m); out = []
    for i in range(p.len):
        a[5] = i; out.append(gen_chain(p, sig[i * p.n:(i + 1) * p.n], ls[i], 15 - ls[i], seed, a))
    return out
def l_tree(p, pk, seed, a):
    l = p.len; h = 0; a[5] = 0; pk = list(pk)
    while l > 1:
        for i in range(l >> 1):
            a[6] = i; pk[i] = thash_h(p, pk[2 * i] + pk[2 * i + 1], seed, a)
        if l & 1: pk[l >> 1] = pk[l - 1]; l = (l >> 1) + 1
        else: l >>= 1
        h += 1; a[5] = h
    return pk[0]
def gen_leaf(p, sk_seed, seed, lt, ot): return l_tree(p, wots_pkgen(p, sk_seed, seed, ot), seed, lt)
def treehash(p, sk_seed, seed, leaf_idx, sub):
    ot = sub[:3] + [0] * 5; lt = sub[:3] + [0] * 5; nd = sub[:3] + [0] * 5
    ot[3], lt[3], nd[3] = 0, 1, 2
    stack, hts, auth = [], [], [None] * p.th
    for idx in range(1 << p.th):
        lt[4] = idx; ot[4] = idx
        stack.append(gen_leaf(p, sk_seed, seed, lt, ot)); hts.append(0)
        if (leaf_idx ^ 1) == idx: auth[0] = stack[-1]
        while len(stack) >= 2 and hts[-1] == hts[-2]:
            ti = idx >> (hts[-1] + 1)
            nd[5] = hts[-1]; nd[6] = ti
            nn = thash_h(p, stack[-2] + stack[-1], seed, nd)
            stack.pop(); hts.pop(); stack[-1] = nn; hts[-1] += 1
            if hts[-1] < p.th and ((leaf_idx >> hts[-1]) ^ 1) == ti: auth[hts[-1]] = stack[-1]
    return stack[0], b''.join(auth)
def set_tree(a, t): a[1] = t >> 32; a[2] = t & 0xffffffff
def keypair(p, oid, seed):
    sk_seed, sk_prf, pub_seed = seed[:p.n], seed[p.n:2 * p.n], seed[2 * p.n:]
    top = [p.d - 1, 0, 0] + [0] * 5
    root, _ = treehash(p, sk_seed, pub_seed, 0, top)
    return tb(oid, 4) + root + pub_seed, tb(oid, 4) + tb(0, p.idxb) + sk_seed + sk_prf + root + pub_seed
def hash_message(p, r, root, idx, m): return core(p, tb(2, p.pad) + r + root + tb(idx, p.n) + m)
def sign(p, sk, m, idx):
    o = 4 + p.idxb; sk_seed, sk_prf, root, seed = (sk[o + i * p.n:o + (i + 1) * p.n] for i in range(4))
    r = prf(p, tb(idx, 32), sk_prf); sig = tb(idx, p.idxb) + r
    cur = hash_message(p, r, root, idx, m)
    for i in range(p.d):
        leaf = idx & ((1 << p.th) - 1); idx >>= p.th
        ot = [i, 0, 0, 0, leaf, 0, 0, 0]; set_tree(ot, idx)
        sig += wots_sign(p, cur, sk_seed, seed, ot)
        cur, auth = treehash(p, sk_seed, seed, leaf, ot)
        sig += auth
    return sig
if __name__ == '__main__':
    # lines: func n h d param seedhex msghex idx... -> prints "MKG param seed pk" and "MSG param sk msg sig" lines
    for line in sys.stdin:
        f = line.split()
        func, n, h, d, param = (int(x, 0) for x in f[:5])
        seed = bytes.fromhex(f[5]); m = bytes.fromhex(f[6]) if f[6] != '-' else b''
        p = P(func, n, h, d)
        pk, sk = keypair(p, param & 0xff, seed)
        print('MKG %d %s %s' % (param, seed.hex(), pk.hex()))
        for ix in f[7:]:
            idx = int(ix, 0)
            skx = sk[:4] + tb(idx, p.idxb) + sk[4 + p.idxb:]
            print('MSG %d %s %s %s %s' % (param, skx.hex(), f[6], sign(p, sk, m, idx).hex(), pk.hex()))
        sys.stdout.flush()
