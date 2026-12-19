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
 * proofkeys.c - the two WOPI proof keys in the CNG key storage provider
 *
 * Machine keys of the Microsoft Software Key Storage Provider, named
 * "Open Office Online Server Proof Key A" and "... B". RSA 2048, not exportable: the
 * private key never exists outside the key store, not even for the
 * administrator. The key ACL gives SYSTEM and Administrators full control
 * and the service SID (NT SERVICE\OpenOfficeOnlineServer) read access, which is what
 * signing needs - nobody else can use them.
 *
 * HKLM\SOFTWARE\Systime\Open Office Online Server\ProofKeyCurrent ("A" or "B") says which key is
 * the current one; the other is published as the old key. Rotation
 * replaces the old key and makes it current, so the previous current key
 * becomes the "old" one. That is for the hosts: a host keeps the public
 * key it read from discovery when it was connected (SharePoint until
 * Update-SPWOPIProofKey), and every request carries a second signature
 * made with the old key (X-WOPI-ProofOld) - the one such a host still
 * has. One rotation therefore breaks nothing; a second one before the
 * hosts read discovery again does.
 *
 * The keys belong to the computer rather than to one installation of the
 * program: an upgrade and an uninstall leave them, so that what the hosts
 * were told stays true; uninstall --purge deletes them (setup.c).
 */
#include "winutil.h"
#include <bcrypt.h>
#include <ncrypt.h>
#include <sddl.h>

static const DESCRIPTOR_W(w_key_a, L"Open Office Online Server Proof Key A");
static const DESCRIPTOR_W(w_key_b, L"Open Office Online Server Proof Key B");
static const struct dsc$descriptor *const key_names_[2] = { &w_key_a, &w_key_b };
static const $ARRAY(key_names, key_names_);     /* by slot: key_name */
static const $DESCRIPTOR(m_provider, "cannot open the key storage provider");

static SRWLOCK           g_mtx = SRWLOCK_INIT;
static NCRYPT_PROV_HANDLE g_prov;
/* the keys the service signs with: the current one and the old one */
static NCRYPT_KEY_HANDLE g_key_cur, g_key_old;
static BCRYPT_ALG_HANDLE g_sha;

/* index of the current key: 0 = A, 1 = B */
/*
* Function: key_name
*
* Description: The name of the proof key in slot slot (0: A, 1: B) in the
*              machine key store, as a wide text. A slot other than 0 and 1 is
*              a program error.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       slot       int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New: every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *key_name(int slot)
{
    PROGRAM_ERROR_IF(slot != 0 && slot != 1, "no slot of a proof key");
    return (const struct dsc$descriptor *) arr_ptr(&key_names, (size_t) slot);
}

/*
* Function: read_current
*
* Description: ProofKeyCurrent as read; 0 if absent. v: a small class D buffer
*              the registry may fill up to its size, never beyond.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       first      wchar_t *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_current(wchar_t *first)
{
    $DESCRIPTOR_D(v);
    DWORD sz;
    int ok = 0;
    if (!$VMS_STATUS_SUCCESS(dsc_get_w(&v, 8))) return 0;
    sz = v.dsc$w_length;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, W(&w_reg_key), W(&rv_proof_current), RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY,
                     NULL, WBUF(&v), &sz) == ERROR_SUCCESS) {
        *first = (wchar_t) w_at(&v, 0);    /* the buffer has 8 characters; the first is read */
        ok = 1;
    }
    str$free1_dx(&v);
    return ok;
}

/*
* Function: current_slot
*
* Description: Which proof key is the current one, as the registry says: 1 for
*              key B, 0 for key A (also when nothing is recorded).
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int current_slot(void)
{
    wchar_t c = 0;
    return read_current(&c) && c == L'B';
}

/*
* Function: set_current_slot
*
* Description: Records slot (0: key A, 1: key B) as the current proof key in
*              the registry. 1 if it was written.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       slot       int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int set_current_slot(int slot)
{
    static const DESCRIPTOR_W(w_a, L"A");
    static const DESCRIPTOR_W(w_b, L"B");
    const struct dsc$descriptor *v = slot ? &w_b : &w_a;
    /* the size is the descriptor's length: the text and its NUL */
    return RegSetKeyValueW(HKEY_LOCAL_MACHINE, W(&w_reg_key), W(&rv_proof_current), REG_SZ, W(v),
                           v->dsc$w_length) == ERROR_SUCCESS;
}

/*
* Function: proofkeys_unload
*
* Description: Lets go of the key handles when the service stops, under the
*              lock a signing request takes: a key is never freed while a
*              signature is being made with it.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_key_cur, g_key_old, g_prov and g_sha.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
void proofkeys_unload(void)
{
    AcquireSRWLockExclusive(&g_mtx);
    if (g_key_cur) NCryptFreeObject(g_key_cur);
    g_key_cur = 0;
    if (g_key_old) NCryptFreeObject(g_key_old);
    g_key_old = 0;
    if (g_prov) NCryptFreeObject(g_prov);
    g_prov = 0;
    if (g_sha) BCryptCloseAlgorithmProvider(g_sha, 0);
    g_sha = NULL;
    ReleaseSRWLockExclusive(&g_mtx);
}

/*
* Function: proofkeys_load
*
* Description: Opens the current and the old proof key in the machine key
*              store, and SHA-256, and makes them the ones the service signs
*              with (at start and after a rotation). 1, or 0 with the reason in
*              err (the keys in use stay).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
*               valid descriptor.
*               Changes g_key_cur, g_key_old, g_prov and g_sha.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int proofkeys_load(struct dsc$descriptor *err)
{
    DSC_IN(err);
    static const $DESCRIPTOR(m_open, "cannot open a proof key (run \"wopisvc install\" as administrator)");
    static const $DESCRIPTOR(m_sha, "SHA-256 not available");
    int cur = current_slot();
    SECURITY_STATUS st;
    NCRYPT_KEY_HANDLE k_cur = 0, k_old = 0;
    NCRYPT_PROV_HANDLE prov = 0;
    BCRYPT_ALG_HANDLE sha = NULL;

    st = NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0);
    if (st != ERROR_SUCCESS) { win_error(err, &m_provider, (DWORD) st); return 0; }
    /* the current key is in the current slot, the old one in the other */
    st = NCryptOpenKey(prov, &k_cur, W(key_name(cur)), 0, NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG);
    if (st == ERROR_SUCCESS)
        st = NCryptOpenKey(prov, &k_old, W(key_name(1 - cur)), 0, NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG);
    if (st != ERROR_SUCCESS) {
        win_error(err, &m_open, (DWORD) st);
        if (k_cur) NCryptFreeObject(k_cur);
        NCryptFreeObject(prov);
        return 0;
    }
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&sha, BCRYPT_SHA256_ALGORITHM, NULL, 0))) {
        str$copy_dx(err, &m_sha);
        NCryptFreeObject(k_cur);
        NCryptFreeObject(k_old);
        NCryptFreeObject(prov);
        return 0;
    }
    /* swapped in one step under the lock: after a rotation (PARAMCHANGE)
     * requests are being signed concurrently, and none of them may find
     * the keys missing in between */
    {
        NCRYPT_KEY_HANDLE o0, o1;
        NCRYPT_PROV_HANDLE op;
        BCRYPT_ALG_HANDLE os;
        AcquireSRWLockExclusive(&g_mtx);
        o0 = g_key_cur;
        o1 = g_key_old;
        op = g_prov;
        os = g_sha;
        g_prov = prov;
        g_key_cur = k_cur;
        g_key_old = k_old;
        g_sha = sha;
        ReleaseSRWLockExclusive(&g_mtx);
        if (o0) NCryptFreeObject(o0);
        if (o1) NCryptFreeObject(o1);
        if (op) NCryptFreeObject(op);
        if (os) BCryptCloseAlgorithmProvider(os, 0);
    }
    return 1;
}

/*
* Function: sha256
*
* Description: one-shot SHA-256 with the system's provider; the hash object is
*              destroyed on every path. BCryptHashData takes a 32-bit length,
*              so more than that is refused rather than cut.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       alg        BCRYPT_ALG_HANDLE   -               IN
*       data       dsc64$descriptor *  const           IN
*       out        unsigned char[32]   -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int sha256(BCRYPT_ALG_HANDLE alg, const struct dsc64$descriptor *data, unsigned char out[32])
{
    DSC64_IN(data);
    BCRYPT_HASH_HANDLE h = NULL;
    uint64_t n = data->dsc64$pq_pointer ? data->dsc64$q_length : 0;
    int ok;
    if (n > 0xFFFFFFFFu) return 0;
    /* the address and the count CNG is given are the one descriptor's */
    ok = BCRYPT_SUCCESS(BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0)) &&
         BCRYPT_SUCCESS(BCryptHashData(h, (PUCHAR) data->dsc64$pq_pointer, (ULONG) n, 0)) &&
         BCRYPT_SUCCESS(BCryptFinishHash(h, out, 32, 0));
    if (h) BCryptDestroyHash(h);
    return ok;
}

/*
* Function: plat_proof_sign
*
* Description: PKCS#1 v1.5 / SHA-256 signature of data with the current (old =
*              0) or previous (old = 1) proof key, into sig: a class D string
*              of the signature's bytes (replaced; emptied on failure)
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       old        int                 -               IN
*       data       dsc64$descriptor *  const           IN
*       sig        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data or sig
*               are not a valid descriptor.
*               Can give the memory of sig back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_proof_sign(int old, const struct dsc64$descriptor *data, struct dsc$descriptor *sig)
{
    DSC64_IN(data);
    DSC_IN(sig);
    unsigned char hash[32];
    /* room for the signature of a key of up to 8192 bits; a larger key's
     * is refused by NCryptSignHash (NTE_BUFFER_TOO_SMALL), not cut */
    unsigned char out[1024];
    struct dsc$descriptor signature;
    BCRYPT_PKCS1_PADDING_INFO pad;
    DWORD got = 0;
    SECURITY_STATUS st = NTE_INVALID_HANDLE;
    pad.pszAlgId = BCRYPT_SHA256_ALGORITHM;
    str$free1_dx(sig);                  /* empty on every failure below */
    AcquireSRWLockExclusive(&g_mtx);
    if ((old ? g_key_old : g_key_cur) && sha256(g_sha, data, hash))
        st = NCryptSignHash(old ? g_key_old : g_key_cur, &pad, hash, sizeof hash, out, (DWORD) sizeof out, &got,
                            BCRYPT_PAD_PKCS1 | NCRYPT_SILENT_FLAG);
    ReleaseSRWLockExclusive(&g_mtx);
    /* CNG's count against the block it was given, then the bytes as a
     * string (a view of the block) copied into the caller's class D string */
    if (st != ERROR_SUCCESS || got == 0 || got > sizeof out) return 0;
    if (!$VMS_STATUS_SUCCESS(dsc_view(&signature, out, got))) return 0;
    return $VMS_STATUS_SUCCESS(str$copy_dx(sig, &signature));
}

/*
* Function: plat_proof_public
*
* Description: The public part of the current (old 0) or the old (old 1) proof
*              key, big-endian as discovery publishes it, into modulus and
*              exponent. 1, or 0 if there is no key or the exported blob is not
*              an RSA public key blob.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       old        int               -               IN
*       modulus    dsc$descriptor *  -               IN/OUT
*       exponent   dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if modulus or
*               exponent are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_proof_public(int old, struct dsc$descriptor *modulus, struct dsc$descriptor *exponent)
{
    DSC_IN(modulus);
    DSC_IN(exponent);
    /* BCRYPT_RSAKEY_BLOB (six ULONGs) followed by the exponent and the
     * modulus. Declared as ULONGs so the header can be read through a
     * pointer of its type; the bytes behind it are addressed through raw */
    ULONG blob[256];
    const unsigned char *raw = (const unsigned char *) blob;
    struct dsc$descriptor all, part;    /* what was exported, and a number in it */
    DWORD got = 0;
    SECURITY_STATUS st = NTE_INVALID_HANDLE;
    const BCRYPT_RSAKEY_BLOB *h = (const BCRYPT_RSAKEY_BLOB *) blob;
    AcquireSRWLockExclusive(&g_mtx);
    if (old ? g_key_old : g_key_cur)
        st = NCryptExportKey(old ? g_key_old : g_key_cur, 0, BCRYPT_RSAPUBLIC_BLOB, NULL, (PBYTE) blob, sizeof blob,
                             &got, 0);
    ReleaseSRWLockExclusive(&g_mtx);
    if (st != ERROR_SUCCESS || got < sizeof *h || h->Magic != BCRYPT_RSAPUBLIC_MAGIC ||
        sizeof *h + (size_t) h->cbPublicExp + h->cbModulus > got)
        return 0;
    /* The exported bytes as a string, and the two numbers as parts of it:
     * dsc_part clamps a part to the string, so even a header that lied
     * about a length could not make a number reach outside what CNG
     * exported (the sum was checked against "got" above as well). */
    if (got > sizeof blob || !$VMS_STATUS_SUCCESS(dsc_view(&all, raw, got))) return 0;
    dsc_part(&part, &all, sizeof *h, h->cbPublicExp);
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(exponent, &part))) return 0;
    dsc_part(&part, &all, sizeof *h + (size_t) h->cbPublicExp, h->cbModulus);
    return $VMS_STATUS_SUCCESS(str$copy_dx(modulus, &part));
}

/* ======================================================================== */
/* setup side (runs as SYSTEM in the MSI, or as an administrator)           */

/*
* Function: key_grant_service
*
* Description: The access list of a machine key of the key storage provider
*              (key: an NCRYPT_KEY_HANDLE): SYSTEM and Administrators
*              everything, the service account may use the key, nobody else
*              anything. For the proof keys and for the key of a certificate
*              setup makes itself.
*
* Parameters:
*
*       Parameter    Datatype          const/volatile  Input/Output/Both
*       key          ULONG_PTR         -               IN
*       service_sid  dsc$descriptor *  const           IN
*       err          dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if service_sid
*               or err are not a valid descriptor.
*               Changes certificate stores or keys (NCryptSetProperty).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int key_grant_service(ULONG_PTR key, const struct dsc$descriptor *service_sid, struct dsc$descriptor *err)
{
    DSC_IN(service_sid);
    DSC_IN(err);
    NCRYPT_KEY_HANDLE k = (NCRYPT_KEY_HANDLE) key;
    /* D:P - protected: nothing inherited. GA full, GR read (= use) */
    static const $DESCRIPTOR(k_head, "D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GR;;;");
    static const $DESCRIPTOR(k_close, ")");
    static const $DESCRIPTOR(m_build, "cannot build the key ACL");
    static const $DESCRIPTOR(m_set, "cannot set the key ACL");
    $DESCRIPTOR_D(sddl);
    $DESCRIPTOR_D(sid);
    $DESCRIPTOR_D(w);
    PSECURITY_DESCRIPTOR sd = NULL;
    ULONG sdlen = 0;
    SECURITY_STATUS st;
    int ok = $VMS_STATUS_SUCCESS(dsc_from_wd(&sid, service_sid, -1)) &&
             $VMS_STATUS_SUCCESS(str$concat(&sddl, &k_head, &sid, &k_close, DSC_END)) &&
             $VMS_STATUS_SUCCESS(dsc_to_w(&w, &sddl)) &&
             ConvertStringSecurityDescriptorToSecurityDescriptorW(W(&w), SDDL_REVISION_1, &sd, &sdlen);
    str$free1_dx(&sddl);
    str$free1_dx(&sid);
    str$free1_dx(&w);
    if (!ok) {
        str$copy_dx(err, &m_build);
        return 0;
    }
    st = NCryptSetProperty(k, NCRYPT_SECURITY_DESCR_PROPERTY, (PBYTE) sd, sdlen, DACL_SECURITY_INFORMATION);
    /* sd is Windows' memory (ConvertStringSecurityDescriptor... allocates
     * it with LocalAlloc): given back with LocalFree, as soon as it has
     * been used - not the runtime's (dsc.h, "Memory") */
    LocalFree(sd);
    if (st != ERROR_SUCCESS) { win_error(err, &m_set, (DWORD) st); return 0; }
    return 1;
}

/*
* Function: create_key
*
* Description: Creates the proof key of slot in the machine's key storage
*              provider prov: RSA 2048 bits, for signing only, neither
*              exportable nor archivable, an existing key of that name
*              replaced, and the service's SID (service_sid) given read access.
*              A key that cannot be finished or granted is deleted again. 1, or
*              0 with the reason in err.
*
* Parameters:
*
*       Parameter    Datatype            const/volatile  Input/Output/Both
*       prov         NCRYPT_PROV_HANDLE  -               IN
*       slot         int                 -               IN
*       service_sid  dsc$descriptor *    const           IN
*       err          dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if service_sid
*               or err are not a valid descriptor.
*               Changes certificate stores or keys (NCryptCreatePersistedKey,
*               NCryptDeleteKey, NCryptFinalizeKey, NCryptSetProperty).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int create_key(NCRYPT_PROV_HANDLE prov, int slot, const struct dsc$descriptor *service_sid,
                      struct dsc$descriptor *err)
{
    DSC_IN(service_sid);
    DSC_IN(err);
    static const $DESCRIPTOR(m_create, "cannot create a proof key");
    static const $DESCRIPTOR(m_final, "cannot finalise a proof key");
    NCRYPT_KEY_HANDLE k = 0;
    DWORD bits = 2048, policy = 0, usage = NCRYPT_ALLOW_SIGNING_FLAG;
    SECURITY_STATUS st;
    st = NCryptCreatePersistedKey(prov, &k, BCRYPT_RSA_ALGORITHM, W(key_name(slot)), 0,
                                  NCRYPT_MACHINE_KEY_FLAG | NCRYPT_OVERWRITE_KEY_FLAG);
    if (st != ERROR_SUCCESS) { win_error(err, &m_create, (DWORD) st); return 0; }
    /* export policy 0: neither exportable nor archivable */
    if (NCryptSetProperty(k, NCRYPT_LENGTH_PROPERTY, (PBYTE) &bits, sizeof bits, 0) != ERROR_SUCCESS ||
        NCryptSetProperty(k, NCRYPT_EXPORT_POLICY_PROPERTY, (PBYTE) &policy, sizeof policy, 0) != ERROR_SUCCESS ||
        NCryptSetProperty(k, NCRYPT_KEY_USAGE_PROPERTY, (PBYTE) &usage, sizeof usage, 0) != ERROR_SUCCESS ||
        (st = NCryptFinalizeKey(k, NCRYPT_SILENT_FLAG)) != ERROR_SUCCESS) {
        win_error(err, &m_final, (DWORD) st);
        NCryptDeleteKey(k, 0);
        return 0;
    }
    if (!key_grant_service(k, service_sid, err)) {
        NCryptDeleteKey(k, 0);
        return 0;
    }
    NCryptFreeObject(k);
    return 1;
}

/*
* Function: proofkeys_create
*
* Description: creates missing keys; existing keys are kept and only get their
*              ACL set again (the service SID is derived from the service name
*              and does not change, but a repair install should leave a correct
*              ACL in any case)
*
* Parameters:
*
*       Parameter    Datatype          const/volatile  Input/Output/Both
*       service_sid  dsc$descriptor *  const           IN
*       err          dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if service_sid
*               or err are not a valid descriptor.
*               Through create_key, key_grant_service: changes certificate
*               stores or keys.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int proofkeys_create(const struct dsc$descriptor *service_sid, struct dsc$descriptor *err)
{
    DSC_IN(service_sid);
    DSC_IN(err);
    NCRYPT_PROV_HANDLE prov = 0;
    int slot, ok = 1;
    if (NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) {
        str$copy_dx(err, &m_provider);
        return 0;
    }
    for (slot = 0; ok && slot < 2; slot++) {
        NCRYPT_KEY_HANDLE k = 0;
        if (NCryptOpenKey(prov, &k, W(key_name(slot)), 0, NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG) ==
            ERROR_SUCCESS) {
            ok = key_grant_service(k, service_sid, err);
            NCryptFreeObject(k);
        } else {
            ok = create_key(prov, slot, service_sid, err);
        }
    }
    NCryptFreeObject(prov);
    if (ok) {
        wchar_t c;
        if (!read_current(&c)) ok = set_current_slot(0);
    }
    return ok;
}

/*
* Function: proofkeys_rotate
*
* Description: Makes a new key in the slot of the old proof key, readable by
*              service_sid, and makes that slot the current one (for "wopisvc
*              rotate-proof-keys", run as administrator). 1, or 0 with the
*              reason in err.
*
* Parameters:
*
*       Parameter    Datatype          const/volatile  Input/Output/Both
*       service_sid  dsc$descriptor *  const           IN
*       err          dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if service_sid
*               or err are not a valid descriptor.
*               Through create_key: changes certificate stores or keys.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int proofkeys_rotate(const struct dsc$descriptor *service_sid, struct dsc$descriptor *err)
{
    DSC_IN(service_sid);
    DSC_IN(err);
    NCRYPT_PROV_HANDLE prov = 0;
    int old = 1 - current_slot(), ok;
    if (NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) {
        str$copy_dx(err, &m_provider);
        return 0;
    }
    /* the old key is replaced by a new one, which becomes current; the key
     * that was current until now is published as the old one */
    ok = create_key(prov, old, service_sid, err) && set_current_slot(old);
    NCryptFreeObject(prov);
    return ok;
}

/*
* Function: proofkeys_delete
*
* Description: Deletes both proof keys from the machine key store (for "wopisvc
*              uninstall --purge").
*
* Parameters:
*
*       None
*
* Side effects: Changes certificate stores or keys (NCryptDeleteKey).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
void proofkeys_delete(void)
{
    NCRYPT_PROV_HANDLE prov = 0;
    int slot;
    if (NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) return;
    for (slot = 0; slot < 2; slot++) {
        NCRYPT_KEY_HANDLE k = 0;
        if (NCryptOpenKey(prov, &k, W(key_name(slot)), 0, NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG) ==
            ERROR_SUCCESS)
            NCryptDeleteKey(k, NCRYPT_SILENT_FLAG);      /* frees the handle */
    }
    NCryptFreeObject(prov);
}
