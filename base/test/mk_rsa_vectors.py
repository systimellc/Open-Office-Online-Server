#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# The vectors rsa_test checks RSA (src/crypto/rsa.c) and the arithmetic
# under it (src/crypto/bn.c) against.
#
#   python3 -I mk_rsa_vectors.py > build/rsa_vectors.txt
#        what make check runs: the vendored vectors (rsa_vectors.txt.gz, in
#        this directory) and, behind them, fresh cross-checks with keys
#        OpenSSL makes through the Python package "cryptography" (1024 to
#        4096 bits, e = 3 and 65537): its PKCS #1 v1.5 signatures, its
#        OAEP and PKCS #1 v1.5 ciphertexts, and the signatures and
#        ciphertexts of the reference below, which OpenSSL must accept and
#        decrypt; and the arithmetic of bn.c against Python's integers. A
#        Python without "cryptography" is noted on standard error and the
#        vendored vectors run alone.
#
#   python3 -I mk_rsa_vectors.py --vendor WYCHEPROOF TLSLITE
#        rewrites rsa_vectors.txt.gz: WYCHEPROOF the testvectors_v1
#        directory of C2SP's Wycheproof (PKCS #1 v1.5 and PSS signature
#        verification with SHA-1, SHA-2 and SHA-3 up to 8192 bits, PKCS #1
#        v1.5 signature generation, OAEP and PKCS #1 v1.5 decryption),
#        TLSLITE the root of a tlslite-ng checkout (its unit tests hold the
#        test vectors of draft-irtf-cfrg-rsa-guidance's implicit rejection
#        for 2048, 2049, 3072 and 4096-bit keys); and keys this script
#        makes from a fixed seed - 8192 bits, odd lengths, exponents from 3
#        to 2^64 + 1 - with every operation on them, each checked by
#        "cryptography" as it is written. Only data is read from the
#        checkouts: JSON, and the tlslite-ng test file through Python's
#        parser (ast), never run. Of the keys longer than 2048 bits the
#        file keeps the first case of each kind and every fifth.
#
#   python3 -I mk_rsa_vectors.py --quick build/rsa_vectors.txt
#        the part of a vector file the sanitizer build of rsa_test runs
#        (quick() says which); make check runs the whole file in the
#        optimised build, the part with AddressSanitizer and
#        UndefinedBehaviorSanitizer - an RSA operation costs ten times
#        as much there.
#
# The reference. Every expected output is computed here as well, by the
# plain RFC 8017 code below (Python integers, pow), written from the RFC
# and the draft and not from rsa.c: the encodings of PKCS #1 v1.5, PSS and
# OAEP, MGF1, DigestInfo built from the OIDs, PKCS #1 v1.5 encryption with
# rsa.c's padding from a seed (PS[i] = 1 + x[i] mod 255 for the bytes x of
# SHAKE256(seed)), and the implicit rejection. Where a published vector
# says what the answer is, the reference must agree before the line is
# written - Wycheproof's valid and invalid cases, tlslite-ng's expected
# messages - so a line in the file is two implementations' answer, and
# rsa_test makes it the third. Wycheproof's PKCS #1 v1.5 decryptions that
# it calls invalid are not rejected here: they decrypt to the synthetic
# message the reference computes. Wycheproof's "acceptable" signatures (a
# DigestInfo without its NULL) are refused: rsa.c compares with the one
# encoding RFC 8017 gives.
#
# Lines (an empty hex field is "-"; alg and mgf are HASH$K_ or SHA3$K_
# values; st: 0 success, L CR$_BADLEN, R CR$_DECRYPT):
#   K  n e d p q dp dq qinv       the private key of the lines after it
#   P  n e                        the public key of the lines after it
#   KB n e d p q dp dq qinv       a private key rsa_private_new must refuse
#   PB n e                        a public key rsa_public_new must refuse
#   SV alg digest sig ok          PKCS #1 v1.5 verification (ok: 1 or 0)
#   SG alg digest sig             PKCS #1 v1.5 signing, byte for byte
#   PV alg mgf slen digest sig ok PSS verification
#   PG alg mgf digest salt sig    PSS signing with salt, byte for byte
#   OE alg mgf label seed msg ct  OAEP encryption with seed
#   OD alg mgf label ct msg st    OAEP decryption
#   EE seed msg ct                PKCS #1 v1.5 encryption with seed
#   ED ct msg st                  PKCS #1 v1.5 decryption (implicit
#                                 rejection: a bad padding is st 0 with
#                                 the synthetic message)
#   BN m a b e add sub mul exp    bn.c: a + b, a - b, a b, a^e mod m (a, b
#                                 below m; e of any length)
#   BL m x r                      bn_load: x of any length, r = x mod m
#   BK m                          a modulus bn_new must refuse

import ast
import gzip
import hashlib
import hmac
import json
import os
import random
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
VENDORED = os.path.join(HERE, 'rsa_vectors.txt.gz')

# HASH$K_ and SHA3$K_ values (hash.h, sha3.h) and Python's names
ALG = {'SHA-1': 3, 'SHA-224': 4, 'SHA-256': 5, 'SHA-384': 6, 'SHA-512': 7, 'SHA-512/224': 8, 'SHA-512/256': 9,
       'SHA3-224': 32, 'SHA3-256': 33, 'SHA3-384': 34, 'SHA3-512': 35}
PY = {3: 'sha1', 4: 'sha224', 5: 'sha256', 6: 'sha384', 7: 'sha512', 8: 'sha512_224', 9: 'sha512_256',
      32: 'sha3_224', 33: 'sha3_256', 34: 'sha3_384', 35: 'sha3_512'}
# the OIDs of DigestInfo (RFC 8017, A.2.4; NIST's CSOR registry)
OID = {3: '1.3.14.3.2.26', 4: '2.16.840.1.101.3.4.2.4', 5: '2.16.840.1.101.3.4.2.1', 6: '2.16.840.1.101.3.4.2.2',
       7: '2.16.840.1.101.3.4.2.3', 8: '2.16.840.1.101.3.4.2.5', 9: '2.16.840.1.101.3.4.2.6',
       32: '2.16.840.1.101.3.4.2.7', 33: '2.16.840.1.101.3.4.2.8', 34: '2.16.840.1.101.3.4.2.9',
       35: '2.16.840.1.101.3.4.2.10'}
PSS_ALGS = (3, 4, 5, 6, 7, 8, 9)


def hx(b):
    return b.hex() if b else '-'


def i2osp(x, n):
    return x.to_bytes(n, 'big')


def os2ip(b):
    return int.from_bytes(b, 'big')


def klen(n):
    return (n.bit_length() + 7) // 8


def digest(alg, msg):
    return hashlib.new(PY[alg], msg).digest()


# ---- the reference (RFC 8017) ------------------------------------------------

CRT = {}       # (n, d) -> (p, q, dp, dq, qinv) of the keys full_key() made


def rsadp(n, d, c):
    """c^d mod n - through the CRT where the key's parts are known (RFC
    8017, 5.1.2: four times as fast), else directly"""
    parts = CRT.get((n, d))
    if parts is None:
        return pow(c, d, n)
    p, q, dp, dq, qinv = parts
    m1, m2 = pow(c, dp, p), pow(c, dq, q)
    return m2 + q * ((m1 - m2) * qinv % p)


def der_len(n):
    if n < 128:
        return bytes([n])
    b = i2osp(n, (n.bit_length() + 7) // 8)
    return bytes([0x80 | len(b)]) + b


def der(tag, body):
    return bytes([tag]) + der_len(len(body)) + body


def der_oid(text):
    arcs = [int(a) for a in text.split('.')]
    body = bytes([40 * arcs[0] + arcs[1]])
    for a in arcs[2:]:
        part = [a & 0x7f]
        a >>= 7
        while a:
            part.insert(0, 0x80 | (a & 0x7f))
            a >>= 7
        body += bytes(part)
    return der(0x06, body)


def digest_info(alg, h):
    return der(0x30, der(0x30, der_oid(OID[alg]) + der(0x05, b'')) + der(0x04, h))


def emsa_pkcs1(alg, h, k):
    t = digest_info(alg, h)
    assert k >= len(t) + 11
    return b'\x00\x01' + b'\xff' * (k - len(t) - 3) + b'\x00' + t


def mgf1(alg, seed, n):
    out = b''
    c = 0
    while len(out) < n:
        out += digest(alg, seed + i2osp(c, 4))
        c += 1
    return out[:n]


def xor(a, b):
    return bytes(x ^ y for x, y in zip(a, b))


def emsa_pss(alg, mgf, h, salt, embits):
    hl = len(h)
    emlen = (embits + 7) // 8
    assert emlen >= hl + len(salt) + 2
    hh = digest(alg, b'\x00' * 8 + h + salt)
    db = b'\x00' * (emlen - len(salt) - hl - 2) + b'\x01' + salt
    mdb = bytearray(xor(db, mgf1(mgf, hh, emlen - hl - 1)))
    mdb[0] &= 0xff >> (8 * emlen - embits)
    return bytes(mdb) + hh + b'\xbc'


def pss_verify(n, e, alg, mgf, slen, h, sig):
    k = klen(n)
    embits = n.bit_length() - 1
    emlen = (embits + 7) // 8
    hl = len(h)
    if len(sig) != k or os2ip(sig) >= n:
        return False
    em = i2osp(pow(os2ip(sig), e, n), k)
    if emlen < k:
        if em[0] != 0:
            return False
        em = em[1:]
    if emlen < hl + slen + 2 or em[-1] != 0xbc:
        return False
    mdb, hh = em[:emlen - hl - 1], em[emlen - hl - 1:-1]
    if mdb[0] & (0xff << (8 - (8 * emlen - embits)) & 0xff):
        return False
    db = bytearray(xor(mdb, mgf1(mgf, hh, emlen - hl - 1)))
    db[0] &= 0xff >> (8 * emlen - embits)
    ps = emlen - hl - slen - 2
    if any(db[:ps]) or db[ps] != 1:
        return False
    salt = bytes(db[len(db) - slen:]) if slen else b''
    return digest(alg, b'\x00' * 8 + h + salt) == hh


def pkcs1_verify(n, e, alg, h, sig):
    k = klen(n)
    if len(sig) != k or os2ip(sig) >= n:
        return False
    return i2osp(pow(os2ip(sig), e, n), k) == emsa_pkcs1(alg, h, k)


def oaep_encrypt(n, e, alg, mgf, label, seed, msg):
    k = klen(n)
    hl = len(digest(alg, b''))
    assert len(msg) <= k - 2 * hl - 2 and len(seed) == hl
    db = digest(alg, label) + b'\x00' * (k - len(msg) - 2 * hl - 2) + b'\x01' + msg
    mdb = xor(db, mgf1(mgf, seed, k - hl - 1))
    ms = xor(seed, mgf1(mgf, mdb, hl))
    return i2osp(pow(os2ip(b'\x00' + ms + mdb), e, n), k)


def oaep_decrypt(n, d, alg, mgf, label, ct):
    """the message, or 'L' or 'R' (rsa.c's two public errors) - R also for a
    block that does not decode, which rsa.c reports the same way"""
    k = klen(n)
    hl = len(digest(alg, b''))
    if len(ct) != k:
        return 'L'
    if os2ip(ct) >= n:
        return 'R'
    em = i2osp(rsadp(n, d, os2ip(ct)), k)
    ms, mdb = em[1:1 + hl], em[1 + hl:]
    seed = xor(ms, mgf1(mgf, mdb, hl))
    db = xor(mdb, mgf1(mgf, seed, k - hl - 1))
    rest = db[hl:]
    one = 0
    while one < len(rest) and rest[one] == 0:
        one += 1
    if em[0] != 0 or db[:hl] != digest(alg, label) or one == len(rest) or rest[one] != 1:
        return 'R'
    return rest[one + 1:]


def pkcs1_encrypt(n, e, seed, msg):
    k = klen(n)
    assert len(msg) <= k - 11 and len(seed) >= 32
    x = hashlib.shake_256(seed).digest(k)
    ps = bytes(1 + x[i] % 255 for i in range(2, k - len(msg) - 1))
    return i2osp(pow(os2ip(b'\x00\x02' + ps + b'\x00' + msg), e, n), k)


def ir_decrypt(n, d, ct):
    """RSAES-PKCS1-v1_5 decryption with implicit rejection
    (draft-irtf-cfrg-rsa-guidance, 7.2): the message, real or synthetic, or
    'L' or 'R'"""
    k = klen(n)
    if len(ct) != k:
        return 'L'
    if os2ip(ct) >= n:
        return 'R'
    em = i2osp(rsadp(n, d, os2ip(ct)), k)
    kdk = hmac.new(hashlib.sha256(i2osp(d, k)).digest(), ct, 'sha256').digest()

    def prf(label, bits):
        out = b''
        i = 0
        while len(out) < bits // 8:
            out += hmac.new(kdk, i2osp(i, 2) + label + i2osp(bits, 2), 'sha256').digest()
            i += 1
        return out[:bits // 8]

    lengths = prf(b'length', 128 * 16)
    rand = prf(b'message', 8 * k)
    maxsep = k - 10
    mask = (1 << maxsep.bit_length()) - 1
    synth = 0
    for i in range(128):
        v = os2ip(lengths[2 * i:2 * i + 2]) & mask
        if v < maxsep:
            synth = v
    sep = em.find(b'\x00', 10)
    if em[0] == 0 and em[1] == 2 and all(em[2:10]) and sep >= 0:
        return em[sep + 1:]
    return rand[k - synth:]


# ---- keys -----------------------------------------------------------------------

SMALL = [p for p in range(3, 2000) if all(p % q for q in range(2, int(p ** 0.5) + 1))]


def is_prime(n, rng):
    if n < 2:
        return False
    for p in SMALL:
        if n % p == 0:
            return n == p
    d, s = n - 1, 0
    while d % 2 == 0:
        d //= 2
        s += 1
    for _ in range(40):
        x = pow(rng.randrange(2, n - 1), d, n)
        if x in (1, n - 1):
            continue
        for _ in range(s - 1):
            x = x * x % n
            if x == n - 1:
                break
        else:
            return False
    return True


def prime(bits, e, rng):
    while True:
        p = rng.getrandbits(bits) | (1 << (bits - 1)) | (3 << (bits - 2) if bits > 2 else 0) | 1
        p &= (1 << bits) - 1
        if p.bit_length() == bits and (p - 1) % e != 0 and is_prime(p, rng):
            from math import gcd
            if gcd(e, p - 1) == 1:
                return p


def key_from_primes(p, q, e):
    from math import gcd
    lam = (p - 1) * (q - 1) // gcd(p - 1, q - 1)
    return full_key(p * q, e, pow(e, -1, lam), p, q)


def make_key(bits, e, rng):
    while True:
        pb = (bits + 1) // 2
        p, q = prime(pb, e, rng), prime(bits - pb, e, rng)
        if p != q and (p * q).bit_length() == bits:
            return key_from_primes(p, q, e)


def factor(n, e, d):
    """p and q from n, e, d (RFC 8017's note: k = e d - 1 is a multiple of
    lambda(n); a square root of 1 other than +-1 splits n)"""
    from math import gcd
    kk = e * d - 1
    t = 0
    while kk % 2 == 0:
        kk //= 2
        t += 1
    for g in range(2, 1000):
        x = pow(g, kk, n)
        for _ in range(t):
            y = x * x % n
            if y == 1 and x not in (1, n - 1):
                p = gcd(x - 1, n)
                q = n // p
                return max(p, q), min(p, q)
            x = y
    raise ValueError('no factors')


def full_key(n, e, d, p=None, q=None):
    if p is None:
        p, q = factor(n, e, d)
    key = {'n': n, 'e': e, 'd': d, 'p': p, 'q': q, 'dp': d % (p - 1), 'dq': d % (q - 1), 'qinv': pow(q, -1, p)}
    CRT[(n, d)] = (p, q, key['dp'], key['dq'], key['qinv'])
    return key


def key_line(key, tag='K'):
    """the key's numbers in the lengths of DER's and PKCS #1's octet
    strings: d in k bytes, the CRT parts in the bytes of p or q - or longer,
    where a broken key's number does not fit"""
    k = klen(key['n'])
    pb = klen(key['p'])
    qb = klen(key['q'])

    def fx(x, size):
        return hx(i2osp(x, max(size, klen(x), 1)))

    return '%s %s %s %s %s %s %s %s %s' % (tag, fx(key['n'], k), fx(key['e'], 1), fx(key['d'], k), fx(key['p'], pb),
                                          fx(key['q'], qb), fx(key['dp'], pb), fx(key['dq'], qb),
                                          fx(key['qinv'], pb))


def pub_line(n, e, tag='P'):
    return '%s %s %s' % (tag, hx(i2osp(n, max(1, klen(n)))), hx(i2osp(e, max(1, klen(e)))))


def ossl_key(key):
    """the key in "cryptography" (OpenSSL), or None without the package"""
    try:
        from cryptography.hazmat.primitives.asymmetric import rsa
    except ImportError:
        return None
    pub = rsa.RSAPublicNumbers(key['e'], key['n'])
    return rsa.RSAPrivateNumbers(key['p'], key['q'], key['d'], key['dp'], key['dq'], key['qinv'], pub).private_key()


def ossl_hash(alg):
    from cryptography.hazmat.primitives import hashes
    return {3: hashes.SHA1, 4: hashes.SHA224, 5: hashes.SHA256, 6: hashes.SHA384, 7: hashes.SHA512,
            8: hashes.SHA512_224, 9: hashes.SHA512_256, 32: hashes.SHA3_224, 33: hashes.SHA3_256,
            34: hashes.SHA3_384, 35: hashes.SHA3_512}[alg]()


def ossl_oaep(alg, mgf):
    """whether "cryptography" offers OAEP with this hash and MGF1 hash (it
    refuses SHA-512/224 and SHA-512/256 as either): the combinations it
    does not are checked by the reference and Wycheproof alone"""
    from cryptography.hazmat.primitives.asymmetric import padding
    return padding.OAEP(padding.MGF1(ossl_hash(mgf)), ossl_hash(alg), None) is not None and \
        alg not in (8, 9) and mgf not in (8, 9)


def operations(key, rng, out, ossl, light=False):
    """every operation on key, the reference's answers, each checked by
    OpenSSL when ossl is its key: signatures it verifies, ciphertexts it
    decrypts, its own PKCS #1 v1.5 signatures and ciphertexts. light: one
    or two of each kind only (the long keys, whose private operations are
    slow)"""
    algs = (5, 7, 35) if light else sorted(PY)
    pss_algs = (5, 9) if light else PSS_ALGS
    if ossl is not None:
        from cryptography.hazmat.primitives.asymmetric import padding, utils
    n, e, d = key['n'], key['e'], key['d']
    k = klen(n)
    out.append(key_line(key))
    for alg in algs:
        if k < len(digest_info(alg, digest(alg, b''))) + 11:
            continue
        h = digest(alg, rng.randbytes(rng.randrange(0, 100)))
        sig = i2osp(rsadp(n, d, os2ip(emsa_pkcs1(alg, h, k))), k)
        if ossl is not None and alg in PSS_ALGS:
            assert ossl.sign(h, padding.PKCS1v15(), utils.Prehashed(ossl_hash(alg))) == sig
        out.append('SG %d %s %s' % (alg, hx(h), hx(sig)))
        out.append('SV %d %s %s 1' % (alg, hx(h), hx(sig)))
        bad = bytearray(sig)
        bad[rng.randrange(k)] ^= 1 << rng.randrange(8)
        out.append('SV %d %s %s 0' % (alg, hx(h), hx(bytes(bad))))
    for alg in pss_algs:
        mgf = rng.choice(PSS_ALGS)
        hl = len(digest(alg, b''))
        emlen = (n.bit_length() - 1 + 7) // 8
        slens = {hl} if light else {0, min(hl, emlen - hl - 2), min(emlen - hl - 2, rng.randrange(0, 80)), emlen - hl - 2}
        for slen in sorted(slens):
            h = digest(alg, rng.randbytes(20))
            salt = rng.randbytes(slen)
            sig = i2osp(rsadp(n, d, os2ip(emsa_pss(alg, mgf, h, salt, n.bit_length() - 1))), k)
            assert pss_verify(n, e, alg, mgf, slen, h, sig)
            if ossl is not None:
                ossl.public_key().verify(sig, h, padding.PSS(padding.MGF1(ossl_hash(mgf)), slen),
                                         utils.Prehashed(ossl_hash(alg)))
            out.append('PG %d %d %s %s %s' % (alg, mgf, hx(h), hx(salt), hx(sig)))
            out.append('PV %d %d %d %s %s 1' % (alg, mgf, slen, hx(h), hx(sig)))
            out.append('PV %d %d %d %s %s %d' % (alg, mgf, slen + 1, hx(h), hx(sig),
                                                 pss_verify(n, e, alg, mgf, slen + 1, h, sig)))
    for alg in pss_algs:
        mgf = rng.choice(PSS_ALGS)
        hl = len(digest(alg, b''))
        if k < 2 * hl + 2:
            continue
        label = rng.randbytes(rng.choice((0, 0, 5, 40)))
        mlens = {k - 2 * hl - 2} if light else {0, 1, k - 2 * hl - 2, rng.randrange(0, k - 2 * hl - 1)}
        for mlen in sorted(mlens):
            msg = rng.randbytes(mlen)
            seed = rng.randbytes(hl)
            ct = oaep_encrypt(n, e, alg, mgf, label, seed, msg)
            assert oaep_decrypt(n, d, alg, mgf, label, ct) == msg
            if ossl is not None and ossl_oaep(alg, mgf):
                oaep = padding.OAEP(padding.MGF1(ossl_hash(mgf)), ossl_hash(alg), label or None)
                assert ossl.decrypt(ct, oaep) == msg
                ct2 = ossl.public_key().encrypt(msg, oaep)
                assert oaep_decrypt(n, d, alg, mgf, label, ct2) == msg
                out.append('OD %d %d %s %s %s 0' % (alg, mgf, hx(label), hx(ct2), hx(msg)))
            out.append('OE %d %d %s %s %s %s' % (alg, mgf, hx(label), hx(seed), hx(msg), hx(ct)))
            out.append('OD %d %d %s %s %s 0' % (alg, mgf, hx(label), hx(ct), hx(msg)))
            bad = bytearray(ct)
            bad[rng.randrange(k)] ^= 1 << rng.randrange(8)
            for c2, l2 in ((bytes(bad), label), (ct, label + b'x')):
                r = oaep_decrypt(n, d, alg, mgf, l2, c2)
                out.append('OD %d %d %s %s %s %s' % (alg, mgf, hx(l2), hx(c2), '-' if isinstance(r, str) else hx(r),
                                                     r if isinstance(r, str) else 0))
    for mlen in sorted({48} if light else {0, 1, 16, 48, k - 11, rng.randrange(0, k - 10)}):
        msg = rng.randbytes(mlen)
        seed = rng.randbytes(32 + rng.randrange(0, 32))
        ct = pkcs1_encrypt(n, e, seed, msg)
        assert ir_decrypt(n, d, ct) == msg
        if ossl is not None:
            assert ossl.decrypt(ct, padding.PKCS1v15()) == msg
            ct2 = ossl.public_key().encrypt(msg, padding.PKCS1v15())
            assert ir_decrypt(n, d, ct2) == msg
            out.append('ED %s %s 0' % (hx(ct2), hx(msg)))
        out.append('EE %s %s %s' % (hx(seed), hx(msg), hx(ct)))
        out.append('ED %s %s 0' % (hx(ct), hx(msg)))
        bad = bytearray(ct)
        bad[rng.randrange(k)] ^= 1 << rng.randrange(8)
        r = ir_decrypt(n, d, bytes(bad))
        out.append('ED %s %s %s' % (hx(bytes(bad)), hx(r) if not isinstance(r, str) else '-',
                                    r if isinstance(r, str) else 0))
    for em in () if light else (b'\x00\x02' + b'\x11' * 7 + b'\x00' * (k - 9),           # PS of 7 bytes
               b'\x00\x02' + b'\x11' * (k - 2),                          # no zero after PS
               b'\x00\x01' + b'\xff' * (k - 4) + b'\x00\x42',            # block type 1
               b'\x01\x02' + b'\x11' * 8 + b'\x00' + b'\x42' * (k - 11),  # first byte 1
               b'\x00\x02' + b'\x11' * 8 + b'\x00' * (k - 10)):          # valid, PS of 8 bytes
        ct = i2osp(pow(os2ip(em), e, n), k)
        r = ir_decrypt(n, d, ct)
        out.append('ED %s %s 0' % (hx(ct), hx(r)))
    out.append('ED %s - R' % hx(i2osp(n, k)))
    out.append('ED %s - L' % hx(i2osp(5, k + 1)))


def broken_keys(key, rng, out):
    """keys whose parts do not fit together - each change once"""
    n = key['n']
    other = make_key(n.bit_length(), key['e'], rng)
    for change in ({'qinv': (key['qinv'] + 1) % key['p']}, {'qinv': key['qinv'] + key['p']},
                   {'dp': key['dq'] % (key['p'] - 1), 'dq': key['dp'] % (key['q'] - 1)},
                   {'dp': (key['dp'] + 2) % (key['p'] - 1)},
                   {'p': other['p'], 'qinv': pow(key['q'], -1, other['p'])},
                   {'p': key['p'] * 3, 'qinv': pow(key['q'], -1, key['p'] * 3)},
                   {'n': n + 2}, {'e': key['e'] + 2}):
        bad = dict(key)
        bad.update(change)
        out.append(key_line(bad, 'KB'))
    # p and q the other way round (p < q) is a key like any other
    out.append(key_line({'n': n, 'e': key['e'], 'd': key['d'], 'p': key['q'], 'q': key['p'], 'dp': key['dq'],
                         'dq': key['dp'], 'qinv': pow(key['p'], -1, key['q'])}))
    h = digest(5, b'swapped')
    out.append('SG 5 %s %s' % (hx(h), hx(i2osp(pow(os2ip(emsa_pkcs1(5, h, klen(n))), key['d'], n), klen(n)))))


def public_cases(rng, out):
    key = make_key(1024, 65537, rng)
    n = key['n']
    for ne in ((n, 2), (n, 1), (n, 0), (n, n), (n, n + 2), (n + 1, 65537), (make_key(1023, 3, rng)['n'], 3)):
        out.append(pub_line(ne[0], ne[1], 'PB'))
    big = (1 << 8193) - 1
    out.append(pub_line(big, 3, 'PB'))
    out.append(pub_line(n, 65537))
    h = digest(5, b'abc')
    sig = i2osp(pow(os2ip(emsa_pkcs1(5, h, 128)), key['d'], n), 128)
    out.append('SV 5 %s %s 1' % (hx(h), hx(sig)))
    out.append('SV 5 %s %s 0' % (hx(h), hx(b'\x00' + sig)))
    out.append('SV 5 %s %s 0' % (hx(h), hx(sig[1:])))
    out.append('SV 5 %s %s 0' % (hx(h), hx(i2osp(n, 128))))
    out.append('SV 6 %s %s 0' % (hx(digest(6, b'abc')), hx(sig)))


def bn_cases(rng, out):
    """bn.c against Python's integers: moduli of the lengths around the
    limb and layout boundaries (32-bit limbs; 4096 bits the small layout's
    end), short exponents mostly - an exponent as long as the modulus on
    one case in eight, and never beyond 2048 bits: the long ones cost much
    and add no path"""
    for _ in range(240):
        bits = rng.choice((2, 3, 31, 32, 33, 63, 64, 65, 127, 521, 1024, 1025, 2048, 4095, 4096, 4097, 8192,
                           rng.randrange(2, 8193)))
        m = rng.getrandbits(bits) | (1 << (bits - 1)) | 1
        if m < 3:
            m = 3
        ml = klen(m)
        a, b = rng.randrange(m), rng.randrange(m)
        if rng.randrange(4) == 0:
            a, b = m - 1, rng.choice((0, 1, m - 1))
        el = ml if rng.randrange(8) == 0 and ml <= 256 else rng.randrange(1, 9)
        ev = rng.getrandbits(8 * el)
        x = rng.getrandbits(8 * rng.randrange(0, 2 * ml + 3))
        xl = (x.bit_length() + 7) // 8 + rng.randrange(0, 3)
        out.append('BN %s %s %s %s %s %s %s %s' % (hx(i2osp(m, ml)), hx(i2osp(a, ml)), hx(i2osp(b, ml)), hx(i2osp(ev, el)),
                                                hx(i2osp((a + b) % m, ml)), hx(i2osp((a - b) % m, ml)),
                                                hx(i2osp(a * b % m, ml)), hx(i2osp(pow(a, ev, m), ml))))
        out.append('BL %s %s %s' % (hx(i2osp(m, ml)), hx(i2osp(x, xl)), hx(i2osp(x % m, ml))))
    for m in (b'\x00', b'\x01', b'\x02', b'\x00\x00\x01', b'\x10\x00', b'\x01' + b'\x00' * 1024 + b'\x01'):
        out.append('BK %s' % hx(m))


# ---- vendoring --------------------------------------------------------------------

def wy_key(d):
    n = int(d['modulus'], 16)
    e = int(d['publicExponent'], 16)
    if 'prime1' in d:
        return full_key(n, e, int(d['privateExponent'], 16), int(d['prime1'], 16), int(d['prime2'], 16))
    return full_key(n, e, int(d['privateExponent'], 16))


def wycheproof(root, out):
    names = sorted(os.listdir(root))
    for name in names:
        if not name.startswith('rsa_') or 'three_primes' in name or 'shake' in name or name.endswith('params_test.json'):
            continue
        data = json.load(open(os.path.join(root, name)))
        count = 0
        seen = set()

        def wanted(g, t):
            """all of a file of 2048 bits or less; of the longer keys the
            first case of each kind (result and flags) and every fifth"""
            kind = (t['result'], tuple(t.get('flags', [])))
            first = kind not in seen
            seen.add(kind)
            return int(g.get('keySize', 0)) <= 2048 or first or int(t['tcId']) % 5 == 0

        for g in data['testGroups']:
            g['tests'] = [t for t in g['tests'] if wanted(g, t)]
            kind = g['type']
            if kind == 'RsassaPkcs1Verify':
                alg = ALG[g['sha']]
                n, e = int(g['publicKey']['modulus'], 16), int(g['publicKey']['publicExponent'], 16)
                out.append(pub_line(n, e))
                for t in g['tests']:
                    h = digest(alg, bytes.fromhex(t['msg']))
                    sig = bytes.fromhex(t['sig'])
                    ok = pkcs1_verify(n, e, alg, h, sig)
                    assert ok == (t['result'] == 'valid'), (name, t['tcId'])
                    out.append('SV %d %s %s %d' % (alg, hx(h), hx(sig), ok))
                    count += 1
            elif kind == 'RsassaPssVerify':
                alg, mgf, slen = ALG[g['sha']], ALG[g['mgfSha']], int(g['sLen'])
                if alg not in PSS_ALGS or mgf not in PSS_ALGS:
                    continue
                n, e = int(g['publicKey']['modulus'], 16), int(g['publicKey']['publicExponent'], 16)
                out.append(pub_line(n, e))
                for t in g['tests']:
                    h = digest(alg, bytes.fromhex(t['msg']))
                    sig = bytes.fromhex(t['sig'])
                    ok = pss_verify(n, e, alg, mgf, slen, h, sig)
                    assert ok == (t['result'] == 'valid'), (name, t['tcId'])
                    out.append('PV %d %d %d %s %s %d' % (alg, mgf, slen, hx(h), hx(sig), ok))
                    count += 1
            elif kind == 'RsassaPkcs1Generate':
                alg = ALG[g['sha']]
                key = wy_key(g['privateKey'])
                out.append(key_line(key))
                for t in g['tests']:
                    h = digest(alg, bytes.fromhex(t['msg']))
                    sig = bytes.fromhex(t['sig'])
                    assert pkcs1_verify(key['n'], key['e'], alg, h, sig), (name, t['tcId'])
                    out.append('SG %d %s %s' % (alg, hx(h), hx(sig)))
                    count += 1
            elif kind == 'RsaesOaepDecrypt':
                alg, mgf = ALG[g['sha']], ALG[g['mgfSha']]
                key = wy_key(g['privateKey'])
                if alg not in PSS_ALGS or mgf not in PSS_ALGS:
                    continue
                if klen(key['n']) < 2 * len(digest(alg, b'')) + 2:
                    continue
                out.append(key_line(key))
                for t in g['tests']:
                    ct, label = bytes.fromhex(t['ct']), bytes.fromhex(t['label'])
                    r = oaep_decrypt(key['n'], key['d'], alg, mgf, label, ct)
                    if t['result'] == 'invalid':
                        assert isinstance(r, str), (name, t['tcId'])
                    else:
                        assert r == bytes.fromhex(t['msg']), (name, t['tcId'])
                    out.append('OD %d %d %s %s %s %s' % (alg, mgf, hx(label), hx(ct),
                                                         '-' if isinstance(r, str) else hx(r),
                                                         r if isinstance(r, str) else 0))
                    count += 1
            elif kind == 'RsaesPkcs1Decrypt':
                key = wy_key(g['privateKey'])
                out.append(key_line(key))
                for t in g['tests']:
                    ct = bytes.fromhex(t['ct'])
                    r = ir_decrypt(key['n'], key['d'], ct)
                    if t['result'] == 'valid':
                        assert r == bytes.fromhex(t['msg']), (name, t['tcId'])
                    out.append('ED %s %s %s' % (hx(ct), '-' if isinstance(r, str) else hx(r),
                                                r if isinstance(r, str) else 0))
                    count += 1
            else:
                raise ValueError('%s: group type %s' % (name, kind))
        sys.stderr.write('mk_rsa_vectors: %s: %d\n' % (name, count))


def tlslite(root, out):
    """the implicit-rejection vectors of tlslite-ng's unit tests: in the
    classes named below, each test method that assigns
    ciphertext = a2b_hex(remove_whitespace("...")) and asserts the
    decryption (msg) equal to a bytes constant, to a2b_hex(...), or to a
    name assigned one of them in the method"""
    from cryptography.hazmat.primitives.serialization import load_pem_private_key
    path = os.path.join(root, 'unit_tests', 'test_tlslite_utils_rsakey.py')
    tree = ast.parse(open(path).read())

    def hexconst(node):
        if isinstance(node, ast.Call) and getattr(node.func, 'id', '') == 'a2b_hex':
            arg = node.args[0]
            if isinstance(arg, ast.Call) and getattr(arg.func, 'id', '') == 'remove_whitespace':
                arg = arg.args[0]
            if isinstance(arg, ast.Constant) and isinstance(arg.value, str):
                return bytes.fromhex(''.join(arg.value.split()))
        if isinstance(node, ast.Constant) and isinstance(node.value, bytes):
            return node.value
        return None

    total = 0
    for cls in tree.body:
        if not (isinstance(cls, ast.ClassDef) and cls.name in ('TestRSADecrypt', 'TestRSA2049Decrypt',
                                                                'TestRSA3072Decrypt', 'TestRSA4096Decrypt')):
            continue
        pem = None
        for node in ast.walk(cls):
            if isinstance(node, ast.Assign) and getattr(node.targets[0], 'id', '') == 'priv_key' and \
                    isinstance(node.value, ast.Constant):
                pem = node.value.value
        nums = load_pem_private_key(pem.strip().encode(), None).private_numbers()
        key = full_key(nums.public_numbers.n, nums.public_numbers.e, nums.d, nums.p, nums.q)
        out.append(key_line(key))
        for fn in cls.body:
            if not (isinstance(fn, ast.FunctionDef) and fn.name.startswith('test_')):
                continue
            names = {}
            want = None
            for node in ast.walk(fn):
                if isinstance(node, ast.Assign) and isinstance(node.targets[0], ast.Name):
                    names[node.targets[0].id] = hexconst(node.value)
            for node in ast.walk(fn):
                if isinstance(node, ast.Call) and getattr(node.func, 'attr', '') == 'assertEqual' and \
                        isinstance(node.args[0], ast.Name) and node.args[0].id == 'msg':
                    arg = node.args[1]
                    want = names.get(arg.id) if isinstance(arg, ast.Name) else hexconst(arg)
            ct = names.get('ciphertext')
            if ct is None or want is None:
                continue
            r = ir_decrypt(key['n'], key['d'], ct)
            assert r == want, (cls.name, fn.name)
            out.append('ED %s %s 0' % (hx(ct), hx(r)))
            total += 1
    assert total >= 40
    sys.stderr.write('mk_rsa_vectors: tlslite-ng implicit rejection: %d\n' % total)


def own_keys(out):
    rng = random.Random(20261217)
    specs = [(8192, 65537), (5000, 65537), (2048, 3), (2049, 17), (1024, 65537), (1025, 3), (3071, 65537),
             (2048, (1 << 32) + 1), (2048, (1 << 64) + 1), (1536, 257)]
    for bits, e in specs:
        key = make_key(bits, e, rng)
        operations(key, rng, out, ossl_key(key), light=bits > 4096)
        sys.stderr.write('mk_rsa_vectors: own key of %d bits, e = %d\n' % (bits, e))
    broken_keys(make_key(2048, 65537, rng), rng, out)
    public_cases(rng, out)


def vendor(wroot, troot):
    out = []
    wycheproof(wroot, out)
    tlslite(troot, out)
    own_keys(out)
    with gzip.open(VENDORED, 'wt', compresslevel=9) as f:
        f.write('\n'.join(out) + '\n')
    sys.stderr.write('mk_rsa_vectors: %d lines into %s\n' % (len(out), VENDORED))


def fresh(out):
    try:
        from cryptography.hazmat.primitives.asymmetric import rsa
    except ImportError:
        sys.stderr.write('mk_rsa_vectors: no "cryptography" - the vendored vectors run alone\n')
        return
    rng = random.Random()
    for bits, e in ((1024, 65537), (2048, 65537), (2048, 3), (3072, 65537), (4096, 65537), (2047, 3)):
        nums = rsa.generate_private_key(e, bits).private_numbers()
        key = full_key(nums.public_numbers.n, e, nums.d, nums.p, nums.q)
        operations(key, rng, out, ossl_key(key))


def quick(path):
    """the lines of a vector file that the sanitizer build runs: keys of
    up to 2048 bits with the first 10 lines of each, every refused key,
    and bn.c's cases with a short exponent or a modulus of up to 2048 bits
    - the same code paths as the whole file, the long keys' arithmetic
    excepted, at a sixth of the time"""
    bits = 0
    left = 0
    for line in open(path):
        f = line.split()
        if f[0] in ('K', 'P'):
            bits = int(f[1], 16).bit_length()
            left = 10
            if bits <= 2048:
                sys.stdout.write(line)
        elif f[0] in ('KB', 'PB', 'BK'):
            sys.stdout.write(line)
        elif f[0] in ('BN', 'BL'):
            if len(f[1]) <= 512 or f[0] == 'BL' or len(f[4]) <= 16:
                sys.stdout.write(line)
        elif bits <= 2048 and left > 0:
            sys.stdout.write(line)
            left -= 1


def main():
    if len(sys.argv) == 4 and sys.argv[1] == '--vendor':
        vendor(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 3 and sys.argv[1] == '--quick':
        quick(sys.argv[2])
    elif len(sys.argv) == 1:
        out = []
        with gzip.open(VENDORED, 'rt') as f:
            sys.stdout.write(f.read())
        fresh(out)
        bn_cases(random.Random(), out)
        sys.stdout.write('\n'.join(out) + '\n')
    else:
        sys.stderr.write('usage: mk_rsa_vectors.py [--vendor WYCHEPROOF TLSLITE | --quick FILE]\n')
        sys.exit(2)


if __name__ == '__main__':
    main()
