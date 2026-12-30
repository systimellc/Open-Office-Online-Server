# Base library - vmsrt, the common modules and the cryptography

The library that the Open Office Online Server (the WOPI server) and the
mail client share. Both are written in C on vmsrt to the same coding
standards; what both need - the runtime, strings as descriptors, buffers,
URLs, JSON, text conversions, the cryptography - is here once, with the
tools that check the standards.

Licence: GPL-3.0-only (COPYING), as the programs that share it. vmsrt
alone is LGPL-2.1-or-later (vmsrt/COPYING.LESSER). Up to the server's
1.0.1870 the whole library was LGPL-2.1-or-later.

## Contents

```
vmsrt/            the runtime: zones, descriptors, STR$, LIB$MOVC5_64 ... (its own README)
src/common/       dsc  - descriptors, views, byte copies, control blocks, the fault report
                  text - UTF-8/UTF-16, URL and XML escaping, JSON text
                  buf  - the 64-bit string that grows
                  url  - URLs taken apart
                  json - JSON values
src/crypto/       cr.h     - the model: descriptors only, contexts as arrays, the crypto zone
                  cr_int.h - the access primitives: the only code that reads a data pointer
                  cr_ctx.c - the crypto zone, contexts, the choice of path, the self-test
                  hash     - MD4, MD5, SHA-1, SHA-224, SHA-256, SHA-384, SHA-512
                  hmac     - HMAC over any of them
                  kdf      - HKDF, PBKDF2, the TLS 1.2 PRF
                  aes      - AES-128/192/256 encryption and decryption: bitsliced, no tables
                  aes_x64  - AES, CBC and GHASH on AES-NI and PCLMULQDQ
                  gcm      - AES-GCM, one call per message
                  cbc      - AES-CBC and AES-CBC-CS3 (the CTS of Kerberos)
                  krb      - the encryption types of Kerberos (RFC 3962, RFC 8009, RFC 4757)
                  chacha   - ChaCha20, Poly1305, ChaCha20-Poly1305 (RFC 8439)
                  rc4      - RC4 in constant time, for NTLM and rc4-hmac
                  bn       - numbers modulo m up to 8192 bits in constant time
                  rsa      - RSA (RFC 8017): PKCS #1 v1.5 and PSS signatures, OAEP,
                             PKCS #1 v1.5 encryption with implicit rejection, blinding
                  sha3     - SHA3-224/256/384/512, SHAKE128, SHAKE256 (FIPS 202)
                  prehash  - the twelve pre-hash functions of ML-DSA and SLH-DSA
                  mlkem    - ML-KEM-512/768/1024 (FIPS 203)
                  mldsa    - ML-DSA-44/65/87 (FIPS 204)
                  slhdsa   - SLH-DSA, all twelve parameter sets (FIPS 205)
                  lms      - LMS and HSS (RFC 8554, SP 800-208)
                  xmss     - XMSS and XMSS^MT (RFC 8391, SP 800-208)
                  drbg     - Hash_DRBG (SP 800-90A) over SHA-2
                  health   - the health tests of a noise source (SP 800-90B, 4.4)
                  noise    - the CPU timing jitter source, its conditioning, RDSEED
entropyd/         the entropy daemon, our random number source (its own README)
test/             Makefile, crypto_test.c, mk_crypto_vectors.py, pqc_test.c,
                  mk_pqc_vectors.py with pqc_vectors.txt.gz and xmss_ref.py,
                  rng_test.c, mk_rng_vectors.py with rng_vectors.txt.gz,
                  rsa_test.c, mk_rsa_vectors.py with rsa_vectors.txt.gz,
                  ext_vectors.txt.gz (published vectors mk_crypto_vectors.py
                  vendors), ct_test.c (the constant-time check under Valgrind),
                  test_common.h, and the checks of the coding standards:
                  check_dsc.py, check_jumps.py, check_calls.py, and of the
                  cryptography's memory model: check_crypto_mem.py;
                  sign_test.py with sign_tool.py and sign_stubs.ps1 (the
                  signing script, run with a stand-in for signtool)
tools/            fnheader.py - the function headers and the descriptor checks
                  standards.py - how the checks read a program's settings
                  check-syms.ps1 - the symbol check after a Windows build
                  Sign-WopiFiles.ps1 - code signing of every program built,
                  the base's and the WOPI server's, all the files of a
                  call in one signtool process (the server's README,
                  "Code signing")
standards.json    the settings of the checks for this tree: where they look,
                  the fault report, the exceptions with their reasons
                  (a program that uses the library has its own)
Base.sln          Visual Studio 2022 (ClangCL): projects/base.vcxproj builds the library
                  as one static library, projects/entropyd.vcxproj the daemon;
                  projects/common.props holds the WOPI server's compiler settings
                  with the base's include directories
```

## Where it comes from

Taken from the WOPI server at commit `18bd5ace1f2808def4cf798018500c870bec802a`:
`vmsrt/` unchanged but for derived comments (below); `src/common/{dsc,text,buf,url,json}.{c,h}`,
`test/check_dsc.py`, `test/check_jumps.py`, `test/check_calls.py` and
`tools/fnheader.py` with the changes below. Everything in `src/crypto/` and
the tests of it are new.

Changes against that commit:

- **`dsc.h`, block ids in two ranges.** The list of control block ids held
  every type of the WOPI server. A shared header cannot: the mail client's
  types would have to go into it, and two programs counting from 1 would
  give two types the same id. The base keeps its own types (1 to 255:
  `url_t`, `json_val`, `buf`, and the ids the crypto contexts carry in
  their head arrays); a program numbers its
  own from `BLK$K_PROGRAM` (256) in a header of its own.
- **`dsc.h` / `dsc.c`, `dsc_bugcheck` and `PROGRAM_ERROR_IF`.** The fault
  report knew invalid descriptors and invalid control blocks. A broken
  invariant of other kinds - an algorithm id no table knows, an output of
  the wrong size - had no report; now it has one in the same form
  (`%DSC-F-BUGCHECK, program error at file:line: why`, the stack, the end
  of the process).
- **`dsc.c`, `zfree`** ended a block with `LIB$FREE_VM` and dropped its
  status: a double free (`LIB$_MEMALRFRE`), an overrun the zone found
  (`LIB$_BADTAGVAL`) or a pointer that is no block went on unreported
  unless `VRT_VM_CHECK=abort` was set. It now ends the process with
  `%DSC-F-BUGCHECK` - the handled program error the coding standards
  forbid. The WOPI server gets this with the library; a double free or
  overrun it has today would now stop it instead of passing.
- **`dsc.h`, its opening paragraph** says that the file belongs to the
  shared library. Its examples, and those of the other modules, still come
  from the WOPI server, where they were written; they are true there and
  the rules are the same for the mail client. They are rewritten as each
  module is next changed.
- **`tools/fnheader.py`** looks at `src/common` and `src/crypto`, and
  takes a check already written as `DSC_IN_OPT` / `DSC64_IN_OPT` /
  `BLK_IN_OPT` as the interface's statement that NULL is allowed: the
  callers that pass NULL are in the programs, outside this tree, and
  `--write` must not tighten such a check into one that would stop them.
  It also follows calls into the static functions of headers (the
  `static inline` primitives of `cr_int.h`, and vmsrt's in its internal
  headers): they belong to every file that includes them. Before, such a
  call ended the analysis, so a view made by `cr_view64` into a parameter
  was taken for an input and given a check, and the side effects of
  vmsrt's condition-variable wrappers were missing. `--write` therefore
  regenerated the "Side effects" lines of some functions of
  `vmsrt/src/farm.c`, `farm_lock.c` and `farm_net.c` ("signals events or
  other threads", which they do) - comments only, no code.
- **`test/check_dsc.py` and `test/check_jumps.py`** look at the base's
  directories, the entropy daemon's sources included. `check_jumps.py`
  holds every source of `src/crypto` and of `entropyd/src` to the whole
  of rule 17 (no early return, no break out of a loop, no continue).
  (Their lists of directories and exceptions have since moved into a
  configuration of each program, standards.json - below, "The WOPI server
  takes the library over".)
- **`test/check_calls.py`** takes `--extra`, a program's further allowed
  calls of the C library, each with its reason - the entropy daemon's
  system calls (`entropyd/calls.txt`); a name without a reason is
  refused.

## Program errors and data errors

The rule both programs follow, and the one that decides every interface
here: **a program error is never handled - it ends the process with a
report; only data errors are handled.**

- A **program error** is a fault in the code that calls: an invalid
  descriptor (`%DSC-F-BADDSC`), a control block that was never made, was
  overwritten or has been finished (`%DSC-F-BADBLK`), a broken invariant
  (`%DSC-F-BUGCHECK`), a segmentation fault (`%DSC-F-ACCVIO`). Nothing
  the function could return would make the result right, and going on
  acts on memory nobody can vouch for. The report names the place and the
  call stack, and the process stops - with a dump where the system keeps
  one. The report has ten seconds for that. Its lines go to an output the
  program has set - a log, a note for another process -, and that output
  may wait for something the faulting thread holds; a process that has
  found itself in a state its code cannot be in must not go on running in
  it for the sake of its report. After ten seconds
  `%DSC-F-NOREPORT, a fault report was not written within ten seconds ...`
  goes to the standard error stream and the process is ended without the
  rest (`report_begin` in `dsc.c`; `dsc.h`, at `dsc_fatal_fn`, has what
  an output has to bear in mind).
- A **data error** is input that is not what it should be: from a server,
  a sender, a file. It is returned as a status, and the caller decides what
  it costs (one item unreadable, one connection closed) - never the
  process.

In the cryptography this means: a hash or MAC has no data error at all
(every byte string has a digest), so every wrong use is a program error -
an unknown algorithm id, a context used after its `_free`, a digest string
of the wrong length, a MAC truncated beyond what RFC 2104 allows. Mapping
an identifier from outside (a certificate's signature algorithm, a CMS
digest algorithm) onto a `HASH$K_` id is the parser's job, and an unknown
one is a data error there. The ciphers have data errors of their own,
each returned as a status: `CR$_BADTAG` for a tag, MAC or checksum that
does not match (compared in constant time), `CR$_BADLEN` for a ciphertext
of a length its mode cannot produce - CBC not in whole blocks, CTS
shorter than a block, a Kerberos message shorter than its confounder and
MAC. The length is a data error, not a program error, because the sender
chose it, and the decrypting routine is the first place that knows which
lengths are possible. The public-key schemes add three: `CR$_BADKEY` for
a key that fails the checks its standard prescribes (an ML-KEM key with a
coefficient not below q, a public key of the wrong length or of unknown
types; an rc4-hmac password that is not UTF-8, which its string-to-key
cannot turn into the UTF-16 RFC 4757 hashes; an RSA key whose parts do
not fit together), `CR$_BADSIG` for a signature that does not verify,
malformed ones included, and `CR$_KEYUSED` for a stateful hash-based
private key (LMS, HSS, XMSS) whose one-time keys are all used - read
from the program's store, so data, not a mistake in the program. The
random source adds two:
`CR$_RESEED` when a Hash_DRBG has served its reseed interval (no output;
the caller reseeds), and `CR$_NOISEFAIL` when a noise source fails its
health tests - the machine misbehaving, not the code; nothing it gave
since its last good window is used (fail closed). RSA adds
`CR$_DECRYPT`, for a ciphertext not below n and an OAEP ciphertext that
does not decrypt - one status for every way it fails; its PKCS #1 v1.5
decryption has none (the implicit rejection). Its fault check is the one
failure of the machine that is not data: a private operation whose result
does not come back by e ends the process, as a program error does. Later
parts will add a malformed certificate.

## The cryptography

Written from the published standards (FIPS, NIST SP 800, RFC), not taken
from another library; the standard and its section are named at every
function.

### Descriptors, arrays, and the crypto zone

`src/crypto/cr.h` has the whole model; in short:

- **No pointer is passed.** Every parameter of every function of the
  cryptography - public or internal - is a descriptor passed by reference
  (`struct dsc$descriptor *`, `struct dsc64$descriptor *`,
  `struct dsc$descriptor_a *`) or a plain number by value (an algorithm
  id, an iteration count, a flag word).
- **No structure.** A context is a set of typed arrays - bytes, longwords,
  quadwords, and quadword matrices for the bit planes and round keys of
  AES - each with its own contiguous array descriptor (`DSC$K_CLASS_A`;
  matrices with Blocks 2 and 3, both dimensions checked). The caller holds
  one descriptor per context, an array descriptor of dtype `DSC` whose
  elements are the descriptors of the context's arrays; it is declared
  with `CR$CONTEXT(name)` and passed by reference. Non-contiguous
  descriptors (`CLASS_NCA`) are not used: every array here is contiguous,
  and strides would only add a way to get an address wrong.
- **Every access is checked.** The access primitives of `cr_int.h` are the
  only code that reads the data pointer of a descriptor; each checks the
  descriptor and the index or byte range against the array's own size
  first. `cr_ctx.c` builds the descriptors; `aes_x64.c` is the only file
  that receives an address (through `cr_addr`/`cr_daddr`, after the check)
  and hands it to the processor's instructions.
- **Every context lives in the crypto zone** ("CRYPTO", created by
  `cr_init`), in one block with its descriptors: a keyed header and
  trailer, a guard page behind each area, no execute permission, zeros on
  the way in and out. The functions keep only scalars and descriptors on
  the stack - no array, so no stack buffer an index could run past.
- **One owner.** `x_new(&ctx, ...)` wants an empty descriptor; `x_free(&ctx)`
  wipes the context, gives it back and empties the descriptor. Every call
  checks the descriptor and the context's head array (type, array count,
  and a check value made of the block's own address) first. Use after
  free and double free - through the owner or a copy of the descriptor - a
  caller's memory described as a context, even holding a copy of a real
  one, and an index outside an array in either dimension all end the
  process with `%DSC-F-BUGCHECK`.
- **Every one of these rules is checked mechanically** by
  `test/check_crypto_mem.py` on every `make check`, and every misuse is a
  test in `crypto_test` that must end the child process with its report.

### The processor's instructions

On x64 processors with AES-NI, PCLMULQDQ and SSSE3 (asked of CPUID by
`cr_init`), AES encryption and decryption, CBC, and the GHASH of GCM run
on those instructions: they work in constant time, in the processor's own
circuits, with no memory access the data chooses. The portable bitsliced
code stays as the reference and the fallback; `cr_init(CR$M_PORTABLE)`
chooses it explicitly. `cr_init` tests the chosen path against published
vectors (FIPS 197 both ways, the GCM specification's test cases 4 and 16,
SP 800-38A's CBC-AES128 both ways) before it returns; a wrong answer ends
the process. The whole test suite runs on both paths, and a bug planted
in either path's code is caught on that path (on the portable path by
the self-test for the inverse cipher, by the suite for the modes).

ARMv8 (Apple silicon, Windows on ARM) has the same kind of instructions.
They come once an ARM machine is at hand to run the tests on:
cryptography that has not run is not shipped.

### Other rules on top of the coding standards

- No branch and no table index depends on a secret. The digests use
  additions, rotations and boolean operations; AES computes its S-box as
  FIPS 197 defines it (inverse in GF(2^8), affine map) on bit planes;
  GHASH multiplies with shifts and masks; ChaCha20 and Poly1305 are
  additions, rotations and products of limbs; RC4 reads and rewrites its
  whole table for every access at a secret index; RSA's numbers are added,
  multiplied and reduced in full, its exponent's windows read from a table
  gone over whole. MACs and tags are
  compared with `cr_eq_ct`. Every mask that selects between secrets
  passes `cr_barrier`, an empty assembler statement the optimiser cannot
  see through: clang -O3 had turned RC4's masks back into branches.
- The claim is checked, not only written: `ct_test.c` runs the
  cryptography under Valgrind's memcheck with keys, plaintexts and the
  secret parts of keys marked undefined (the method of ctgrind), and
  memcheck reports every branch and every address that depends on them -
  ChaCha20-Poly1305, Poly1305, RC4, rc4-hmac, AES, GCM and CBC on the
  portable code, HMAC, SHA-2, SHA-3, ML-KEM-768's encapsulation and its
  decapsulation with a good and a forged ciphertext (the implicit
  rejection), RSA's key loading, signing and decryption (both paddings,
  good and bad). It runs on six builds - gcc and clang, -O1 to -O3 - after
  a control (one branch on a secret) that memcheck must report. Left out,
  because they branch on what is public by design: whether a tag matched,
  rc4-hmac's UTF-8 decoding of a password (krb.h), ML-KEM's key generation
  (its matrix sampled from rho, which is public but derived from the
  secret seed).
- GCM and ChaCha20-Poly1305 decrypt in one call and only after the tag
  over the whole message has matched; on a mismatch the output is zeroed
  and `CR$_BADTAG` returned. No unauthenticated plaintext ever exists
  (EFAIL, threat model T22). Kerberos decrypts the same way: the RFC 8009
  types check the MAC before they decrypt; the RFC 3962 types and
  rc4-hmac, whose MAC covers the plaintext, decrypt first and zero the
  output again when the MAC does not match, inside the same call.
- RC4 and rc4-hmac are broken and deprecated (RFC 7465, RFC 8429). They
  are here for NTLM's key exchange and sealing (MS-NLMP) and for domain
  controllers that hand out nothing better; the protocol code asks for
  AES first. rc4-hmac numbers its messages as MIT krb5 does (3 is 8, 23
  is 13, and usage 9 also accepts 8, as Windows encrypts it), checked
  against MIT's library.
- CBC and CTS do not authenticate (cbc.h): Kerberos puts a MAC around
  them; for S/MIME the CMS code will remove CBC's padding in constant time
  and report a bad one like any other message that cannot be decrypted,
  and the client shows mail encrypted with CBC and not signed as
  unauthenticated (threat model, T22). These routines take and give whole
  blocks.
- Every algorithm is tested three ways: the published vectors; thousands
  of inputs against second implementations (Python's hashlib, hmac and
  the `cryptography` package, an independent MD4, an independent TLS 1.2
  PRF, an independent RC4, and an independent CBC-CS3 and Kerberos
  written from their RFCs, shaped differently from the C code); and every
  wrong use in a child
  process that must die with its report. At the end the test checks the
  crypto zone: every context freed, no block ever damaged, the zone
  verifies.
- Kerberos has a third reference where it is installed: MIT krb5's
  libk5crypto, the reference implementation. The vector generator calls it
  through ctypes on every CTS, string-to-key, encryption and checksum line
  (its raw AES-CTS, its string-to-key, its decryption of our ciphertexts,
  its checksums) and stops `make check` if it disagrees - rc4-hmac's
  string-to-key, encryption, forgeries and checksums included. The
  published vectors (RFC 3962 appendix B, RFC 8009 appendix A, and MIT's
  own for the SHA-1 types and for rc4-hmac) are taken from MIT's test
  files, which carry them.
- ChaCha20-Poly1305 has Wycheproof's 316 tests with 12-byte nonces (the
  edge cases of Poly1305's arithmetic and of its key, modified tags) and
  its ChaCha20 counter tests at the end of the 32-bit counter - three of
  which must be refused, as program errors here; RFC 8439's own vectors
  come through OpenSSL's test files, with OpenSSL's Poly1305 and RC4 tests
  (RFC 6229's first blocks). `mk_crypto_vectors.py --vendor` takes them
  from the three checkouts, read as data, into `ext_vectors.txt.gz`. One
  difference to know: for a message of exactly one block MIT's raw AES-CTS
  ignores the IV, where CBC-CS3 as NIST defines it is plain CBC with the
  IV; Kerberos's IV is always zero, where the two agree.

### RSA

`bn` (numbers modulo m) and `rsa`, written from RFC 8017 (PKCS #1 v2.2)
and draft-irtf-cfrg-rsa-guidance under the same rules as the rest: what
certificates, S/MIME and TLS still need of RSA.

- **Keys** of 1024 to 8192 bits, public (n, e) or private with the CRT
  parts PKCS #1's RSAPrivateKey carries (two primes; p may be the smaller
  one). That a new signature or encryption needs 2048 bits is the
  protocol code's rule: an old key must still open old mail. A private
  key is checked when it is loaded - the lengths of p and q add up to n's,
  p q = n, qinv q = 1 mod p, Fermat's inverse of a random number works
  modulo p and q, and the private operation on a random number comes back
  by e; parts that do not fit together are `CR$_BADKEY`. Key generation is
  not here: the client works with the keys it is given (certificate
  stores, PKCS #12); it comes with the step that needs it.
- **Constant time.** 32-bit limbs; Montgomery multiplication, the
  multiple of the modulus added in the same pass as the product; a fixed
  window of 4 bits, its table entry read by going over all 16; a longer
  number reduced bit by bit, the subtraction chosen by a mask; every mask
  behind `cr_barrier`. A private exponent is processed over the length of
  its modulus, never its own.
- **The private operation** goes through the CRT (Garner's formula) with
  base blinding: the input multiplied by r^e, the result by r^-1, both
  factors squared after every use, r drawn from a seed the caller gives
  (SHAKE256 of it), r^-1 made by Fermat modulo p and q. Afterwards the
  result is raised to e and compared with the input: a mismatch is a fault
  of the machine - the Bellcore attack turns one faulty CRT signature into
  the factors of n - and ends the process; the result is never given out.
- **Signatures:** PKCS #1 v1.5 with SHA-1, the SHA-2 family and SHA-3, and
  PSS with MGF1 (SHA-1 and SHA-2) and the salt length the signature's
  parameters name. A PKCS #1 v1.5 signature is verified by building the one
  encoding RFC 8017 gives and comparing it whole - nothing of the
  decrypted block is parsed, so no forgery of the kind of Bleichenbacher's
  of 2006 or BERserk gets through; Wycheproof's "acceptable" signatures
  without the NULL of the DigestInfo are refused.
- **Encryption:** OAEP, whose decryption has one error, `CR$_DECRYPT`,
  found by masks over every byte (Manger's attack needs two); and PKCS #1
  v1.5, because S/MIME mail is mostly encrypted with it and must be read.
  Its decryption never fails for a ciphertext of the right length below n:
  a wrong padding gives a pseudo-random message of a pseudo-random length,
  made from a hash of d and the ciphertext - the implicit rejection of the
  draft, as OpenSSL, NSS and tlslite-ng have it - so Bleichenbacher's oracle
  has nothing to ask. The message is moved to the front of the output by
  shifts under masks, not by an index; every failure leaves the output
  zeroed.
- **Randomness comes from the caller:** the blinding seed, PSS's salt,
  OAEP's seed, and the seed PKCS #1 v1.5's nonzero padding bytes are made
  from (SHAKE256 of it).

Tested against, beyond the general rules below:

- Wycheproof (C2SP): PKCS #1 v1.5 signature verification with SHA-2 and
  SHA-3 from 2048 to 8192 bits, PSS verification, PKCS #1 v1.5 signature
  generation from 1024 to 4096 bits, OAEP decryption with every hash pair
  it has for two-prime keys, PKCS #1 v1.5 decryption - where Wycheproof
  calls a ciphertext invalid, it must decrypt to the synthetic message;
- the 65 implicit-rejection test vectors in tlslite-ng's unit tests (keys
  of 2048, 2049, 3072 and 4096 bits), read from the test file as data;
- `test/mk_rsa_vectors.py`, a second implementation in Python written from
  the RFC and the draft, which every line must satisfy before it is
  written - Wycheproof's verdicts and tlslite-ng's messages included - and
  its own keys made from a fixed seed: 8192 and 5000 bits, odd lengths,
  e from 3 to 2^64 + 1, every operation on them, keys whose parts do not
  fit, keys that are no keys;
- on every `make check`, fresh keys of OpenSSL (through `cryptography`):
  its signatures and ciphertexts accepted and decrypted, ours accepted
  and decrypted by it; and `bn` against Python's integers on moduli
  around the limb and layout boundaries;
- `ct_test.c`: key loading, signing, OAEP decryption and PKCS #1 v1.5
  decryption with a good and a bad padding, under Valgrind with the
  private key's parts and the seeds secret. The library tells memcheck in
  three places, marked `cr_declassify`, that a result made from secrets
  may be known: whether a key is good, whether the fault check held.

`make check` runs the whole of `test/rsa_vectors.txt.gz` (8245 lines of
the published and the reference's vectors; of Wycheproof's longer keys
the first case of each kind and every fifth) and the fresh lines
optimised, and a part of them (`--quick`: keys up to 2048 bits) under the
sanitizers - an RSA operation costs ten times as much there.

### Post-quantum cryptography

Every final NIST standard of post-quantum cryptography, written from the
standards under the same rules as the rest: descriptors only, contexts as
arrays in the crypto zone (one work context per call, made at its start
and wiped at its end), parameter sets as plain numbers, every misuse a
program error, every malformed input from outside a data error.

| Standard | What | Parameter sets |
|---|---|---|
| FIPS 202 | SHA-3 and SHAKE (`sha3`) | SHA3-224/256/384/512, SHAKE128, SHAKE256 |
| FIPS 203 | ML-KEM, key encapsulation (`mlkem`) | 512, 768, 1024 |
| FIPS 204 | ML-DSA, signatures (`mldsa`) | 44, 65, 87; pure, pre-hash (twelve functions), external mu |
| FIPS 205 | SLH-DSA, hash-based signatures (`slhdsa`) | all twelve: SHA2 and SHAKE, 128/192/256, s and f |
| SP 800-208, RFC 8554 | LMS and HSS, stateful (`lms`) | all 20 LMS and 16 LM-OTS types, HSS of 1 to 8 levels |
| SP 800-208, RFC 8391 | XMSS and XMSS^MT, stateful (`xmss`) | all 21 XMSS and 56 XMSS^MT sets |

SHA-512/224 and SHA-512/256 joined `hash`, as FIPS 204 and 205 list them
among the pre-hash functions. Not implemented, on purpose: FN-DSA (FIPS
206, Falcon) and HQC (FIPS 207) are drafts as this is written; they come
from their final texts, not from drafts that may still change. The
hybrid key exchange of TLS 1.3 (X25519MLKEM768) comes with X25519 and TLS
(steps 3 and 5 below).

- **Randomness comes from the caller** (threat model, T18): the seeds of
  key generation, ML-KEM's m, ML-DSA's rnd and SLH-DSA's addrnd (both
  hedged - FIPS's recommendation - or deterministic), the seed of LMS and
  XMSS keys. No module calls a random generator of its own.
- **Inputs are checked as the standards prescribe:** ML-KEM's
  encapsulation and decapsulation key checks (FIPS 203, 7.2 and 7.3) and
  its implicit rejection - a damaged ciphertext gives a pseudo-random
  secret, chosen with masks, never an error the sender could time; ML-DSA's
  hint encoding; the lengths and types of every signature and key.
- **No secret-dependent branch or index** in ML-KEM and ML-DSA: reductions
  by multiplication and folding, rounding by masks. The hash-based schemes
  put their secrets through the hash functions only.
- **Stateful keys** (LMS, HSS, XMSS): every one-time key may sign once. The
  private key carries the counter; signing advances it in the caller's key
  string before it makes the signature, and on the last one-time key wipes
  the secret seeds from it as well. The program must store the new key
  where a crash cannot undo it before it releases the signature; a key
  that is used up answers `CR$_KEYUSED`. SP 800-208 wants these keys made
  and used only in hardware modules that keep the counter - verification
  may run anywhere. Signing keeps no traversal state between calls, so it
  computes the 2^h one-time keys of each level anew: right for the
  hierarchies of trees of height 5 to 15 that SP 800-208 has in mind, slow
  for single trees of height 20 or more (as their key generation is).

Tested against, beyond the general rules below:

- NIST's ACVP vectors: all of ML-KEM (240), ML-DSA (615: key generation,
  signing in every interface with all twelve pre-hash functions,
  verification) and SLH-DSA (1248, all twelve sets) passed during
  development; LMS key generation and verification - the latter for all
  80 LMS/LM-OTS type pairs, from OpenSSL's copy of the full ACVP set;
- the test cases of RFC 8554 (two-level HSS) and of the SP 800-208 LMS
  parameter sets (draft-fluhrer-lms-more-parm-sets), whose signatures are
  reproduced byte for byte - the derivation of the randomiser and of
  lower trees follows the reference implementation of RFC 8554's authors;
- Botan's XMSS vectors: verification in all 21 XMSS sets, 336 invalid
  signatures, key generation and signing byte for byte; XMSS^MT, which
  has no published vectors, against `test/xmss_ref.py`, a Python
  transliteration of the reference implementation of RFC 8391's authors
  (keys and signatures byte for byte, indices up to 2^60 - 1);
- on every `make check`, fresh keys, ciphertexts and hedged signatures of
  OpenSSL (through the `cryptography` package): ML-KEM-768 and -1024 keys
  from the same seeds, OpenSSL's ciphertexts decapsulated, ML-DSA-44/65/87
  keys from the same seeds and OpenSSL's signatures verified.

`make check` runs a subset of the published vectors
(`test/pqc_vectors.txt.gz`, 663 lines: every ML-KEM vector, a few per
group of the others), so that it stays short; `mk_pqc_vectors.py --vendor`
remakes it from the published sources.

Done: MD4, MD5, SHA-1, SHA-224, SHA-256, SHA-384, SHA-512, HMAC, HKDF,
PBKDF2, the TLS 1.2 PRF, AES encryption and decryption (128, 192, 256),
AES-GCM, AES-CBC, AES-CBC-CS3; the encryption types of Kerberos
(aes128/aes256-cts-hmac-sha1-96, aes128-cts-hmac-sha256-128,
aes256-cts-hmac-sha384-192, rc4-hmac): string-to-key, the keys of a key
usage, encryption with integrity, checksums; ChaCha20, Poly1305 and
ChaCha20-Poly1305; RC4 in constant time; AES, CBC and GHASH on AES-NI and
PCLMULQDQ; SHA-512/224, SHA-512/256, SHA-3 and SHAKE; ML-KEM, ML-DSA,
SLH-DSA, LMS, HSS, XMSS and XMSS^MT; the random source - Hash_DRBG, the
health tests, the jitter noise source and the entropy daemon on them
(entropyd/README.md); numbers modulo m in constant time and RSA - PKCS #1
v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit
rejection, blinding and the fault check.

Speed, measured on the build machine of this tree (x64, gcc -O2; a busy
two-core machine, so rounded): on the processor's instructions AES-GCM
about 400 to 600 MB/s, AES-CBC encryption about 900 MB/s (each block
waits for the one before), CBC and CTS decryption about 2 GB/s (four
blocks at once); on the portable code AES-GCM about 7 to 9 MB/s, CBC
encryption about 4.5 MB/s, CBC and CTS decryption about 16 MB/s.
Kerberos aes256-cts-hmac-sha384-192 encrypts and decrypts at about 100 to
200 MB/s on the processor path, where HMAC-SHA-384 sets the pace; a new key
usage (three derived keys) takes about 75 to 100 microseconds. SHA-256
about 95 MB/s; PBKDF2-HMAC-SHA256 about 340,000 iterations per second.
ChaCha20-Poly1305 about 85 MB/s (ChaCha20 alone about 125 MB/s, Poly1305
alone about 260 MB/s), on portable code only. RC4 about 9 MB/s - two
passes over its table for every byte, the price of constant time - and
its key schedule about 13 microseconds.
Checking every access against its descriptor costs the portable code:
SHA-256 ran at about 220 MB/s before its arrays were reached through
descriptors. The SHA extensions of x64 and ARMv8 would win that back the
way AES-NI did for AES.

The post-quantum schemes, same machine: ML-KEM-768 key generation,
encapsulation and decapsulation about 0.15 to 0.2 ms each; ML-DSA-65
signing about 2.4 ms (rejections included), verification about 0.5 ms;
SLH-DSA-SHA2-128f signing about 0.1 s and -128s about 2.3 s,
verification 2 to 6 ms; HSS with an H10/W4 tree over an H5/W8 tree about
1.1 s per signature (no traversal state) and 4 ms to verify;
XMSS-SHA2_10_256 about 4.3 s per signature and 2 ms to verify. The
hash-based schemes spend their time in SHA-256 and SHAKE256, so the SHA
extensions would speed them most.

RSA, same machine, a private operation (signing or decryption, blinding
and the fault check included) and a verification with e = 65537: 2048
bits about 9 ms and 0.4 ms, 3072 bits about 26 ms and 0.9 ms, 4096 bits
about 56 ms and 1.5 ms, 8192 bits about 0.4 s and 5.5 ms; loading a
private key (its checks and the blinding's inverse) costs about three
private operations. Every limb goes through the checked access of its
array - four accesses per limb and step of a multiplication; the speed of
OpenSSL's assembler is not the aim. A mail client signs and decrypts a
message at a time; a server would rather sign with ECDSA (next step).

Next, in this order, each with its vectors (NIST CAVP and Wycheproof where
they exist), under the constant-time check, and, for the parsers, a fuzz
target:

1. P-256 and P-384 (FIPS 186-5, SP 800-186) with complete formulas, X25519
   (RFC 7748), ECDSA and ECDH - on the arithmetic of `bn`
2. ASN.1 DER and X.509 with path validation (RFC 5280, RFC 6125); TLS 1.2
   and 1.3 (RFC 5246, RFC 8446); CMS for S/MIME (RFC 5652, RFC 8551), with
   the padding of CBC removed in constant time; PKCS#12 (RFC 7292); the
   RSA key parser (RSAPrivateKey, SubjectPublicKeyInfo) with them
3. AES and GHASH on the ARMv8 crypto extensions (Apple silicon, Windows on
   ARM), written and tested on an ARM machine

### SHA-256 twice

vmsrt's farm (`vmsrt/src/farm_crypto.c`) has its own SHA-256, HMAC-SHA256,
HKDF and ChaCha20-Poly1305 for the links between the servers of a farm.
They stay there: vmsrt builds and is used without this library (the farm,
the Syspack port), and its crypto routines are internal to the farm - they
are declared in `vrt_farm.h`, which brings the lock manager's headers with
it, and take an address and a length where this library takes descriptors.
So SHA-256 exists twice, both written from FIPS 180-4 and both tested
against the same vectors. To have it once, vmsrt would give these
routines a public, portable header and this library would wrap them - a
change to vmsrt, and a decision of its designer.

## Building on Windows

`Base.sln` with Visual Studio 2022 and the ClangCL toolset ("C++ Clang
tools for Windows"), as the WOPI server: one static library, `base.lib`,
with `tools\check-syms.ps1` run after the build, and the daemon,
`entropyd.exe`, signed after its build by `tools\Sign-WopiFiles.ps1`
(a Release build if the certificate is on the machine; `WOPI_SIGN` says
otherwise - the script's head lists the settings). That holds for
`Base.sln`. In the solution of a program that holds the base as a folder
of its own tree, the daemon's project does not sign: the program signs
the daemon when it packs it, with everything else it packs, in one call
of the script. The call is what counts - where the key of the
certificate is on a USB token, Windows asks for the token's PIN in every
signtool process (`projects\common.props`, target `WopiSign`, says how
the sheet tells the two solutions apart). The project is
modelled on the WOPI server's `vmsrt_core.vcxproj`; `make check-win`
below compiles the cryptography for the MSVC target on Linux.

The same `base.vcxproj` is built from the solution of a program that holds
this tree as a folder of its own (the WOPI server: `base\` beside its
`src\`, in `WopiServer.sln`). So `projects\common.props` names the base's
directories from its own place (`$(MSBuildThisFileDirectory)..\`), not
from `$(SolutionDir)`, which is the root of whichever solution is being
built; the output goes where that solution puts it.

## Building and checking (Linux)

```
cd test
make check
```

- `mk_crypto_vectors.py` writes the vectors of the second
  implementations and, where MIT krb5 is installed, compares the CTS and
  Kerberos lines with it, then appends the vendored published vectors;
- `crypto_test` with AddressSanitizer and UndefinedBehaviorSanitizer, the
  zones' full checks (`VRT_VM_CHECK=full,abort`) and the pattern for
  uninitialised locals, once on the processor's instructions and once on
  the portable code;
- `mk_pqc_vectors.py` and `pqc_test`: the vendored post-quantum vectors and
  the OpenSSL cross-checks, the program errors and data errors of the
  post-quantum interfaces, under the same sanitizers and checks, once -
  the post-quantum code has no processor-specific path;
- `mk_rng_vectors.py` and `rng_test`: Hash_DRBG against NIST's 180 ACVP
  vectors, the reseed interval, the health tests' cutoffs against SP
  800-90B's table, a stuck and a biased source caught, the noise source's
  blocks and RDSEED, the program errors;
- `mk_rsa_vectors.py` and `rsa_test`: RSA and `bn` (above) - all the
  vectors in an optimised build with the zones' full checks, the part
  `--quick` keeps under the sanitizers as well;
- `check-syms`: the objects call nothing of the C library but the few
  system calls of the fault report (`check_calls.py` lists them), with gcc
  and clang, at -O2 and -O0;
- `check-win`: `src/crypto` compiled for Windows (clang, MSVC target,
  freestanding) calls nothing outside the library;
- `check-ct`: the constant-time check under Valgrind (above), on six
  builds, after its control; without Valgrind it says so and passes;
- `check-sign`: `tools\Sign-WopiFiles.ps1` run under PowerShell 7 with a
  stand-in for signtool that writes down its runs (`sign_test.py`, 26
  checks): the 47 files of a list are signed by one signtool process and
  each is looked at afterwards; a file a run left is given to the next
  run by itself, the timestamp servers in turn; a signed file is not
  signed again; a key that cannot be used - the token not plugged in,
  its PIN prompt cancelled - is not asked for a second time, and is a
  warning or, with `WOPI_SIGN=required`, an error. A run is a process,
  and a process is what a USB token asks its PIN for. Without PowerShell
  (`pwsh`, or `make check-sign PWSH=<path>`) it says so and passes;
- `check_dsc.py`, `check_jumps.py`, `fnheader.py --check`: rules 3 to 8,
  15, 17 and 19 of the coding standards, on the library and on the
  daemon's sources (`entropyd/src`), with the settings of
  `standards.json`;
- `check_crypto_mem.py`: the memory model of the cryptography (above).

The coding standards are the 19 rules of the WOPI server's README,
unchanged. Rule 18 (every call into the operating system on a list) is
checked on Windows objects by the WOPI server's `test/wincheck.sh` with
the headers of mingw-w64; it comes over with the platform layer of the
mail client. The cryptography makes no system call; `check-win` holds it
to that.

## The WOPI server takes the library over

The WOPI server holds this tree as `base/` at the root of its own, the
same tree the mail client holds; it has no copy of anything here.

1. **What the server had changed since the library was taken** (its
   0.53.1090) is here, so that it is not lost: the review of 0.53.1090 -
   `text.c` (the log's time stamps in local time; `log_day`; the stamp
   made through `dsc_put`), `buf.c` and `json.c` (checked stores), the
   descriptions of `LIB$MOVC5` and `LIB$MOVC3` in `movc.c`, the checks of
   `dsc_part`, `dsc_append_u64`, `dsc64_part`, `dsc64_text`, `dsc64_put`,
   `dsc64_get1` and `dsc64_free1` made strict (each reads its parameter
   at once, so a NULL was a segmentation fault where it is now the
   descriptor report), and in the tools: `fnheader.py`'s rule for
   optional checks (a check is `_OPT` only where NULL is a value the
   function is in fact given, and `--check` fails on an optional
   parameter read without a test), the rules of `check_dsc.py` for a
   `char *` parameter and for a structure that holds a descriptor without
   a head, and the README comparisons of `check_dsc.py` and
   `check_jumps.py`.
2. **Its control block ids** that are not the base's (`BLK$K_CONFIG` ...
   `BLK$K_NPAGE`) are in a header of its own, `src/common/wopiblk.h`,
   numbered from `BLK$K_PROGRAM`.
3. **`src/common/{dsc,text,buf,url,json}` and `vmsrt/`** are taken from
   here; its Makefile, `wincheck.sh` and Visual Studio projects point
   there. `WopiServer.sln` builds `base\projects\base.vcxproj`, and both
   programs reference it; the server's `vmsrt_core.vcxproj` keeps the
   farm alone, which only the server uses.
4. **The check tools are used from here**, and the server's copies are
   gone. What differs between the programs is data, and is in each
   program's `standards.json` (`tools/standards.py` says what it holds):
   - `fnheader.py --config FILE`: the program's directories, its single
     files, vmsrt, and a **context** - directories that are read and never
     written (for the server: this tree). The context is part of the
     analysis - side effects, prototypes, control block types -, its
     headers are kept by its own run; a call of the program that hands
     NULL to a parameter the library checks strictly fails the program's
     `--check`. `callers_outside` says that a tree is a library whose
     callers it cannot see (this one): only there does a check already
     written as `_OPT` count as the interface's word; in a program, where
     every caller is in view, an `_OPT` no caller needs is made strict.
     `copy_ok` names a program's functions that copy a whole block into
     their first argument besides `mem_move` (the server's `arr_get`, its
     checked copy of an element out of an array descriptor): a function
     that hands its block parameter to one, with the block's whole size,
     makes the block and gets no check of it. `writes_through` names the
     functions that write the memory their first argument describes
     although they take the descriptor as a pointer to const (the
     server's `wr_le32`, `arr_set_ptr` ...): a function that hands them
     `&g` of a file-scope table changes `g`. A table declared with its
     descriptor (`$ARRAY(g, g_)`) is the variable `g_`, and a function
     that hands out a writable pointer into it (`arr_ref(&g, ...)`) is its
     accessor: a caller that stores through what the accessor returns, or
     hands it to a parameter that is not const, changes `g_`.
   - `check_dsc.py --config FILE`: the sources, the context (whose
     control block types and makers a program uses), and the exceptions
     of rules 1, 3 and 4, each with its reason and, where it is allowed in
     some files only, those files; `copy_ok` as for `fnheader.py` - a
     local block whose first use is such a copy is made, as one copied
     with `mem_move` is; the README sentence that counts the program's
     control block types.
   - `check_jumps.py --config FILE`: the sources, those held to the whole
     rule with their early returns and why, and the README passage that
     names them.
   - `check_calls.py`: the library's own calls of the C library (the
     fault report's system calls); a program adds its own with `--extra`
     (the server: `test/calls-linux.txt`, `test/calls-windows.txt`).

   The lists were checked when they moved: an exception the check no
   longer needed for any source did not move - for rule 1 the
   conversions `MultiByteToWideChar` and `WideCharToMultiByte`, `read`,
   `mem_fill` and `mem_eq_ct`; for rule 4 `mem_fill` and `utf16_cp`,
   whose length parameters the rule does not see as lengths - and
   `ReadFile` is no longer allowed so in `lokworker.c` and `editworker.c`,
   nor `BCryptHashData` in `proofkeys.c`, which no longer call them so.

5. **Code signing is done from here.** `tools/Sign-WopiFiles.ps1` was the
   server's; it moved here, because the base's own projects sign what
   they build (`entropyd.exe`) and `Base.sln` has no `tools\` of the
   server's to find it in - a Release build of the daemon from `Base.sln`
   stopped on the missing script. `projects/common.props` finds it from
   its own directory; the server's WiX project, its wizard's project and
   its pipeline call it as `base\tools\Sign-WopiFiles.ps1`. (Since
   1.0.1950 the server signs what its package packs in one call, the
   daemon with it; "Building on Windows" above.)

One behaviour of the WOPI server changes: `zfree` now ends the process
where `LIB$FREE_VM` refuses a block (double free, overrun), instead of
going on. Its whole test suite runs with it.

## Zero Trust: why everything here is our own

We implement everything ourselves, because:

- **we do not trust third-party code;**
- **we manage the memory ourselves** - vmsrt's zones and descriptors, no
  allocator or buffer handling of someone else's;
- **we use designs meant to work for years, not months;**
- **we write all code in C**, to keep full control over the application,
  with no dependency on libraries whose designers' and implementers' skills
  we cannot know.

So, writing code, we follow a principle of networks: **Zero Trust.** No
code is trusted for where it comes from; every input is checked where it
enters; every interface takes descriptors that carry their own bounds; a
program error ends the process instead of being survived. The only code
from outside that runs is the operating system's (and, in the mail
client, WebView2 or WebKit for the editor). The tests consult outside
implementations - OpenSSL, MIT krb5, Botan's and NIST's published vectors
- only as second opinions; none of them is linked into the library.

And we write code **secure by design** - not by the rule "we do not fix
it, as long as nobody has found a leak". Others write code and wait for
the security CVE; we design the software so that it does not come.
