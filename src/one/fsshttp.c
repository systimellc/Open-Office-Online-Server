/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * fsshttp.c - the XML of MS-FSSHTTP around a cobalt answer. fsshttp.h says
 * what it is and why it is read here; this file is how.
 *
 * The three forms of an answer, as Microsoft's inspector of WOPI traffic
 * reads them and as [MS-FSSHTTP] 4 shows them:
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
#define BOUNDARY_MAX   200u   /* a MIME boundary line, at most (RFC 2046: 70
                               * characters, a prefix and a suffix)          */
#define CODE_MAX        64u   /* an error code's text kept for the log      */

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
* Description: The byte at offset i of b (the caller has made sure that i is
*              inside it).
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
*
* Copyright: (C) Bruli, 2026
*
*/
static uint8_t byte_at(const struct dsc64$descriptor *b, size_t i)
{
    DSC64_IN_OPT(b);
    return ((const uint8_t *) b->dsc64$pq_pointer)[i];
}

/*
* Function: bytes_at
*
* Description: 1 if the bytes of lit stand at offset i of b, whole and inside
*              it.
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int bytes_at(const struct dsc64$descriptor *b, size_t i, const struct dsc$descriptor *lit)
{
    DSC64_IN_OPT(b);
    DSC_IN(lit);
    struct dsc64$descriptor here, want;
    size_t n = (size_t) b->dsc64$q_length;
    if (i > n || lit->dsc$w_length > n - i) return 0;
    dsc64_part(&here, b, i, lit->dsc$w_length);
    dsc64_of(&want, lit);
    return dsc64_eq(&here, &want);
}

/*
* Function: find
*
* Description: Where lit first stands in b at or after from, whole before to;
*              to if it does not. A plain scan: what is looked for is a few
*              bytes long (a tag's end, a MIME boundary), and a simple loop is
*              the one that is plainly correct.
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
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t find(const struct dsc64$descriptor *b, size_t from, size_t to, const struct dsc$descriptor *lit)
{
    DSC64_IN_OPT(b);
    DSC_IN(lit);
    size_t i = from, at = to;
    while (at == to && i < to && lit->dsc$w_length <= to - i) {
        if (bytes_at(b, i, lit)) at = i;
        i++;
    }
    return at;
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int xml_tag(const struct dsc64$descriptor *x, size_t i, size_t end, xtok *t,
                   const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(x);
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int xml_next(const struct dsc64$descriptor *x, size_t *pos, size_t end, xtok *t,
                    const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(x);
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int name_is(const struct dsc64$descriptor *x, const xtok *t, const struct dsc$descriptor *name)
{
    DSC64_IN_OPT(x);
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int xml_attr(const struct dsc64$descriptor *x, const xtok *t, const struct dsc$descriptor *name,
                    size_t *at, size_t *end)
{
    DSC64_IN_OPT(x);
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
*
* Copyright: (C) Bruli, 2026
*
*/
static void keep_code(const struct dsc64$descriptor *x, size_t at, size_t end, struct dsc$descriptor *code)
{
    DSC64_IN_OPT(x);
    DSC_IN(code);
    static const $DESCRIPTOR(k_unknown, "unknown");
    char kept[CODE_MAX];
    unsigned short n = 0;
    struct dsc$descriptor v;
    while (at < end && n < CODE_MAX) {
        uint8_t c = byte_at(x, at++);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) kept[n++] = (char) c;
    }
    dsc_view(&v, kept, n);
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
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int xml_walk(const struct dsc64$descriptor *x, size_t at, size_t end, xfound *f,
                             struct dsc$descriptor *code, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(x);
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
* Function: xop_parts
*
* Description: The parts of a MIME multipart body (RFC 2046): its first line,
*              at start, is the boundary ("--" and a token); every later
*              boundary stands after a CR LF, and the last one is followed by
*              "--". A part is headers, an empty line, content. At most
*              XOP_PARTS_MAX parts are recorded; a body with more, or a part
*              without the empty line, is refused. Returns 1 with the parts in
*              p and their number in *np, or 0 with the reason in *why.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          dsc64$descriptor *  const           IN
*       start      size_t              -               IN
*       p          xpart *             -               OUT
*       np         size_t *            -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if b is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*
* Copyright: (C) Bruli, 2026
*
*/
static int xop_parts(const struct dsc64$descriptor *b, size_t start, xpart *p, size_t *np,
                     const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(b);
    static const $DESCRIPTOR(k_crlf, "\r\n");
    static const $DESCRIPTOR(k_blank, "\r\n\r\n");
    static const $DESCRIPTOR(k_dash, "--");
    char delim[BOUNDARY_MAX + 2];
    struct dsc$descriptor d;
    size_t n = (size_t) b->dsc64$q_length, eol, pos, next;
    int more = 1;

    *np = 0;
    eol = find(b, start, n, &k_crlf);
    if (eol == n || !bytes_at(b, start, &k_dash) || eol - start < 3u || eol - start > BOUNDARY_MAX) {
        ONE_WHY(why, "cobalt: the answer's MIME boundary is missing or too long");
        return 0;
    }
    /* the delimiter of every later part: CR LF and the boundary line */
    delim[0] = '\r';
    delim[1] = '\n';
    mem_move(delim + 2, (const uint8_t *) b->dsc64$pq_pointer + start, eol - start);
    dsc_view(&d, delim, (unsigned short) (eol - start + 2u));
    pos = eol + 2u;
    while (more) {
        next = find(b, pos, n, &d);
        if (next == n || *np == XOP_PARTS_MAX) {
            ONE_WHY(why, "cobalt: the answer's MIME parts do not end, or are too many");
            return 0;
        }
        p[*np].hdr_at = pos;
        p[*np].hdr_end = find(b, pos, next, &k_blank);
        if (p[*np].hdr_end == next) {
            ONE_WHY(why, "cobalt: an answer's MIME part has no end to its headers");
            return 0;
        }
        p[*np].at = p[*np].hdr_end + 4u;
        p[*np].end = next;
        (*np)++;
        pos = next + d.dsc$w_length;
        if (bytes_at(b, pos, &k_dash)) more = 0;
        else if (bytes_at(b, pos, &k_crlf)) pos += 2u;
        else {
            ONE_WHY(why, "cobalt: an answer's MIME boundary is followed by something else");
            return 0;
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
*              escapes - into a local copy; a part's Content-ID header is found
*              case-blind and taken without white space and angle brackets.
*              Returns the part's index, or np if none has it (or the href is
*              not a cid: one, or holds another entity).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       x          dsc64$descriptor *  const           IN
*       h0         size_t              -               IN
*       h1         size_t              -               IN
*       p          xpart *             const           IN
*       np         size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (the XML around a cobalt answer)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t part_named(const struct dsc64$descriptor *x, size_t h0, size_t h1, const xpart *p, size_t np)
{
    DSC64_IN_OPT(x);
    static const $DESCRIPTOR(k_cid, "cid:");
    static const $DESCRIPTOR(k_amp, "&amp;");
    static const $DESCRIPTOR(k_lt, "&lt;");
    static const $DESCRIPTOR(k_gt, "&gt;");
    static const $DESCRIPTOR(k_quot, "&quot;");
    static const $DESCRIPTOR(k_apos, "&apos;");
    static const $DESCRIPTOR(k_header, "content-id:");
    char id[BOUNDARY_MAX];
    size_t n = 0, i, k, found = np, lim;
    int ok = 1;

    if (!bytes_at(x, h0, &k_cid) || h1 - h0 < k_cid.dsc$w_length) return np;
    i = h0 + k_cid.dsc$w_length;
    /* the id the href names, decoded */
    while (ok && i < h1) {
        uint8_t c = byte_at(x, i);
        if (n == sizeof id) {
            ok = 0;
        } else if (c == '&') {
            if (bytes_at(x, i, &k_amp)) { id[n++] = '&'; i += k_amp.dsc$w_length; }
            else if (bytes_at(x, i, &k_lt)) { id[n++] = '<'; i += k_lt.dsc$w_length; }
            else if (bytes_at(x, i, &k_gt)) { id[n++] = '>'; i += k_gt.dsc$w_length; }
            else if (bytes_at(x, i, &k_quot)) { id[n++] = '"'; i += k_quot.dsc$w_length; }
            else if (bytes_at(x, i, &k_apos)) { id[n++] = '\''; i += k_apos.dsc$w_length; }
            else ok = 0;
        } else if (c == '%' && i + 2 < h1) {
            uint8_t a = lower(byte_at(x, i + 1)), b = lower(byte_at(x, i + 2));
            unsigned hi = a >= '0' && a <= '9' ? (unsigned) (a - '0') : a >= 'a' && a <= 'f' ? (unsigned) (a - 'a' + 10) : 16u;
            unsigned lo = b >= '0' && b <= '9' ? (unsigned) (b - '0') : b >= 'a' && b <= 'f' ? (unsigned) (b - 'a' + 10) : 16u;
            if (hi == 16u || lo == 16u) ok = 0;
            else { id[n++] = (char) ((hi << 4) | lo); i += 3; }
        } else {
            id[n++] = (char) c;
            i++;
        }
    }
    if (!ok || !n) return np;
    /* the part whose Content-ID is that id */
    for (k = 0; k < np && found == np; k++) {
        i = p[k].hdr_at;
        while (i < p[k].hdr_end && found == np) {
            size_t eol = i, v0, v1, j;
            while (eol < p[k].hdr_end && byte_at(x, eol) != '\r') eol++;
            lim = i + k_header.dsc$w_length;
            ok = lim <= eol;
            for (j = i; ok && j < lim; j++)
                if (lower(byte_at(x, j)) != (uint8_t) k_header.dsc$a_pointer[j - i]) ok = 0;
            if (ok) {
                v0 = lim;
                v1 = eol;
                while (v0 < v1 && is_space(byte_at(x, v0))) v0++;
                while (v1 > v0 && is_space(byte_at(x, v1 - 1))) v1--;
                if (v1 - v0 >= 2u && byte_at(x, v0) == '<' && byte_at(x, v1 - 1) == '>') { v0++; v1--; }
                if (v1 - v0 == n && mem_eq((const uint8_t *) x->dsc64$pq_pointer + v0, id, n)) found = k;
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
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int b64_decode(unsigned int zone, const struct dsc64$descriptor *x, size_t at, size_t end,
                               struct dsc64$descriptor *bin, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(x);
    DSC64_IN(bin);
    size_t i, chars = 0, pad = 0, out_n, o = 0;
    uint32_t acc = 0;
    unsigned v, k = 0;
    uint8_t *w;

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
    w = (uint8_t *) bin->dsc64$pq_pointer;
    for (i = at; i < end; i++) {
        v = b64_value(byte_at(x, i));
        if (v < 64u) {
            acc = (acc << 6) | v;
            k++;
            if (k == 4u) {
                if (o < out_n) w[o++] = (uint8_t) (acc >> 16);
                if (o < out_n) w[o++] = (uint8_t) (acc >> 8);
                if (o < out_n) w[o++] = (uint8_t) acc;
                acc = 0;
                k = 0;
            }
        } else if (v == 64u) {
            /* padding: the group completes with zero bits, which the
             * shorter output above leaves out */
            acc <<= 6;
            k++;
            if (k == 4u) {
                if (o < out_n) w[o++] = (uint8_t) (acc >> 16);
                if (o < out_n) w[o++] = (uint8_t) (acc >> 8);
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
*              space, a '<' (XML) or "--" (a MIME multipart).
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
    if (!body || !body->dsc64$pq_pointer) return 0;
    n = (size_t) body->dsc64$q_length;
    if (bytes_at(body, 0, &k_bom)) i = k_bom.dsc$w_length;
    while (i < n && i < 64u && is_space(byte_at(body, i))) i++;
    return (i < n && byte_at(body, i) == '<') || bytes_at(body, i, &k_dash);
}

/*
* Function: fsshttp_unwrap
*
* Description: The binary answer inside a cobalt answer through WOPI (fsshttp.h
*              says what goes in and out). A MIME multipart is split first
*              (xop_parts) and its first part taken as the XML; the XML is gone
*              through once (xml_walk); then the first sub-response's data is
*              the binary: the part its Include names (part_named), copied, or
*              its content, base64-decoded (b64_decode).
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
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int fsshttp_unwrap(unsigned int zone, const struct dsc64$descriptor *body, struct dsc64$descriptor *bin,
                            struct dsc$descriptor *code, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(body);
    DSC_IN(code);
    static const $DESCRIPTOR(k_bom, "\xEF\xBB\xBF");
    xpart parts[XOP_PARTS_MAX];
    xfound f;
    struct dsc64$descriptor part;
    size_t n = (size_t) body->dsc64$q_length, at = 0, end = n, np = 0, k;
    unsigned int st;

    dsc64_init(bin);
    str$free1_dx(code);
    if (!fsshttp_is_answer(body)) {
        ONE_WHY(why, "cobalt: not an answer of MS-FSSHTTP (XML or MIME)");
        return ONE_E_CORRUPT;
    }
    if (bytes_at(body, 0, &k_bom)) at = k_bom.dsc$w_length;
    while (at < n && is_space(byte_at(body, at))) at++;
    if (byte_at(body, at) == '-') {
        if (!xop_parts(body, at, parts, &np, why)) return ONE_E_CORRUPT;
        at = parts[0].at;
        end = parts[0].end;
    }
    st = xml_walk(body, at, end, &f, code, why);
    /* a code read from a fault's detail before the XML broke off is not an
     * answer: only a refusal comes with the host's code (fsshttp.h) */
    if (st == ONE_E_CORRUPT) str$free1_dx(code);
    if (st != ONE_S_OK) return st;
    if (f.include) {
        k = np ? part_named(body, f.href_at, f.href_end, parts, np) : np;
        if (k == np || k == 0) {
            ONE_WHY(why, "cobalt: the part an Include of the answer names is not there");
            return ONE_E_CORRUPT;
        }
        dsc64_part(&part, body, parts[k].at, parts[k].end - parts[k].at);
        if (!part.dsc64$q_length) {
            ONE_WHY(why, "cobalt: the part an Include of the answer names is empty");
            return ONE_E_CORRUPT;
        }
        if (!$VMS_STATUS_SUCCESS(dsc64_get1(bin, part.dsc64$q_length, zone))) {
            ONE_WHY(why, "out of memory");
            return ONE_E_NOMEM;
        }
        (void) dsc64_put(bin, 0, &part);
        return ONE_S_OK;
    }
    if (!f.data || f.data_end <= f.data_at) {
        ONE_WHY(why, "cobalt: the answer's sub-response holds no data");
        return ONE_E_CORRUPT;
    }
    return b64_decode(zone, body, f.data_at, f.data_end, bin, why);
}
