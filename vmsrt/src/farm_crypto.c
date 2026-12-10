/*
 * Copyright (C) Bruli, 2026
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see
 * <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/*
 * farm_crypto.c - the cryptography of the farm's links: SHA-256 (FIPS
 * 180-4), HMAC-SHA256 (RFC 2104), HKDF (RFC 5869) and the AEAD
 * ChaCha20-Poly1305 (RFC 8439).
 *
 * Why these, and why here: the servers of a farm are workgroup servers -
 * no domain, no Kerberos - so they prove to each other that they belong
 * to the farm with the farm key, a secret all of them hold, and every
 * message between them is encrypted and authenticated with keys derived
 * from it for that one connection. The lock manager's messages carry
 * resource names and value blocks; what the WOPI server exchanges over the
 * same links (sessions, their access tokens) must not be readable on the
 * wire either.
 * ChaCha20-Poly1305 needs no hardware support and no tables (so no
 * cache-timing side channel), its RFC has test vectors for every part
 * (test/vrt_farm_test.c checks them), and it is small enough to be read in
 * full. The same code runs on Windows and Linux: one implementation to
 * review instead of two system libraries with different interfaces.
 *
 * Every multi-byte value is read and written byte by byte, little-endian
 * (big-endian for SHA-256): no word access to a buffer that may not be
 * aligned. Secrets on the stack are overwritten before a function returns.
 * Tags are compared in constant time.
 */
#include "vrt_int.h"
#include "vrt_farm.h"

/*
* Function: ld32le
*
* Description: The 32-bit value at p, little-endian, read byte by byte.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          unsigned char *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t ld32le(const unsigned char *p)
{
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

/*
* Function: st32le
*
* Description: Writes v at p, little-endian, byte by byte.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          unsigned char *  -               OUT
*       v          uint32_t         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
static void st32le(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char) v;
    p[1] = (unsigned char) (v >> 8);
    p[2] = (unsigned char) (v >> 16);
    p[3] = (unsigned char) (v >> 24);
}

/*
* Function: wipe
*
* Description: Overwrites n bytes at p with zeros through a volatile pointer,
*              so that the compiler cannot leave the write out as a store to
*              dead memory: what a key was must not stay on the stack.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          void *    -               IN/OUT
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
static void wipe(void *p, size_t n)
{
    volatile unsigned char *b = (volatile unsigned char *) p;
    while (n--) *b++ = 0;
}

/* ---- SHA-256 ------------------------------------------------------------ */

static const uint32_t K256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

/*
* Function: sha256_block
*
* Description: One compression of SHA-256: the 64 bytes at p into the state of
*              c (FIPS 180-4, 6.2.2). The words are read big-endian, byte by
*              byte.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       c          vrt$$sha256 *    -               IN/OUT
*       p          unsigned char *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
static void sha256_block(vrt$$sha256 *c, const unsigned char *p)
{
    uint32_t w[64], a, b, d, e, f, g, h, cc, t1, t2;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = ((uint32_t) p[4 * i] << 24) | ((uint32_t) p[4 * i + 1] << 16) | ((uint32_t) p[4 * i + 2] << 8) |
               (uint32_t) p[4 * i + 3];
    for (i = 16; i < 64; i++) {
        uint32_t s0 = ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3];
    e = c->h[4]; f = c->h[5]; g = c->h[6]; h = c->h[7];
    for (i = 0; i < 64; i++) {
        t1 = h + (ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        t2 = (ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22)) + ((a & b) ^ (a & cc) ^ (b & cc));
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
    wipe(w, sizeof w);
}

/*
* Function: vrt$$sha256_init
*
* Description: Starts a SHA-256 hash in c (the initial hash value of FIPS
*              180-4, 5.3.3).
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       c          vrt$$sha256 *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$sha256_init(vrt$$sha256 *c)
{
    static const uint32_t iv[8] = { 0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u };
    vrt$$move(c->h, iv, sizeof iv);
    c->len = 0;
    c->n = 0;
}

/*
* Function: vrt$$sha256_add
*
* Description: Adds n bytes at p to the hash in c, a block at a time; a partial
*              block waits in c->buf for the next bytes.
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       c          vrt$$sha256 *  -               OUT
*       p          void *         const           IN
*       n          size_t         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$sha256_add(vrt$$sha256 *c, const void *p, size_t n)
{
    const unsigned char *b = (const unsigned char *) p;
    c->len += (uint64_t) n;
    while (n) {
        size_t k = 64 - c->n;
        if (k > n) k = n;
        vrt$$move(c->buf + c->n, b, k);
        c->n += (unsigned int) k;
        b += k;
        n -= k;
        if (c->n == 64) {
            sha256_block(c, c->buf);
            c->n = 0;
        }
    }
}

/*
* Function: vrt$$sha256_end
*
* Description: Finishes the hash in c - the padding with its length in bits -
*              and writes the 32-byte digest to out, big-endian. c is wiped.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       c          vrt$$sha256 *      -               IN/OUT
*       out        unsigned char[32]  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$sha256_end(vrt$$sha256 *c, unsigned char out[32])
{
    uint64_t bits = c->len * 8u;
    unsigned char pad = 0x80, z = 0, l[8];
    int i;
    vrt$$sha256_add(c, &pad, 1);
    while (c->n != 56) vrt$$sha256_add(c, &z, 1);
    for (i = 0; i < 8; i++) l[i] = (unsigned char) (bits >> (56 - 8 * i));
    vrt$$sha256_add(c, l, 8);
    for (i = 0; i < 8; i++) {
        out[4 * i] = (unsigned char) (c->h[i] >> 24);
        out[4 * i + 1] = (unsigned char) (c->h[i] >> 16);
        out[4 * i + 2] = (unsigned char) (c->h[i] >> 8);
        out[4 * i + 3] = (unsigned char) c->h[i];
    }
    wipe(c, sizeof *c);
}

/*
* Function: vrt$$hmac_sha256
*
* Description: HMAC-SHA256 (RFC 2104) of the message m (mlen bytes) with the
*              key k (klen bytes; a key longer than a block is hashed first)
*              into out.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       k          void *             const           IN
*       klen       size_t             -               IN
*       m          void *             const           IN
*       mlen       size_t             -               IN
*       out        unsigned char[32]  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$hmac_sha256(const void *k, size_t klen, const void *m, size_t mlen, unsigned char out[32])
{
    unsigned char key[64], pad[64], inner[32];
    vrt$$sha256 c;
    int i;
    vrt$$fill(key, 0, sizeof key);
    if (klen > 64) {
        vrt$$sha256_init(&c);
        vrt$$sha256_add(&c, k, klen);
        vrt$$sha256_end(&c, key);
    } else if (klen) {
        vrt$$move(key, k, klen);
    }
    for (i = 0; i < 64; i++) pad[i] = (unsigned char) (key[i] ^ 0x36);
    vrt$$sha256_init(&c);
    vrt$$sha256_add(&c, pad, 64);
    vrt$$sha256_add(&c, m, mlen);
    vrt$$sha256_end(&c, inner);
    for (i = 0; i < 64; i++) pad[i] = (unsigned char) (key[i] ^ 0x5c);
    vrt$$sha256_init(&c);
    vrt$$sha256_add(&c, pad, 64);
    vrt$$sha256_add(&c, inner, 32);
    vrt$$sha256_end(&c, out);
    wipe(key, sizeof key);
    wipe(pad, sizeof pad);
    wipe(inner, sizeof inner);
}

/*
* Function: vrt$$hkdf_sha256
*
* Description: HKDF with SHA-256 (RFC 5869): extract a pseudorandom key from
*              the input key ikm with salt, expand it with info into olen bytes
*              at out (at most 255 blocks of 32 bytes).
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       ikm        void *           const           IN
*       ilen       size_t           -               IN
*       salt       void *           const           IN
*       slen       size_t           -               IN
*       info       void *           const           IN
*       nlen       size_t           -               IN
*       out        unsigned char *  -               IN/OUT
*       olen       size_t           -               IN
*
* Side effects: Changes buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$hkdf_sha256(const void *ikm, size_t ilen, const void *salt, size_t slen, const void *info, size_t nlen,
                     unsigned char *out, size_t olen)
{
    unsigned char prk[32], t[32], buf[32 + 256 + 1];
    size_t done = 0, tl = 0;
    unsigned char i = 1;
    if (olen > 255u * 32u || nlen > 256) return 0;
    vrt$$hmac_sha256(salt, slen, ikm, ilen, prk);
    while (done < olen) {
        size_t k;
        if (tl) vrt$$move(buf, t, tl);
        if (nlen) vrt$$move(buf + tl, info, nlen);
        buf[tl + nlen] = i++;
        vrt$$hmac_sha256(prk, 32, buf, tl + nlen + 1, t);
        tl = 32;
        k = olen - done < 32 ? olen - done : 32;
        vrt$$move(out + done, t, k);
        done += k;
    }
    wipe(prk, sizeof prk);
    wipe(t, sizeof t);
    wipe(buf, sizeof buf);
    return 1;
}

/* ---- ChaCha20 ----------------------------------------------------------- */

#define ROL32(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define QR(a, b, c, d) \
    a += b; d ^= a; d = ROL32(d, 16); \
    c += d; b ^= c; b = ROL32(b, 12); \
    a += b; d ^= a; d = ROL32(d, 8);  \
    c += d; b ^= c; b = ROL32(b, 7)

/*
* Function: chacha20_block
*
* Description: The ChaCha20 block function (RFC 8439, 2.3): 64 bytes of key
*              stream for the key, the block counter and the 96-bit nonce,
*              written to out.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       key        unsigned char[32]  const           IN
*       counter    uint32_t           -               IN
*       nonce      unsigned char[12]  const           IN
*       out        unsigned char[64]  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
static void chacha20_block(const unsigned char key[32], uint32_t counter, const unsigned char nonce[12],
                           unsigned char out[64])
{
    uint32_t s[16], x[16];
    int i;
    s[0] = 0x61707865u; s[1] = 0x3320646eu; s[2] = 0x79622d32u; s[3] = 0x6b206574u;
    for (i = 0; i < 8; i++) s[4 + i] = ld32le(key + 4 * i);
    s[12] = counter;
    for (i = 0; i < 3; i++) s[13 + i] = ld32le(nonce + 4 * i);
    for (i = 0; i < 16; i++) x[i] = s[i];
    for (i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8], x[12]);
        QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]);
        QR(x[3], x[4], x[9], x[14]);
    }
    for (i = 0; i < 16; i++) st32le(out + 4 * i, x[i] + s[i]);
    wipe(s, sizeof s);
    wipe(x, sizeof x);
}

/*
* Function: vrt$$chacha20
*
* Description: Encrypts (or decrypts: the same operation) n bytes from in to
*              out with the ChaCha20 key stream that starts at block counter
*              (RFC 8439, 2.4). in and out may be the same buffer.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       key        unsigned char[32]  const           IN
*       counter    uint32_t           -               IN
*       nonce      unsigned char[12]  const           IN
*       in         unsigned char *    const           IN
*       out        unsigned char *    -               OUT
*       n          size_t             -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$chacha20(const unsigned char key[32], uint32_t counter, const unsigned char nonce[12],
                   const unsigned char *in, unsigned char *out, size_t n)
{
    unsigned char ks[64];
    while (n) {
        size_t k = n < 64 ? n : 64, i;
        chacha20_block(key, counter++, nonce, ks);
        for (i = 0; i < k; i++) out[i] = (unsigned char) (in[i] ^ ks[i]);
        in += k;
        out += k;
        n -= k;
    }
    wipe(ks, sizeof ks);
}

/* ---- Poly1305 ----------------------------------------------------------- */
/*
 * The accumulator in five limbs of 26 bits (the "donna" representation):
 * every product of two limbs fits in 64 bits with room for the sums, so
 * no 128-bit arithmetic is needed and the code is the same for every
 * compiler.
 */
typedef struct {
    uint32_t r[5], h[5], pad[4];
    unsigned char buf[16];
    size_t n;
} poly1305;

/*
* Function: poly_init
*
* Description: Starts a Poly1305 authenticator with the one-time key key: r
*              clamped as RFC 8439 2.5 requires, s kept as pad.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       p          poly1305 *         -               OUT
*       key        unsigned char[32]  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_init(poly1305 *p, const unsigned char key[32])
{
    p->r[0] = ld32le(key) & 0x3ffffffu;
    p->r[1] = (ld32le(key + 3) >> 2) & 0x3ffff03u;
    p->r[2] = (ld32le(key + 6) >> 4) & 0x3ffc0ffu;
    p->r[3] = (ld32le(key + 9) >> 6) & 0x3f03fffu;
    p->r[4] = (ld32le(key + 12) >> 8) & 0x00fffffu;
    p->h[0] = p->h[1] = p->h[2] = p->h[3] = p->h[4] = 0;
    p->pad[0] = ld32le(key + 16);
    p->pad[1] = ld32le(key + 20);
    p->pad[2] = ld32le(key + 24);
    p->pad[3] = ld32le(key + 28);
    p->n = 0;
}

/*
* Function: poly_blocks
*
* Description: Adds the 16-byte blocks at m (n bytes, a multiple of 16) to the
*              accumulator and multiplies by r modulo 2^130 - 5. hibit is 2^24
*              in the top limb for a full block (the 1 appended to each block),
*              0 for the final block, which carries its own 1 byte.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          poly1305 *       -               IN/OUT
*       m          unsigned char *  const           IN
*       n          size_t           -               IN
*       hibit      uint32_t         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_blocks(poly1305 *p, const unsigned char *m, size_t n, uint32_t hibit)
{
    uint32_t r0 = p->r[0], r1 = p->r[1], r2 = p->r[2], r3 = p->r[3], r4 = p->r[4];
    uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4];
    while (n >= 16) {
        uint64_t d0, d1, d2, d3, d4;
        uint32_t c;
        h0 += ld32le(m) & 0x3ffffffu;
        h1 += (ld32le(m + 3) >> 2) & 0x3ffffffu;
        h2 += (ld32le(m + 6) >> 4) & 0x3ffffffu;
        h3 += (ld32le(m + 9) >> 6) & 0x3ffffffu;
        h4 += (ld32le(m + 12) >> 8) | hibit;
        d0 = (uint64_t) h0 * r0 + (uint64_t) h1 * s4 + (uint64_t) h2 * s3 + (uint64_t) h3 * s2 + (uint64_t) h4 * s1;
        d1 = (uint64_t) h0 * r1 + (uint64_t) h1 * r0 + (uint64_t) h2 * s4 + (uint64_t) h3 * s3 + (uint64_t) h4 * s2;
        d2 = (uint64_t) h0 * r2 + (uint64_t) h1 * r1 + (uint64_t) h2 * r0 + (uint64_t) h3 * s4 + (uint64_t) h4 * s3;
        d3 = (uint64_t) h0 * r3 + (uint64_t) h1 * r2 + (uint64_t) h2 * r1 + (uint64_t) h3 * r0 + (uint64_t) h4 * s4;
        d4 = (uint64_t) h0 * r4 + (uint64_t) h1 * r3 + (uint64_t) h2 * r2 + (uint64_t) h3 * r1 + (uint64_t) h4 * r0;
        c = (uint32_t) (d0 >> 26); h0 = (uint32_t) d0 & 0x3ffffffu;
        d1 += c; c = (uint32_t) (d1 >> 26); h1 = (uint32_t) d1 & 0x3ffffffu;
        d2 += c; c = (uint32_t) (d2 >> 26); h2 = (uint32_t) d2 & 0x3ffffffu;
        d3 += c; c = (uint32_t) (d3 >> 26); h3 = (uint32_t) d3 & 0x3ffffffu;
        d4 += c; c = (uint32_t) (d4 >> 26); h4 = (uint32_t) d4 & 0x3ffffffu;
        h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffffu;
        h1 += c;
        m += 16;
        n -= 16;
    }
    p->h[0] = h0; p->h[1] = h1; p->h[2] = h2; p->h[3] = h3; p->h[4] = h4;
}

/*
* Function: poly_add
*
* Description: Adds n bytes at m to the authenticator; a partial block waits in
*              p->buf.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          poly1305 *       -               IN/OUT
*       m          unsigned char *  const           IN
*       n          size_t           -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_add(poly1305 *p, const unsigned char *m, size_t n)
{
    if (p->n) {
        size_t k = 16 - p->n;
        if (k > n) k = n;
        vrt$$move(p->buf + p->n, m, k);
        p->n += k;
        m += k;
        n -= k;
        if (p->n < 16) return;
        poly_blocks(p, p->buf, 16, 1u << 24);
        p->n = 0;
    }
    if (n >= 16) {
        size_t full = n & ~(size_t) 15;
        poly_blocks(p, m, full, 1u << 24);
        m += full;
        n -= full;
    }
    if (n) {
        vrt$$move(p->buf, m, n);
        p->n = n;
    }
}

/*
* Function: poly_pad16
*
* Description: Zero bytes up to the next multiple of 16 (the padding the AEAD
*              construction of RFC 8439 2.8 puts after the associated data and
*              after the ciphertext).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       p          poly1305 *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_pad16(poly1305 *p)
{
    static const unsigned char z[16] = { 0 };
    if (p->n) poly_add(p, z, 16 - p->n);
}

/*
* Function: poly_end
*
* Description: Finishes the authenticator: the last partial block, the full
*              reduction modulo 2^130 - 5 and the addition of s, into the
*              16-byte tag. p is wiped.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       p          poly1305 *         -               IN/OUT
*       tag        unsigned char[16]  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_end(poly1305 *p, unsigned char tag[16])
{
    uint32_t h0, h1, h2, h3, h4, c, g0, g1, g2, g3, g4, mask;
    uint64_t f;
    if (p->n) {
        size_t i = p->n;
        p->buf[i++] = 1;
        while (i < 16) p->buf[i++] = 0;
        poly_blocks(p, p->buf, 16, 0);
    }
    h0 = p->h[0]; h1 = p->h[1]; h2 = p->h[2]; h3 = p->h[3]; h4 = p->h[4];
    c = h1 >> 26; h1 &= 0x3ffffffu;
    h2 += c; c = h2 >> 26; h2 &= 0x3ffffffu;
    h3 += c; c = h3 >> 26; h3 &= 0x3ffffffu;
    h4 += c; c = h4 >> 26; h4 &= 0x3ffffffu;
    h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffffu;
    h1 += c;
    /* h - p: taken where it does not go below zero, chosen without a branch */
    g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffffu;
    g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffffu;
    g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffffu;
    g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffffu;
    g4 = h4 + c - (1u << 26);
    mask = (g4 >> 31) - 1;
    g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0; h1 = (h1 & mask) | g1; h2 = (h2 & mask) | g2;
    h3 = (h3 & mask) | g3; h4 = (h4 & mask) | g4;
    h0 = (h0 | (h1 << 26)) & 0xffffffffu;
    h1 = ((h1 >> 6) | (h2 << 20)) & 0xffffffffu;
    h2 = ((h2 >> 12) | (h3 << 14)) & 0xffffffffu;
    h3 = ((h3 >> 18) | (h4 << 8)) & 0xffffffffu;
    f = (uint64_t) h0 + p->pad[0]; h0 = (uint32_t) f;
    f = (uint64_t) h1 + p->pad[1] + (f >> 32); h1 = (uint32_t) f;
    f = (uint64_t) h2 + p->pad[2] + (f >> 32); h2 = (uint32_t) f;
    f = (uint64_t) h3 + p->pad[3] + (f >> 32); h3 = (uint32_t) f;
    st32le(tag, h0);
    st32le(tag + 4, h1);
    st32le(tag + 8, h2);
    st32le(tag + 12, h3);
    wipe(p, sizeof *p);
}

/*
* Function: vrt$$poly1305
*
* Description: The Poly1305 tag (RFC 8439, 2.5) of n bytes at m with the
*              one-time key key - for the known-answer test; the AEAD below
*              uses the parts.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       key        unsigned char[32]  const           IN
*       m          unsigned char *    const           IN
*       n          size_t             -               IN
*       tag        unsigned char[16]  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$poly1305(const unsigned char key[32], const unsigned char *m, size_t n, unsigned char tag[16])
{
    poly1305 p;
    poly_init(&p, key);
    poly_add(&p, m, n);
    poly_end(&p, tag);
}

/*
* Function: aead_tag
*
* Description: The tag of the AEAD construction (RFC 8439, 2.8): Poly1305 with
*              the one-time key from block 0 of the key stream over the
*              associated data, the ciphertext, each padded to 16 bytes, and
*              both lengths as 64-bit little-endian numbers.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       key        unsigned char[32]  const           IN
*       nonce      unsigned char[12]  const           IN
*       aad        unsigned char *    const           IN
*       alen       size_t             -               IN
*       ct         unsigned char *    const           IN
*       n          size_t             -               IN
*       tag        unsigned char[16]  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
static void aead_tag(const unsigned char key[32], const unsigned char nonce[12], const unsigned char *aad,
                     size_t alen, const unsigned char *ct, size_t n, unsigned char tag[16])
{
    unsigned char otk[64], lens[16];
    poly1305 p;
    uint64_t a = alen, c = n;
    int i;
    chacha20_block(key, 0, nonce, otk);
    poly_init(&p, otk);
    poly_add(&p, aad, alen);
    poly_pad16(&p);
    poly_add(&p, ct, n);
    poly_pad16(&p);
    for (i = 0; i < 8; i++) {
        lens[i] = (unsigned char) (a >> (8 * i));
        lens[8 + i] = (unsigned char) (c >> (8 * i));
    }
    poly_add(&p, lens, 16);
    poly_end(&p, tag);
    wipe(otk, sizeof otk);
}

/*
* Function: vrt$$aead_seal
*
* Description: ChaCha20-Poly1305 encryption (RFC 8439, 2.8): n bytes of pt to
*              ct (may be the same buffer), the 16-byte tag over the associated
*              data aad and the ciphertext to tag.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       key        unsigned char[32]  const           IN
*       nonce      unsigned char[12]  const           IN
*       aad        unsigned char *    const           IN
*       alen       size_t             -               IN
*       pt         unsigned char *    const           IN
*       ct         unsigned char *    -               OUT
*       n          size_t             -               IN
*       tag        unsigned char[16]  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$aead_seal(const unsigned char key[32], const unsigned char nonce[12], const unsigned char *aad,
                    size_t alen, const unsigned char *pt, unsigned char *ct, size_t n, unsigned char tag[16])
{
    vrt$$chacha20(key, 1, nonce, pt, ct, n);
    aead_tag(key, nonce, aad, alen, ct, n, tag);
}

/*
* Function: vrt$$aead_open
*
* Description: ChaCha20-Poly1305 decryption: checks the tag first, in constant
*              time, and decrypts n bytes of ct to pt only if it is right. 1 if
*              the message is authentic, 0 if not - then pt is not written.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       key        unsigned char[32]  const           IN
*       nonce      unsigned char[12]  const           IN
*       aad        unsigned char *    const           IN
*       alen       size_t             -               IN
*       ct         unsigned char *    const           IN
*       pt         unsigned char *    -               OUT
*       n          size_t             -               IN
*       tag        unsigned char[16]  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's links)
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$aead_open(const unsigned char key[32], const unsigned char nonce[12], const unsigned char *aad,
                   size_t alen, const unsigned char *ct, unsigned char *pt, size_t n, const unsigned char tag[16])
{
    unsigned char want[16];
    unsigned int diff = 0;
    int i;
    aead_tag(key, nonce, aad, alen, ct, n, want);
    for (i = 0; i < 16; i++) diff |= (unsigned int) (want[i] ^ tag[i]);
    wipe(want, sizeof want);
    if (diff) return 0;
    vrt$$chacha20(key, 1, nonce, ct, pt, n);
    return 1;
}
