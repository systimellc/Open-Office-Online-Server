/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * fsshttp.c - the XML of MS-FSSHTTP around a cobalt answer. fsshttp.h says
 * what it is and why it is read here; this file is how.
 *
 * The forms of an answer - three as Microsoft's inspector of WOPI traffic
 * reads them and as [MS-FSSHTTP] 4 shows them, and the one SharePoint sends:
 *
 *   the Body's content   <ResponseVersion .../><ResponseCollection ...>
 *                        <Response ...><SubResponse ... ErrorCode="Success">
 *                        <SubResponseData ...>base64</SubResponseData>
 *                        </SubResponse></Response></ResponseCollection>
 *   a SOAP envelope      the same inside <s:Envelope><s:Body>, or a
 *                        <s:Fault> where the request failed as a whole
 *   MIME, XOP            a multipart body: the first part is the XML, in
 *                        which SubResponseData holds an <xop:Include
 *                        href="cid:..."/>; the part whose Content-ID that
 *                        names holds the binary as it is
 *   a MIME message       the same multipart body after the message's own
 *                        headers - a Content-Type of multipart/related that
 *                        names the boundary, perhaps a MIME-Version - and
 *                        the empty line that ends them. SharePoint Server
 *                        2019 answers so (its HTTP answer's Content-Type
 *                        says text/html): the MTOM message as .NET writes it
 *                        when told to write the message's headers too.
 *
 * How it is read. A strict, small scanner goes through the XML once - start
 * tags, end tags, empty tags, text - and looks only at the elements the
 * answer is made of, by their local name (a prefix, s: or xop: or none, is
 * not part of what is compared): Fault, ResponseVersion, Response,
 * SubResponse, SubResponseData, Include, and the ErrorCode of a fault's
 * detail (2.2.2.3). Everything else is passed over. What the scanner does
 * not read it refuses instead of guessing: a document type declaration (an
 * answer has none, and a DTD is where entity expansion attacks live), a
 * CDATA section, a tag that runs past the end. Attribute values are taken
 * as they are; only an Include's href is decoded - its five predefined
 * entities, then its "%HH" escapes (RFC 2392) - to compare it with a
 * Content-ID.
 *
 * Only the first sub-response is read: the service sends one sub-request,
 * so the first answers it. Its ErrorCode must be "Success"; any other, or an
 * ErrorCode on ResponseVersion or Response, or a fault, is the host's
 * refusal, and its code goes to the log (as letters and digits only: it is
 * text from outside, written into a log line).
 */
#include "fsshttp.h"

#define XOP_PARTS_MAX   16u   /* MIME parts of a multipart answer looked at */
#define BOUNDARY_MAX   200u   /* a MIME boundary taken from a delimiter line
                               * itself, at most (RFC 2046 allows 70
                               * characters; a sender that names none in a
                               * header is given more room than that)       */
#define BOUNDARY_RFC    70u   /* a MIME boundary a Content-Type names, at
                               * most (RFC 2046 5.1.1)                      */
#define CID_MAX        200u   /* a Content-ID as an Include's href names it,
                               * decoded, at most                           */
#define CODE_MAX        64u   /* an error code's text kept for the log      */
#define MIME_HEAD_MAX 8192u   /* a MIME message's own headers, at most: an
                               * MTOM answer's are a Content-Type and perhaps
                               * a MIME-Version, a few hundred bytes          */

/* a MIME part of a multipart answer: its headers and its content, as places
 * in the body */
typedef struct {
    size_t hdr_at, hdr_end;
    size_t at, end;
} xpart;

/* a piece of the XML, as xml_next reads it */
enum { XT_EOF = 0, XT_START, XT_EMPTY, XT_END, XT_TEXT };
typedef struct {
    int    kind;
    size_t at, end;              /* the whole piece: '<' to '>', or the text */
    size_t name_at, name_end;    /* a tag's local name (after "prefix:")     */
    size_t attr_at;              /* where a start or empty tag's attributes
                                  * begin (its name's end)                   */
} xtok;

/* what xml_walk found of the first sub-response's data */
typedef struct {
    int    data;                 /* a SubResponseData with content           */
    size_t data_at, data_end;    /* its content, between its tags            */
    int    include;              /* an Include in it                         */
    size_t href_at, href_end;    /* that Include's href value                */
} xfound;

/*
* Function: byte_at
*
* Description: The byte at offset i of b, read through dsc64_get, which checks
*              the offset against b's length: a place outside b reads as 0. No
*              scan here looks for a 0 - it is not white space, not a name's
*              byte, not a quote - so a scan that runs to the end of b stops
*              there, whatever its own bound says.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       i          size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       Checks its offset (dsc64_get): 0 for a place outside b
*   2026-12-13  Bruli       Claude       Its check of b strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static uint8_t byte_at(const struct dsc64$descriptor *b, size_t i)
{
    DSC64_IN(b);
    uint8_t c;
    /* a place outside b reads as 0: none of the bytes a scan here looks
     * for, so a scan that comes to the end stops there by itself */
    if (!dsc64_get(&c, 1u, b, (uint64_t) i)) c = 0;
    return c;
}

/*
* Function: bytes_at
*
* Description: 1 if the bytes of lit stand at offset i of b, whole and inside
*              it: the piece of b there, as long as lit and no longer than b
*              has (dsc64_part), is equal to lit.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       i          size_t              -               IN
*       lit        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b or lit are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       One return: the piece dsc64_part gives is compared, shorter where b ends
*   2026-12-13  Bruli       Claude       Its check of b strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int bytes_at(const struct dsc64$descriptor *b, size_t i, const struct dsc$descriptor *lit)
{
    DSC64_IN(b);
    DSC_IN(lit);
    struct dsc64$descriptor here, want;
    /* the piece of b at i, as long as lit: dsc64_part gives less where b
     * has less, and a shorter piece is not equal */
    dsc64_part(&here, b, i, lit->dsc$w_length);
    dsc64_of(&want, lit);
    return dsc64_eq(&here, &want);
}

/*
* Function: find
*
* Description: Where lit first stands in b at or after from, whole before to;
*              to if it does not: dsc64_find over the piece of b that ends at
*              to (dsc64_part), so that what is found lies inside it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       from       size_t              -               IN
*       to         size_t              -               IN
*       lit        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b or lit are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       By dsc64_find over the piece of b before "to", not a loop of its own
*   2026-12-13  Bruli       Claude       Its check of b strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t find(const struct dsc64$descriptor *b, size_t from, size_t to, const struct dsc$descriptor *lit)
{
    DSC64_IN(b);
    DSC_IN(lit);
    struct dsc64$descriptor before;
    uint64_t at;
    /* b up to "to": what is found in that piece lies whole before "to" */
    dsc64_part(&before, b, 0, to);
    at = dsc64_find(&before, from, lit);
    return at == DSC64_NONE ? to : (size_t) at;
}

/*
* Function: lower
*
* Description: An ASCII letter in lower case; any other byte as it is.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          uint8_t   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint8_t lower(uint8_t c)
{
    return c >= 'A' && c <= 'Z' ? (uint8_t) (c + ('a' - 'A')) : c;
}

/*
* Function: is_space
*
* Description: 1 for the white space of XML and of MIME headers: space, tab,
*              CR, LF.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          uint8_t   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_space(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/*
* Function: is_name
*
* Description: 1 for a byte of an XML name as an answer has them: letters,
*              digits, '_', '-', '.', ':' and any byte of a multi-byte UTF-8
*              character (a name of an element the reader does not look at may
*              have one; it is passed over all the same).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          uint8_t   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_name(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
           c == '.' || c == ':' || c >= 0x80u;
}

/*
* Function: xml_tag
*
* Description: The tag that begins with the '<' at i: an end tag ("</"), an
*              empty tag (ending "/>") or a start tag; its local name - what
*              follows the last ':' of its name - and where its attributes
*              begin. The tag ends at the first '>' outside a quoted attribute
*              value; a '<' before it, or no end before end, is a malformed
*              tag. Returns 1 with t filled, or 0 with the reason in *why.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       x          dsc64$descriptor *  const           IN
*       i          size_t              -               IN
*       end        size_t              -               IN
*       t          xtok *              -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       Its check of x strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int xml_tag(const struct dsc64$descriptor *x, size_t i, size_t end, xtok *t,
                   const struct dsc$descriptor **why)
{
    DSC64_IN(x);
    size_t j = i + 1, n0;
    uint8_t q = 0;
    int closing = 0;
    if (j < end && byte_at(x, j) == '/') {
        closing = 1;
        j++;
    }
    n0 = j;
    while (j < end && is_name(byte_at(x, j))) {
        if (byte_at(x, j) == ':') n0 = j + 1;
        j++;
    }
    if (j == n0) {
        ONE_WHY(why, "cobalt: the answer's XML has a tag without a name");
        return 0;
    }
    t->name_at = n0;
    t->name_end = j;
    t->attr_at = j;
    /* to the tag's '>', past quoted values (which may hold a '>') */
    while (j < end && (q || byte_at(x, j) != '>')) {
        uint8_t c = byte_at(x, j);
        if (q) {
            if (c == q) q = 0;
        } else if (c == '"' || c == '\'') {
            q = c;
        } else if (c == '<') {
            ONE_WHY(why, "cobalt: the answer's XML has a tag that does not end");
            return 0;
        }
        j++;
    }
    if (j >= end) {
        ONE_WHY(why, "cobalt: the answer's XML has a tag that runs past its end");
        return 0;
    }
    t->at = i;
    t->end = j + 1;
    t->kind = closing ? XT_END : j > t->attr_at && byte_at(x, j - 1) == '/' ? XT_EMPTY : XT_START;
    return 1;
}

/*
* Function: xml_next
*
* Description: The next piece of the XML from *pos, up to end: text, or a tag
*              (xml_tag); an XML declaration or processing instruction ("<?" to
*              "?>") and a comment ("<!--" to "-->") are passed over. Any other
*              "<!" - a document type declaration, a CDATA section - is
*              refused: an answer has none, and a document type declaration is
*              where entity expansion attacks live. XT_EOF at end. *pos moves
*              past what was read. Returns 1, or 0 with the reason in *why.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       x          dsc64$descriptor *  const           IN
*       pos        size_t *            -               IN/OUT
*       end        size_t              -               IN
*       t          xtok *              -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       Its check of x strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int xml_next(const struct dsc64$descriptor *x, size_t *pos, size_t end, xtok *t,
                    const struct dsc$descriptor **why)
{
    DSC64_IN(x);
    static const $DESCRIPTOR(k_lt, "<");
    static const $DESCRIPTOR(k_pi, "<?");
    static const $DESCRIPTOR(k_pi_end, "?>");
    static const $DESCRIPTOR(k_comment, "<!--");
    static const $DESCRIPTOR(k_comment_end, "-->");
    static const $DESCRIPTOR(k_bang, "<!");
    size_t i = *pos, j;
    int more = 1, ok = 1;
    mem_fill(t, 0, sizeof *t);
    while (more && ok) {
        if (i >= end) {
            t->kind = XT_EOF;
            more = 0;
        } else if (byte_at(x, i) != '<') {
            j = find(x, i, end, &k_lt);
            t->kind = XT_TEXT;
            t->at = i;
            t->end = j;
            i = j;
            more = 0;
        } else if (bytes_at(x, i, &k_pi)) {
            j = find(x, i + 2, end, &k_pi_end);
            if (j == end) {
                ONE_WHY(why, "cobalt: the answer's XML has a declaration that does not end");
                ok = 0;
            }
            i = j + 2;
        } else if (bytes_at(x, i, &k_comment)) {
            j = find(x, i + 4, end, &k_comment_end);
            if (j == end) {
                ONE_WHY(why, "cobalt: the answer's XML has a comment that does not end");
                ok = 0;
            }
            i = j + 3;
        } else if (bytes_at(x, i, &k_bang)) {
            ONE_WHY(why, "cobalt: the answer's XML has a document type declaration or CDATA section (refused)");
            ok = 0;
        } else {
            ok = xml_tag(x, i, end, t, why);
            i = t->end;
            more = 0;
        }
    }
    *pos = i;
    return ok;
}

/*
* Function: name_is
*
* Description: 1 if the tag t's local name is name.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       x          dsc64$descriptor *  const           IN
*       t          xtok *              const           IN
*       name       dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x or name
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       Its check of x strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int name_is(const struct dsc64$descriptor *x, const xtok *t, const struct dsc$descriptor *name)
{
    DSC64_IN(x);
    DSC_IN(name);
    return t->name_end - t->name_at == name->dsc$w_length && bytes_at(x, t->name_at, name);
}

/*
* Function: xml_attr
*
* Description: The value of the attribute of tag t whose local name is name: 1
*              with where it lies (between its quotes) in *at and *end, or 0 if
*              the tag has none - or none the scan can read: what does not look
*              like name="value" or name='value' ends the scan there.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       x          dsc64$descriptor *  const           IN
*       t          xtok *              const           IN
*       name       dsc$descriptor *    const           IN
*       at         size_t *            -               OUT
*       end        size_t *            -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x or name
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       Its check of x strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int xml_attr(const struct dsc64$descriptor *x, const xtok *t, const struct dsc$descriptor *name,
                    size_t *at, size_t *end)
{
    DSC64_IN(x);
    DSC_IN(name);
    size_t j = t->attr_at, limit = t->end - 1, a0, a1, v0;
    uint8_t q;
    int found = 0, more = 1;
    while (more && !found) {
        while (j < limit && is_space(byte_at(x, j))) j++;
        a0 = a1 = j;
        while (j < limit && is_name(byte_at(x, j))) {
            if (byte_at(x, j) == ':') a0 = j + 1;
            j++;
        }
        if (j == a1) {
            more = 0;                           /* '/', '>' or something else */
        } else {
            a1 = j;
            while (j < limit && is_space(byte_at(x, j))) j++;
            if (j < limit && byte_at(x, j) == '=') j++;
            else more = 0;
            while (more && j < limit && is_space(byte_at(x, j))) j++;
            q = more && j < limit ? byte_at(x, j) : 0;
            if (q != '"' && q != '\'') {
                more = 0;
            } else {
                v0 = ++j;
                while (j < limit && byte_at(x, j) != q) j++;
                if (j >= limit) {
                    more = 0;
                } else {
                    if (a1 - a0 == name->dsc$w_length && bytes_at(x, a0, name)) {
                        *at = v0;
                        *end = j;
                        found = 1;
                    }
                    j++;
                }
            }
        }
    }
    return found;
}

/*
* Function: keep_code
*
* Description: The error code's text at [at, end) of x into code, for the log:
*              its ASCII letters and digits only, at most CODE_MAX of them - it
*              is text from outside, written into a log line. "unknown" if
*              nothing is left.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       x          dsc64$descriptor *  const           IN
*       at         size_t              -               IN
*       end        size_t              -               IN
*       code       dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x or code
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       Its check of x strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void keep_code(const struct dsc64$descriptor *x, size_t at, size_t end, struct dsc$descriptor *code)
{
    DSC64_IN(x);
    DSC_IN(code);
    static const $DESCRIPTOR(k_unknown, "unknown");
    char kept_[CODE_MAX];
    unsigned short n = 0;
    struct dsc$descriptor kept, v;
    /* the letters and digits, written through a descriptor of the field */
    dsc_view(&kept, kept_, sizeof kept_);
    while (at < end && n < CODE_MAX) {
        uint8_t c = byte_at(x, at++);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) ch_put(&kept, n++, c);
    }
    dsc_part(&v, &kept, 0, n);
    str$copy_dx(code, n ? &v : &k_unknown);
}

/*
* Function: xml_walk
*
* Description: Goes through the answer's XML at [at, end) once. A Fault, an
*              ErrorCode on ResponseVersion or Response, or a first SubResponse
*              whose ErrorCode is not "Success" is the host's refusal:
*              ONE_E_REJECTED, the code in code (for a fault, the text of the
*              first ErrorCode element in it, 2.2.2.3), *why saying where.
*              Otherwise the first SubResponse's SubResponseData goes to f: its
*              content, and an Include in it with its href. Returns ONE_S_OK,
*              ONE_E_REJECTED, or ONE_E_CORRUPT with the reason in *why (a tag
*              the scanner refuses, no sub-response at all).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       x          dsc64$descriptor *  const           IN
*       at         size_t              -               IN
*       end        size_t              -               IN
*       f          xfound *            -               OUT
*       code       dsc$descriptor *    -               IN/OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x or code
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       Its check of x strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int xml_walk(const struct dsc64$descriptor *x, size_t at, size_t end, xfound *f,
                             struct dsc$descriptor *code, const struct dsc$descriptor **why)
{
    DSC64_IN(x);
    DSC_IN(code);
    static const $DESCRIPTOR(n_fault, "Fault");
    static const $DESCRIPTOR(n_errorcode, "ErrorCode");
    static const $DESCRIPTOR(n_version, "ResponseVersion");
    static const $DESCRIPTOR(n_response, "Response");
    static const $DESCRIPTOR(n_sub, "SubResponse");
    static const $DESCRIPTOR(n_data, "SubResponseData");
    static const $DESCRIPTOR(n_include, "Include");
    static const $DESCRIPTOR(n_href, "href");
    static const $DESCRIPTOR(k_success, "Success");
    xtok t;
    size_t pos = at, v0, v1;
    unsigned int st = ONE_S_OK;
    int in_fault = 0, fault = 0, in_code = 0, in_sub = 0, subs = 0, in_data = 0, more = 1;
    size_t code_at = 0;

    mem_fill(f, 0, sizeof *f);
    while (more) {
        if (!xml_next(x, &pos, end, &t, why)) return ONE_E_CORRUPT;
        if (t.kind == XT_EOF) {
            more = 0;
        } else if (t.kind == XT_START || t.kind == XT_EMPTY) {
            if (name_is(x, &t, &n_fault)) {
                /* a fault: the request failed as a whole; its detail may
                 * name the error (read while inside it) */
                fault = 1;
                in_fault = t.kind == XT_START;
            } else if (in_fault && name_is(x, &t, &n_errorcode) && t.kind == XT_START && !in_code) {
                in_code = 1;
                code_at = t.end;
            } else if ((name_is(x, &t, &n_version) || name_is(x, &t, &n_response)) &&
                       xml_attr(x, &t, &n_errorcode, &v0, &v1) && !(v1 - v0 == k_success.dsc$w_length &&
                                                                     bytes_at(x, v0, &k_success))) {
                keep_code(x, v0, v1, code);
                if (name_is(x, &t, &n_version)) ONE_WHY(why, "cobalt: the host refused the request (its version)");
                else ONE_WHY(why, "cobalt: the host refused the request (the response)");
                return ONE_E_REJECTED;
            } else if (name_is(x, &t, &n_sub) && !subs) {
                subs = 1;
                in_sub = t.kind == XT_START;
                if (!xml_attr(x, &t, &n_errorcode, &v0, &v1) ||
                    !(v1 - v0 == k_success.dsc$w_length && bytes_at(x, v0, &k_success))) {
                    if (xml_attr(x, &t, &n_errorcode, &v0, &v1)) keep_code(x, v0, v1, code);
                    else keep_code(x, 0, 0, code);
                    ONE_WHY(why, "cobalt: the host refused the request (its sub-response)");
                    return ONE_E_REJECTED;
                }
            } else if (in_sub && name_is(x, &t, &n_data) && t.kind == XT_START && !f->data) {
                in_data = 1;
                f->data = 1;
                f->data_at = t.end;
            } else if (in_data && name_is(x, &t, &n_include) && !f->include) {
                if (!xml_attr(x, &t, &n_href, &f->href_at, &f->href_end)) {
                    ONE_WHY(why, "cobalt: an Include in the answer names no part (href)");
                    return ONE_E_CORRUPT;
                }
                f->include = 1;
            }
        } else if (t.kind == XT_END) {
            if (in_code && name_is(x, &t, &n_errorcode)) {
                keep_code(x, code_at, t.at, code);
                in_code = 0;
            } else if (in_fault && name_is(x, &t, &n_fault)) {
                in_fault = 0;
            } else if (in_data && name_is(x, &t, &n_data)) {
                f->data_end = t.at;
                in_data = 0;
            } else if (in_sub && name_is(x, &t, &n_sub)) {
                in_sub = 0;
            }
        }
    }
    if (fault) {
        if (!code->dsc$w_length) keep_code(x, 0, 0, code);
        ONE_WHY(why, "cobalt: the host answered with a SOAP fault");
        st = ONE_E_REJECTED;
    } else if (!subs) {
        ONE_WHY(why, "cobalt: the answer's XML holds no sub-response");
        st = ONE_E_CORRUPT;
    } else if (in_data || in_sub) {
        ONE_WHY(why, "cobalt: the answer's XML ends inside the sub-response");
        st = ONE_E_CORRUPT;
    }
    return st;
}

/*
* Function: is_lws
*
* Description: 1 for a blank or a horizontal tab: the white space inside a line
*              of a MIME header (RFC 5322 WSP) and of a boundary's transport
*              padding (RFC 2046).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          uint8_t   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a MIME message's own headers)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_lws(uint8_t c)
{
    return c == ' ' || c == '\t';
}

/*
* Function: ci_at
*
* Description: 1 if the bytes of b from i on, before end, begin with lit,
*              letters compared without regard to case (lit is written in lower
*              case): the names of MIME headers and parameters, which are not
*              case sensitive (RFC 2045).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       i          size_t              -               IN
*       end        size_t              -               IN
*       lit        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b or lit are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a MIME message's own headers)
*   2026-12-13  Bruli       Claude       Its check of b strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ci_at(const struct dsc64$descriptor *b, size_t i, size_t end, const struct dsc$descriptor *lit)
{
    DSC64_IN(b);
    DSC_IN(lit);
    size_t k, n = lit->dsc$w_length;
    int ok = end >= i && n <= end - i;
    for (k = 0; ok && k < n; k++) ok = lower(byte_at(b, i + k)) == ch_at(lit, k);
    return ok;
}

/*
* Function: mime_starts
*
* Description: 1 if a MIME message's own headers begin at at: a Content-Type or
*              MIME-Version header field (RFC 2045), the fields a message
*              begins with. SharePoint Server 2019 answers a cobalt request so:
*              the whole MIME message of an MTOM answer, its headers first (as
*              .NET's MTOM writer writes it when told to write the message
*              headers), though the HTTP answer's own Content-Type says
*              text/html.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       at         size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (SharePoint's answer, a MIME message with its headers)
*   2026-12-13  Bruli       Claude       Its check of b strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int mime_starts(const struct dsc64$descriptor *b, size_t at)
{
    DSC64_IN(b);
    static const $DESCRIPTOR(k_type, "content-type:");
    static const $DESCRIPTOR(k_version, "mime-version:");
    size_t n = (size_t) b->dsc64$q_length;
    return ci_at(b, at, n, &k_type) || ci_at(b, at, n, &k_version);
}

/*
* Function: is_tchar
*
* Description: 1 for a character of a MIME token (RFC 2045 5.1): printable
*              ASCII but the blank and the tspecials ()<>@,;:\"/[]?=.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          uint8_t   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a MIME message's own headers)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_tchar(uint8_t c)
{
    static const $DESCRIPTOR(k_special, "()<>@,;:\\\"/[]?=");
    size_t k;
    int ok = c > 0x20u && c < 0x7Fu;
    for (k = 0; ok && k < k_special.dsc$w_length; k++) ok = c != ch_at(&k_special, k);
    return ok;
}

/*
* Function: is_bchar
*
* Description: 1 for a character a MIME boundary may have (RFC 2046 5.1.1,
*              bcharsnospace and the blank): letters, digits and '()+_,-./:=?.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          uint8_t   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a MIME message's own headers)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_bchar(uint8_t c)
{
    static const $DESCRIPTOR(k_more, "'()+_,-./:=? ");
    size_t k;
    int ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    for (k = 0; !ok && k < k_more.dsc$w_length; k++) ok = c == ch_at(&k_more, k);
    return ok;
}

/*
* Function: skip_fws
*
* Description: The first place at or after i, before end, that is not white
*              space of a header field's value - blanks, tabs, and the CR LF of
*              a folded line (inside one field, a CR LF is always one: the
*              field ends at the first that is not followed by white space,
*              field_end).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       i          size_t              -               IN
*       end        size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a MIME message's own headers)
*   2026-12-13  Bruli       Claude       Its check of b strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t skip_fws(const struct dsc64$descriptor *b, size_t i, size_t end)
{
    DSC64_IN(b);
    while (i < end && is_space(byte_at(b, i))) i++;
    return i;
}

/*
* Function: field_end
*
* Description: Where the header field that begins at i ends, before end: at the
*              first CR LF that is not followed by a blank or a tab (a CR LF
*              followed by one folds the field onto the next line, RFC 5322
*              2.2.3); end if there is none.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       i          size_t              -               IN
*       end        size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a MIME message's own headers)
*   2026-12-13  Bruli       Claude       Its check of b strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t field_end(const struct dsc64$descriptor *b, size_t i, size_t end)
{
    DSC64_IN(b);
    static const $DESCRIPTOR(k_crlf, "\r\n");
    size_t at = find(b, i, end, &k_crlf);
    while (at < end && end - at > 2u && is_lws(byte_at(b, at + 2u))) at = find(b, at + 2u, end, &k_crlf);
    return at;
}

/*
* Function: put_char
*
* Description: The byte c stored at place k of room; 0 if room has no such
*              place (dsc_put checks it). For a value gathered character by
*              character into a field of a fixed size: the bound is the field's
*              own, wherever the count comes from.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       room       dsc$descriptor *  -               IN/OUT
*       k          size_t            -               IN
*       c          uint8_t           -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if room is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: a character into a field through dsc_put (the boundary a header names)
*
* Copyright: (C) Bruli, 2026
*
*/
static int put_char(struct dsc$descriptor *room, size_t k, uint8_t c)
{
    DSC_IN(room);
    struct dsc$descriptor one;
    dsc_view(&one, &c, 1u);
    return dsc_put(room, k, &one);
}

/*
* Function: mime_boundary
*
* Description: The boundary of a Content-Type field's value, [i, end), into bnd
*              (class D): the media type must be multipart/related - the type
*              of an MTOM message ([MS-FSSHTTP] 2.1; XOP) - and its parameters
*              (RFC 2045 5.1: ";" name "=" token or quoted string, names
*              without case) must name the boundary once. A quoted string's
*              backslash takes the next character as it is. The boundary is
*              gathered into a field of the longest one's size (put_char) and
*              checked as RFC 2046 (5.1.1) has it: 1 to 70 characters of its
*              set, not ending in a blank. Other parameters (type, start,
*              start-info) are passed over: the parts are read in their order,
*              the first being the XML, as fsshttp_unwrap takes them. Returns
*              ONE_S_OK with the boundary in bnd; ONE_E_CORRUPT - bnd as it was
*              - where the field names no such boundary; ONE_E_NOMEM.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       i          size_t              -               IN
*       end        size_t              -               IN
*       bnd        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b or bnd are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (SharePoint's answer, a MIME message with its headers)
*   2026-12-13  Bruli       Claude       The boundary handed back as a string, not written into a caller's buffer
*   2026-12-13  Bruli       Claude       Its check of b strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int mime_boundary(const struct dsc64$descriptor *b, size_t i, size_t end, struct dsc$descriptor *bnd)
{
    DSC64_IN(b);
    DSC_IN(bnd);
    static const $DESCRIPTOR(k_type, "multipart/related");
    static const $DESCRIPTOR(k_name, "boundary");
    char kept[BOUNDARY_RFC];
    struct dsc$descriptor room, value;
    size_t n0, n1, v0, k, nb = 0;
    unsigned int st = ONE_E_CORRUPT;
    int ok, named, found = 0;

    dsc_view(&room, kept, sizeof kept);
    i = skip_fws(b, i, end);
    ok = ci_at(b, i, end, &k_type);
    i += k_type.dsc$w_length;
    /* the media type ends there: not "multipart/related-something" */
    ok = ok && (i == end || byte_at(b, i) == ';' || is_space(byte_at(b, i)));
    i = skip_fws(b, i, end);
    while (ok && i < end) {
        /* ";" name "=" value */
        ok = byte_at(b, i) == ';';
        i = skip_fws(b, i + 1u, end);
        n0 = i;
        while (i < end && is_tchar(byte_at(b, i))) i++;
        n1 = i;
        i = skip_fws(b, i, end);
        ok = ok && n1 > n0 && i < end && byte_at(b, i) == '=';
        i = skip_fws(b, i + 1u, end);
        named = ok && n1 - n0 == k_name.dsc$w_length && ci_at(b, n0, n1, &k_name);
        /* the boundary named twice is not one boundary */
        ok = ok && !(named && found);
        k = 0;
        if (ok && i < end && byte_at(b, i) == '"') {
            i++;
            while (ok && i < end && byte_at(b, i) != '"') {
                if (byte_at(b, i) == '\\' && end - i > 1u) i++;
                /* the boundary's characters are kept; one more than the
                 * longest boundary has no place (put_char), and ends it */
                if (named) ok = put_char(&room, k++, byte_at(b, i));
                i++;
            }
            /* the closing quote */
            ok = ok && i < end;
            i++;
        } else if (ok) {
            v0 = i;
            while (ok && i < end && is_tchar(byte_at(b, i))) {
                if (named) ok = put_char(&room, k++, byte_at(b, i));
                i++;
            }
            ok = ok && i > v0;
        }
        if (ok && named) {
            found = 1;
            nb = k;
        }
        i = skip_fws(b, i, end);
    }
    /* what was kept, as a string: 1 to 70 characters of the boundary's set,
     * the last not a blank (the loop is over that string, by its length) */
    dsc_part(&value, &room, 0, nb);
    ok = ok && found && value.dsc$w_length >= 1u && ch_at(&value, value.dsc$w_length - 1u) != ' ';
    for (k = 0; ok && k < value.dsc$w_length; k++) ok = is_bchar((uint8_t) ch_at(&value, k));
    if (ok) st = $VMS_STATUS_SUCCESS(str$copy_dx(bnd, &value)) ? ONE_S_OK : ONE_E_NOMEM;
    return st;
}

/*
* Function: delim_at
*
* Description: 1 if a delimiter of the boundary bnd begins at offset i of b:
*              "--" and the boundary (RFC 2046 5.1.1). The boundary is compared
*              where it stands, as a descriptor: no copy of the delimiter is
*              put together to search for.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       i          size_t              -               IN
*       bnd        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b or bnd are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: a delimiter compared where it stands, no copy of one built
*
* Copyright: (C) Bruli, 2026
*
*/
static int delim_at(const struct dsc64$descriptor *b, size_t i, const struct dsc$descriptor *bnd)
{
    DSC64_IN(b);
    DSC_IN(bnd);
    static const $DESCRIPTOR(k_dash, "--");
    return bytes_at(b, i, &k_dash) && bytes_at(b, i + k_dash.dsc$w_length, bnd);
}

/*
* Function: find_delim
*
* Description: Where the delimiter line of a later part begins in b at or after
*              from: the first CR LF that a delimiter of the boundary bnd
*              follows, the whole of both before to; to if there is none. A CR
*              LF nothing of the kind follows is the part's own - the content
*              of a part may hold any bytes.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       from       size_t              -               IN
*       to         size_t              -               IN
*       bnd        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b or bnd are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: the next delimiter line, by the boundary as a descriptor
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t find_delim(const struct dsc64$descriptor *b, size_t from, size_t to, const struct dsc$descriptor *bnd)
{
    DSC64_IN(b);
    DSC_IN(bnd);
    static const $DESCRIPTOR(k_crlf, "\r\n");
    size_t at = find(b, from, to, &k_crlf);
    /* CR LF, "--" and the boundary: 4 bytes and its length, before to */
    while (at < to && !(to - at >= 4u + bnd->dsc$w_length && delim_at(b, at + 2u, bnd)))
        at = find(b, at + 2u, to, &k_crlf);
    return at;
}

/*
* Function: mime_head
*
* Description: A MIME message's own headers, from at (mime_starts): its header
*              fields up to the empty line - at most MIME_HEAD_MAX bytes - of
*              which the Content-Type, read by mime_boundary, gives the
*              boundary; then the first delimiter line, at the start of the
*              body or after a preamble (RFC 2046: text before the first
*              delimiter, which is not read). Returns ONE_S_OK with the
*              boundary in bnd (class D) and the first delimiter line's place
*              in *first; ONE_E_CORRUPT with the reason in *why; ONE_E_NOMEM.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       at         size_t              -               IN
*       bnd        dsc$descriptor *    -               IN/OUT
*       first      size_t *            -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b or bnd are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (SharePoint's answer, a MIME message with its headers)
*   2026-12-13  Bruli       Claude       The boundary a string; delimiters compared where they stand, none built
*   2026-12-13  Bruli       Claude       Its check of b strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int mime_head(const struct dsc64$descriptor *b, size_t at, struct dsc$descriptor *bnd,
                              size_t *first, const struct dsc$descriptor **why)
{
    DSC64_IN(b);
    DSC_IN(bnd);
    static const $DESCRIPTOR(k_blank, "\r\n\r\n");
    static const $DESCRIPTOR(k_type, "content-type:");
    size_t n = (size_t) b->dsc64$q_length, lim, end, i, fe;
    unsigned int st = ONE_S_OK, named = ONE_E_CORRUPT;
    int types = 0;

    *first = n;
    lim = at <= n && n - at > MIME_HEAD_MAX ? at + MIME_HEAD_MAX : n;
    end = find(b, at, lim, &k_blank);
    if (end == lim) {
        ONE_WHY(why, "cobalt: the headers of the answer's MIME message do not end");
        st = ONE_E_CORRUPT;
    } else {
        /* the fields, each up to its CR LF that folds no further; the last
         * ends at the empty line */
        end += 2u;
        i = at;
        while (i < end) {
            fe = field_end(b, i, end);
            if (ci_at(b, i, fe, &k_type)) {
                types++;
                named = mime_boundary(b, i + k_type.dsc$w_length, fe, bnd);
            }
            i = fe + 2u;
        }
        if (named == ONE_E_NOMEM) {
            ONE_WHY(why, "out of memory");
            st = ONE_E_NOMEM;
        } else if (types != 1 || named != ONE_S_OK) {
            ONE_WHY(why, "cobalt: the answer's MIME message names no multipart/related boundary, or more than one");
            st = ONE_E_CORRUPT;
        } else {
            /* the first delimiter: at the body's start, or after a CR LF
             * that ends the preamble */
            if (delim_at(b, end + 2u, bnd)) {
                *first = end + 2u;
            } else {
                i = find_delim(b, end + 2u, n, bnd);
                if (i < n) *first = i + 2u;
            }
            if (*first == n) {
                ONE_WHY(why, "cobalt: the answer's MIME message has no part");
                st = ONE_E_CORRUPT;
            }
        }
    }
    return st;
}

/*
* Function: xop_parts
*
* Description: The parts of a MIME multipart body (RFC 2046) whose first
*              delimiter line is at start: "--", the boundary, transport
*              padding (blanks and tabs) at most. The boundary is bnd - the one
*              the message's Content-Type names (mime_head) - or, without bnd,
*              the rest of that first line, taken as a view of the body. Every
*              later delimiter stands after a CR LF (find_delim) and is
*              followed by padding and a CR LF, or by "--" after the last part.
*              A part is headers, an empty line, content. At most XOP_PARTS_MAX
*              parts are recorded - p has room for that many; a body with more,
*              or a part without the empty line, is refused. Returns 1 with the
*              parts in p and their number in *np, or 0 with the reason in
*              *why.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       start      size_t              -               IN
*       bnd        dsc$descriptor *    const           IN
*       p          dsc$descriptor_a *  const           IN
*       np         size_t *            -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b or bnd are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       The boundary a message's headers name; transport padding
*   2026-12-13  Bruli       Claude       The boundary a view of the body or the string given; no delimiter copied
*   2026-12-13  Bruli       Claude       Its check of b strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int xop_parts(const struct dsc64$descriptor *b, size_t start, const struct dsc$descriptor *bnd,
                     const struct dsc$descriptor_a *p, size_t *np, const struct dsc$descriptor **why)
{
    DSC64_IN(b);
    DSC_IN_OPT(bnd);
    ARR_IN(p);
    xpart x;
    static const $DESCRIPTOR(k_crlf, "\r\n");
    static const $DESCRIPTOR(k_blank, "\r\n\r\n");
    static const $DESCRIPTOR(k_dash, "--");
    struct dsc$descriptor own;
    const struct dsc$descriptor *bd = bnd;
    size_t n = (size_t) b->dsc64$q_length, eol, pos, next, i;
    int more = 1, ok;

    *np = 0;
    eol = find(b, start, n, &k_crlf);
    ok = eol < n && bytes_at(b, start, &k_dash);
    if (ok && bnd) {
        /* the line must be a delimiter of that boundary, and nothing after
         * it but padding */
        ok = bnd->dsc$w_length > 0 && delim_at(b, start, bnd);
        i = start + 2u + bnd->dsc$w_length;
        while (ok && i < eol && is_lws(byte_at(b, i))) i++;
        ok = ok && i == eol;
    } else if (ok) {
        /* the boundary is the line's rest, without its padding: a view of
         * it where it stands in the body (dsc64_text, which checks that it
         * lies inside b and fits a string) */
        i = eol;
        while (i > start + 2u && is_lws(byte_at(b, i - 1u))) i--;
        ok = i > start + 2u && i - (start + 2u) <= BOUNDARY_MAX &&
             $VMS_STATUS_SUCCESS(dsc64_text(&own, b, start + 2u, i - (start + 2u)));
        bd = &own;
    }
    if (!ok) {
        ONE_WHY(why, "cobalt: the answer's MIME boundary is missing or too long");
        return 0;
    }
    /* every later delimiter: a CR LF, "--" and the boundary (find_delim) */
    pos = eol + 2u;
    while (more) {
        next = find_delim(b, pos, n, bd);
        if (next == n || *np == arr_count(p)) {
            ONE_WHY(why, "cobalt: the answer's MIME parts do not end, or are too many");
            return 0;
        }
        x.hdr_at = pos;
        x.hdr_end = find(b, pos, next, &k_blank);
        if (x.hdr_end == next) {
            ONE_WHY(why, "cobalt: an answer's MIME part has no end to its headers");
            return 0;
        }
        x.at = x.hdr_end + 4u;
        x.end = next;
        arr_put(p, (*np)++, &x, sizeof x);
        pos = next + 4u + bd->dsc$w_length;
        if (bytes_at(b, pos, &k_dash)) {
            more = 0;
        } else {
            while (pos < n && is_lws(byte_at(b, pos))) pos++;
            if (!bytes_at(b, pos, &k_crlf)) {
                ONE_WHY(why, "cobalt: an answer's MIME boundary is followed by something else");
                return 0;
            }
            pos += 2u;
        }
    }
    return 1;
}

/*
* Function: part_named
*
* Description: Which of the np parts p has the Content-ID that the href at [h0,
*              h1) of x names (XOP 1.0: href="cid:" and the Content-ID without
*              its angle brackets; RFC 2392: "%HH" escapes in it). The href is
*              decoded first - its five predefined XML entities, then its
*              escapes - into a local field of CID_MAX bytes; a part's
*              Content-ID header is found case-blind (ci_at) and taken without
*              white space and angle brackets, and the two are compared as
*              descriptors. Returns the part's index, or np if none has it (or
*              the href is not a cid: one, holds another entity, or names an id
*              longer than the field).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       x          dsc64$descriptor *  const           IN
*       h0         size_t              -               IN
*       h1         size_t              -               IN
*       p          dsc$descriptor_a *  const           IN
*       np         size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       One return; the Content-ID compared as descriptors, not through a pointer
*   2026-12-13  Bruli       Claude       Its check of x strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t part_named(const struct dsc64$descriptor *x, size_t h0, size_t h1, const struct dsc$descriptor_a *p,
                         size_t np)
{
    DSC64_IN(x);
    ARR_IN(p);
    static const $DESCRIPTOR(k_cid, "cid:");
    static const $DESCRIPTOR(k_amp, "&amp;");
    static const $DESCRIPTOR(k_lt, "&lt;");
    static const $DESCRIPTOR(k_gt, "&gt;");
    static const $DESCRIPTOR(k_quot, "&quot;");
    static const $DESCRIPTOR(k_apos, "&apos;");
    static const $DESCRIPTOR(k_header, "content-id:");
    uint8_t id_[CID_MAX];
    struct dsc64$descriptor id, want, here;
    xpart xp;
    size_t n = 0, i, k, found = np, eol, v0, v1;
    int ok;

    dsc64_view(&id, id_, sizeof id_);

    /* the id the href names, decoded into id - a store there only where
     * id has a place left (the first test of every turn) */
    ok = h1 >= h0 && h1 - h0 >= k_cid.dsc$w_length && bytes_at(x, h0, &k_cid);
    i = h0 + k_cid.dsc$w_length;
    while (ok && i < h1) {
        uint8_t c = byte_at(x, i);
        if (n == sizeof id_) {
            ok = 0;
        } else if (c == '&') {
            if (bytes_at(x, i, &k_amp)) { wr_u8(&id, n++, '&'); i += k_amp.dsc$w_length; }
            else if (bytes_at(x, i, &k_lt)) { wr_u8(&id, n++, '<'); i += k_lt.dsc$w_length; }
            else if (bytes_at(x, i, &k_gt)) { wr_u8(&id, n++, '>'); i += k_gt.dsc$w_length; }
            else if (bytes_at(x, i, &k_quot)) { wr_u8(&id, n++, '"'); i += k_quot.dsc$w_length; }
            else if (bytes_at(x, i, &k_apos)) { wr_u8(&id, n++, '\''); i += k_apos.dsc$w_length; }
            else ok = 0;
        } else if (c == '%' && h1 - i > 2u) {
            uint8_t a = lower(byte_at(x, i + 1u)), b = lower(byte_at(x, i + 2u));
            unsigned hi = a >= '0' && a <= '9' ? (unsigned) (a - '0') : a >= 'a' && a <= 'f' ? (unsigned) (a - 'a' + 10) : 16u;
            unsigned lo = b >= '0' && b <= '9' ? (unsigned) (b - '0') : b >= 'a' && b <= 'f' ? (unsigned) (b - 'a' + 10) : 16u;
            if (hi == 16u || lo == 16u) ok = 0;
            else { wr_u8(&id, n++, (hi << 4) | lo); i += 3u; }
        } else {
            wr_u8(&id, n++, c);
            i++;
        }
    }
    /* the id as a descriptor: what a part's header holds is compared with
     * it as one piece of the body with another string */
    ok = ok && n > 0;
    dsc64_part(&want, &id, 0, n);
    /* the part whose Content-ID is that id */
    for (k = 0; ok && k < np && found == np; k++) {
        arr_get(&xp, sizeof xp, p, k);
        i = xp.hdr_at;
        while (i < xp.hdr_end && found == np) {
            eol = i;
            while (eol < xp.hdr_end && byte_at(x, eol) != '\r') eol++;
            if (ci_at(x, i, eol, &k_header)) {
                v0 = i + k_header.dsc$w_length;
                v1 = eol;
                while (v0 < v1 && is_space(byte_at(x, v0))) v0++;
                while (v1 > v0 && is_space(byte_at(x, v1 - 1u))) v1--;
                if (v1 - v0 >= 2u && byte_at(x, v0) == '<' && byte_at(x, v1 - 1u) == '>') { v0++; v1--; }
                dsc64_part(&here, x, v0, v1 - v0);
                if (dsc64_eq(&here, &want)) found = k;
            }
            i = eol + 2u;
        }
    }
    return found;
}

/*
* Function: b64_value
*
* Description: The value (0 to 63) of a character of base64's alphabet (RFC
*              4648, section 4: A-Z, a-z, 0-9, '+', '/'), 64 for '=', 65 for
*              white space (which MIME and XML allow between the characters),
*              and 66 for any other byte.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          uint8_t   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned b64_value(uint8_t c)
{
    unsigned v = 66u;
    if (c >= 'A' && c <= 'Z') v = (unsigned) (c - 'A');
    else if (c >= 'a' && c <= 'z') v = (unsigned) (c - 'a') + 26u;
    else if (c >= '0' && c <= '9') v = (unsigned) (c - '0') + 52u;
    else if (c == '+') v = 62u;
    else if (c == '/') v = 63u;
    else if (c == '=') v = 64u;
    else if (is_space(c)) v = 65u;
    return v;
}

/*
* Function: b64_decode
*
* Description: The base64 text at [at, end) of x decoded into *bin, allocated
*              in zone at the decoded length exactly. Two passes: the first
*              checks every character and counts the bytes - white space passed
*              over, '=' only as padding at the end, the characters a multiple
*              of four - the second decodes. Returns ONE_S_OK, ONE_E_CORRUPT
*              with the reason in *why, or ONE_E_NOMEM.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       x          dsc64$descriptor *  const           IN
*       at         size_t              -               IN
*       end        size_t              -               IN
*       bin        dsc64$descriptor *  -               IN/OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x or bin are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       Its check of x strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int b64_decode(unsigned int zone, const struct dsc64$descriptor *x, size_t at, size_t end,
                               struct dsc64$descriptor *bin, const struct dsc$descriptor **why)
{
    DSC64_IN(x);
    DSC64_IN(bin);
    size_t i, chars = 0, pad = 0, out_n, o = 0;
    uint32_t acc = 0;
    unsigned v, k = 0;

    for (i = at; i < end; i++) {
        v = b64_value(byte_at(x, i));
        if (v == 66u || (v < 64u && pad)) {
            ONE_WHY(why, "cobalt: the answer's base64 text holds something else");
            return ONE_E_CORRUPT;
        }
        if (v == 64u) pad++;
        if (v <= 64u) chars++;
    }
    if (chars == 0 || chars % 4u || pad > 2u) {
        ONE_WHY(why, "cobalt: the answer's base64 text is empty or cut short");
        return ONE_E_CORRUPT;
    }
    out_n = chars / 4u * 3u - pad;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(bin, (uint64_t) out_n, zone))) {
        ONE_WHY(why, "out of memory");
        return ONE_E_NOMEM;
    }
    /* the bytes written through bin, which is out_n long (wr_u8) */
    for (i = at; i < end; i++) {
        v = b64_value(byte_at(x, i));
        if (v < 64u) {
            acc = (acc << 6) | v;
            k++;
            if (k == 4u) {
                if (o < out_n) wr_u8(bin, o++, acc >> 16);
                if (o < out_n) wr_u8(bin, o++, acc >> 8);
                if (o < out_n) wr_u8(bin, o++, acc);
                acc = 0;
                k = 0;
            }
        } else if (v == 64u) {
            /* padding: the group completes with zero bits, which the
             * shorter output above leaves out */
            acc <<= 6;
            k++;
            if (k == 4u) {
                if (o < out_n) wr_u8(bin, o++, acc >> 16);
                if (o < out_n) wr_u8(bin, o++, acc >> 8);
                acc = 0;
                k = 0;
            }
        }
    }
    return ONE_S_OK;
}

/*
* Function: fsshttp_is_answer
*
* Description: 1 if body begins as a cobalt answer through WOPI can
*              (fsshttp.h): after an optional UTF-8 byte order mark and white
*              space, a '<' (XML), "--" (a MIME multipart) or a MIME message's
*              own header (mime_starts).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       body       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if body is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       A MIME message with its own headers (SharePoint Server 2019)
*   2026-12-13  Bruli       Claude       One return: no body is the answer "no", reached like any other
*
* Copyright: (C) Bruli, 2026
*
*/
int fsshttp_is_answer(const struct dsc64$descriptor *body)
{
    DSC64_IN_OPT(body);
    static const $DESCRIPTOR(k_bom, "\xEF\xBB\xBF");
    static const $DESCRIPTOR(k_dash, "--");
    size_t i = 0, n;
    int is = 0;
    if (body && body->dsc64$pq_pointer) {
        n = (size_t) body->dsc64$q_length;
        if (bytes_at(body, 0, &k_bom)) i = k_bom.dsc$w_length;
        while (i < n && i < 64u && is_space(byte_at(body, i))) i++;
        is = byte_at(body, i) == '<' || bytes_at(body, i, &k_dash) || mime_starts(body, i);
    }
    return is;
}

/*
* Function: fsshttp_unwrap
*
* Description: The binary answer inside a cobalt answer through WOPI (fsshttp.h
*              says what goes in and out). A MIME multipart is split first
*              (xop_parts) - after the message's own headers, which name its
*              boundary, where the answer begins with them (mime_head) - and
*              its first part taken as the XML; the XML is gone through once
*              (xml_walk); then the first sub-response's data is the binary:
*              the part its Include names (part_named), copied, or its content,
*              base64-decoded (b64_decode).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       body       dsc64$descriptor *  const           IN
*       bin        dsc64$descriptor *  -               OUT
*       code       dsc$descriptor *    -               IN/OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if body or code
*               are not a valid descriptor.
*               Can give the memory of code back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*   2026-12-13  Bruli       Claude       A MIME message with its own headers (SharePoint Server 2019)
*   2026-12-13  Bruli       Claude       One exit; the copy of a part checked; the boundary a string (mime_head)
*   2026-12-13  Bruli       Claude       Its check of body strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int fsshttp_unwrap(unsigned int zone, const struct dsc64$descriptor *body, struct dsc64$descriptor *bin,
                            struct dsc$descriptor *code, const struct dsc$descriptor **why)
{
    DSC64_IN(body);
    DSC_IN(code);
    static const $DESCRIPTOR(k_bom, "\xEF\xBB\xBF");
    xpart parts_[XOP_PARTS_MAX];
    struct dsc$descriptor_a parts;
    xpart xp;
    xfound f;
    struct dsc64$descriptor part;
    $DESCRIPTOR_D(bnd);
    size_t n = (size_t) body->dsc64$q_length, at = 0, end = n, np = 0, k, first = 0;
    unsigned int st = ONE_S_OK;

    dsc64_init(bin);
    str$free1_dx(code);
    mem_fill(&f, 0, sizeof f);
    ARR_OF(parts, parts_);
    if (!fsshttp_is_answer(body)) {
        ONE_WHY(why, "cobalt: not an answer of MS-FSSHTTP (XML or MIME)");
        st = ONE_E_CORRUPT;
    } else {
        if (bytes_at(body, 0, &k_bom)) at = k_bom.dsc$w_length;
        while (at < n && is_space(byte_at(body, at))) at++;
        if (byte_at(body, at) == '-') {
            /* a MIME multipart: its boundary is its first line's */
            if (!xop_parts(body, at, (const struct dsc$descriptor *) 0, &parts, &np, why)) st = ONE_E_CORRUPT;
        } else if (mime_starts(body, at)) {
            /* the whole MIME message, its headers first (SharePoint Server
             * 2019): the boundary from its Content-Type, then the parts */
            st = mime_head(body, at, &bnd, &first, why);
            if (st == ONE_S_OK && !xop_parts(body, first, &bnd, &parts, &np, why)) st = ONE_E_CORRUPT;
        }
        /* of a multipart, the first part is the XML */
        if (st == ONE_S_OK && np) {
            arr_get(&xp, sizeof xp, &parts, 0);
            at = xp.at;
            end = xp.end;
        }
    }
    if (st == ONE_S_OK) {
        st = xml_walk(body, at, end, &f, code, why);
        /* a code read from a fault's detail before the XML broke off is not
         * an answer: only a refusal comes with the host's code (fsshttp.h) */
        if (st == ONE_E_CORRUPT) str$free1_dx(code);
    }
    if (st == ONE_S_OK && f.include) {
        /* the binary is the part the Include names: a copy of it */
        k = np ? part_named(body, f.href_at, f.href_end, &parts, np) : np;
        if (k == np || k == 0) {
            ONE_WHY(why, "cobalt: the part an Include of the answer names is not there");
            st = ONE_E_CORRUPT;
        } else {
            arr_get(&xp, sizeof xp, &parts, k);
            dsc64_part(&part, body, xp.at, xp.end - xp.at);
            if (!part.dsc64$q_length) {
                ONE_WHY(why, "cobalt: the part an Include of the answer names is empty");
                st = ONE_E_CORRUPT;
            } else if (!$VMS_STATUS_SUCCESS(dsc64_get1(bin, part.dsc64$q_length, zone))) {
                ONE_WHY(why, "out of memory");
                st = ONE_E_NOMEM;
            } else if (!dsc64_put(bin, 0, &part)) {
                /* cannot be - bin was made as long as the part - and is
                 * asked all the same: a copy that did not happen is not
                 * handed on as the answer */
                ONE_WHY(why, "internal: the part an Include names did not fit its copy");
                dsc64_free1(bin, zone);
                st = ONE_E_CORRUPT;
            }
        }
    } else if (st == ONE_S_OK) {
        /* the binary is the sub-response's content, base64 text */
        if (!f.data || f.data_end <= f.data_at) {
            ONE_WHY(why, "cobalt: the answer's sub-response holds no data");
            st = ONE_E_CORRUPT;
        } else {
            st = b64_decode(zone, body, f.data_at, f.data_end, bin, why);
        }
    }
    str$free1_dx(&bnd);
    return st;
}
