#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# The vectors pqc_test checks the post-quantum cryptography against.
#
#   python3 -I mk_pqc_vectors.py > build/pqc_vectors.txt
#        what make check runs: the vendored vectors (pqc_vectors.txt.gz,
#        in this directory) and, behind them, fresh cross-checks made with
#        OpenSSL through the Python package "cryptography" - ML-KEM-768 and
#        -1024 and ML-DSA-44, -65 and -87 keys from random seeds, OpenSSL's
#        ciphertexts and hedged signatures; pqc_test must derive the same
#        public keys, decapsulate to the same shared secrets and accept the
#        signatures. A package without them is noted on standard error and
#        the vendored vectors run alone.
#
#   python3 -I mk_pqc_vectors.py --vendor ACVP OSSL HSIGS BOTAN
#        rewrites pqc_vectors.txt.gz from the published sources, each the
#        root of a checkout: ACVP the json-files directory of NIST's
#        ACVP-Server (gen-val/json-files), OSSL OpenSSL's test directory
#        (its copy of the ACVP LMS verification vectors for all 80 type
#        pairs, and the test cases of draft-fluhrer-lms-more-parm-sets with
#        their private keys), HSIGS the test_testvector.c of Cisco's
#        hash-sigs (RFC 8554's test cases 1 and 2, two-level HSS), BOTAN
#        Botan's src/tests/data/pubkey (XMSS keys, signatures, and valid and
#        invalid verification cases of all 21 XMSS sets). XMSS^MT has no
#        published vectors; xmss_ref.py, written from the reference
#        implementation, makes them. Only data is read from the checkouts.
#
# A subset is vendored, to keep the file small and make check short: every
# ML-KEM vector; of the others a few per group of the ACVP files (parameter
# set, interface, pre-hash, deterministic or hedged) and per LMS type pair
# or XMSS set - each kind of input and each failure the sources have. SLH-
# DSA's signatures are long (up to 49856 bytes): its fast sets are signed
# in three groups each, the slow "s" sets in one group of the 128-bit ones,
# and verified once validly and once not per set; key generation runs for
# all.
#
# Lines (an empty hex field is "-"):
#   KG  p seed ek dk               ML-KEM key generation (seed = d || z)
#   KE  p ek m ct ss               encapsulation with m
#   KD  p dk ct ss                 decapsulation (implicit rejection included)
#   KCE p ek ok                    encapsulation key check (FIPS 203, 7.2)
#   KCD p dk ok                    decapsulation key check (7.3)
#   KX  p seed ek ct ss            OpenSSL: its ek from seed, its ct and ss
#   DKG p seed pk sk               ML-DSA key generation
#   DSG p form ph sk pk msg ctx rnd sig
#                                  signing; form E external (ph 0 pure, else
#                                  the pre-hash), I internal (M' = msg), U
#                                  external mu (msg = mu); rnd 32 bytes
#   DSV p form ph pk msg ctx sig ok
#   DX  p seed pk msg ctx sig      OpenSSL: its pk from seed, its signature
#   SKG p skseed skprf pkseed pk sk          SLH-DSA key generation
#   SSG p form ph addrnd sk msg ctx sig      signing; form E or I
#   SSV p form ph pk msg ctx sig ok
#   LV  pub msg sig ok             LMS verification
#   HV  pub msg sig ok             HSS verification
#   LKG lt ot seed i pub           LMS key generation (HSS, one level)
#   LSG lt ot q seed i pub msg sig signing at counter q, byte for byte
#   XKG p seed pk                  XMSS, XMSS^MT key generation
#   XSG p sk msg sig               signing with the index in sk
#   XSV p pk msg sig ok
# p: the module's parameter constant (mlkem.h, mldsa.h, slhdsa.h, xmss.h);
# ph: the pre-hash function's HASH$K_ or SHA3$K_ value; ok: 1 valid, 0 not.

import gzip
import json
import os
import random
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
VENDORED = os.path.join(HERE, 'pqc_vectors.txt.gz')

PH = {'SHA2-224': 4, 'SHA2-256': 5, 'SHA2-384': 6, 'SHA2-512': 7, 'SHA2-512/224': 8, 'SHA2-512/256': 9,
      'SHA3-224': 32, 'SHA3-256': 33, 'SHA3-384': 34, 'SHA3-512': 35, 'SHAKE-128': 36, 'SHAKE-256': 37}
SLH = ['SHA2-128s', 'SHAKE-128s', 'SHA2-128f', 'SHAKE-128f', 'SHA2-192s', 'SHAKE-192s', 'SHA2-192f', 'SHAKE-192f',
       'SHA2-256s', 'SHAKE-256s', 'SHA2-256f', 'SHAKE-256f']


def hx(b):
    return b.hex() if b else '-'


def h(s):
    return s if s else '-'


def acvp(root, name):
    with open(os.path.join(root, name, 'internalProjection.json')) as f:
        return json.load(f)['testGroups']


def kem_lines(root):
    out = []
    for g in acvp(root, 'ML-KEM-keyGen-FIPS203'):
        p = int(g['parameterSet'][7:])
        for t in g['tests']:
            out.append('KG %d %s %s %s' % (p, t['d'] + t['z'], t['ek'], t['dk']))
    for g in acvp(root, 'ML-KEM-encapDecap-FIPS203'):
        p, fn = int(g['parameterSet'][7:]), g['function']
        for t in g['tests']:
            if fn == 'encapsulation':
                out.append('KE %d %s %s %s %s' % (p, t['ek'], t['m'], t['c'], t['k']))
            elif fn == 'decapsulation':
                out.append('KD %d %s %s %s' % (p, t['dk'], t['c'], t['k']))
            elif fn == 'encapsulationKeyCheck':
                out.append('KCE %d %s %d' % (p, t['ek'], 1 if t['testPassed'] else 0))
            else:
                out.append('KCD %d %s %d' % (p, t['dk'], 1 if t['testPassed'] else 0))
    return out


def dsa_form(g):
    if g['signatureInterface'] == 'external':
        return 'E'
    return 'U' if g.get('externalMu') else 'I'


def dsa_lines(root):
    out = []
    for g in acvp(root, 'ML-DSA-keyGen-FIPS204'):
        p = int(g['parameterSet'][7:])
        for t in g['tests'][:5]:
            out.append('DKG %d %s %s %s' % (p, t['seed'], t['pk'], t['sk']))
    for g in acvp(root, 'ML-DSA-sigGen-FIPS204'):
        p, form = int(g['parameterSet'][7:]), dsa_form(g)
        for t in g['tests'][:3]:
            ph = PH[t['hashAlg']] if g.get('preHash') == 'preHash' else 0
            msg = t['mu'] if form == 'U' else t['message']
            rnd = t.get('rnd') or '00' * 32
            out.append('DSG %d %s %d %s %s %s %s %s %s' % (p, form, ph, t['sk'], t['pk'], h(msg), h(t.get('context', '')),
                                                          rnd, t['signature']))
    for g in acvp(root, 'ML-DSA-sigVer-FIPS204'):
        p, form = int(g['parameterSet'][7:]), dsa_form(g)
        good = [t for t in g['tests'] if t['testPassed']][:1]
        bad = [t for t in g['tests'] if not t['testPassed']][:3]
        for t in good + bad:
            ph = PH[t['hashAlg']] if g.get('preHash') == 'preHash' else 0
            msg = t['mu'] if form == 'U' else t['message']
            out.append('DSV %d %s %d %s %s %s %s %d' % (p, form, ph, t['pk'], h(msg), h(t.get('context', '')),
                                                       t['signature'], 1 if t['testPassed'] else 0))
    return out


def slh_lines(root):
    out = []
    pid = lambda name: SLH.index(name[len('SLH-DSA-'):]) + 1
    for g in acvp(root, 'SLH-DSA-keyGen-FIPS205'):
        for t in g['tests'][:2]:
            out.append('SKG %d %s %s %s %s %s' % (pid(g['parameterSet']), t['skSeed'], t['skPrf'], t['pkSeed'], t['pk'],
                                                   t['sk']))
    for g in acvp(root, 'SLH-DSA-sigGen-FIPS205'):
        name = g['parameterSet']
        key = ('det' if g['deterministic'] else 'hedged', g['signatureInterface'],
               g.get('preHash') if g['signatureInterface'] == 'external' else None)
        # the fast sets in three groups each (deterministic internal, hedged pure, deterministic pre-hash),
        # the slow ones in one group of the 128-bit sets
        if key not in (('det', 'internal', None), ('hedged', 'external', 'pure'), ('det', 'external', 'preHash')) or \
                (name.endswith('s') and (not name.endswith('128s') or key[2] == 'preHash' or
                                         (key[1] == 'internal') != name.startswith('SLH-DSA-SHA2'))):
            continue
        form = 'I' if g['signatureInterface'] == 'internal' else 'E'
        for t in g['tests'][:1]:
            ph = PH[t['hashAlg']] if g.get('preHash') == 'preHash' else 0
            out.append('SSG %d %s %d %s %s %s %s %s' % (pid(name), form, ph, h(t.get('additionalRandomness', '')), t['sk'],
                                                       h(t['message']), h(t.get('context', '')), t['signature']))
    per = {}
    for g in acvp(root, 'SLH-DSA-sigVer-FIPS205'):
        form = 'I' if g['signatureInterface'] == 'internal' else 'E'
        for t in g['tests']:
            # one valid and one invalid signature per parameter set
            k = (g['parameterSet'], t['testPassed'])
            if k in per:
                continue
            per[k] = 1
            ph = PH[t['hashAlg']] if g.get('preHash') == 'preHash' else 0
            out.append('SSV %d %s %d %s %s %s %s %d' % (pid(g['parameterSet']), form, ph, t['pk'], h(t['message']),
                                                       h(t.get('context', '')), h(t['signature']),
                                                       1 if t['testPassed'] else 0))
    return out


def c_array(src, name):
    m = re.search(r'static const unsigned char %s\[\] = \{(.*?)\};' % re.escape(name), src, re.S)
    body = re.sub(r'/\*.*?\*/', '', m.group(1), flags=re.S)
    return bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', body))


def lms_lines(acvp_root, ossl, hsigs):
    ots = {}
    lms = {}
    for i, (hh, n) in enumerate([('SHA256', 32), ('SHA256', 24), ('SHAKE', 32), ('SHAKE', 24)]):
        for j, w in enumerate([1, 2, 4, 8]):
            ots['LMOTS_%s_N%d_W%d' % (hh, n, w)] = 1 + 4 * i + j
        for j, ht in enumerate([5, 10, 15, 20, 25]):
            lms['LMS_%s_M%d_H%d' % (hh, n, ht)] = 5 + 5 * i + j
    out = []
    with open(os.path.join(ossl, 'recipes', '30-test_evp_data', 'evppkey_lms_sigver.txt')) as f:
        txt = f.read()
    keys, per = {}, {}
    for blk in txt.split('\n\n'):
        m = re.search(r'^PublicKeyRaw = (\S+):LMS:([0-9A-Fa-f]+)', blk, re.M)
        if m:
            keys[m.group(1)] = m.group(2)
        m = re.search(r'^Verify-Message-Public = LMS:(\S+)', blk, re.M)
        if m:
            ok = 0 if re.search(r'^Result = VERIFY_ERROR', blk, re.M) else 1
            k = (keys[m.group(1)][:16], ok)
            if per.get(k, 0) < 1:      # one valid and one invalid case per type pair
                per[k] = per.get(k, 0) + 1
                inp = re.search(r'^Input = ([0-9A-Fa-f]*)', blk, re.M).group(1)
                sig = re.search(r'^Output = ([0-9A-Fa-f]*)', blk, re.M).group(1)
                out.append('LV %s %s %s %d' % (keys[m.group(1)], h(inp), sig, ok))
    for g in acvp(acvp_root, 'LMS-keyGen-1.0'):
        for t in g['tests']:
            out.append('LKG %d %d %s %s %s' % (lms[g['lmsMode']], ots[g['lmOtsMode']], t['seed'], t['i'], t['publicKey']))
    with open(os.path.join(ossl, 'lms_common.inc')) as f:
        src = f.read()
    for nm in ('sha256_192', 'shake256_192', 'shake256_256'):
        pub, priv, msg, sig = (c_array(src, nm + s) for s in ('_pub', '_priv', '_msg', '_sig'))
        lt, ot = int.from_bytes(pub[4:8], 'big'), int.from_bytes(pub[8:12], 'big')
        n = len(priv) - 16
        out.append('LSG %d %d %d %s %s %s %s %s' % (lt, ot, int.from_bytes(sig[4:8], 'big'), priv[:n].hex(), priv[n:].hex(),
                                                   pub.hex(), hx(msg), sig.hex()))
        out.append('HV %s %s %s 1' % (pub.hex(), hx(msg), sig.hex()))
    with open(hsigs) as f:
        src = f.read()
    for fn in ('test_testvector_1', 'test_testvector_2'):
        body = src[src.index('bool %s' % fn):]
        body = body[:body.index('\n}\n')]
        pub, msg, sig = (c_array(body, s) for s in ('public_key', 'message', 'signature'))
        out.append('HV %s %s %s 1' % (pub.hex(), hx(msg), sig.hex()))
    return out


def botan_blocks(path):
    cur = {}
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line.startswith('#'):
                if 'legacy' in line:
                    cur['_legacy'] = 1
            elif not line:
                if 'Params' in cur:
                    yield cur
                cur = {}
            elif '=' in line:
                k, v = line.split('=', 1)
                cur[k.strip()] = v.strip()
    if 'Params' in cur:
        yield cur


def xmss_ids():
    """the XMSS$K_ values of xmss.h by their names (SHA2_10_256 ...)"""
    with open(os.path.join(HERE, '..', 'src', 'crypto', 'xmss.h')) as f:
        return {m.group(1): int(m.group(2), 16) for m in re.finditer(r'XMSS\$K_(\w+) = 0x([0-9a-f]+)', f.read())}


def xmss_lines(botan):
    ids = xmss_ids()
    pid = lambda p: ids[p.replace('XMSS-', '')]
    out = []
    for b in botan_blocks(os.path.join(botan, 'xmss_keygen_reference.vec')):
        if b['Params'] in ('XMSS-SHA2_10_256', 'XMSS-SHAKE256_10_192'):
            out.append('XKG %d %s %s' % (pid(b['Params']), b['SecretSeed'] + b['SecretPrf'] + b['PublicSeed'], b['PublicKey']))
    signed = set()
    for b in botan_blocks(os.path.join(botan, 'xmss_sig.vec')):
        sk = bytes.fromhex(b['PrivateKey'])
        n = (len(sk) - 9) // 4
        if b.get('_legacy') or len(sk) != 4 * n + 9 or sk[-1] != 2 or b['Params'] not in ('SHA2_10_192', 'SHAKE256_10_256') \
                or b['Params'] in signed:
            continue
        signed.add(b['Params'])
        # Botan's private key: public key, idx (4), SK_PRF, SK_SEED, derivation byte; ours: xmss.h
        oid, root, seed = sk[:4], sk[4:4 + n], sk[4 + n:4 + 2 * n]
        idx, prf, sks = sk[4 + 2 * n:8 + 2 * n], sk[8 + 2 * n:8 + 3 * n], sk[8 + 3 * n:8 + 4 * n]
        out.append('XSG %d %s %s %s' % (pid(b['Params']), (oid + idx + sks + prf + root + seed).hex(), h(b['Msg']),
                                       b['Signature']))
    seen = set()
    for name, ok in (('xmss_verify.vec', 1), ('xmss_invalid.vec', 0)):
        for b in botan_blocks(os.path.join(botan, name)):
            if (b['Params'], ok) in seen:
                continue
            seen.add((b['Params'], ok))
            out.append('XSV %d %s %s %s %d' % (pid(b['Params']), b['PublicKey'], h(b['Msg']),
                                              b.get('Signature', b.get('InvalidSignature')), ok))
    sys.path.insert(0, HERE)
    import xmss_ref
    rnd = random.Random(20261217)
    for func, n, ht, d, param, idx in ((0, 32, 20, 4, 0x102, 1), (2, 24, 40, 8, 0x135, (1 << 40) - 1)):
        p = xmss_ref.P(func, n, ht, d)
        seed = bytes(rnd.getrandbits(8) for _ in range(3 * n))
        msg = bytes(rnd.getrandbits(8) for _ in range(rnd.randrange(1, 100)))
        pk, sk = xmss_ref.keypair(p, param & 0xff, seed)
        sig = xmss_ref.sign(p, sk, msg, idx)
        skx = sk[:4] + idx.to_bytes(p.idxb, 'big') + sk[4 + p.idxb:]
        out.append('XKG %d %s %s' % (param, seed.hex(), pk.hex()))
        out.append('XSG %d %s %s %s' % (param, skx.hex(), msg.hex(), sig.hex()))
        out.append('XSV %d %s %s %s 1' % (param, pk.hex(), msg.hex(), sig.hex()))
    return out


def openssl_lines():
    try:
        from cryptography.hazmat.primitives.asymmetric import mldsa, mlkem
        from cryptography.hazmat.primitives import serialization as ser
    except ImportError:
        sys.stderr.write('mk_pqc_vectors: the package "cryptography" has no ML-KEM or ML-DSA - vendored vectors only\n')
        return []
    rnd = random.Random(20261217)
    raw = (ser.Encoding.Raw, ser.PublicFormat.Raw)
    out = []
    for p, cls in ((768, mlkem.MLKEM768PrivateKey), (1024, mlkem.MLKEM1024PrivateKey)):
        for _ in range(8):
            seed = os.urandom(64)
            k = cls.from_seed_bytes(seed)
            ek = k.public_key().public_bytes(*raw)
            a, b = k.public_key().encapsulate()
            ss, ct = (a, b) if len(a) == 32 else (b, a)
            assert k.decapsulate(ct) == ss
            out.append('KX %d %s %s %s %s' % (p, seed.hex(), ek.hex(), ct.hex(), ss.hex()))
    for p, cls in ((44, mldsa.MLDSA44PrivateKey), (65, mldsa.MLDSA65PrivateKey), (87, mldsa.MLDSA87PrivateKey)):
        for _ in range(8):
            seed = os.urandom(32)
            k = cls.from_seed_bytes(seed)
            msg = os.urandom(rnd.randrange(0, 300))
            ctx = os.urandom(rnd.choice([0, 1, 17, 255]))
            sig = k.sign(msg, ctx)
            out.append('DX %d %s %s %s %s %s' % (p, seed.hex(), k.public_key().public_bytes(*raw).hex(), hx(msg), hx(ctx),
                                                sig.hex()))
    sys.stderr.write('mk_pqc_vectors: %d cross-checks with OpenSSL (ML-KEM-768/1024, ML-DSA-44/65/87)\n' % len(out))
    return out


def main():
    if len(sys.argv) == 6 and sys.argv[1] == '--vendor':
        acvp_root, ossl, hsigs, botan = sys.argv[2:]
        out = kem_lines(acvp_root) + dsa_lines(acvp_root) + slh_lines(acvp_root) + \
            lms_lines(acvp_root, ossl, hsigs) + xmss_lines(botan)
        with gzip.GzipFile(VENDORED, 'wb', mtime=0) as f:
            f.write(('\n'.join(out) + '\n').encode())
        sys.stderr.write('mk_pqc_vectors: %d lines written to %s\n' % (len(out), VENDORED))
    elif len(sys.argv) == 1:
        with gzip.open(VENDORED, 'rt') as f:
            sys.stdout.write(f.read())
        lines = openssl_lines()
        if lines:
            sys.stdout.write('\n'.join(lines) + '\n')
    else:
        sys.stderr.write('usage: mk_pqc_vectors.py [--vendor ACVP OSSL HSIGS BOTAN]\n')
        sys.exit(2)


if __name__ == '__main__':
    main()
