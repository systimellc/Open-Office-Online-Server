#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# The vectors rng_test checks the Hash_DRBG (drbg.c) against: NIST's ACVP
# vectors of Hash_DRBG for the six hash functions drbg.h offers, with and
# without prediction resistance - all 180 of them, vendored in
# rng_vectors.txt.gz.
#
#   python3 -I mk_rng_vectors.py > build/rng_vectors.txt
#        the vendored vectors (what make check runs)
#   python3 -I mk_rng_vectors.py --vendor ACVP
#        rewrites rng_vectors.txt.gz from ACVP-Server's json-files
#        directory (hashDRBG-1.0); only data is read
#
# A line:  GD <hash> <pr> <bytes> <entropy> <nonce> <perso> <steps> <out>
#   hash: HASH$K_ value; pr: 1 if every generate is preceded by a reseed
#   with the step's entropy (prediction resistance, SP 800-90A 9.3.1);
#   steps: R:<entropy>:<addin> (a reseed) or G:<entropy>:<addin> (a
#   generate), joined by commas; out: what the last generate returns.
#   An empty field is "-".

import gzip
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
VENDORED = os.path.join(HERE, 'rng_vectors.txt.gz')
MODES = {'SHA2-224': 4, 'SHA2-256': 5, 'SHA2-384': 6, 'SHA2-512': 7, 'SHA2-512/224': 8, 'SHA2-512/256': 9}


def h(s):
    return s if s else '-'


def main():
    if len(sys.argv) == 3 and sys.argv[1] == '--vendor':
        with open(os.path.join(sys.argv[2], 'hashDRBG-1.0', 'internalProjection.json')) as f:
            groups = json.load(f)['testGroups']
        out = []
        for g in groups:
            if g['mode'] not in MODES:
                continue
            for t in g['tests']:
                steps = ','.join('%s:%s:%s' % ('R' if o['intendedUse'] == 'reSeed' else 'G', h(o.get('entropyInput', '')),
                                               h(o.get('additionalInput', ''))) for o in t['otherInput'])
                out.append('GD %d %d %d %s %s %s %s %s' % (MODES[g['mode']], 1 if g['predResistance'] else 0,
                                                          g['returnedBitsLen'] // 8, h(t['entropyInput']), h(t['nonce']),
                                                          h(t['persoString']), steps, t['returnedBits']))
        with gzip.GzipFile(VENDORED, 'wb', mtime=0) as f:
            f.write(('\n'.join(out) + '\n').encode())
        sys.stderr.write('mk_rng_vectors: %d lines written to %s\n' % (len(out), VENDORED))
    elif len(sys.argv) == 1:
        with gzip.open(VENDORED, 'rt') as f:
            sys.stdout.write(f.read())
    else:
        sys.stderr.write('usage: mk_rng_vectors.py [--vendor ACVP-json-files]\n')
        sys.exit(2)


if __name__ == '__main__':
    main()
