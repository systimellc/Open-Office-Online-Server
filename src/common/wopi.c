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
 * wopi.c - WOPI host calls (see wopi.h)
 */
#include "wopi.h"
#include "json.h"
#include "text.h"
#include "proof.h"
#include "plat.h"
#include "version.h"

#define CFI_MAX_BODY (1024u * 1024u)    /* CheckFileInfo is a few KiB at most */

void cfi_init(cfi *f)
{
    dsc_init(&f->base_file_name);
    dsc_init(&f->version);
    dsc_init(&f->owner_id);
    dsc_init(&f->user_id);
    dsc_init(&f->user_friendly_name);
    dsc_init(&f->brand);
    dsc_init(&f->close_url);
    dsc_init(&f->host_edit_url);
    f->size = 0;
    f->have_size = 0;
    f->disable_print = 0;
    f->disable_export = 0;
    f->restricted = 0;
    f->web_editing_disabled = 0;
    f->user_can_write = 0;
    f->read_only = 0;
    f->supports_update = 0;
    f->supports_locks = 0;
    f->supports_get_lock = 0;
    f->dup = 0;
}

void cfi_free(cfi *f)
{
    str$free1_dx(&f->base_file_name);
    str$free1_dx(&f->version);
    str$free1_dx(&f->owner_id);
    str$free1_dx(&f->user_id);
    str$free1_dx(&f->user_friendly_name);
    str$free1_dx(&f->brand);
    str$free1_dx(&f->close_url);
    str$free1_dx(&f->host_edit_url);
    cfi_init(f);
}

void wopi_trace_init(wopi_trace *t)
{
    dsc_init(&t->corr);
    dsc_init(&t->host_error);
    dsc_init(&t->host_machine);
    dsc_init(&t->host_corr);
    dsc_init(&t->lock_reason);
    dsc_init(&t->signed_note);
}

void wopi_trace_free(wopi_trace *t)
{
    str$free1_dx(&t->corr);
    str$free1_dx(&t->host_error);
    str$free1_dx(&t->host_machine);
    str$free1_dx(&t->lock_reason);
    str$free1_dx(&t->signed_note);
    str$free1_dx(&t->host_corr);
}

/* Does the host's error speak of a signature? SharePoint answers a request
 * whose proof it cannot verify with HTTP 500 and "Verifying signature
 * failed" in X-WOPI-ServerError; other hosts have words of their own, and
 * the one word they share is looked for, in any case of letters, in the
 * part of the header that reaches the log. The only signature a WOPI
 * request carries is the proof, so the word is taken to mean that. */
static int about_signature(const struct dsc$descriptor *host_error)
{
    static const $DESCRIPTOR(k_word, "SIGNATURE");
    $DESCRIPTOR_D(up);
    struct dsc$descriptor part;
    int found;
    dsc_part(&part, host_error, 0, 512);
    found = $VMS_STATUS_SUCCESS(str$upcase(&up, &part)) && str$position(&up, &k_word, NULL) != 0;
    str$free1_dx(&up);
    return found;
}

void wopi_trace_append(struct dsc$descriptor *line, const wopi_trace *t)
{
    static const $DESCRIPTOR(k_says, "; host says: ");
    static const $DESCRIPTOR(k_by, "; answered by ");
    static const $DESCRIPTOR(k_lock, "; lock refused because: ");
    struct dsc$descriptor part;
    /* a log line: its STR$ statuses are not checked (see dsc.h). The host
     * decides how long its headers are; the log line does not follow it
     * beyond 512 bytes each. */
    if (t->host_error.dsc$w_length) {
        dsc_part(&part, &t->host_error, 0, 512);
        str$concat(line, line, &k_says, &part, DSC_END);
        /* the one failure this server can say more about than the host
         * did: what it signed, and what to do on the host (call()) */
        if (t->signed_note.dsc$w_length) str$append(line, &t->signed_note);
    }
    if (t->lock_reason.dsc$w_length) {
        dsc_part(&part, &t->lock_reason, 0, 512);
        str$concat(line, line, &k_lock, &part, DSC_END);
    }
    if (t->host_machine.dsc$w_length) {
        dsc_part(&part, &t->host_machine, 0, 512);
        str$concat(line, line, &k_by, &part, DSC_END);
    }
    /* SharePoint's correlation id: a GUID, 36 characters; more is not one */
    if (t->host_corr.dsc$w_length) {
        static const $DESCRIPTOR(k_spcorr, "; SharePoint correlation ");
        dsc_part(&part, &t->host_corr, 0, 64);
        str$concat(line, line, &k_spcorr, &part, DSC_END);
    }
}

int wopi_corr_new(struct dsc$descriptor *out)
{
    static const $DESCRIPTOR(k_dash, "-");
    unsigned char r[16];
    $DESCRIPTOR_D(id);
    unsigned int st;
    if (!plat_random(r, sizeof r)) return 0;
    /* RFC 4122, 4.4: version 4 in the high nibble of byte 6, the variant
     * bits 10 in byte 8 - a host that parses the value as a GUID gets one */
    r[6] = (unsigned char) ((r[6] & 0x0F) | 0x40);
    r[8] = (unsigned char) ((r[8] & 0x3F) | 0x80);
    st = dsc_append_hex(&id, r, 4);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(&id, &k_dash);
    if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_hex(&id, r + 4, 2);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(&id, &k_dash);
    if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_hex(&id, r + 6, 2);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(&id, &k_dash);
    if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_hex(&id, r + 8, 2);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(&id, &k_dash);
    if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_hex(&id, r + 10, 6);
    if ($VMS_STATUS_SUCCESS(st)) st = str$copy_dx(out, &id);
    str$free1_dx(&id);
    return $VMS_STATUS_SUCCESS(st);
}

/*
 * The request URL: WOPISrc (+ "/contents") with the access token as a
 * query parameter, percent-encoded. This exact string is what is sent and
 * what the proof signs. *shown is how much of it may be shown to anybody:
 * the bytes up to and including "access_token=".
 */
static unsigned int request_url(struct dsc$descriptor *out, const url_t *src, const struct dsc$descriptor *token,
                                int contents, size_t *shown)
{
    static const $DESCRIPTOR(k_contents, "/contents");
    static const $DESCRIPTOR(k_none, "");
    static const $DESCRIPTOR(k_qm, "?");
    static const $DESCRIPTOR(k_amp, "&");
    static const $DESCRIPTOR(k_token, "access_token=");
    unsigned int st;
    if (src->query.dsc$w_length)
        st = str$concat(out, &src->origin, &src->path, contents ? &k_contents : &k_none, &k_qm, &src->query,
                        &k_amp, &k_token, DSC_END);
    else
        st = str$concat(out, &src->origin, &src->path, contents ? &k_contents : &k_none, &k_qm, &k_token,
                        DSC_END);
    *shown = out->dsc$w_length;
    if ($VMS_STATUS_SUCCESS(st)) st = url_enc_append(out, token);
    return st;
}

/*
 * What this call signed, for the log line of a host that answers that the
 * signature did not verify (wopi.h).
 *
 * A host checks the proof with the public key it read from this server's
 * discovery document, and over the URL as the request reached it. It
 * reads discovery when it is connected to the server and then keeps the
 * key: SharePoint does until Update-SPWOPIProofKey (or a new binding)
 * makes it read again - it does not come back by itself when a signature
 * stops verifying. So the usual cause is a key that is no longer this
 * server's: the server was installed anew (another computer, or uninstall
 * --purge, both of which mean new keys), or its keys were rotated twice
 * since the host read them (one rotation is covered: X-WOPI-ProofOld is
 * signed with the key the host still has). The other cause is a URL that
 * changed on the way - a reverse proxy in front of the host that turns
 * https into http or one name into another: the host then computes the
 * proof over another URL than was signed.
 *
 * The note names the remedy for the first and gives the evidence for the
 * second: SharePoint writes the URL it checked into its own log (category
 * WOPI, with the length of the token), so the two can be laid side by
 * side. shown bytes of the URL are in the note: up to "access_token=".
 * The token is the user's key to the document and is in no log.
 *
 * A log text: its STR$ statuses are not checked (see dsc.h); what cannot
 * be built is left out.
 */
static void signed_note(wopi_trace *t, const struct dsc$descriptor *full, size_t shown,
                        const struct dsc$descriptor *token, uint64_t ticks)
{
    static const $DESCRIPTOR(k_what, "; the host checks this server's signature with the public key it read from "
                                     "discovery when it was connected - no longer the right one after this server "
                                     "was installed anew or its proof keys were rotated twice. On a SharePoint "
                                     "server: Update-SPWOPIProofKey. If that does not help, compare with the "
                                     "host's log what was signed: the URL '");
    static const $DESCRIPTOR(k_token, "' followed by the token (");
    static const $DESCRIPTOR(k_stamp, " bytes), and the time stamp ");
    $DESCRIPTOR_D(up);
    struct dsc$descriptor part;
    dsc_part(&part, full, 0, shown);
    /* upper case, as it is in the signed data and in the host's log */
    if (!$VMS_STATUS_SUCCESS(str$upcase(&up, &part))) return;
    str$concat(&t->signed_note, &k_what, &up, &k_token, DSC_END);
    dsc_append_u64(&t->signed_note, token->dsc$w_length);
    str$append(&t->signed_note, &k_stamp);
    dsc_append_u64(&t->signed_note, ticks);
    str$free1_dx(&up);
}

/*
 * The extras of a write (editing) call; NULL for a plain GET (CheckFileInfo,
 * GetFile). override is the X-WOPI-Override value (LOCK, UNLOCK, ...); lock
 * and oldlock go into X-WOPI-Lock / X-WOPI-OldLock when set; req_file (len
 * bytes) is the POST body (PutFile); cur receives the X-WOPI-Lock of the
 * response (a lock conflict), emptied when the header is absent.
 */
typedef struct wopi_extra {
    const struct dsc$descriptor *override;
    const struct dsc$descriptor *lock;
    const struct dsc$descriptor *oldlock;
    const struct dsc$descriptor *req_file;
    uint64_t req_len;
    struct dsc$descriptor *cur;
} wopi_extra;

/* one more request header; 0 when the list is full (HTTP_MAX_XHDR), which
 * no call reaches - but a header silently left out would be worse than a
 * call that fails */
static int add_hdr(http_get *g, const struct dsc$descriptor *name, const struct dsc$descriptor *value)
{
    if (g->nh == HTTP_MAX_XHDR) return 0;
    g->hname[g->nh] = name;
    g->hval[g->nh++] = value;
    return 1;
}

/* one more response header to capture into dst */
static int add_want(http_get *g, const struct dsc$descriptor *name, struct dsc$descriptor *dst)
{
    if (g->nwant == HTTP_MAX_WANT) return 0;
    g->want_hdr[g->nwant] = name;
    g->got_hdr[g->nwant++] = dst;
    return 1;
}

/* the request goes to the URL just built; the parsed form is needed by the
 * HTTP client (host, port, path) */
static int call(const config *c, const url_t *src, const struct dsc$descriptor *token, int contents,
                const wopi_extra *x, unsigned int zone, size_t max, buf *body,
                const struct dsc$descriptor *file, wopi_trace *t, int *status, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(h_proof, "X-WOPI-Proof");
    static const $DESCRIPTOR(h_proof_old, "X-WOPI-ProofOld");
    static const $DESCRIPTOR(h_stamp, "X-WOPI-TimeStamp");
    static const $DESCRIPTOR(h_max, "X-WOPI-MaxExpectedSize");
    static const $DESCRIPTOR(h_override, "X-WOPI-Override");
    static const $DESCRIPTOR(h_lock, "X-WOPI-Lock");
    static const $DESCRIPTOR(h_oldlock, "X-WOPI-OldLock");
    static const $DESCRIPTOR(h_lock_resp, "X-WOPI-Lock");
    static const $DESCRIPTOR(h_auth, "Authorization");
    static const $DESCRIPTOR(k_bearer, "Bearer ");
    static const $DESCRIPTOR(h_version, "X-WOPI-ClientVersion");
    static const $DESCRIPTOR(v_version, WOPI_VERSION_STR);
    static const $DESCRIPTOR(h_corr, "X-WOPI-CorrelationId");
    static const $DESCRIPTOR(h_host_error, "X-WOPI-ServerError");
    static const $DESCRIPTOR(h_host_machine, "X-WOPI-MachineName");
    static const $DESCRIPTOR(h_lock_reason, "X-WOPI-LockFailureReason");
    static const $DESCRIPTOR(h_host_corr, "SPRequestGuid");
    static const $DESCRIPTOR(k_post, "POST");
    static const $DESCRIPTOR(m_url, "cannot build the request URL");
    static const $DESCRIPTOR(m_sign, "cannot sign the request (proof key unavailable)");
    static const $DESCRIPTOR(m_reach, "WOPI host not reachable");
    static const $DESCRIPTOR(k_sep, ": ");
    $DESCRIPTOR_D(full);
    $DESCRIPTOR_D(proof);
    $DESCRIPTOR_D(proof_old);
    $DESCRIPTOR_D(stamp);
    $DESCRIPTOR_D(maxs);
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(auth);
    url_t u;
    http_get g;
    wopi_trace mine;
    uint64_t ticks = plat_ticks();
    size_t shown = 0;
    int ok = 0, hdrs = 1;

    url_init(&u);
    http_get_init(&g);
    wopi_trace_init(&mine);
    /* a caller without a trace still sends a correlation id: the host's
     * log entry can then be matched by time and client address at least */
    if (!t) t = &mine;
    str$free1_dx(&t->host_error);
    str$free1_dx(&t->host_machine);
    str$free1_dx(&t->lock_reason);
    str$free1_dx(&t->signed_note);
    str$free1_dx(&t->host_corr);
    if (!t->corr.dsc$w_length) wopi_corr_new(&t->corr);
    *status = 0;
    if (x && x->cur) str$free1_dx(x->cur);
    if (!$VMS_STATUS_SUCCESS(request_url(&full, src, token, contents, &shown)) || !url_parse(&u, &full, &why)) {
        str$copy_dx(err, &m_url);
        goto done;
    }
    /* the proof signs the exact URL and the access token; the method and
     * the override header are not part of the signed data (MS-WOPI) */
    if (!proof_sign(token, &full, ticks, zone, &proof, &proof_old)) {
        str$copy_dx(err, &m_sign);
        goto done;
    }
    if (!$VMS_STATUS_SUCCESS(dsc_append_u64(&stamp, ticks))) {
        str$copy_dx(err, &m_url);
        goto done;
    }
    /* MS-WOPI 2.2.1: "Authorization: Bearer <token>" MUST be in every
     * request - the token in the URL alone is what the newer WOPI REST
     * documentation settles for, and a host written to the older text may
     * insist on the header. The HTTP client follows no redirect, so the
     * header cannot travel further than the URL does. */
    if (!$VMS_STATUS_SUCCESS(str$concat(&auth, &k_bearer, token, DSC_END))) {
        str$copy_dx(err, &m_url);
        goto done;
    }
    g.url = &u;
    g.full = &full;
    hdrs = add_hdr(&g, &h_proof, &proof) && add_hdr(&g, &h_proof_old, &proof_old) && add_hdr(&g, &h_stamp, &stamp) &&
           add_hdr(&g, &h_auth, &auth) &&
           /* for the host's log only: which build is calling, and the id
            * that links its log entry to ours */
           add_hdr(&g, &h_version, &v_version) && (!t->corr.dsc$w_length || add_hdr(&g, &h_corr, &t->corr));
    /* what the host says when it fails, and which of its servers said it */
    hdrs = hdrs && add_want(&g, &h_host_error, &t->host_error) && add_want(&g, &h_host_machine, &t->host_machine) &&
           add_want(&g, &h_host_corr, &t->host_corr);
    if (x && x->override) {
        hdrs = hdrs && add_hdr(&g, &h_override, x->override) && (!x->lock || add_hdr(&g, &h_lock, x->lock)) &&
               (!x->oldlock || add_hdr(&g, &h_oldlock, x->oldlock)) &&
               add_want(&g, &h_lock_reason, &t->lock_reason) &&
               (!x->cur || add_want(&g, &h_lock_resp, x->cur));
        g.method = &k_post;
        g.req_file = x->req_file;
        g.req_len = x->req_len;
    }
    if (contents && !(x && x->override)) {
        /* MS-WOPI GetFile: the host may refuse a file larger than this
         * instead of sending it; we enforce the limit either way */
        if (!$VMS_STATUS_SUCCESS(dsc_append_u64(&maxs, (uint64_t) max))) {
            str$copy_dx(err, &m_url);
            goto done;
        }
        hdrs = hdrs && add_hdr(&g, &h_max, &maxs);
    }
    if (!hdrs) {
        str$copy_dx(err, &m_url);
        goto done;
    }
    g.max_body = max;
    g.body = body;
    g.file = file;
    g.plain_ok = c->allow_http;
    if (!plat_http_get(c, &g)) {
        if (g.err.dsc$w_length) str$concat(err, &m_reach, &k_sep, &g.err, DSC_END);
        else str$copy_dx(err, &m_reach);
        goto done;
    }
    *status = g.status;
    /* a host that could not verify the proof: say what was signed, while
     * the URL is still here (signed_note) */
    if (t->host_error.dsc$w_length && about_signature(&t->host_error)) signed_note(t, &full, shown, token, ticks);
    ok = 1;
done:
    /* the URL and the Authorization value contain the token */
    if (full.dsc$a_pointer) mem_fill(full.dsc$a_pointer, 0, full.dsc$w_length);
    if (auth.dsc$a_pointer) mem_fill(auth.dsc$a_pointer, 0, auth.dsc$w_length);
    str$free1_dx(&full);
    str$free1_dx(&auth);
    wopi_trace_free(&mine);
    str$free1_dx(&proof);
    str$free1_dx(&proof_old);
    str$free1_dx(&stamp);
    str$free1_dx(&maxs);
    str$free1_dx(&why);
    str$free1_dx(&g.err);
    url_free(&u);
    return ok;
}

/* the common shape of the lock operations: a POST with an override and,
 * usually, a lock id; the current lock comes back in cur on a conflict */
static int lock_op(const config *c, const url_t *src, const struct dsc$descriptor *token,
                   const struct dsc$descriptor *override, const struct dsc$descriptor *lock,
                   const struct dsc$descriptor *oldlock, unsigned int zone, wopi_trace *t, int *status,
                   struct dsc$descriptor *cur, struct dsc$descriptor *err)
{
    wopi_extra x;
    mem_fill(&x, 0, sizeof x);
    x.override = override;
    x.lock = lock;
    x.oldlock = oldlock;
    x.cur = cur;
    return call(c, src, token, 0, &x, zone, 0, NULL, NULL, t, status, err);
}

int wopi_lock(const config *c, const url_t *src, const struct dsc$descriptor *token,
              const struct dsc$descriptor *lock, unsigned int zone, wopi_trace *t, int *status,
              struct dsc$descriptor *cur, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(o_lock, "LOCK");
    return lock_op(c, src, token, &o_lock, lock, NULL, zone, t, status, cur, err);
}

int wopi_refresh_lock(const config *c, const url_t *src, const struct dsc$descriptor *token,
                      const struct dsc$descriptor *lock, unsigned int zone, wopi_trace *t, int *status,
                      struct dsc$descriptor *cur, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(o_refresh, "REFRESH_LOCK");
    return lock_op(c, src, token, &o_refresh, lock, NULL, zone, t, status, cur, err);
}

int wopi_unlock(const config *c, const url_t *src, const struct dsc$descriptor *token,
                const struct dsc$descriptor *lock, unsigned int zone, wopi_trace *t, int *status,
                struct dsc$descriptor *cur, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(o_unlock, "UNLOCK");
    return lock_op(c, src, token, &o_unlock, lock, NULL, zone, t, status, cur, err);
}

int wopi_unlock_and_relock(const config *c, const url_t *src, const struct dsc$descriptor *token,
                           const struct dsc$descriptor *newlock, const struct dsc$descriptor *oldlock,
                           unsigned int zone, wopi_trace *t, int *status, struct dsc$descriptor *cur,
                           struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(o_lock, "LOCK");
    return lock_op(c, src, token, &o_lock, newlock, oldlock, zone, t, status, cur, err);
}

int wopi_get_lock(const config *c, const url_t *src, const struct dsc$descriptor *token, unsigned int zone,
                  wopi_trace *t, int *status, struct dsc$descriptor *cur, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(o_get, "GET_LOCK");
    /* GET_LOCK carries no lock id; the current lock comes back in cur */
    return lock_op(c, src, token, &o_get, NULL, NULL, zone, t, status, cur, err);
}

int wopi_put_file(const config *c, const url_t *src, const struct dsc$descriptor *token,
                  const struct dsc$descriptor *lock, const struct dsc$descriptor *file, uint64_t len,
                  unsigned int zone, wopi_trace *t, int *status, struct dsc$descriptor *cur,
                  struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(o_put, "PUT");
    wopi_extra x;
    mem_fill(&x, 0, sizeof x);
    x.override = &o_put;
    x.lock = lock;
    x.req_file = file;
    x.req_len = len;
    x.cur = cur;
    /* contents = 1: the POST goes to WOPISrc/contents */
    return call(c, src, token, 1, &x, zone, 0, NULL, NULL, t, status, err);
}

static int set_once(cfi *f, struct dsc$descriptor *dst, const json_val *v)
{
    if (dst->dsc$w_length) { f->dup = 1; return 0; }
    if (v->type != J_STR) return 1;         /* wrong type: treated as absent */
    return $VMS_STATUS_SUCCESS(str$copy_dx(dst, &v->str));
}

static int bool_of(const json_val *v) { return v->type == J_TRUE; }

/* member names are compared exactly (STR$COMPARE_EQL): JSON keys are case
 * sensitive, and MS-WOPI spells them like this */
static int key_is(const struct dsc$descriptor *key, const struct dsc$descriptor *name)
{
    return str$compare_eql(key, name) == 0;
}

/*
 * Each member we use may appear only once: with duplicate keys, different
 * JSON parsers take the first or the last value, and a host-side proxy
 * could then see another file name or size than we do.
 */
static int cfi_member(void *ctx, const struct dsc$descriptor *key, const json_val *v)
{
    static const $DESCRIPTOR(k_base, "BaseFileName");
    static const $DESCRIPTOR(k_version, "Version");
    static const $DESCRIPTOR(k_owner, "OwnerId");
    static const $DESCRIPTOR(k_user, "UserId");
    static const $DESCRIPTOR(k_friendly, "UserFriendlyName");
    static const $DESCRIPTOR(k_brand, "BreadcrumbBrandName");
    static const $DESCRIPTOR(k_close, "CloseUrl");
    static const $DESCRIPTOR(k_hostedit, "HostEditUrl");
    static const $DESCRIPTOR(k_size, "Size");
    static const $DESCRIPTOR(k_dprint, "DisablePrint");
    static const $DESCRIPTOR(k_dexport, "DisableExport");
    static const $DESCRIPTOR(k_hprint, "HidePrintOption");
    static const $DESCRIPTOR(k_hexport, "HideExportOption");
    static const $DESCRIPTOR(k_restricted, "RestrictedWebViewOnly");
    static const $DESCRIPTOR(k_protect, "ProtectInClient");
    static const $DESCRIPTOR(k_noedit, "WebEditingDisabled");
    static const $DESCRIPTOR(k_canwrite, "UserCanWrite");
    static const $DESCRIPTOR(k_readonly, "ReadOnly");
    static const $DESCRIPTOR(k_supupdate, "SupportsUpdate");
    static const $DESCRIPTOR(k_suplocks, "SupportsLocks");
    static const $DESCRIPTOR(k_supgetlock, "SupportsGetLock");
    cfi *f = (cfi *) ctx;
    if (key_is(key, &k_base)) return set_once(f, &f->base_file_name, v);
    if (key_is(key, &k_version)) return set_once(f, &f->version, v);
    if (key_is(key, &k_owner)) return set_once(f, &f->owner_id, v);
    if (key_is(key, &k_user)) return set_once(f, &f->user_id, v);
    if (key_is(key, &k_friendly)) return set_once(f, &f->user_friendly_name, v);
    if (key_is(key, &k_brand)) return set_once(f, &f->brand, v);
    if (key_is(key, &k_close)) return set_once(f, &f->close_url, v);
    if (key_is(key, &k_hostedit)) return set_once(f, &f->host_edit_url, v);
    if (key_is(key, &k_size)) {
        if (f->have_size) { f->dup = 1; return 0; }
        if (v->type != J_NUM || !v->is_int || v->num < 0) return 0;
        f->size = v->num;
        f->have_size = 1;
        return 1;
    }
    if (key_is(key, &k_dprint)) { f->disable_print |= bool_of(v); return 1; }
    if (key_is(key, &k_dexport)) { f->disable_export |= bool_of(v); return 1; }
    if (key_is(key, &k_hprint)) { f->disable_print |= bool_of(v); return 1; }
    if (key_is(key, &k_hexport)) { f->disable_export |= bool_of(v); return 1; }
    /* MS-WOPI 3.3.5.1.1.2: with RestrictedWebViewOnly the client "MUST NOT
     * allow the user to download the file or open the file in a separate
     * application", with ProtectInClient it should prevent copying and
     * printing, and with WebEditingDisabled it must not offer its editor -
     * which says nothing about the user's rights (that is UserCanWrite) */
    if (key_is(key, &k_restricted)) { f->restricted |= bool_of(v); return 1; }
    if (key_is(key, &k_protect)) { f->restricted |= bool_of(v); return 1; }
    if (key_is(key, &k_noedit)) { f->web_editing_disabled |= bool_of(v); return 1; }
    /* write capability: booleans, absent means false (view only) */
    if (key_is(key, &k_canwrite)) { f->user_can_write |= bool_of(v); return 1; }
    if (key_is(key, &k_readonly)) { f->read_only |= bool_of(v); return 1; }
    if (key_is(key, &k_supupdate)) { f->supports_update |= bool_of(v); return 1; }
    if (key_is(key, &k_suplocks)) { f->supports_locks |= bool_of(v); return 1; }
    if (key_is(key, &k_supgetlock)) { f->supports_get_lock |= bool_of(v); return 1; }
    return 1;
}

int wopi_check_file_info(const config *c, const url_t *src, const struct dsc$descriptor *token,
                         unsigned int zone, cfi *f, wopi_trace *t, int *status, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(m_status, "unexpected status");
    static const $DESCRIPTOR(m_dup, "CheckFileInfo has duplicate members");
    static const $DESCRIPTOR(m_json, "CheckFileInfo is not valid JSON");
    static const $DESCRIPTOR(m_lacks, "CheckFileInfo lacks BaseFileName or Size");
    buf body;
    int ok = 0;
    buf_init(&body, zone, CFI_MAX_BODY);
    if (!call(c, src, token, 0, NULL, zone, CFI_MAX_BODY, &body, NULL, t, status, err)) goto done;
    if (*status != 200) {
        /* the caller logs the status with the reason (and reads it) */
        str$copy_dx(err, &m_status);
        goto done;
    }
    if (!json_members(body.p, body.len, cfi_member, f)) {
        str$copy_dx(err, f->dup ? &m_dup : &m_json);
        goto done;
    }
    if (!f->base_file_name.dsc$w_length || !f->have_size) {
        str$copy_dx(err, &m_lacks);
        goto done;
    }
    ok = 1;
done:
    buf_free(&body);
    return ok;
}

int wopi_get_file(const config *c, const url_t *src, const struct dsc$descriptor *token, uint64_t max,
                  const struct dsc$descriptor *file, unsigned int zone, wopi_trace *t, int *status,
                  struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(m_status, "unexpected status");
    if (!call(c, src, token, 1, NULL, zone, (size_t) max, NULL, file, t, status, err)) return 0;
    if (*status != 200) {
        str$copy_dx(err, &m_status);
        return 0;
    }
    return 1;
}
