#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# Writes the vectors crypto_test checks the base library's digests and MACs
# against, made by a second implementation: Python's hashlib and hmac
# (OpenSSL underneath) for MD5, the SHA-1 and SHA-2 family (SHA-512/224 and
# SHA-512/256 included) and SHA-3 with SHAKE, and the pure-Python MD4
# below for MD4, which OpenSSL 3 no longer offers by default. The C code was
# written from the standards; agreeing with an independent implementation
# on thousands of inputs is what catches a wrong constant, a wrong rotation
# or a padding off by one that the few published vectors can miss.
#
# The inputs are chosen to reach every path of the frame (hash.c, hash_add
# and finish): every length from 0 to 300 bytes - which crosses the block
# boundaries of 64 and 128, and the places where the padding's length no
# longer fits the last block (56 and 112) - and random lengths up to 20000.
# HMAC keys run from 0 to 200 bytes, so they are shorter than, equal to and
# longer than both block lengths (64 and 128): the three cases of K0.
# A fixed seed: the same file every run, so a failure can be repeated.
#
#   python3 -I mk_crypto_vectors.py > vectors.txt
#
# Lines:  H <alg> <message hex> <digest hex>
#         M <alg> <key hex> <message hex> <mac hex>     (mac may be truncated)
#         K <alg> <salt> <ikm> <info> <okm>             HKDF (RFC 5869)
#         P <alg> <password> <salt> <iterations> <dk>   PBKDF2 (RFC 8018)
#         T <alg> <secret> <label> <seed> <out>         TLS 1.2 PRF (RFC 5246)
#         A <key> <block> <encrypted block>             AES (FIPS 197)
#         D <key> <block> <decrypted block>             AES decryption (FIPS 197, 5.3)
#         G <key> <iv> <aad> <plaintext> <ciphertext> <tag>   AES-GCM (SP 800-38D)
#         C <key> <iv> <plaintext> <ciphertext>         AES-CBC (SP 800-38A)
#         S <key> <iv> <plaintext> <ciphertext>         AES-CBC-CS3 (RFC 3962)
#         J <etype> <password> <salt> <iterations> <key>        Kerberos string-to-key
#         E <etype> <key> <usage> <confounder> <plaintext> <ciphertext>   Kerberos encryption
#         Q <etype> <key> <usage> <data> <checksum>     Kerberos checksum
#         X <fn> <message> <output>                     SHA-3 or SHAKE (FIPS 202); a SHAKE output
#                                                       of the length written
#         Y <key> <nonce> <aad> <pt> <ct> <tag> <1|0>   ChaCha20-Poly1305 (RFC 8439, 2.8); 0: the
#                                                       tag must not match
#         Z <key> <nonce> <counter> <in> <out>          ChaCha20 from a block counter (2.4); out "!":
#                                                       the counter would wrap - a program error
#         W <key> <message> <tag>                       Poly1305 (2.5)
#         R <key> <in> <out>                            RC4
#         B <etype> <key> <usage> <ct> <pt>             Kerberos decryption only (MIT's known
#                                                       answers; rc4-hmac under T = 8 for usage 9)
#         N <etype> <key> <usage> <ct>                  a Kerberos ciphertext whose MAC must not match
#         U <etype> <password>                          a password string-to-key must refuse
#                                                       (rc4-hmac: not UTF-8)
# An empty hex field is written as "-".
#
# The stream ciphers and rc4-hmac. ChaCha20-Poly1305, ChaCha20 and Poly1305
# against "cryptography" (OpenSSL); RC4 against the pure-Python RC4 below
# and, for the key lengths "cryptography" allows (5 to 32 bytes), against
# its ARC4 as well; rc4-hmac against RFC 4757 written below and, where it
# is installed, against MIT krb5 - which is where the numbering of the
# messages comes from (krb.h). Every line of the stream ciphers is made
# twice in this script, once by each implementation, and a disagreement
# stops it.
#
# Published vectors, vendored in ext_vectors.txt.gz and appended to the
# output: Wycheproof's ChaCha20-Poly1305 tests (the 12-byte nonces, valid
# and forged) and its ChaCha20 counter tests (the 96-bit nonce: counters at
# the end of their range, three that must be refused), OpenSSL's ChaCha20,
# ChaCha20-Poly1305, Poly1305 and RC4 tests (RFC 8439's own vectors among
# them, and RFC 6229's first blocks), MIT krb5's known answers for rc4-hmac
# decryption and its hmac-md5 checksum. Rebuilt only on purpose, from the
# three checkouts - read as data, nothing of them run:
#
#   python3 -I mk_crypto_vectors.py --vendor WYCHEPROOF OPENSSL KRB5
#
# References for the newer lines: HKDF, AES, AES-GCM and AES-CBC from the
# Python package "cryptography" (OpenSSL underneath), PBKDF2 from hashlib,
# and the TLS 1.2 PRF written below from RFC 5246 section 5, separately
# from the C code.
#
# CBC-CS3 and the Kerberos types are written below from RFC 3961, 3962 and
# 8009, shaped differently from the C code (CTS here is CBC over the
# zero-padded message with the last two blocks swapped afterwards; the
# decryption rebuilds the stolen block; the messages are concatenated, not
# split). If MIT krb5's libk5crypto is installed - the reference
# implementation of Kerberos - every CTS, string-to-key, encryption and
# checksum line is also checked against it: its raw AES-CTS, its
# string-to-key, its decryption of our ciphertexts, its checksums. A
# disagreement stops the generator, and so make check. Without the
# library the note on standard error says so, and the Kerberos code is
# checked against the RFCs' own vectors in crypto_test only. One known
# difference, irrelevant to Kerberos: for a message of exactly one block,
# MIT's raw AES-CTS ignores the IV, where CS3 (SP 800-38A addendum) is plain
# CBC with it; Kerberos's IV is always zero, where the two agree, so that
# case is compared with a zero IV only.

import ctypes
import ctypes.util
import gzip
import hashlib
import json
import os
import re
import hmac
import random
import struct
import sys
from math import gcd

from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM, ChaCha20Poly1305
from cryptography.hazmat.primitives import poly1305
from cryptography.hazmat.decrepit.ciphers.algorithms import ARC4
from cryptography.hazmat.primitives.kdf.hkdf import HKDF

ALGS = ['md4', 'md5', 'sha1', 'sha224', 'sha256', 'sha384', 'sha512', 'sha512_224', 'sha512_256']
BLOCK = {'md4': 64, 'md5': 64, 'sha1': 64, 'sha224': 64, 'sha256': 64, 'sha384': 128, 'sha512': 128,
         'sha512_224': 128, 'sha512_256': 128}
# FIPS 202: the four SHA-3 digests and the two XOFs, with the rate (bytes per block) of each
SHA3 = {'sha3_224': 144, 'sha3_256': 136, 'sha3_384': 104, 'sha3_512': 72, 'shake_128': 168, 'shake_256': 136}


def md4(data):
    """MD4 as RFC 1320 section 3 writes it, written separately from the C
    code: three explicit rounds of sixteen steps"""
    def rol(x, n):
        x &= 0xffffffff
        return ((x << n) | (x >> (32 - n))) & 0xffffffff

    msg = bytearray(data)
    bitlen = (8 * len(data)) & 0xffffffffffffffff
    msg.append(0x80)
    while len(msg) % 64 != 56:
        msg.append(0)
    msg += struct.pack('<Q', bitlen)
    a, b, c, d = 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476
    for off in range(0, len(msg), 64):
        x = struct.unpack('<16I', bytes(msg[off:off + 64]))
        aa, bb, cc, dd = a, b, c, d

        def f(x_, y, z):
            return (x_ & y) | (~x_ & z)

        def g(x_, y, z):
            return (x_ & y) | (x_ & z) | (y & z)

        def h(x_, y, z):
            return x_ ^ y ^ z

        for k in (0, 4, 8, 12):
            a = rol(a + f(b, c, d) + x[k], 3)
            d = rol(d + f(a, b, c) + x[k + 1], 7)
            c = rol(c + f(d, a, b) + x[k + 2], 11)
            b = rol(b + f(c, d, a) + x[k + 3], 19)
        for k in (0, 1, 2, 3):
            a = rol(a + g(b, c, d) + x[k] + 0x5a827999, 3)
            d = rol(d + g(a, b, c) + x[k + 4] + 0x5a827999, 5)
            c = rol(c + g(d, a, b) + x[k + 8] + 0x5a827999, 9)
            b = rol(b + g(c, d, a) + x[k + 12] + 0x5a827999, 13)
        for k in (0, 2, 1, 3):
            a = rol(a + h(b, c, d) + x[k] + 0x6ed9eba1, 3)
            d = rol(d + h(a, b, c) + x[k + 8] + 0x6ed9eba1, 9)
            c = rol(c + h(d, a, b) + x[k + 4] + 0x6ed9eba1, 11)
            b = rol(b + h(c, d, a) + x[k + 12] + 0x6ed9eba1, 15)
        a = (a + aa) & 0xffffffff
        b = (b + bb) & 0xffffffff
        c = (c + cc) & 0xffffffff
        d = (d + dd) & 0xffffffff
    return struct.pack('<4I', a, b, c, d)


# the reference MD4 must itself pass RFC 1320's test suite (A.5) before it
# is allowed to judge the C code
RFC1320 = [
    (b'', '31d6cfe0d16ae931b73c59d7e0c089c0'),
    (b'a', 'bde52cb31de33e46245e05fbdbd6fb24'),
    (b'abc', 'a448017aaf21d8525fc10ae87aa6729d'),
    (b'message digest', 'd9130a8164549fe818874806e1c7014b'),
    (b'abcdefghijklmnopqrstuvwxyz', 'd79e1c308aa5bbcdeea8ed63df412da9'),
    (b'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789', '043f8582f241db351ce627e153e7f0e4'),
    (b'1234567890' * 8, 'e33b4ddc9c38f2199c3e7b164fcc0536'),
]
for m_, want in RFC1320:
    if md4(m_).hex() != want:
        sys.exit('mk_crypto_vectors: the reference MD4 fails RFC 1320 A.5 for %r' % m_)


def digest(alg, data):
    return md4(data) if alg == 'md4' else hashlib.new(alg, data).digest()


def mac(alg, key, data):
    """HMAC by RFC 2104 with the digest above, so that MD4 has one too; for
    the others it is checked against Python's hmac module on the spot"""
    bl = BLOCK[alg]
    k0 = digest(alg, key) if len(key) > bl else key
    k0 = k0 + b'\0' * (bl - len(k0))
    inner = digest(alg, bytes(c ^ 0x36 for c in k0) + data)
    out = digest(alg, bytes(c ^ 0x5c for c in k0) + inner)
    if alg != 'md4' and out != hmac.new(key, data, alg).digest():
        sys.exit('mk_crypto_vectors: the reference HMAC disagrees with Python hmac (%s)' % alg)
    return out


def hx(b):
    return b.hex() if b else '-'


CRYPTO_HASH = {'sha1': hashes.SHA1, 'sha224': hashes.SHA224, 'sha256': hashes.SHA256,
               'sha384': hashes.SHA384, 'sha512': hashes.SHA512}


def tls12_prf(alg, secret, label, seed, n):
    """P_hash(secret, label + seed) of RFC 5246 section 5"""
    s = label + seed
    a = hmac.new(secret, s, alg).digest()
    out = b''
    while len(out) < n:
        out += hmac.new(secret, a + s, alg).digest()
        a = hmac.new(secret, a, alg).digest()
    return out[:n]


def rb(rnd, n):
    return bytes(rnd.getrandbits(8) for _ in range(n))


def kdf_lines(rnd):
    out = []
    for alg in ('sha1', 'sha224', 'sha256', 'sha384', 'sha512'):
        dl = hashlib.new(alg).digest_size
        for _ in range(25):
            salt, ikm, info = rb(rnd, rnd.randrange(0, 140)), rb(rnd, rnd.randrange(1, 140)), rb(rnd, rnd.randrange(0, 80))
            n = rnd.choice([1, dl - 1, dl, dl + 1, 2 * dl, rnd.randrange(1, 255 * dl + 1), 255 * dl])
            okm = HKDF(algorithm=CRYPTO_HASH[alg](), length=n, salt=salt if salt else None, info=info).derive(ikm)
            out.append('K %s %s %s %s %s' % (alg, hx(salt), hx(ikm), hx(info), okm.hex()))
        for _ in range(12):
            pw, salt = rb(rnd, rnd.randrange(0, 150)), rb(rnd, rnd.randrange(0, 40))
            it = rnd.choice([1, 2, 3, rnd.randrange(4, 60), 1000])
            n = rnd.choice([1, dl, dl + 1, rnd.randrange(1, 4 * dl)])
            dk = hashlib.pbkdf2_hmac(alg, pw, salt, it, n)
            out.append('P %s %s %s %d %s' % (alg, hx(pw), hx(salt), it, dk.hex()))
    for alg in ('sha256', 'sha384'):
        for _ in range(25):
            secret, seed = rb(rnd, rnd.randrange(0, 100)), rb(rnd, rnd.randrange(0, 80))
            label = rnd.choice([b'master secret', b'key expansion', b'client finished', b'server finished', b''])
            n = rnd.choice([12, 48, 104, 128, rnd.randrange(1, 300)])
            out.append('T %s %s %s %s %s' % (alg, hx(secret), hx(label), hx(seed), tls12_prf(alg, secret, label, seed, n).hex()))
    return out


def cipher_lines(rnd):
    out = []
    for kl in (16, 24, 32):
        for _ in range(100):
            key, blk = rb(rnd, kl), rb(rnd, 16)
            e = Cipher(algorithms.AES(key), modes.ECB()).encryptor()
            out.append('A %s %s %s' % (key.hex(), blk.hex(), (e.update(blk) + e.finalize()).hex()))
        for _ in range(60):
            key, blk = rb(rnd, kl), rb(rnd, 16)
            out.append('D %s %s %s' % (key.hex(), blk.hex(), aes_ecb(key, blk, False).hex()))
        for n in list(range(1, 9)) + [rnd.randrange(9, 300) for _ in range(30)]:
            key, iv, p = rb(rnd, kl), rb(rnd, 16), rb(rnd, 16 * n)
            out.append('C %s %s %s %s' % (key.hex(), iv.hex(), p.hex(), aes_cbc(key, iv, p).hex()))
        for _ in range(60):
            key = rb(rnd, kl)
            ivl = rnd.choice([12, 12, 12, 8, 16, 1 + rnd.randrange(8, 64)])
            iv = rb(rnd, ivl)
            aad = rb(rnd, rnd.choice([0, 1, 15, 16, 17, rnd.randrange(0, 200)]))
            pt = rb(rnd, rnd.choice([0, 1, 15, 16, 17, 63, 64, 65, rnd.randrange(0, 1000), rnd.randrange(1000, 5000)]))
            ctag = AESGCM(key).encrypt(iv, pt, aad)
            ct, tag = ctag[:-16], ctag[-16:]
            tl = rnd.choice([16, 16, 12, 13, 14, 15])
            out.append('G %s %s %s %s %s %s' % (key.hex(), iv.hex(), hx(aad), hx(pt), hx(ct), tag[:tl].hex()))
    return out


# ---- CBC-CS3 and the AES types of Kerberos, from the RFCs ----------------

def aes_ecb(key, b, enc=True):
    c = Cipher(algorithms.AES(key), modes.ECB())
    x = c.encryptor() if enc else c.decryptor()
    return x.update(b) + x.finalize()


def aes_cbc(key, iv, b, enc=True):
    c = Cipher(algorithms.AES(key), modes.CBC(iv))
    x = c.encryptor() if enc else c.decryptor()
    return x.update(b) + x.finalize()


def cts_encrypt(key, iv, p):
    """CBC-CS3: CBC over P padded with zeros, then the last two ciphertext
    blocks swapped and the one that ends up last cut to the length of P's
    last block"""
    if len(p) == 16:
        return aes_cbc(key, iv, p)
    n = (len(p) + 15) // 16
    d = len(p) - 16 * (n - 1)
    c = aes_cbc(key, iv, p + bytes(16 * n - len(p)))
    return c[:16 * (n - 2)] + c[16 * (n - 1):] + c[16 * (n - 2):16 * (n - 2) + d]


def cts_decrypt(key, iv, c):
    """the stolen part of C_(n-1) comes back from CIPH^-1(C_n), then plain
    CBC over the rebuilt blocks"""
    if len(c) == 16:
        return aes_cbc(key, iv, c, False)
    n = (len(c) + 15) // 16
    d = len(c) - 16 * (n - 1)
    cn, cstar = c[16 * (n - 2):16 * (n - 1)], c[16 * (n - 1):]
    z = aes_ecb(key, cn, False)
    return aes_cbc(key, iv, c[:16 * (n - 2)] + cstar + z[d:], False) + bytes(a ^ b for a, b in zip(z[:d], cstar))


def nfold(data, nbytes):
    """n-fold (RFC 3961, 5.1): copies rotated 13 bits further right each,
    to lcm bits, the n-bit pieces added with one's-complement addition"""
    lb, nb = 8 * len(data), 8 * nbytes
    lcm = lb * nb // gcd(lb, nb)
    x, m = int.from_bytes(data, 'big'), (1 << lb) - 1
    big = 0
    for r in range(lcm // lb):
        s = (13 * r) % lb
        big = (big << lb) | (((x >> s) | (x << (lb - s))) & m)
    tot, mask = 0, (1 << nb) - 1
    for i in range(lcm // nb):
        tot += (big >> (lcm - nb * (i + 1))) & mask
        tot = (tot & mask) + (tot >> nb)
    return tot.to_bytes(nbytes, 'big')


def krb_dk(key, label):
    """DK = DR (RFC 3961, 5.1): K1 = AES(key, n-fold(label)), K2 = AES(key, K1)"""
    blk, out = nfold(label, 16), b''
    while len(out) < len(key):
        blk = aes_ecb(key, blk)
        out += blk
    return out[:len(key)]


def krb_kdf(alg, key, label, bits):
    """KDF-HMAC-SHA2 (RFC 8009, 3)"""
    return hmac.new(key, b'\0\0\0\1' + label + b'\0' + bits.to_bytes(4, 'big'), alg).digest()[:bits // 8]


# hash, key length, MAC length, name (RFC 8009 types only)
KRB = {17: ('sha1', 16, 12, None), 18: ('sha1', 32, 12, None),
       19: ('sha256', 16, 16, b'aes128-cts-hmac-sha256-128'), 20: ('sha384', 32, 24, b'aes256-cts-hmac-sha384-192')}


def krb_s2k(et, pw, salt, it):
    alg, kl, _, name = KRB[et]
    if name is None:
        return krb_dk(hashlib.pbkdf2_hmac('sha1', pw, salt, it, kl), b'kerberos')
    return krb_kdf(alg, hashlib.pbkdf2_hmac(alg, pw, name + b'\0' + salt, it, kl), b'kerberos', 8 * kl)


def krb_keys(et, base, usage):
    alg, kl, h, name = KRB[et]
    u = usage.to_bytes(4, 'big')
    if name is None:
        return krb_dk(base, u + b'\xaa'), krb_dk(base, u + b'\x55'), krb_dk(base, u + b'\x99')
    return krb_kdf(alg, base, u + b'\xaa', 8 * kl), krb_kdf(alg, base, u + b'\x55', 8 * h), krb_kdf(alg, base, u + b'\x99', 8 * h)


def krb_encrypt(et, base, usage, conf, pt):
    alg, _, h, name = KRB[et]
    ke, ki, _ = krb_keys(et, base, usage)
    c = cts_encrypt(ke, bytes(16), conf + pt)
    return c + hmac.new(ki, conf + pt if name is None else bytes(16) + c, alg).digest()[:h]


def krb_checksum(et, base, usage, data):
    alg, _, h, _ = KRB[et]
    return hmac.new(krb_keys(et, base, usage)[2], data, alg).digest()[:h]


class Mit:
    """MIT krb5's libk5crypto through ctypes, where it is installed"""

    class Data(ctypes.Structure):
        _fields_ = [('magic', ctypes.c_int32), ('length', ctypes.c_uint), ('data', ctypes.c_void_p)]

    class Keyblock(ctypes.Structure):
        _fields_ = [('magic', ctypes.c_int32), ('enctype', ctypes.c_int32), ('length', ctypes.c_uint),
                    ('contents', ctypes.c_void_p)]

    class Cksum(Keyblock):
        pass

    def __init__(self):
        self.k5 = ctypes.CDLL(ctypes.util.find_library('k5crypto') or 'libk5crypto.so.3')
        self.krb5 = krb5 = ctypes.CDLL(ctypes.util.find_library('krb5') or 'libkrb5.so.3')
        Data = Mit.Data

        class EncData(ctypes.Structure):
            _fields_ = [('magic', ctypes.c_int32), ('enctype', ctypes.c_int32), ('kvno', ctypes.c_uint32),
                        ('ciphertext', Data)]

        class Iov(ctypes.Structure):
            _fields_ = [('flags', ctypes.c_int32), ('data', Data)]
        self.EncData, self.Iov = EncData, Iov
        # MIT refuses fewer than 4096 PBKDF2 iterations unless told; its own
        # tests set the same variable
        ctypes.c_int.in_dll(self.k5, 'k5_allow_weak_pbkdf2iter').value = 1
        self.ctx = ctypes.c_void_p()
        assert krb5.krb5_init_context(ctypes.byref(self.ctx)) == 0
        self.keep = []

    def data(self, b):
        buf = ctypes.create_string_buffer(b, len(b) or 1)
        self.keep.append(buf)
        return Mit.Data(0, len(b), ctypes.cast(buf, ctypes.c_void_p))

    def kb(self, et, key):
        buf = ctypes.create_string_buffer(key, len(key))
        self.keep.append(buf)
        return Mit.Keyblock(0, et, len(key), ctypes.cast(buf, ctypes.c_void_p))

    def cts(self, key, iv, b, enc):
        k = ctypes.c_void_p()
        assert self.k5.krb5_k_create_key(None, ctypes.byref(self.kb(17 if len(key) == 16 else 18, key)), ctypes.byref(k)) == 0
        buf = ctypes.create_string_buffer(b, len(b))
        iov = self.Iov(2, Mit.Data(0, len(b), ctypes.cast(buf, ctypes.c_void_p)))   # KRB5_CRYPTO_TYPE_DATA
        fn = self.k5.krb5int_aes_encrypt if enc else self.k5.krb5int_aes_decrypt
        assert fn(k, ctypes.byref(self.data(iv)), ctypes.byref(iov), ctypes.c_size_t(1)) == 0
        self.k5.krb5_k_free_key(None, k)
        return buf.raw[:len(b)]

    def s2k(self, et, pw, salt, it):
        out = Mit.Keyblock()
        params = None if et == 23 else ctypes.byref(self.data(it.to_bytes(4, 'big')))
        r = self.k5.krb5_c_string_to_key_with_params(self.ctx, et, ctypes.byref(self.data(pw)), ctypes.byref(self.data(salt)),
                                                     params, ctypes.byref(out))
        if r != 0:
            return None
        key = ctypes.string_at(out.contents, out.length)
        self.krb5.krb5_free_keyblock_contents(self.ctx, ctypes.byref(out))
        return key

    def decrypt(self, et, key, usage, ct):
        out = ctypes.create_string_buffer(len(ct))
        self.keep.append(out)
        d = Mit.Data(0, len(ct), ctypes.cast(out, ctypes.c_void_p))
        r = self.k5.krb5_c_decrypt(self.ctx, ctypes.byref(self.kb(et, key)), usage, None,
                                   ctypes.byref(self.EncData(0, et, 0, self.data(ct))), ctypes.byref(d))
        return out.raw[:d.length] if r == 0 else None

    def checksum(self, et, key, usage, msg):
        ck = Mit.Cksum()
        sumtype = {17: 15, 18: 16, 19: 19, 20: 20, 23: -138}[et]
        assert self.k5.krb5_c_make_checksum(self.ctx, sumtype, ctypes.byref(self.kb(et, key)), usage,
                                            ctypes.byref(self.data(msg)), ctypes.byref(ck)) == 0
        r = ctypes.string_at(ck.contents, ck.length)
        self.krb5.krb5_free_checksum_contents(self.ctx, ctypes.byref(ck))
        return r


def krb_lines(rnd):
    try:
        mit = Mit()
    except (OSError, AttributeError, AssertionError):
        mit = None
    out, checked = [], 0

    def agree(what, ours, theirs):
        if ours != theirs:
            sys.stderr.write('mk_crypto_vectors: MIT krb5 disagrees on %s\n' % what)
            sys.exit(1)
    for kl in (16, 24, 32):
        for n in [16, 17, 31, 32, 33, 47, 48, 49, 63, 64, 65, 80] + [rnd.randrange(16, 3000) for _ in range(40)]:
            key, iv, p = rb(rnd, kl), rb(rnd, 16), rb(rnd, n)
            c = cts_encrypt(key, iv, p)
            assert cts_decrypt(key, iv, c) == p
            if mit and kl != 24:          # Kerberos has no AES-192
                agree('CTS', c if n > 16 else cts_encrypt(key, bytes(16), p), mit.cts(key, iv if n > 16 else bytes(16), p, True))
                checked += 1
            out.append('S %s %s %s %s' % (key.hex(), iv.hex(), p.hex(), c.hex()))
    for et in (17, 18, 19, 20):
        _, kl, h, _ = KRB[et]
        for _ in range(6):
            pw, salt, it = rb(rnd, rnd.randrange(0, 80)), rb(rnd, rnd.randrange(0, 60)), rnd.choice([1, 2, 5, 64])
            key = krb_s2k(et, pw, salt, it)
            if mit:
                agree('string-to-key', key, mit.s2k(et, pw, salt, it))
                checked += 1
            out.append('J %d %s %s %d %s' % (et, hx(pw), hx(salt), it, key.hex()))
        for n in list(range(0, 34)) + [47, 48, 49, 64, 65] + [rnd.randrange(66, 3000) for _ in range(20)]:
            key, conf, pt = rb(rnd, kl), rb(rnd, 16), rb(rnd, n)
            usage = rnd.choice([0, 1, 2, 3, 7, 11, 12, 22, 24, 1023, 0xffffffff, rnd.randrange(0, 1 << 32)])
            ct = krb_encrypt(et, key, usage, conf, pt)
            if mit:
                agree('encryption', mit.decrypt(et, key, usage, ct), pt)
                checked += 1
            out.append('E %d %s %d %s %s %s' % (et, key.hex(), usage, conf.hex(), hx(pt), ct.hex()))
        for _ in range(25):
            key, usage, m_ = rb(rnd, kl), rnd.randrange(0, 1 << 32), rb(rnd, rnd.choice([0, 1, 63, 64, 65, rnd.randrange(0, 500)]))
            ck = krb_checksum(et, key, usage, m_)
            if mit:
                agree('checksum', ck, mit.checksum(et, key, usage, m_))
                checked += 1
            out.append('Q %d %s %d %s %s' % (et, key.hex(), usage, hx(m_), ck.hex()))
    out, checked = out + rc4hmac_lines(rnd, mit, agree), checked + (len(rc4hmac_lines.checked) if mit else 0)
    if mit:
        sys.stderr.write('mk_crypto_vectors: MIT krb5 (libk5crypto) agrees on all %d CTS and Kerberos lines\n' % checked)
    else:
        sys.stderr.write('mk_crypto_vectors: MIT krb5 not found - the Kerberos lines rest on the RFCs\' vectors in crypto_test\n')
    return out


# ---- rc4-hmac (RFC 4757), written from the RFC -------------------------

def rc4(key, data):
    """RC4 as it is usually written - table, swap, index - separately from
    the C code, which reads and writes the table only with masks"""
    s_ = list(range(256))
    j = 0
    for i in range(256):
        j = (j + s_[i] + key[i % len(key)]) & 255
        s_[i], s_[j] = s_[j], s_[i]
    i = j = 0
    out = bytearray()
    for c in data:
        i = (i + 1) & 255
        j = (j + s_[i]) & 255
        s_[i], s_[j] = s_[j], s_[i]
        out.append(c ^ s_[(s_[i] + s_[j]) & 255])
    return bytes(out)


def rc4_t(usage):
    """the message type of RFC 4757 for a key usage (krb.h)"""
    return {3: 8, 23: 13}.get(usage, usage)


def rc4hmac_s2k(pw):
    return md4(pw.decode('utf-8').encode('utf-16-le'))


def rc4hmac_encrypt(key, t, conf, pt):
    k1 = hmac.new(key, t.to_bytes(4, 'little'), 'md5').digest()
    cks = hmac.new(k1, conf + pt, 'md5').digest()
    k3 = hmac.new(k1, cks, 'md5').digest()
    return cks + rc4(k3, conf + pt)


def rc4hmac_checksum(key, usage, data):
    ksign = hmac.new(key, b'signaturekey\0', 'md5').digest()
    return hmac.new(ksign, hashlib.md5(rc4_t(usage).to_bytes(4, 'little') + data).digest(), 'md5').digest()


def rand_utf8(rnd, n):
    """n characters from every plane UTF-8 has: ASCII, two-, three- and
    four-byte forms, the edges of each"""
    cps = []
    for _ in range(n):
        cps.append(rnd.choice([rnd.randrange(0x20, 0x7f), rnd.randrange(0x80, 0x800), rnd.randrange(0x800, 0xd800),
                               rnd.randrange(0xe000, 0x10000), rnd.randrange(0x10000, 0x110000),
                               0x7f, 0x80, 0x7ff, 0x800, 0xd7ff, 0xe000, 0xffff, 0x10000, 0x10ffff]))
    return ''.join(chr(c) for c in cps).encode('utf-8')


BAD_UTF8 = [b'\x80', b'\xbf', b'\xc0\x80', b'\xc1\xbf', b'\xc2', b'\xc2\x41', b'\xe0\x80\x80', b'\xe0\x9f\xbf',
            b'\xed\xa0\x80', b'\xed\xbf\xbf', b'\xef\xbf', b'\xf0\x80\x80\x80', b'\xf0\x8f\xbf\xbf', b'\xf4\x90\x80\x80',
            b'\xf5\x80\x80\x80', b'\xff', b'\xfe', b'abc\xc3', b'\xe2\x82', b'\xf0\x9f\x98', b'ok\xc3(', b'\xc3\xa9\x80']


def rc4hmac_lines(rnd, mit, agree):
    out, rc4hmac_lines.checked = [], []

    def check(what, ours, theirs):
        agree(what, ours, theirs)
        rc4hmac_lines.checked.append(what)
    for n in list(range(0, 12)) + [rnd.randrange(12, 40) for _ in range(20)]:
        pw = rand_utf8(rnd, n)
        key = rc4hmac_s2k(pw)
        if mit:
            check('rc4-hmac string-to-key', key, mit.s2k(23, pw, b'', 0))
        out.append('J 23 %s - 0 %s' % (hx(pw), key.hex()))
    for bad in BAD_UTF8:
        try:
            bad.decode('utf-8')
            raise AssertionError('not bad: %r' % bad)
        except UnicodeDecodeError:
            pass
        out.append('U 23 %s' % bad.hex())
    for n in list(range(0, 34)) + [rnd.randrange(34, 3000) for _ in range(25)]:
        key, conf, pt = rb(rnd, 16), rb(rnd, 8), rb(rnd, n)
        usage = rnd.choice([1, 2, 3, 3, 7, 9, 11, 12, 13, 22, 23, 23, 24, 1023, 0xffffffff, rnd.randrange(0, 1 << 32)])
        ct = rc4hmac_encrypt(key, rc4_t(usage), conf, pt)
        if mit:
            check('rc4-hmac encryption', mit.decrypt(23, key, usage, ct), pt)
        out.append('E 23 %s %d %s %s %s' % (key.hex(), usage, conf.hex(), hx(pt), ct.hex()))
        if n % 3 == 0:                       # usage 9 under T = 8, as Windows has it
            ct8 = rc4hmac_encrypt(key, 8, conf, pt)
            if mit:
                check('rc4-hmac usage 9 as 8', mit.decrypt(23, key, 9, ct8), pt)
            out.append('B 23 %s 9 %s %s' % (key.hex(), ct8.hex(), hx(pt)))
        if n % 4 == 1:                       # a forgery: one bit of checksum or body changed
            bad = bytearray(ct)
            bad[rnd.randrange(len(bad))] ^= 1 << rnd.randrange(8)
            if mit:
                check('rc4-hmac forgery', mit.decrypt(23, key, usage, bytes(bad)), None)
            out.append('N 23 %s %d %s' % (key.hex(), usage, bytes(bad).hex()))
    for _ in range(30):
        key, usage = rb(rnd, 16), rnd.choice([3, 23, 9, 17, rnd.randrange(0, 1 << 32)])
        m_ = rb(rnd, rnd.choice([0, 1, 63, 64, 65, rnd.randrange(0, 500)]))
        ck = rc4hmac_checksum(key, usage, m_)
        if mit:
            check('hmac-md5 checksum', ck, mit.checksum(23, key, usage, m_))
        out.append('Q 23 %s %d %s %s' % (key.hex(), usage, hx(m_), ck.hex()))
    return out


# ---- ChaCha20, Poly1305, RC4 against "cryptography" ------------------------

def chacha20(key, nonce, counter, data):
    c = Cipher(algorithms.ChaCha20(key, counter.to_bytes(4, 'little') + nonce), None).encryptor()
    return c.update(data) + c.finalize()


def stream_lines(rnd):
    out = []

    def same(what, a, b):
        if a != b:
            sys.stderr.write('mk_crypto_vectors: the two implementations disagree on %s\n' % what)
            sys.exit(1)
    for n in list(range(0, 300)) + [rnd.randrange(300, 6000) for _ in range(30)]:
        key, nonce, pt = rb(rnd, 32), rb(rnd, 12), rb(rnd, n)
        aad = rb(rnd, rnd.choice([0, 0, 1, 12, 15, 16, 17, 31, 32, 33, rnd.randrange(0, 300)]))
        ct = ChaCha20Poly1305(key).encrypt(nonce, pt, aad)
        out.append('Y %s %s %s %s %s %s 1' % (key.hex(), nonce.hex(), hx(aad), hx(pt), hx(ct[:-16]), ct[-16:].hex()))
        if n % 5 == 0:                       # forged: a bit of the tag, of ct or of aad
            which = rnd.randrange(3) if n else rnd.choice([0, 2]) if aad else 0
            body, tag, a2 = bytearray(ct[:-16]), bytearray(ct[-16:]), bytearray(aad)
            if which == 0 or (which == 2 and not aad):
                tag[rnd.randrange(16)] ^= 1 << rnd.randrange(8)
            elif which == 1:
                body[rnd.randrange(len(body))] ^= 1 << rnd.randrange(8)
            else:
                a2[rnd.randrange(len(a2))] ^= 1 << rnd.randrange(8)
            out.append('Y %s %s %s %s %s %s 0' % (key.hex(), nonce.hex(), hx(bytes(a2)), hx(pt), hx(bytes(body)),
                                                bytes(tag).hex()))
    counters = [0, 1, 2, 7, 0x7fffffff, 0xfffffff0, rnd.randrange(0, 1 << 31)]
    for c in counters:
        for _ in range(8):
            room = ((1 << 32) - c) * 64
            n = min(room, rnd.choice([0, 1, 63, 64, 65, 128, 1000, rnd.randrange(0, 3000)]))
            key, nonce, m_ = rb(rnd, 32), rb(rnd, 12), rb(rnd, n)
            out.append('Z %s %s %d %s %s' % (key.hex(), nonce.hex(), c, hx(m_), hx(chacha20(key, nonce, c, m_))))
    edge_keys = [b'\xff' * 32, b'\x00' * 16 + b'\xff' * 16, b'\xff' * 16 + b'\x00' * 16,
                 bytes([0x0f, 0xff, 0xff, 0xfc] * 4) + b'\xff' * 16, bytes([0x0f, 0xff, 0xff, 0x0f] * 4) + bytes(16)]
    for n in list(range(0, 100)) + [rnd.randrange(100, 4000) for _ in range(30)]:
        key = rb(rnd, 32) if n % 4 else rnd.choice(edge_keys)
        m_ = rb(rnd, n) if n % 3 else b'\xff' * n
        out.append('W %s %s %s' % (key.hex(), hx(m_), poly1305.Poly1305.generate_tag(key, m_).hex()))
    for kl in list(range(1, 33)) + [40, 64, 100, 128, 200, 255, 256]:
        for _ in range(3):
            key, m_ = rb(rnd, kl), rb(rnd, rnd.choice([0, 1, 255, 256, 257, rnd.randrange(0, 3000)]))
            c = rc4(key, m_)
            if 5 <= kl <= 32 and kl in (5, 7, 8, 10, 16, 20, 24, 32):
                e = Cipher(ARC4(key), None).encryptor()
                same('RC4', c, e.update(m_) + e.finalize())
            out.append('R %s %s %s' % (key.hex(), hx(m_), hx(c)))
    return out


# ---- the published vectors, vendored -----------------------------------------

EXT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'ext_vectors.txt.gz')


def evp_blocks(path):
    """the tests of an OpenSSL evp test file: dictionaries of its key = value lines"""
    blocks, cur = [], {}
    for line in open(path, encoding='utf-8'):
        line = line.strip()
        if not line:
            if cur:
                blocks.append(cur)
            cur = {}
        elif not line.startswith('#') and '=' in line:
            k, v = line.split('=', 1)
            cur[k.strip()] = v.strip()
    if cur:
        blocks.append(cur)
    return blocks


def c_bytes(lit):
    """the bytes of concatenated C string literals: "\x7A\x25" "abc" """
    out = bytearray()
    for part in re.findall(r'"((?:[^"\\]|\\.)*)"', lit):
        i = 0
        while i < len(part):
            if part[i] == '\\' and part[i + 1] == 'x':
                j = i + 2
                while j < len(part) and j < i + 4 and part[j] in '0123456789abcdefABCDEF':
                    j += 1
                out.append(int(part[i + 2:j], 16))
                i = j
            elif part[i] == '\\':
                out.append(ord({'n': '\n', 't': '\t', '0': '\0', '\\': '\\', '"': '"'}[part[i + 1]]))
                i += 2
            else:
                out.append(ord(part[i]))
                i += 1
    return bytes(out)


def vendor(wyche, ossl, krb5):
    out = []
    d = json.load(open(os.path.join(wyche, 'testvectors_v1', 'chacha20_poly1305_test.json')))
    for g in d['testGroups']:
        if g['ivSize'] != 96:
            continue                         # other nonce lengths: a program error here
        for t in g['tests']:
            assert t['result'] in ('valid', 'invalid')
            out.append('Y %s %s %s %s %s %s %d' % (t['key'], t['iv'], t['aad'] or '-', t['msg'] or '-', t['ct'] or '-',
                                                 t['tag'], t['result'] == 'valid'))
    d = json.load(open(os.path.join(wyche, 'testvectors_v1', 'chacha20_counter_test.json')))
    for g in d['testGroups']:
        if g['ivSize'] != 96:
            continue                         # XChaCha20: not here
        for t in g['tests']:
            c = int.from_bytes(bytes.fromhex(t['initialCounter']), 'little')
            out.append('Z %s %s %d %s %s' % (t['key'], t['iv'], c, t['msg'] or '-',
                                            (t['ct'] or '-') if t['result'] == 'valid' else '!'))
    evp = os.path.join(ossl, 'test', 'recipes', '30-test_evp_data')
    for b in evp_blocks(os.path.join(evp, 'evpciph_chacha.txt')):
        if 'Result' in b and b['Result'] != 'CIPHERFINAL_ERROR':
            continue                         # the wrong IV lengths OpenSSL refuses
        if b.get('Cipher', '').lower() == 'chacha20':
            iv = bytes.fromhex(b['IV'])
            out.append('Z %s %s %d %s %s' % (b['Key'].lower(), iv[4:].hex(), int.from_bytes(iv[:4], 'little'),
                                            b['Plaintext'].lower(), b['Ciphertext'].lower()))
        elif b.get('Cipher', '').lower() == 'chacha20-poly1305' and len(b['IV']) == 24:
            out.append('Y %s %s %s %s %s %s %d' % (b['Key'].lower(), b['IV'].lower(), b.get('AAD', '').lower() or '-',
                                                 b.get('Plaintext', '').lower() or '-', b.get('Ciphertext', '').lower() or '-',
                                                 b['Tag'].lower(), 'Result' not in b))
    for b in evp_blocks(os.path.join(evp, 'evpmac_poly1305.txt')):
        if b.get('MAC') == 'Poly1305' and 'Result' not in b:
            out.append('W %s %s %s' % (b['Key'].lower(), b['Input'].lower() or '-', b['Output'].lower()))
    for b in evp_blocks(os.path.join(evp, 'evpciph_rc4.txt')):
        if b.get('Cipher') in ('RC4', 'RC4-40'):
            out.append('R %s %s %s' % (b['Key'].lower(), b['Plaintext'].lower(), b['Ciphertext'].lower()))
    tests = os.path.join(krb5, 'src', 'lib', 'crypto', 'crypto_tests')
    src = open(os.path.join(tests, 't_decrypt.c'), encoding='utf-8').read()
    for m in re.finditer(r'\{\s*ENCTYPE_ARCFOUR_HMAC,\s*\{\s*KV5M_DATA,\s*\d+,\s*((?:"(?:[^"\\]|\\.)*"\s*)+),?\s*\},\s*(\d+),'
                         r'\s*\{\s*KV5M_DATA,\s*\d+,\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\},\s*\{\s*KV5M_DATA,\s*\d+,\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\}',
                         src):
        pt, usage, key, ct = c_bytes(m.group(1)), int(m.group(2)), c_bytes(m.group(3)), c_bytes(m.group(4))
        out.append('B 23 %s %d %s %s' % (key.hex(), usage, ct.hex(), hx(pt)))
    src = open(os.path.join(tests, 't_cksums.c'), encoding='utf-8').read()
    for m in re.finditer(r'\{\s*\{\s*KV5M_DATA,\s*\d+,\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\},\s*CKSUMTYPE_HMAC_MD5_ARCFOUR,\s*'
                         r'ENCTYPE_ARCFOUR_HMAC,\s*(\d+),\s*\{\s*KV5M_DATA,\s*\d+,\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\},\s*'
                         r'\{\s*KV5M_DATA,\s*\d+,\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\}', src):
        data, usage, key, ck = c_bytes(m.group(1)), int(m.group(2)), c_bytes(m.group(3)), c_bytes(m.group(4))
        out.append('Q 23 %s %d %s %s' % (key.hex(), usage, hx(data), ck.hex()))
    with gzip.GzipFile(EXT, 'wb', mtime=0) as f:
        f.write(('\n'.join(out) + '\n').encode())
    kinds = {}
    for line in out:
        kinds[line[0]] = kinds.get(line[0], 0) + 1
    sys.stderr.write('mk_crypto_vectors: %d published vectors written to %s (%s)\n'
                     % (len(out), EXT, ', '.join('%s %d' % kv for kv in sorted(kinds.items()))))


def sha3_lines(rnd):
    """SHA-3 and SHAKE against hashlib: every message length from 0 to two
    blocks and a little more of each rate - the padding's byte 0x06 or 0x1F
    and its 0x80 then share a byte, fall in the last byte of a block or
    start a block of their own - and random lengths up to 5000; SHAKE
    outputs of lengths that end inside, at and across the end of a block of
    output"""
    out = []
    for fn, rate in SHA3.items():
        for n in list(range(0, 2 * rate + 3)) + [rnd.randrange(2 * rate + 3, 5000) for _ in range(10)]:
            m_ = bytes(rnd.getrandbits(8) for _ in range(n))
            if fn.startswith('shake'):
                ol = rnd.choice([1, 16, 32, 64, rate - 1, rate, rate + 1, 2 * rate, 500])
                d = getattr(hashlib, fn)(m_).digest(ol)
            else:
                d = getattr(hashlib, fn)(m_).digest()
            out.append('X %s %s %s' % (fn, hx(m_), d.hex()))
    return out


def main():
    rnd = random.Random(20261216)
    out = []
    for alg in ALGS:
        for n in range(0, 301):
            m_ = bytes(rnd.getrandbits(8) for _ in range(n))
            out.append('H %s %s %s' % (alg, hx(m_), digest(alg, m_).hex()))
        for _ in range(20):
            n = rnd.randrange(301, 20000)
            m_ = bytes(rnd.getrandbits(8) for _ in range(n))
            out.append('H %s %s %s' % (alg, hx(m_), digest(alg, m_).hex()))
        for kl in range(0, 201, 7):
            key = bytes(rnd.getrandbits(8) for _ in range(kl))
            m_ = bytes(rnd.getrandbits(8) for _ in range(rnd.randrange(0, 600)))
            full = mac(alg, key, m_)
            out.append('M %s %s %s %s' % (alg, hx(key), hx(m_), full.hex()))
            # the shortest truncation RFC 2104 section 5 allows: half the
            # digest and at least 10 bytes
            t = max(len(full) // 2 + len(full) % 2, 10)
            out.append('M %s %s %s %s' % (alg, hx(key), hx(m_), full[:t].hex()))
    out += sha3_lines(rnd)
    out += kdf_lines(rnd)
    out += cipher_lines(rnd)
    out += krb_lines(rnd)
    out += stream_lines(rnd)
    with gzip.open(EXT, 'rt') as f:
        out += f.read().split('\n')[:-1]
    sys.stdout.write('\n'.join(out) + '\n')


if __name__ == '__main__':
    if len(sys.argv) == 5 and sys.argv[1] == '--vendor':
        vendor(sys.argv[2], sys.argv[3], sys.argv[4])
    elif len(sys.argv) == 1:
        main()
    else:
        sys.stderr.write('usage: mk_crypto_vectors.py [--vendor WYCHEPROOF OPENSSL KRB5]\n')
        sys.exit(2)
