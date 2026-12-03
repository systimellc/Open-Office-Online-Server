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
static const struct dsc$descriptor *const key_name[2] = { &w_key_a, &w_key_b };
static const $DESCRIPTOR(m_provider, "cannot open the key storage provider");

static SRWLOCK           g_mtx = SRWLOCK_INIT;
static NCRYPT_PROV_HANDLE g_prov;
static NCRYPT_KEY_HANDLE g_key[2];       /* [0] current, [1] old           */
static BCRYPT_ALG_HANDLE g_sha;

/* index of the current key: 0 = A, 1 = B */
/* ProofKeyCurrent as read; 0 if absent. v: a small class D buffer the
 * registry may fill up to its size, never beyond. */
static int read_current(wchar_t *first)
{
    $DESCRIPTOR_D(v);
    DWORD sz;
    int ok = 0;
    if (!$VMS_STATUS_SUCCESS(dsc_get_w(&v, 8))) return 0;
    sz = v.dsc$w_length;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, W(&w_reg_key), W(&rv_proof_current), RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY,
                     NULL, WBUF(&v), &sz) == ERROR_SUCCESS) {
        *first = W(&v)[0];
        ok = 1;
    }
    str$free1_dx(&v);
    return ok;
}

static int current_slot(void)
{
    wchar_t c = 0;
    return read_current(&c) && c == L'B';
}

static int set_current_slot(int slot)
{
    static const DESCRIPTOR_W(w_a, L"A");
    static const DESCRIPTOR_W(w_b, L"B");
    const struct dsc$descriptor *v = slot ? &w_b : &w_a;
    /* the size is the descriptor's length: the text and its NUL */
    return RegSetKeyValueW(HKEY_LOCAL_MACHINE, W(&w_reg_key), W(&rv_proof_current), REG_SZ, W(v),
                           v->dsc$w_length) == ERROR_SUCCESS;
}

void proofkeys_unload(void)
{
    int i;
    AcquireSRWLockExclusive(&g_mtx);
    for (i = 0; i < 2; i++) {
        if (g_key[i]) NCryptFreeObject(g_key[i]);
        g_key[i] = 0;
    }
    if (g_prov) NCryptFreeObject(g_prov);
    g_prov = 0;
    if (g_sha) BCryptCloseAlgorithmProvider(g_sha, 0);
    g_sha = NULL;
    ReleaseSRWLockExclusive(&g_mtx);
}

int proofkeys_load(struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(m_open, "cannot open a proof key (run \"wopisvc install\" as administrator)");
    static const $DESCRIPTOR(m_sha, "SHA-256 not available");
    int cur = current_slot(), i;
    SECURITY_STATUS st;
    NCRYPT_KEY_HANDLE k[2];
    NCRYPT_PROV_HANDLE prov = 0;
    BCRYPT_ALG_HANDLE sha = NULL;

    {
        /* Both handles 0 through LIB$MOVC5 with a source length of 0 (a
         * pure fill): the initialiser "= { 0, 0 }" becomes a memset call
         * when the compiler does not optimise (Debug builds). */
        static const char nul = 0;
        const unsigned short none = 0, len = (unsigned short) sizeof k;
        lib$movc5(&none, NULL, &nul, &len, k);
    }
    st = NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0);
    if (st != ERROR_SUCCESS) { win_error(err, &m_provider, (DWORD) st); return 0; }
    for (i = 0; i < 2; i++) {
        /* [0] = current, [1] = old */
        int slot = i == 0 ? cur : 1 - cur;
        st = NCryptOpenKey(prov, &k[i], W(key_name[slot]), 0, NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG);
        if (st != ERROR_SUCCESS) {
            win_error(err, &m_open, (DWORD) st);
            if (k[0]) NCryptFreeObject(k[0]);
            NCryptFreeObject(prov);
            return 0;
        }
    }
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&sha, BCRYPT_SHA256_ALGORITHM, NULL, 0))) {
        str$copy_dx(err, &m_sha);
        NCryptFreeObject(k[0]);
        NCryptFreeObject(k[1]);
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
        o0 = g_key[0];
        o1 = g_key[1];
        op = g_prov;
        os = g_sha;
        g_prov = prov;
        g_key[0] = k[0];
        g_key[1] = k[1];
        g_sha = sha;
        ReleaseSRWLockExclusive(&g_mtx);
        if (o0) NCryptFreeObject(o0);
        if (o1) NCryptFreeObject(o1);
        if (op) NCryptFreeObject(op);
        if (os) BCryptCloseAlgorithmProvider(os, 0);
    }
    return 1;
}

static int sha256(BCRYPT_ALG_HANDLE alg, const unsigned char *p, size_t n, unsigned char out[32])
{
    BCRYPT_HASH_HANDLE h = NULL;
    int ok;
    if (n > 0xFFFFFFFFu) return 0;
    ok = BCRYPT_SUCCESS(BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0)) &&
         BCRYPT_SUCCESS(BCryptHashData(h, (PUCHAR) p, (ULONG) n, 0)) &&
         BCRYPT_SUCCESS(BCryptFinishHash(h, out, 32, 0));
    if (h) BCryptDestroyHash(h);
    return ok;
}

int plat_proof_sign(int old, const unsigned char *data, size_t n,
                    unsigned char *sig, size_t cap, size_t *len)
{
    unsigned char hash[32];
    BCRYPT_PKCS1_PADDING_INFO pad;
    DWORD got = 0;
    SECURITY_STATUS st = NTE_INVALID_HANDLE;
    pad.pszAlgId = BCRYPT_SHA256_ALGORITHM;
    AcquireSRWLockExclusive(&g_mtx);
    if (g_key[old ? 1 : 0] && sha256(g_sha, data, n, hash))
        st = NCryptSignHash(g_key[old ? 1 : 0], &pad, hash, sizeof hash, sig, (DWORD) cap, &got,
                            BCRYPT_PAD_PKCS1 | NCRYPT_SILENT_FLAG);
    ReleaseSRWLockExclusive(&g_mtx);
    *len = got;
    return st == ERROR_SUCCESS && got > 0;
}

/* BCRYPT_RSAPUBLIC_BLOB: header, then exponent and modulus, big-endian */
int plat_proof_public(int old, buf *modulus, buf *exponent)
{
    unsigned char blob[1024];
    DWORD got = 0;
    SECURITY_STATUS st = NTE_INVALID_HANDLE;
    const BCRYPT_RSAKEY_BLOB *h = (const BCRYPT_RSAKEY_BLOB *) blob;
    AcquireSRWLockExclusive(&g_mtx);
    if (g_key[old ? 1 : 0])
        st = NCryptExportKey(g_key[old ? 1 : 0], 0, BCRYPT_RSAPUBLIC_BLOB, NULL, blob, sizeof blob, &got, 0);
    ReleaseSRWLockExclusive(&g_mtx);
    if (st != ERROR_SUCCESS || got < sizeof *h || h->Magic != BCRYPT_RSAPUBLIC_MAGIC ||
        sizeof *h + (size_t) h->cbPublicExp + h->cbModulus > got)
        return 0;
    return buf_add(exponent, blob + sizeof *h, h->cbPublicExp) &&
           buf_add(modulus, blob + sizeof *h + h->cbPublicExp, h->cbModulus);
}

/* ======================================================================== */
/* setup side (runs as SYSTEM in the MSI, or as an administrator)           */

int key_grant_service(ULONG_PTR key, const struct dsc$descriptor *service_sid, struct dsc$descriptor *err)
{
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
    int ok = $VMS_STATUS_SUCCESS(dsc_from_w(&sid, W(service_sid), -1)) &&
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

static int create_key(NCRYPT_PROV_HANDLE prov, int slot, const struct dsc$descriptor *service_sid,
                      struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(m_create, "cannot create a proof key");
    static const $DESCRIPTOR(m_final, "cannot finalise a proof key");
    NCRYPT_KEY_HANDLE k = 0;
    DWORD bits = 2048, policy = 0, usage = NCRYPT_ALLOW_SIGNING_FLAG;
    SECURITY_STATUS st;
    st = NCryptCreatePersistedKey(prov, &k, BCRYPT_RSA_ALGORITHM, W(key_name[slot]), 0,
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

/* creates missing keys; existing keys are kept and only get their ACL
 * set again (the service SID is derived from the service name and does not
 * change, but a repair install should leave a correct ACL in any case) */
int proofkeys_create(const struct dsc$descriptor *service_sid, struct dsc$descriptor *err)
{
    NCRYPT_PROV_HANDLE prov = 0;
    int slot, ok = 1;
    if (NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) {
        str$copy_dx(err, &m_provider);
        return 0;
    }
    for (slot = 0; ok && slot < 2; slot++) {
        NCRYPT_KEY_HANDLE k = 0;
        if (NCryptOpenKey(prov, &k, W(key_name[slot]), 0, NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG) ==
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

int proofkeys_rotate(const struct dsc$descriptor *service_sid, struct dsc$descriptor *err)
{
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

void proofkeys_delete(void)
{
    NCRYPT_PROV_HANDLE prov = 0;
    int slot;
    if (NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) return;
    for (slot = 0; slot < 2; slot++) {
        NCRYPT_KEY_HANDLE k = 0;
        if (NCryptOpenKey(prov, &k, W(key_name[slot]), 0, NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG) ==
            ERROR_SUCCESS)
            NCryptDeleteKey(k, NCRYPT_SILENT_FLAG);      /* frees the handle */
    }
    NCryptFreeObject(prov);
}
