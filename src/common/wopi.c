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
#include "wopiblk.h"   /* the server's control block ids */
#include "json.h"
#include "text.h"
#include "proof.h"
#include "plat.h"
#include "rnd.h"
#include "version.h"

#define CFI_MAX_BODY (1024u * 1024u)    /* CheckFileInfo is a few KiB at most */
/* EnumerateChildren: a line of a few hundred bytes per file of a notebook,
 * and a notebook has tens of sections - this is thousands of them */
#define CHILDREN_MAX_BODY (4u * 1024u * 1024u)
/* call()'s "contents": which resource of the file or folder is asked */
enum { WOPI_ITSELF = 0, WOPI_CONTENTS = 1, WOPI_CHILDREN = 2 };

/*
* Function: cfi_init
*
* Description: Makes f an empty CheckFileInfo answer: empty strings, no size,
*              and every flag 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       f          cfi *     -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       The control block head first (dsc.h, "control blocks")
*   2026-12-12  Bruli       Claude       SupportsCobalt
*
* Copyright: (C) Bruli, 2026
*
*/
void cfi_init(cfi *f)
{
    blk_init(&f->blk, cfi_BID, sizeof *f);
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
    f->supports_cobalt = 0;
    f->supports_get_lock = 0;
    f->dup = 0;
}

/*
* Function: cfi_free
*
* Description: frees the strings and re-initialises: safe to call twice, and on
*              a cfi that a failed CheckFileInfo filled only in part
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       f          cfi *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if f is not a
*               valid cfi.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
void cfi_free(cfi *f)
{
    BLK_IN(f, cfi);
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

/*
* Function: wopi_trace_init
*
* Description: valid empty descriptors, so wopi_trace_free and the log code may
*              be used whether or not a call to the host was ever made
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       t          wopi_trace *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       The control block head first (dsc.h, "control blocks")
*   2026-12-13  Bruli       Claude       The answer's Content-Type and Content-Encoding
*
* Copyright: (C) Bruli, 2026
*
*/
void wopi_trace_init(wopi_trace *t)
{
    blk_init(&t->blk, wopi_trace_BID, sizeof *t);
    dsc_init(&t->corr);
    dsc_init(&t->host_error);
    dsc_init(&t->host_machine);
    dsc_init(&t->host_corr);
    dsc_init(&t->lock_reason);
    dsc_init(&t->signed_note);
    dsc_init(&t->answer_type);
    dsc_init(&t->answer_coding);
}

/*
* Function: wopi_trace_free
*
* Description: Gives back the strings that a call to the host left in t for the
*              log (correlation ids, the host's error, machine and lock reason,
*              the note about the signed URL).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       t          wopi_trace *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if t is not a
*               valid wopi_trace.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       The answer's Content-Type and Content-Encoding
*
* Copyright: (C) Bruli, 2026
*
*/
void wopi_trace_free(wopi_trace *t)
{
    BLK_IN(t, wopi_trace);
    str$free1_dx(&t->corr);
    str$free1_dx(&t->host_error);
    str$free1_dx(&t->host_machine);
    str$free1_dx(&t->lock_reason);
    str$free1_dx(&t->signed_note);
    str$free1_dx(&t->host_corr);
    str$free1_dx(&t->answer_type);
    str$free1_dx(&t->answer_coding);
}

/*
* Function: about_signature
*
* Description: Does the host's error speak of a signature? SharePoint answers a
*              request whose proof it cannot verify with HTTP 500 and
*              "Verifying signature failed" in X-WOPI-ServerError; other hosts
*              have words of their own, and the one word they share is looked
*              for, in any case of letters, in the part of the header that
*              reaches the log. The only signature a WOPI request carries is
*              the proof, so the word is taken to mean that.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       host_error  dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host_error
*               is not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int about_signature(const struct dsc$descriptor *host_error)
{
    DSC_IN(host_error);
    static const $DESCRIPTOR(k_word, "SIGNATURE");
    $DESCRIPTOR_D(up);
    struct dsc$descriptor part;
    int found;
    dsc_part(&part, host_error, 0, 512);
    found = $VMS_STATUS_SUCCESS(str$upcase(&up, &part)) && str$position(&up, &k_word, NULL) != 0;
    str$free1_dx(&up);
    return found;
}

/*
* Function: wopi_trace_append
*
* Description: appends "; host says: ...; answered by ...; lock refused because
*              ...; SharePoint correlation ..." - whatever of it the host
*              supplied - to a log line, and the signed_note behind the host's
*              words it belongs to. Each part from the host is cut to 512
*              bytes; plat_log() makes the whole line safe to write.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  -               IN/OUT
*       t          wopi_trace *      const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if t is not a
*               valid wopi_trace.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
void wopi_trace_append(struct dsc$descriptor *line, const wopi_trace *t)
{
    DSC_IN(line);
    BLK_IN(t, wopi_trace);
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

/*
* Function: wopi_answer_append
*
* Description: appends "; the answer's Content-Type: ...; its Content-Encoding:
*              ..." - whichever of the two the host sent, each cut to 128 bytes
*              - to a log line about an answer that could not be read.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  -               IN/OUT
*       t          wopi_trace *      const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if t is not a
*               valid wopi_trace.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (an answer of SharePoint the reader did not know)
*
* Copyright: (C) Bruli, 2026
*
*/
void wopi_answer_append(struct dsc$descriptor *line, const wopi_trace *t)
{
    DSC_IN(line);
    BLK_IN(t, wopi_trace);
    static const $DESCRIPTOR(k_type, "; the answer's Content-Type: ");
    static const $DESCRIPTOR(k_coding, "; its Content-Encoding: ");
    struct dsc$descriptor part;
    /* a log line: its STR$ statuses are not checked (see dsc.h); the host
     * decides how long its headers are, the line takes 128 bytes of each */
    if (t->answer_type.dsc$w_length) {
        dsc_part(&part, &t->answer_type, 0, 128);
        str$concat(line, line, &k_type, &part, DSC_END);
    }
    if (t->answer_coding.dsc$w_length) {
        dsc_part(&part, &t->answer_coding, 0, 128);
        str$concat(line, line, &k_coding, &part, DSC_END);
    }
}

/*
* Function: wopi_corr_new
*
* Description: a new correlation id: a random (version 4) UUID in the
*              lower-case 8-4-4-4-12 form that Office itself sends and hosts
*              expect. 0 without randomness - a call then goes out without the
*              header.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Through rnd_bytes: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; writes
*               the Event Log.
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
int wopi_corr_new(struct dsc$descriptor *out)
{
    DSC_IN(out);
    static const $DESCRIPTOR(k_dash, "-");
    unsigned char r_[16];
    /* the sixteen bytes as a string, and the five groups of a GUID's text
     * as parts of it - clamped to it by dsc_part; r: the same bytes, read
     * and written through it */
    struct dsc$descriptor all, part;
    struct dsc64$descriptor r;
    $DESCRIPTOR_D(id);
    unsigned int st;
    /* zeroed before it is described and filled: no byte of the id can be a
     * leftover of the stack if the generator fills less than it says */
    mem_fill(r_, 0, sizeof r_);
    dsc_view(&all, r_, sizeof r_);
    dsc64_view(&r, r_, sizeof r_);
    if (!rnd_bytes(&all)) return 0;
    /* RFC 4122, 4.4: version 4 in the high nibble of byte 6, the variant
     * bits 10 in byte 8 - a host that parses the value as a GUID gets one */
    wr_u8(&r, 6, (rd_u8(&r, 6) & 0x0Fu) | 0x40u);
    wr_u8(&r, 8, (rd_u8(&r, 8) & 0x3Fu) | 0x80u);
    dsc_part(&part, &all, 0, 4);
    st = dsc_append_hex(&id, &part);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(&id, &k_dash);
    dsc_part(&part, &all, 4, 2);
    if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_hex(&id, &part);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(&id, &k_dash);
    dsc_part(&part, &all, 6, 2);
    if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_hex(&id, &part);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(&id, &k_dash);
    dsc_part(&part, &all, 8, 2);
    if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_hex(&id, &part);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(&id, &k_dash);
    dsc_part(&part, &all, 10, 6);
    if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_hex(&id, &part);
    if ($VMS_STATUS_SUCCESS(st)) st = str$copy_dx(out, &id);
    str$free1_dx(&id);
    return $VMS_STATUS_SUCCESS(st);
}

/*
* Function: token_char
*
* Description: Whether c is one of the characters of a Bearer token before its
*              closing "=": RFC 6750 (2.1) b64token - the letters, the digits
*              and - . _ ~ + /.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       c          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (security review 2026-12-20, finding 1: what a Bearer token holds)
*
* Copyright: (C) Bruli, 2026
*
*/
static int token_char(unsigned int c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
           c == '_' || c == '~' || c == '+' || c == '/';
}

/*
* Function: wopi_token_ok
*
* Description: Whether tok has the shape of a Bearer token (RFC 6750, 2.1): one
*              or more of the characters token_char names, then any number of
*              "=". 1, or 0 with the place of the first byte that does not fit
*              in *at (the token's length for an empty token or one of "="
*              only: nothing stands before the "="). The token comes from
*              outside - the browser's form, or the Url of a child the host
*              lists - and is written, as it is, into the Authorization header
*              of every request this server makes with it (call): a CR or LF in
*              it would end that header and begin another of the sender's
*              choosing, signed with this server's proof key. A header value
*              may hold more than this alphabet, but a Bearer credential may
*              not, and the hosts this server serves send tokens of base64url
*              and dots (JSON Web Tokens). Each place a token comes in refuses
*              one that is not of this shape (launch, child_src); call() holds
*              it again, and add_hdr and the HTTP client hold every header to
*              http_field_ok.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       tok        dsc$descriptor *  const           IN
*       at         size_t *          -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (security review 2026-12-20, finding 1: CR LF in the access token)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_token_ok(const struct dsc$descriptor *tok, size_t *at)
{
    DSC_IN(tok);
    size_t n = tok->dsc$w_length, body = n, i;
    /* the "=" at its end, from the end back: the token proper ends there */
    while (body > 0 && ch_at(tok, body - 1) == '=')
        body--;
    for (i = 0; i < body && token_char(ch_at(tok, i)); i++)
        ;
    *at = body > 0 ? i : n;
    return body > 0 && i == body;
}

/*
* Function: request_url
*
* Description: The request URL: WOPISrc (+ "/contents") with the access token
*              as a query parameter, percent-encoded. This exact string is what
*              is sent and what the proof signs. *shown is how much of it may
*              be shown to anybody: the bytes up to and including
*              "access_token=".
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       contents   int               -               IN
*       shown      size_t *          -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or token
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if src is not a
*               valid url_t.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       /children for EnumerateChildren
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int request_url(struct dsc$descriptor *out, const url_t *src, const struct dsc$descriptor *token,
                                int contents, size_t *shown)
{
    DSC_IN(out);
    BLK_IN(src, url_t);
    DSC_IN(token);
    static const $DESCRIPTOR(k_contents, "/contents");
    static const $DESCRIPTOR(k_children, "/children");
    static const $DESCRIPTOR(k_none, "");
    /* what follows the resource: its contents (GetFile, PutFile), the
     * children of a folder (EnumerateChildren), or nothing */
    const struct dsc$descriptor *tail = contents == WOPI_CONTENTS ? &k_contents :
                                        contents == WOPI_CHILDREN ? &k_children : &k_none;
    static const $DESCRIPTOR(k_qm, "?");
    static const $DESCRIPTOR(k_amp, "&");
    static const $DESCRIPTOR(k_token, "access_token=");
    unsigned int st;
    if (src->query.dsc$w_length)
        st = str$concat(out, &src->origin, &src->path, tail, &k_qm, &src->query,
                        &k_amp, &k_token, DSC_END);
    else
        st = str$concat(out, &src->origin, &src->path, tail, &k_qm, &k_token,
                        DSC_END);
    *shown = out->dsc$w_length;
    if ($VMS_STATUS_SUCCESS(st)) st = url_enc_append(out, token);
    return st;
}

/*
* Function: signed_note
*
* Description: What this call signed, for the log line of a host that answers
*              that the signature did not verify (wopi.h).
*
*              A host checks the proof with the public key it read from this
*              server's discovery document, and over the URL as the request
*              reached it. It reads discovery when it is connected to the
*              server and then keeps the key: SharePoint does until
*              Update-SPWOPIProofKey (or a new binding) makes it read again -
*              it does not come back by itself when a signature stops
*              verifying. So the usual cause is a key that is no longer this
*              server's: the server was installed anew (another computer, or
*              uninstall
*              --purge, both of which mean new keys), or its keys were rotated twice
*              since the host read them (one rotation is covered:
*              X-WOPI-ProofOld is signed with the key the host still has). The
*              other cause is a URL that changed on the way - a reverse proxy
*              in front of the host that turns https into http or one name into
*              another: the host then computes the proof over another URL than
*              was signed.
*
*              The note names the remedy for the first and gives the evidence
*              for the second: SharePoint writes the URL it checked into its
*              own log (category WOPI, with the length of the token), so the
*              two can be laid side by side. shown bytes of the URL are in the
*              note: up to "access_token=". The token is the user's key to the
*              document and is in no log.
*
*              A log text: its STR$ statuses are not checked (see dsc.h); what
*              cannot be built is left out.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       t          wopi_trace *      -               IN/OUT
*       full       dsc$descriptor *  const           IN
*       shown      size_t            -               IN
*       token      dsc$descriptor *  const           IN
*       ticks      uint64_t          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if full or
*               token are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if t is not a
*               valid wopi_trace.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of t strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static void signed_note(wopi_trace *t, const struct dsc$descriptor *full, size_t shown,
                        const struct dsc$descriptor *token, uint64_t ticks)
{
    BLK_IN(t, wopi_trace);
    DSC_IN(full);
    DSC_IN(token);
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
    /* X-WOPI-RelativeTarget of a GET (EnumerateChildren of a folder below
     * the one addressed, wopi_children): already UTF-7, as MS-WOPI says */
    const struct dsc$descriptor *relative;
    /* X-WOPI-Size: the length of the body in decimal - MS-WOPI names it
     * for ExecuteCellStorageRequest (wopi_cobalt) */
    const struct dsc$descriptor *size;
} wopi_extra;

/*
* Function: add_hdr
*
* Description: one more request header; 0 when the list is full
*              (HTTP_MAX_XHDR), which no call reaches - but a header silently
*              left out would be worse than a call that fails
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       g          http_get *        -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       value      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or
*               value are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if g is not a
*               valid http_get.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       A control character in a header name or value is a program error
*
* Copyright: (C) Bruli, 2026
*
*/
static int add_hdr(http_get *g, const struct dsc$descriptor *name, const struct dsc$descriptor *value)
{
    BLK_IN(g, http_get);
    DSC_IN(name);
    DSC_IN(value);
    struct dsc$descriptor_a names, values;
    int room = g->nh < HTTP_MAX_XHDR;
    /* Every header this client sends is made here, of this server's own
     * text or of values checked where they came in (the token:
     * wopi_token_ok): a name or a value with a control character - a CR or
     * an LF would end the header and begin another - is one that was not
     * checked, a program error. The platform's HTTP client holds the same
     * when it reads the table (http_hname, http_hval). */
    PROGRAM_ERROR_IF(!http_field_ok(name, 1), "add_hdr: a header name with a character a name cannot hold");
    PROGRAM_ERROR_IF(!http_field_ok(value, 0), "add_hdr: a header value with a control character (not checked)");
    /* the header into its place in the two tables */
    if (room) {
        ARR_OF(names, g->hname_);
        ARR_OF(values, g->hval_);
        arr_set_ptr(&names, (size_t) g->nh, name);
        arr_set_ptr(&values, (size_t) g->nh++, value);
    }
    return room;
}

/*
* Function: add_want
*
* Description: Asks the GET g to capture the response header name into dst. 1,
*              or 0 when g already captures HTTP_MAX_WANT headers.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       g          http_get *        -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       dst        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or dst
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if g is not a
*               valid http_get.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int add_want(http_get *g, const struct dsc$descriptor *name, struct dsc$descriptor *dst)
{
    BLK_IN(g, http_get);
    DSC_IN(name);
    DSC_IN(dst);
    struct dsc$descriptor_a want, got;   /* the two tables, by place */
    if (g->nwant == HTTP_MAX_WANT) return 0;
    ARR_OF(want, g->want_);
    ARR_OF(got, g->got_);
    arr_set_ptr(&want, (size_t) g->nwant, name);
    arr_set_ptr(&got, (size_t) g->nwant, dst);
    g->nwant++;
    return 1;
}

/*
* Function: call
*
* Description: the request goes to the URL just built; the parsed form is
*              needed by the HTTP client (host, port, path)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       contents   int               -               IN
*       x          wopi_extra *      const           IN
*       zone       unsigned int      -               IN
*       max        size_t            -               IN
*       body       buf *             -               IN/OUT
*       file       dsc$descriptor *  const           IN
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token, file
*               or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t, body is not a valid buf
*               or t is not a valid wopi_trace.
*               Through plat_http_get, wopi_corr_new: changes g_evsrc,
*               g_logdate, g_logfile, g_rnd_ask_at, g_rnd_from, g_rnd_mtx,
*               g_rnd_stood_in and g_rnd_wait; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; sends on the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       MaxExpectedSize for contents only
*   2026-12-06  Bruli       Claude       X-WOPI-RelativeTarget (wopi_extra.relative)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-12  Bruli       Claude       X-WOPI-Size (wopi_extra.size)
*   2026-12-13  Bruli       Claude       Accept-Encoding: identity; the answer's Content-Type and Content-Encoding kept
*   2026-12-20  Bruli       Claude       An access token not checked where it came in is a program error
*
* Copyright: (C) Bruli, 2026
*
*/
static int call(const config *c, const url_t *src, const struct dsc$descriptor *token, int contents,
                const wopi_extra *x, unsigned int zone, size_t max, buf *body,
                const struct dsc$descriptor *file, wopi_trace *t, int *status, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    BLK_IN_OPT(body, buf);
    DSC_IN_OPT(file);
    BLK_IN_OPT(t, wopi_trace);
    DSC_IN(err);
    static const $DESCRIPTOR(h_proof, "X-WOPI-Proof");
    static const $DESCRIPTOR(h_proof_old, "X-WOPI-ProofOld");
    static const $DESCRIPTOR(h_stamp, "X-WOPI-TimeStamp");
    static const $DESCRIPTOR(h_max, "X-WOPI-MaxExpectedSize");
    static const $DESCRIPTOR(h_override, "X-WOPI-Override");
    static const $DESCRIPTOR(h_relative, "X-WOPI-RelativeTarget");
    static const $DESCRIPTOR(h_size, "X-WOPI-Size");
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
    static const $DESCRIPTOR(h_type, "Content-Type");
    static const $DESCRIPTOR(h_coding, "Content-Encoding");
    /* Every answer uncoded: RFC 9110 (12.5.3) lets a server choose any
     * content coding for a request without Accept-Encoding, and this client
     * decodes none - a gzip body would reach the readers as bytes nobody
     * could take apart. "identity" asks for the representation itself. */
    static const $DESCRIPTOR(h_accept_coding, "Accept-Encoding");
    static const $DESCRIPTOR(v_identity, "identity");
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
    size_t shown = 0, bad = 0;
    int ok = 0, hdrs = 1;

    /* every token was checked where it came in (wopi_token_ok: launch,
     * child_src); one that was not would be written into the Authorization
     * header as it is - a program error, not one more refusal here */
    PROGRAM_ERROR_IF(!wopi_token_ok(token, &bad), "call: an access token that was not checked where it came in");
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
    hdrs = hdrs && add_hdr(&g, &h_accept_coding, &v_identity) && add_want(&g, &h_host_error, &t->host_error) &&
           add_want(&g, &h_host_machine, &t->host_machine) && add_want(&g, &h_host_corr, &t->host_corr) &&
           add_want(&g, &h_type, &t->answer_type) && add_want(&g, &h_coding, &t->answer_coding);
    if (x && x->override) {
        hdrs = hdrs && add_hdr(&g, &h_override, x->override) && (!x->lock || add_hdr(&g, &h_lock, x->lock)) &&
               (!x->oldlock || add_hdr(&g, &h_oldlock, x->oldlock)) &&
               add_want(&g, &h_lock_reason, &t->lock_reason) &&
               (!x->cur || add_want(&g, &h_lock_resp, x->cur));
        g.method = &k_post;
        g.req_file = x->req_file;
        g.req_len = x->req_len;
    }
    if (x && x->relative) hdrs = hdrs && add_hdr(&g, &h_relative, x->relative);
    if (x && x->size) hdrs = hdrs && add_hdr(&g, &h_size, x->size);
    if (contents == WOPI_CONTENTS && !(x && x->override)) {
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
    dsc_wipe(&full);
    dsc_wipe(&auth);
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

/*
* Function: lock_op
*
* Description: the common shape of the lock operations: a POST with an override
*              and, usually, a lock id; the current lock comes back in cur on a
*              conflict
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       override   dsc$descriptor *  const           IN
*       lock       dsc$descriptor *  const           IN
*       oldlock    dsc$descriptor *  const           IN
*       zone       unsigned int      -               IN
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               OUT
*       cur        dsc$descriptor *  -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token,
*               override, lock, oldlock, cur or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t or t is not a valid
*               wopi_trace.
*               Through call: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int lock_op(const config *c, const url_t *src, const struct dsc$descriptor *token,
                   const struct dsc$descriptor *override, const struct dsc$descriptor *lock,
                   const struct dsc$descriptor *oldlock, unsigned int zone, wopi_trace *t, int *status,
                   struct dsc$descriptor *cur, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    DSC_IN(override);
    DSC_IN_OPT(lock);
    DSC_IN_OPT(oldlock);
    BLK_IN(t, wopi_trace);
    DSC_IN(cur);
    DSC_IN(err);
    wopi_extra x;
    mem_fill(&x, 0, sizeof x);
    x.override = override;
    x.lock = lock;
    x.oldlock = oldlock;
    x.cur = cur;
    return call(c, src, token, 0, &x, zone, 0, NULL, NULL, t, status, err);
}

/*
* Function: wopi_lock
*
* Description: The write path (editing). Each call is a proof-signed POST to
*              WOPISrc (PutFile: WOPISrc/contents) with an X-WOPI-Override
*              header, per MS-WOPI.
*
*              Return value: 1 if the host answered (then *status holds the
*              HTTP status and the caller decides), 0 only on a
*              transport/policy failure (err set). The caller reads *status:
*              200 is success; 409 is a lock conflict, and then cur holds the
*              host's current lock (from the X-WOPI-Lock response header) so
*              the caller can compare or take it over. cur is emptied when the
*              header is absent. lock strings are the server's own ASCII lock
*              ids.
*
*              These do not themselves check CheckFileInfo's write flags; the
*              caller (the edit session) does that first. They never send the
*              access token to the browser and wipe the signed URL from memory,
*              as the GET calls do.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       lock       dsc$descriptor *  const           IN
*       zone       unsigned int      -               IN
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               OUT
*       cur        dsc$descriptor *  -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token, lock,
*               cur or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t or t is not a valid
*               wopi_trace.
*               Through lock_op: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_lock(const config *c, const url_t *src, const struct dsc$descriptor *token,
              const struct dsc$descriptor *lock, unsigned int zone, wopi_trace *t, int *status,
              struct dsc$descriptor *cur, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    DSC_IN(lock);
    BLK_IN(t, wopi_trace);
    DSC_IN(cur);
    DSC_IN(err);
    static const $DESCRIPTOR(o_lock, "LOCK");
    return lock_op(c, src, token, &o_lock, lock, NULL, zone, t, status, cur, err);
}

/*
* Function: wopi_refresh_lock
*
* Description: REFRESH_LOCK: asks the host to renew the lock lock on the file
*              src, with the access token token. 1 if the host answered (its
*              HTTP status in *status, on 409 its current lock in cur); 0 on a
*              transport or policy failure, the reason in err.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       lock       dsc$descriptor *  const           IN
*       zone       unsigned int      -               IN
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               OUT
*       cur        dsc$descriptor *  -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token, lock,
*               cur or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t or t is not a valid
*               wopi_trace.
*               Through lock_op: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_refresh_lock(const config *c, const url_t *src, const struct dsc$descriptor *token,
                      const struct dsc$descriptor *lock, unsigned int zone, wopi_trace *t, int *status,
                      struct dsc$descriptor *cur, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    DSC_IN(lock);
    BLK_IN(t, wopi_trace);
    DSC_IN(cur);
    DSC_IN(err);
    static const $DESCRIPTOR(o_refresh, "REFRESH_LOCK");
    return lock_op(c, src, token, &o_refresh, lock, NULL, zone, t, status, cur, err);
}

/*
* Function: wopi_unlock
*
* Description: UNLOCK: asks the host to release the lock lock on the file src,
*              with the access token token. 1 if the host answered (its HTTP
*              status in *status, on 409 its current lock in cur); 0 on a
*              transport or policy failure, the reason in err.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       lock       dsc$descriptor *  const           IN
*       zone       unsigned int      -               IN
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               OUT
*       cur        dsc$descriptor *  -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token, lock,
*               cur or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t or t is not a valid
*               wopi_trace.
*               Through lock_op: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_unlock(const config *c, const url_t *src, const struct dsc$descriptor *token,
                const struct dsc$descriptor *lock, unsigned int zone, wopi_trace *t, int *status,
                struct dsc$descriptor *cur, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    DSC_IN(lock);
    BLK_IN(t, wopi_trace);
    DSC_IN(cur);
    DSC_IN(err);
    static const $DESCRIPTOR(o_unlock, "UNLOCK");
    return lock_op(c, src, token, &o_unlock, lock, NULL, zone, t, status, cur, err);
}

/*
* Function: wopi_unlock_and_relock
*
* Description: replaces oldlock with newlock atomically (X-WOPI-Lock +
*              X-WOPI-OldLock)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       newlock    dsc$descriptor *  const           IN
*       oldlock    dsc$descriptor *  const           IN
*       zone       unsigned int      -               IN
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               OUT
*       cur        dsc$descriptor *  -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token,
*               newlock, oldlock, cur or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t or t is not a valid
*               wopi_trace.
*               Through lock_op: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_unlock_and_relock(const config *c, const url_t *src, const struct dsc$descriptor *token,
                           const struct dsc$descriptor *newlock, const struct dsc$descriptor *oldlock,
                           unsigned int zone, wopi_trace *t, int *status, struct dsc$descriptor *cur,
                           struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    DSC_IN(newlock);
    DSC_IN(oldlock);
    BLK_IN(t, wopi_trace);
    DSC_IN(cur);
    DSC_IN(err);
    static const $DESCRIPTOR(o_lock, "LOCK");
    return lock_op(c, src, token, &o_lock, newlock, oldlock, zone, t, status, cur, err);
}

/*
* Function: wopi_get_lock
*
* Description: cur receives the host's current lock (empty when the file is
*              unlocked)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       zone       unsigned int      -               IN
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               OUT
*       cur        dsc$descriptor *  -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token, cur
*               or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t or t is not a valid
*               wopi_trace.
*               Through lock_op: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_get_lock(const config *c, const url_t *src, const struct dsc$descriptor *token, unsigned int zone,
                  wopi_trace *t, int *status, struct dsc$descriptor *cur, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    BLK_IN(t, wopi_trace);
    DSC_IN(cur);
    DSC_IN(err);
    static const $DESCRIPTOR(o_get, "GET_LOCK");
    /* GET_LOCK carries no lock id; the current lock comes back in cur */
    return lock_op(c, src, token, &o_get, NULL, NULL, zone, t, status, cur, err);
}

/*
* Function: wopi_put_file
*
* Description: PutFile: the body is streamed from file (len bytes), under lock
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       lock       dsc$descriptor *  const           IN
*       file       dsc$descriptor *  const           IN
*       len        uint64_t          -               IN
*       zone       unsigned int      -               IN
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               OUT
*       cur        dsc$descriptor *  -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token, lock,
*               file, cur or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t or t is not a valid
*               wopi_trace.
*               Through call: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_put_file(const config *c, const url_t *src, const struct dsc$descriptor *token,
                  const struct dsc$descriptor *lock, const struct dsc$descriptor *file, uint64_t len,
                  unsigned int zone, wopi_trace *t, int *status, struct dsc$descriptor *cur,
                  struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    DSC_IN(lock);
    DSC_IN(file);
    BLK_IN(t, wopi_trace);
    DSC_IN(cur);
    DSC_IN(err);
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

static int utf7_encode(const struct dsc$descriptor *in, struct dsc$descriptor *out);

/* ---- cobalt: MS-FSSHTTP through WOPI ------------------------------------------ *
 *
 * MS-WOPI's ExecuteCellStorageRequest is a POST to the file with
 * X-WOPI-Override: COBALT whose body is, in MS-WOPI's words, "content that
 * conforms to the Body element specified in [MS-FSSHTTP] section 2.2.2.1":
 * the XML of a SOAP body without the envelope - RequestVersion and
 * RequestCollection - in which a Cell sub-request carries the binary
 * request of [MS-FSSHTTPB] 2.2.2 as base64 text (SubRequestData, with
 * BinaryDataSize its length, as [MS-FSSHTTP] 4 shows it). The answer is the
 * Body element of 2.2.2.2 (wopi_cobalt_body has the request's XML, and
 * src/one/fsshttp.c the answer's forms). It is how OneNote Online reads and
 * saves a section, and what CheckFileInfo's SupportsCobalt says a host has.
 *
 * The binary request that reads a whole section: a Query Changes
 * (2.2.2.1.3) with no cell to scope it to and an empty knowledge - the
 * client has nothing yet, so everything is a change - asking for the storage
 * manifest and the cell changes. Its bytes are always the same, so they are
 * a constant, written out field by field below. Their shape is the shape of
 * the example request in [MS-FSSHTTP] 4.3.1 (a client reading a file), byte
 * for byte where a field has the same meaning; test/unit.c compares the two.
 * Two fields are this client's own: the User Agent GUID, which names the
 * client to the host's log ({F6C7E7B4-5B26-4E1B-9C64-3A0D8F2E91A5}, made for
 * this server and never changed), and its version, 1 - the version of this
 * client's cobalt requests, not of the product. And one field of the example
 * is left out: its Query Changes data constraint (a largest number of data
 * elements), which is optional and which the host truncates to its own
 * largest anyway - left out, the host's own applies.
 *
 * The answer is not read here. It is a section's data elements, input from
 * outside as a GetFile's bytes are, and is read where a section is: in the
 * sandboxed worker (onepkg.h, one_pkg_read_cobalt). The service only moves
 * the bytes. */
static const unsigned char k_cobalt_query[] = {
    0x0C, 0x00,                                     /* Protocol Version 12           */
    0x0B, 0x00,                                     /* Minimum Version 11            */
    0x9C, 0xCF, 0x29, 0xF3, 0x39, 0x94, 0x06, 0x9B, /* Signature 0x9B069439F329CF9C  */
    0x06, 0x02, 0x00, 0x00,                         /* Request Start: 32-bit header,
                                                     * type 0x040, compound, length 0 */
    0xEE, 0x02, 0x00, 0x00,                         /* User Agent Start: 0x05D,
                                                     * compound, length 0            */
    0xAA, 0x02, 0x20, 0x00,                         /* User Agent GUID: 0x055,
                                                     * length 16                     */
    0xB4, 0xE7, 0xC7, 0xF6, 0x26, 0x5B, 0x1B, 0x4E, /*   {F6C7E7B4-5B26-4E1B-        */
    0x9C, 0x64, 0x3A, 0x0D, 0x8F, 0x2E, 0x91, 0xA5, /*    9C64-3A0D8F2E91A5}         */
    0x7A, 0x02, 0x08, 0x00,                         /* User Agent Version: 0x04F,
                                                     * length 4                      */
    0x01, 0x00, 0x00, 0x00,                         /*   1                           */
    0x77, 0x01,                                     /* User Agent End: 16-bit end
                                                     * of 0x05D                      */
    0x16, 0x02, 0x06, 0x00,                         /* Sub-request Start: 0x042,
                                                     * compound, length 3            */
    0x03,                                           /*   Request ID 1 (compact:
                                                     *   the value shifted left one,
                                                     *   the low bit set)            */
    0x05,                                           /*   Request Type 2: Query
                                                     *   Changes                     */
    0x00,                                           /*   Priority 0                  */
    0x8A, 0x02, 0x02, 0x00,                         /* Query Changes Request: 0x051,
                                                     * length 1                      */
    0x00,                                           /*   no flags: as the example -
                                                     *   fragments not asked for,
                                                     *   the reader would take them  */
    0xDA, 0x02, 0x06, 0x00,                         /* Query Changes Request
                                                     * Arguments: 0x05B, length 3    */
    0x03,                                           /*   Include Storage Manifest,
                                                     *   Include Cell Changes        */
    0x00, 0x00,                                     /*   Cell ID: two null Extended
                                                     *   GUIDs - the whole storage   */
    0x84, 0x00,                                     /* Knowledge Start: 16-bit,
                                                     * 0x10, compound, length 0      */
    0x41,                                           /* Knowledge End: 8-bit end of
                                                     * 0x10 - an empty knowledge     */
    0x0B, 0x01,                                     /* Sub-request End: 16-bit end
                                                     * of 0x042                      */
    0xAC, 0x02, 0x00,                               /* Data Element Package Start:
                                                     * 16-bit, 0x15, compound,
                                                     * length 1; the reserved byte   */
    0x55,                                           /* Data Element Package End:
                                                     * 8-bit end of 0x15 - empty     */
    0x03, 0x01                                      /* Request End: 16-bit end of
                                                     * 0x040                         */
};

/*
* Function: wopi_cobalt_query
*
* Description: A view of the request that reads a whole section through cobalt
*              (the constant above, and why it is one), for the caller to write
*              into the file that wopi_cobalt sends.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (sections read through cobalt)
*   2026-12-13  Bruli       Claude       The constant handed over as it is: no cast that takes its const away
*
* Copyright: (C) Bruli, 2026
*
*/
void wopi_cobalt_query(struct dsc64$descriptor *out)
{
    dsc64_view(out, k_cobalt_query, sizeof k_cobalt_query);
}

/*
* Function: wopi_cobalt_body
*
* Description: The body of a cobalt request around the binary request payload
*              (MS-WOPI: the Body element of [MS-FSSHTTP] 2.2.2.1), into out:
*
*                <RequestVersion Version="2" MinorVersion="0" xmlns="tns"/>
*                <RequestCollection CorrelationId="{corr}" xmlns="tns">
*                 <Request Url="url" RequestToken="1">
*                  <SubRequest Type="Cell" SubRequestToken="1">
*                   <SubRequestData BinaryDataSize="n">base64</SubRequestData>
*                  </SubRequest></Request></RequestCollection>
*
*              (on one line), tns being http://schemas.microsoft.com/
*              sharepoint/soap/, the namespace of both. This is the shape of
*              the example request in [MS-FSSHTTP] 4.3.1, whose Cell
*              sub-request carries the same Query Changes as base64 text.
*              Version is 2, the one value VersionNumberType allows (a host
*              answers a lower one with an ErrorCode on ResponseVersion);
*              MinorVersion is reserved, 0 as in the example. CorrelationId,
*              required, is the request's own: the trace's - the
*              X-WOPI-CorrelationId the request is sent with - in braces and
*              upper case, as the example writes a GUID. Url, required and not
*              empty, names the file: its WOPISrc as a full address - the
*              origin (scheme, host, the port when not the scheme's default)
*              and the path - which is the address this request goes to
*              (request_url), without the query string. The query is left out
*              because the request's query carries the access token, and the
*              host may log Url. The origin is the WOPISrc's own: it passed
*              AllowedHosts, and it is the name under which the host is
*              published (through the WAF). No other name is ever put here - in
*              particular no internal server name of the host, which this
*              server cannot reach (the zone firewall blocks it), and no name
*              from a host's answer. A Url of the path alone made SharePoint's
*              own logging fail on every request (a UriFormatException in its
*              instrumentation: it wants an absolute URI). RequestToken and
*              SubRequestToken are 1: one request of one sub-request. The
*              binary goes as base64 text (RFC 4648, with padding), as the
*              example carries it, and BinaryDataSize, which a Cell sub-request
*              must have, is its length. Returns 1, or 0 when the buffer cannot
*              hold it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        buf *               -               IN/OUT
*       src        url_t *             const           IN
*       payload    dsc64$descriptor *  const           IN
*       corr       dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if payload or
*               corr are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf or src is not a valid url_t.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: the XML of MS-FSSHTTP around the binary request
*   2026-12-12  Bruli       Claude       Url the WOPISrc's path, no host: SharePoint refused its internal name there
*   2026-12-13  Bruli       Claude       Url the full WOPISrc address (the published name), no query; never another name
*   2026-12-13  Bruli       Claude       A chunk of the payload is a piece of it (dsc64_text), not pointer and offset
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_cobalt_body(buf *out, const url_t *src, const struct dsc64$descriptor *payload,
                     const struct dsc$descriptor *corr)
{
    BLK_IN(out, buf);
    BLK_IN(src, url_t);
    DSC64_IN(payload);
    DSC_IN(corr);
    static const $DESCRIPTOR(k_head, "<RequestVersion Version=\"2\" MinorVersion=\"0\" "
                                     "xmlns=\"http://schemas.microsoft.com/sharepoint/soap/\"/>"
                                     "<RequestCollection CorrelationId=\"{");
    static const $DESCRIPTOR(k_url, "}\" xmlns=\"http://schemas.microsoft.com/sharepoint/soap/\"><Request Url=\"");
    static const $DESCRIPTOR(k_sub, "\" RequestToken=\"1\"><SubRequest Type=\"Cell\" SubRequestToken=\"1\">"
                                    "<SubRequestData BinaryDataSize=\"");
    static const $DESCRIPTOR(k_data, "\">");
    static const $DESCRIPTOR(k_tail, "</SubRequestData></SubRequest></Request></RequestCollection>");
    /* 3072 bytes encode to 4096 characters: a chunk fits a 16-bit string,
     * and a multiple of 3 needs no padding before the last */
    enum { CHUNK = 3072 };
    $DESCRIPTOR_D(t);
    struct dsc$descriptor in;
    struct dsc64$descriptor idv;       /* id's bytes, written through it */
    char id[36];
    uint64_t off = 0, n = payload->dsc64$q_length;
    unsigned short i, len = corr->dsc$w_length < sizeof id ? corr->dsc$w_length : (unsigned short) sizeof id;
    unsigned c;
    int ok;

    /* the correlation id in upper case, as the examples write a GUID */
    mem_fill(id, 0, sizeof id);
    dsc64_view(&idv, id, sizeof id);
    for (i = 0; i < len; i++) {
        c = ch_at(corr, i);
        wr_u8(&idv, i, c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c);
    }
    dsc_view(&in, id, len);
    ok = buf_append(out, &k_head) && buf_append(out, &in) && buf_append(out, &k_url) &&
         $VMS_STATUS_SUCCESS(str$concat(&t, &src->origin, &src->path, DSC_END));
    if (ok) {
        $DESCRIPTOR_D(esc);
        ok = $VMS_STATUS_SUCCESS(xml_esc_append(&esc, &t)) && buf_append(out, &esc) && buf_append(out, &k_sub) &&
             buf_append_u64(out, n) && buf_append(out, &k_data);
        str$free1_dx(&esc);
    }
    while (ok && off < n) {
        unsigned short k = (unsigned short) (n - off < (uint64_t) CHUNK ? n - off : (uint64_t) CHUNK);
        /* the chunk as a string: a piece of the payload, taken through
         * dsc64_text, which checks it against the payload's own length */
        ok = $VMS_STATUS_SUCCESS(dsc64_text(&in, payload, off, k)) && in.dsc$w_length == k;
        str$free1_dx(&t);
        ok = ok && $VMS_STATUS_SUCCESS(b64_append(&t, &in, 0)) && buf_append(out, &t);
        off += k;
    }
    ok = ok && buf_append(out, &k_tail) && !out->failed;
    str$free1_dx(&t);
    return ok;
}

/*
* Function: wopi_cobalt
*
* Description: A cobalt request (MS-WOPI): ExecuteCellStorageRequest, or with
*              relative an ExecuteCellStorageRelativeRequest whose
*              X-WOPI-RelativeTarget it is - the name of a file beside src (a
*              file) or in it (a folder), in UTF-8, sent in UTF-7 as MS-WOPI
*              has a name in that header written (utf7_encode, as for
*              EnumerateChildren and PutRelativeFile). The binary request
*              payload is wrapped in the XML of MS-FSSHTTP (wopi_cobalt_body),
*              written to req_file and sent in a proof-signed POST to src with
*              X-WOPI-Override: COBALT and X-WOPI-Size; the answer - the Body
*              element of MS-FSSHTTP, up to max bytes - goes to the file out,
*              unread. As for the other write calls: 1 if the host answered,
*              with its HTTP status in *status; 0 on a transport or policy
*              failure, or when the request could not be built, with err set.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       c          config *            const           IN
*       src        url_t *             const           IN
*       token      dsc$descriptor *    const           IN
*       payload    dsc64$descriptor *  const           IN
*       relative   dsc$descriptor *    const           IN
*       req_file   dsc$descriptor *    const           IN
*       max        uint64_t            -               IN
*       out        dsc$descriptor *    const           IN
*       zone       unsigned int        -               IN
*       t          wopi_trace *        -               IN/OUT
*       status     int *               -               OUT
*       err        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token,
*               payload, relative, req_file, out or err are not a valid
*               descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t or t is not a valid
*               wopi_trace.
*               Through call, plat_remove_tree, plat_write_file, wopi_corr_new:
*               changes g_evsrc, g_logdate, g_logfile, g_rnd_ask_at,
*               g_rnd_from, g_rnd_mtx, g_rnd_stood_in, g_rnd_wait and 1 more;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (sections read through cobalt)
*   2026-12-12  Bruli       Claude       The binary sent in MS-FSSHTTP's XML; a relative target
*   2026-12-12  Bruli       Claude       Its request and answer files removed first: written as new files only
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_cobalt(const config *c, const url_t *src, const struct dsc$descriptor *token,
                const struct dsc64$descriptor *payload, const struct dsc$descriptor *relative,
                const struct dsc$descriptor *req_file, uint64_t max, const struct dsc$descriptor *out,
                unsigned int zone, wopi_trace *t, int *status, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    DSC64_IN(payload);
    DSC_IN_OPT(relative);
    DSC_IN(req_file);
    DSC_IN(out);
    BLK_IN(t, wopi_trace);
    DSC_IN(err);
    static const $DESCRIPTOR(o_cobalt, "COBALT");
    static const $DESCRIPTOR(m_build, "cannot build the request");
    $DESCRIPTOR_D(size);
    $DESCRIPTOR_D(rel7);
    wopi_extra x;
    buf body;
    int ok = 0;
    mem_fill(&x, 0, sizeof x);
    *status = 0;
    /* the request file and the answer file are this call's own: both are
     * written as new files only (Windows: CREATE_NEW, "never write through
     * a file someone placed there"), and a caller asks again with the same
     * names - a save that the host refused with a coherency failure, a
     * section read by GetFile into the file a cobalt answer went to */
    plat_remove_tree(req_file);
    plat_remove_tree(out);
    buf_init(&body, zone, (size_t) (max < (uint64_t) SIZE_MAX / 2u ? max * 2u + 4096u : (uint64_t) SIZE_MAX / 2u));
    /* the correlation id made here, not in call(): the body names it, and
     * the X-WOPI-CorrelationId header call() sends must be the same one */
    if (!t->corr.dsc$w_length) wopi_corr_new(&t->corr);
    if (max > (uint64_t) SIZE_MAX || !wopi_cobalt_body(&body, src, payload, &t->corr) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(&size, body.d.dsc64$q_length)) || !plat_write_file(req_file, &body.d) ||
        (relative && !utf7_encode(relative, &rel7))) {
        str$copy_dx(err, &m_build);
    } else {
        x.override = &o_cobalt;
        x.req_file = req_file;
        x.req_len = body.d.dsc64$q_length;
        x.size = &size;
        x.relative = relative ? &rel7 : (const struct dsc$descriptor *) 0;
        /* contents = 0: the POST goes to WOPISrc itself, as MS-WOPI's URI
         * for both operations says (files/<id>, not files/<id>/contents) */
        ok = call(c, src, token, 0, &x, zone, (size_t) max, NULL, out, t, status, err);
    }
    buf_free(&body);
    str$free1_dx(&rel7);
    str$free1_dx(&size);
    return ok;
}

/*
* Function: set_once
*
* Description: Stores the string value v of a CheckFileInfo member in dst. A
*              member that came before already (dst not empty) marks the answer
*              as duplicated and returns 0; a value that is not a string is
*              treated as absent (1). Else the status of the copy.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       f          cfi *             -               IN/OUT
*       dst        dsc$descriptor *  -               IN/OUT
*       v          json_val *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dst is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if f is not a
*               valid cfi or v is not a valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int set_once(cfi *f, struct dsc$descriptor *dst, const json_val *v)
{
    BLK_IN(f, cfi);
    DSC_IN(dst);
    BLK_IN(v, json_val);
    if (dst->dsc$w_length) { f->dup = 1; return 0; }
    if (v->type != J_STR) return 1;         /* wrong type: treated as absent */
    return $VMS_STATUS_SUCCESS(str$copy_dx(dst, &v->str));
}

/*
* Function: bool_of
*
* Description: 1 if the JSON value v is true, else 0 (false, or any other
*              type).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       v          json_val *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int bool_of(const json_val *v) {
    BLK_IN(v, json_val);
     return v->type == J_TRUE; }

/*
* Function: key_is
*
* Description: member names are compared exactly (STR$COMPARE_EQL): JSON keys
*              are case sensitive, and MS-WOPI spells them like this
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       key        dsc$descriptor *  const           IN
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key or name
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int key_is(const struct dsc$descriptor *key, const struct dsc$descriptor *name)
{
    DSC_IN(key);
    DSC_IN(name);
    return str$compare_eql(key, name) == 0;
}

/*
* Function: cfi_member
*
* Description: Each member we use may appear only once: with duplicate keys,
*              different JSON parsers take the first or the last value, and a
*              host-side proxy could then see another file name or size than we
*              do.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ctx        void *            -               IN/OUT
*       key        dsc$descriptor *  const           IN
*       v          json_val *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-12  Bruli       Claude       SupportsCobalt
*   2026-12-13  Bruli       Claude       One chain of the members to one return, where each had a return of its own
*
* Copyright: (C) Bruli, 2026
*
*/
static int cfi_member(void *ctx, const struct dsc$descriptor *key, const json_val *v)
{
    DSC_IN(key);
    BLK_IN(v, json_val);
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
    static const $DESCRIPTOR(k_supcobalt, "SupportsCobalt");
    static const $DESCRIPTOR(k_supgetlock, "SupportsGetLock");
    cfi *f = (cfi *) ctx;
    int ok = 1;
    if (key_is(key, &k_base)) {
        ok = set_once(f, &f->base_file_name, v);
    } else if (key_is(key, &k_version)) {
        ok = set_once(f, &f->version, v);
    } else if (key_is(key, &k_owner)) {
        ok = set_once(f, &f->owner_id, v);
    } else if (key_is(key, &k_user)) {
        ok = set_once(f, &f->user_id, v);
    } else if (key_is(key, &k_friendly)) {
        ok = set_once(f, &f->user_friendly_name, v);
    } else if (key_is(key, &k_brand)) {
        ok = set_once(f, &f->brand, v);
    } else if (key_is(key, &k_close)) {
        ok = set_once(f, &f->close_url, v);
    } else if (key_is(key, &k_hostedit)) {
        ok = set_once(f, &f->host_edit_url, v);
    } else if (key_is(key, &k_size)) {
        /* once, and a whole number that is not negative */
        if (f->have_size) {
            f->dup = 1;
            ok = 0;
        } else if (v->type != J_NUM || !v->is_int || v->num < 0) {
            ok = 0;
        } else {
            f->size = v->num;
            f->have_size = 1;
        }
    } else if (key_is(key, &k_dprint) || key_is(key, &k_hprint)) {
        f->disable_print |= bool_of(v);
    } else if (key_is(key, &k_dexport) || key_is(key, &k_hexport)) {
        f->disable_export |= bool_of(v);
    } else if (key_is(key, &k_restricted) || key_is(key, &k_protect)) {
        /* MS-WOPI 3.3.5.1.1.2: with RestrictedWebViewOnly the client "MUST
         * NOT allow the user to download the file or open the file in a
         * separate application", and with ProtectInClient it should prevent
         * copying and printing */
        f->restricted |= bool_of(v);
    } else if (key_is(key, &k_noedit)) {
        /* ... and with WebEditingDisabled it must not offer its editor -
         * which says nothing about the user's rights (that is UserCanWrite) */
        f->web_editing_disabled |= bool_of(v);
    } else if (key_is(key, &k_canwrite)) {
        /* write capability: booleans, absent means false (view only) */
        f->user_can_write |= bool_of(v);
    } else if (key_is(key, &k_readonly)) {
        f->read_only |= bool_of(v);
    } else if (key_is(key, &k_supupdate)) {
        f->supports_update |= bool_of(v);
    } else if (key_is(key, &k_suplocks)) {
        f->supports_locks |= bool_of(v);
    } else if (key_is(key, &k_supcobalt)) {
        f->supports_cobalt |= bool_of(v);
    } else if (key_is(key, &k_supgetlock)) {
        f->supports_get_lock |= bool_of(v);
    }
    return ok;
}

/*
* Function: wopi_check_file_info
*
* Description: GET <WOPISrc>?access_token=...; status is the HTTP status (0:
*              none). Returns 1 only for a 200 with a valid CheckFileInfo
*              object.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       zone       unsigned int      -               IN
*       f          cfi *             -               IN/OUT
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token or err
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t, f is not a valid cfi or
*               t is not a valid wopi_trace.
*               Through call: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_check_file_info(const config *c, const url_t *src, const struct dsc$descriptor *token,
                         unsigned int zone, cfi *f, wopi_trace *t, int *status, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    BLK_IN(f, cfi);
    BLK_IN(t, wopi_trace);
    DSC_IN(err);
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
    if (!json_members(&body.d, cfi_member, f)) {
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

/*
* Function: wopi_get_file
*
* Description: GetFile: the body goes straight into the job file, never through
*              memory (max bounds it). Only 200 is a document - a host's error
*              page saved as the file would be handed to LibreOffice as the
*              user's document.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       max        uint64_t          -               IN
*       file       dsc$descriptor *  const           IN
*       zone       unsigned int      -               IN
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token, file
*               or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t or t is not a valid
*               wopi_trace.
*               Through call: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_get_file(const config *c, const url_t *src, const struct dsc$descriptor *token, uint64_t max,
                  const struct dsc$descriptor *file, unsigned int zone, wopi_trace *t, int *status,
                  struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    DSC_IN(file);
    BLK_IN(t, wopi_trace);
    DSC_IN(err);
    static const $DESCRIPTOR(m_status, "unexpected status");
    if (!call(c, src, token, 1, NULL, zone, (size_t) max, NULL, file, t, status, err)) return 0;
    if (*status != 200) {
        str$copy_dx(err, &m_status);
        return 0;
    }
    return 1;
}

/*
* Function: folder_member
*
* Description: the member of CheckFolderInfo that is read: the folder's name,
*              for the view's title
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ctx        void *            -               IN/OUT
*       key        dsc$descriptor *  const           IN
*       v          json_val *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int folder_member(void *ctx, const struct dsc$descriptor *key, const json_val *v)
{
    DSC_IN(key);
    BLK_IN(v, json_val);
    static const $DESCRIPTOR(k_name, "FolderName");
    struct dsc$descriptor *name = (struct dsc$descriptor *) ctx;
    if (v->type == J_STR && str$compare_eql(key, &k_name) == 0)
        return $VMS_STATUS_SUCCESS(str$copy_dx(name, &v->str));
    return 1;
}

/*
* Function: wopi_check_folder_info
*
* Description: CheckFolderInfo of the folder src (MS-WOPI 3.3.5.2) - on
*              SharePoint a OneNote notebook: the folder's name (FolderName)
*              into name, for the view's title. 1, or 0 with the HTTP status in
*              *status and the reason in err (no answer, another status, not
*              JSON, no FolderName).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       zone       unsigned int      -               IN
*       name       dsc$descriptor *  -               IN/OUT
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token, name
*               or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t or t is not a valid
*               wopi_trace.
*               Can give the memory of name back (it is empty then).
*               Through call: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_check_folder_info(const config *c, const url_t *src, const struct dsc$descriptor *token,
                           unsigned int zone, struct dsc$descriptor *name, wopi_trace *t, int *status,
                           struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    DSC_IN(name);
    BLK_IN(t, wopi_trace);
    DSC_IN(err);
    static const $DESCRIPTOR(m_status, "unexpected status");
    static const $DESCRIPTOR(m_json, "CheckFolderInfo is not valid JSON");
    static const $DESCRIPTOR(m_lacks, "CheckFolderInfo lacks FolderName");
    buf body;
    int ok = 0;
    str$free1_dx(name);
    buf_init(&body, zone, CFI_MAX_BODY);
    if (!call(c, src, token, WOPI_ITSELF, NULL, zone, CFI_MAX_BODY, &body, NULL, t, status, err)) goto done;
    if (*status != 200) {
        str$copy_dx(err, &m_status);
        goto done;
    }
    if (!json_members(&body.d, folder_member, name)) {
        str$copy_dx(err, &m_json);
        goto done;
    }
    if (!name->dsc$w_length) {
        str$copy_dx(err, &m_lacks);
        goto done;
    }
    ok = 1;
done:
    buf_free(&body);
    return ok;
}

/* what is collected of one child while its members arrive (json_elements
 * reports members, not elements: a child is complete when the next one
 * begins, or the list ends) */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    wopi_child_cb cb;
    void         *ctx;
    uint32_t      index;          /* the child being collected           */
    int           have;           /* a member of it has been seen         */
    int           stopped;        /* cb said stop                         */
    struct dsc$descriptor name, url;
} child_acc;
#define child_acc_BID BLK$K_CHILD_ACC

/*
* Function: child_flush
*
* Description: Hands the child collected so far to the caller's callback, if it
*              has a name and an address, and empties the collection. 1, or 0
*              when the callback stopped the listing.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       a          child_acc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if a is not a
*               valid child_acc.
*               Calls a->cb, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int child_flush(child_acc *a)
{
    BLK_IN(a, child_acc);
    int go = 1;
    if (a->have && a->name.dsc$w_length && a->url.dsc$w_length) go = a->cb(a->ctx, &a->name, &a->url);
    str$free1_dx(&a->name);
    str$free1_dx(&a->url);
    a->have = 0;
    if (!go) a->stopped = 1;
    return go;
}

/*
* Function: child_member
*
* Description: json_elem_cb of EnumerateChildren: Name and Url of each child
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ctx        void *            -               IN/OUT
*       index      uint32_t          -               IN
*       key        dsc$descriptor *  const           IN
*       v          json_val *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int child_member(void *ctx, uint32_t index, const struct dsc$descriptor *key, const json_val *v)
{
    DSC_IN(key);
    BLK_IN(v, json_val);
    static const $DESCRIPTOR(k_name, "Name");
    static const $DESCRIPTOR(k_url, "Url");
    child_acc *a = (child_acc *) ctx;
    if (a->have && index != a->index && !child_flush(a)) return 0;
    a->index = index;
    a->have = 1;
    if (v->type != J_STR) return 1;
    if (str$compare_eql(key, &k_name) == 0) return $VMS_STATUS_SUCCESS(str$copy_dx(&a->name, &v->str));
    if (str$compare_eql(key, &k_url) == 0) return $VMS_STATUS_SUCCESS(str$copy_dx(&a->url, &v->str));
    return 1;
}

/*
* Function: utf7_encode
*
* Description: The UTF-8 string in as UTF-7 (RFC 2152) into out: the encoding
*              MS-WOPI asks for X-WOPI-RelativeTarget. The letters, the digits,
*              the space and ' ( ) , - . / : ? stand for themselves (RFC 2152's
*              "directly encoded" set); every other character - "+" too - is
*              written in a run of modified base64 of its UTF-16 code units,
*              begun by "+" and always ended by "-". The result is ASCII
*              without a control character, so it can stand in a header. 1, or
*              0 if in is not UTF-8 or out could not be written.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups listed by their path)
*   2026-12-13  Bruli       Claude       Its check of in strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int utf7_encode(const struct dsc$descriptor *in, struct dsc$descriptor *out)
{
    DSC_IN(in);
    DSC_IN(out);
    static const $DESCRIPTOR(k_b64, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
    static const $DESCRIPTOR(k_direct, "'(),-./:? ");
    $DESCRIPTOR_D(w16);                 /* in as UTF-16: what UTF-7 encodes  */
    struct dsc64$descriptor units, t;   /* its code units; the result's bytes */
    struct dsc$descriptor v;
    size_t nu = 0, q, o = 0, k;
    uint32_t c, bits = 0;
    unsigned nbits = 0;
    int run = 0, is_direct, ok;
    dsc64_init(&t);
    /* the code units by the library's converter, which also refuses what
     * is no well-formed UTF-8 - an overlong, a surrogate, more than
     * U+10FFFF - and a name of more than 32766 units, which as UTF-7 would
     * not fit in a string anyway */
    ok = $VMS_STATUS_SUCCESS(utf8_to_utf16_dx(&w16, in));
    if (ok) {
        dsc64_of(&units, &w16);
        nu = (size_t) (units.dsc64$q_length / 2u) - 1u;      /* without the end's unit of 0 */
        /* at most four bytes out per unit - "+" and three letters of
         * base64 for its 16 bits beside fewer than six left over, or the
         * last letter of a run, its "-" and the character itself - and two
         * for the end of the last run. Counted right, no write below ends
         * outside t (wr_u8 would stop the program: the count is wrong). */
        ok = $VMS_STATUS_SUCCESS(dsc64_get1(&t, (uint64_t) nu * 4u + 2u, 0));
    }
    for (q = 0; ok && q < nu; q++) {
        c = rd_le16(&units, 2u * q);
        is_direct = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        for (k = 0; !is_direct && k < k_direct.dsc$w_length; k++) is_direct = c == ch_at(&k_direct, k);
        if (is_direct && run) {
            /* the bits left over, padded with zeros, and the end */
            if (nbits) wr_u8(&t, o++, ch_at(&k_b64, (bits << (6 - nbits)) & 0x3F));
            wr_u8(&t, o++, '-');
            run = 0;
            bits = 0;
            nbits = 0;
        }
        if (is_direct) {
            wr_u8(&t, o++, c);
        } else {
            /* a code unit - one half of a surrogate pair is one, too - as
             * sixteen bits of the run, written out six at a time */
            if (!run) {
                wr_u8(&t, o++, '+');
                run = 1;
            }
            bits = (bits << 16) | c;
            nbits += 16;
            while (nbits >= 6) {
                nbits -= 6;
                wr_u8(&t, o++, ch_at(&k_b64, (bits >> nbits) & 0x3F));
            }
            bits &= (1u << nbits) - 1u;
        }
    }
    if (ok && run) {
        if (nbits) wr_u8(&t, o++, ch_at(&k_b64, (bits << (6 - nbits)) & 0x3F));
        wr_u8(&t, o++, '-');
    }
    ok = ok && o <= DSC_MAX && $VMS_STATUS_SUCCESS(dsc64_text(&v, &t, 0, o)) &&
         $VMS_STATUS_SUCCESS(str$copy_dx(out, &v));
    dsc64_free1(&t, 0);
    str$free1_dx(&w16);
    return ok;
}

/*
* Function: wopi_children
*
* Description: EnumerateChildren (GET src/children) of the folder src - or of
*              the folder below it that relative names by its path from src,
*              asked for with X-WOPI-RelativeTarget (utf7_encode): cb gets the
*              Name and the Url of each child - "Children" as MS-WOPI names the
*              list, or "ChildFiles" as the container operation does. The Url
*              is the host's and is checked by the caller before it is used. 1
*              if the list was read (and perhaps stopped by cb); 0 with the
*              HTTP status in *status and the reason in err.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        url_t *           const           IN
*       token      dsc$descriptor *  const           IN
*       relative   dsc$descriptor *  const           IN
*       zone       unsigned int      -               IN
*       cb         wopi_child_cb     -               IN
*       ctx        void *            -               IN/OUT
*       t          wopi_trace *      -               IN/OUT
*       status     int *             -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token,
*               relative or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config, src is not a valid url_t or t is not a valid
*               wopi_trace.
*               Through call: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-06  Bruli       Claude       A folder below src by its path (relative)
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int wopi_children(const config *c, const url_t *src, const struct dsc$descriptor *token,
                  const struct dsc$descriptor *relative, unsigned int zone, wopi_child_cb cb, void *ctx,
                  wopi_trace *t, int *status, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN(src, url_t);
    DSC_IN(token);
    DSC_IN_OPT(relative);
    BLK_IN(t, wopi_trace);
    DSC_IN(err);
    static const $DESCRIPTOR(m_status, "unexpected status");
    static const $DESCRIPTOR(m_json, "EnumerateChildren is not valid JSON");
    /* MS-WOPI names the list "Children"; the newer container operation of
     * the same name says "ChildFiles" - a host that answers in that form
     * is read too */
    static const $DESCRIPTOR(k_children, "Children");
    static const $DESCRIPTOR(k_files, "ChildFiles");
    static const $DESCRIPTOR(m_relative, "the folder's path cannot be written in UTF-7");
    buf body;
    child_acc a;
    wopi_extra x;
    $DESCRIPTOR_D(rel7);
    int ok = 0, k;
    blk_init(&a.blk, child_acc_BID, sizeof a);
    a.cb = cb;
    a.ctx = ctx;
    a.index = 0;
    a.have = 0;
    a.stopped = 0;
    dsc_init(&a.name);
    dsc_init(&a.url);
    buf_init(&body, zone, CHILDREN_MAX_BODY);
    mem_fill(&x, 0, sizeof x);
    if (relative && relative->dsc$w_length) {
        /* a folder below src, named by its path from src: MS-WOPI's
         * X-WOPI-RelativeTarget of EnumerateChildren, a UTF-7 string */
        if (!utf7_encode(relative, &rel7)) {
            str$copy_dx(err, &m_relative);
            goto done;
        }
        x.relative = &rel7;
    }
    if (!call(c, src, token, WOPI_CHILDREN, x.relative ? &x : NULL, zone, CHILDREN_MAX_BODY, &body, NULL, t, status,
              err))
        goto done;
    if (*status != 200) {
        str$copy_dx(err, &m_status);
        goto done;
    }
    for (k = 0; k < 2; k++) {
        uint32_t before = a.index;
        int seen;
        if (!json_elements(&body.d, k == 0 ? &k_children : &k_files, child_member, &a) && !a.stopped) {
            str$copy_dx(err, &m_json);
            goto done;
        }
        seen = a.have || a.index != before;
        if (!a.stopped) child_flush(&a);
        if (seen || a.stopped) break;
    }
    ok = 1;
done:
    str$free1_dx(&a.name);
    str$free1_dx(&a.url);
    str$free1_dx(&rel7);
    buf_free(&body);
    return ok;
}
