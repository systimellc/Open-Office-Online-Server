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
 * fuzz_text.c - the encodings of text.c and the parameter lookup
 *
 * The input is taken as text from outside, the way these functions get
 * it: a file name of a host that goes into a log line and into a page, a
 * query string, bytes that become a session id.
 *
 *   log_clean        what it writes cannot break out of a log line,
 *                    whatever bytes come in - also bytes that are not
 *                    UTF-8, which a header of a WOPI host can carry
 *   utf8_valid       agrees with a second implementation (fuzz.h)
 *   xml_esc_append   leaves no character that ends text or an attribute
 *   url_enc/url_dec  encoding and decoding give the bytes back
 *   b64_append       decodes to the bytes it was given
 *   param_get        finds a parameter exactly when a plain reading of
 *                    the query string does
 *   fwd_clients      takes an X-Forwarded-For header for a list of
 *                    addresses exactly when the C library's own parser of
 *                    addresses does, and shows what that one would show
 *   wopi_token_ok    takes a token exactly when a plain reading of RFC
 *                    6750's b64token does, names the first byte that does
 *                    not fit, and what it takes makes an Authorization
 *                    value that may be sent (http_field_ok) - no CR, no LF
 *                    (security review 2026-12-20, finding 1)
 */
#include "fuzz.h"
#include "text.h"
#include "json.h"
#include "wopi.h"
#include "plat.h"
#include <arpa/inet.h>

/* ---- log_clean ---------------------------------------------------------- */
static void check_log(const struct dsc$descriptor *in, size_t max)
{
    $DESCRIPTOR_D(out);
    const unsigned char *p;
    size_t i, n;
    FZ_REQUIRE($VMS_STATUS_SUCCESS(log_clean(&out, in, max)), "log_clean succeeds");
    p = (const unsigned char *) out.dsc$a_pointer;
    n = out.dsc$w_length;
    FZ_REQUIRE(n <= max + 3, "at most max bytes and the three dots");
    if (in->dsc$w_length <= max) FZ_REQUIRE(n == in->dsc$w_length, "a short message keeps its length");
    /* Nothing a reader of the log could take for the end of the line, and
     * nothing a terminal could take for a command: no C0 control, no DEL,
     * and none of the bytes 0x80-0x9F on their own. Those are the C1
     * controls of the 8-bit character sets - 0x9B is "control sequence
     * introducer" to a terminal that is not in UTF-8 mode - and in
     * well-formed UTF-8 they only ever follow a lead byte. So the line
     * must be well-formed UTF-8, whatever came in ... */
    for (i = 0; i < n; i++)
        FZ_REQUIRE(p[i] >= 0x20 && p[i] != 0x7F, "no control character below 0x20 and no DEL in a log line");
    FZ_REQUIRE(fz_utf8_ok(p, n), "a log line is well-formed UTF-8");
    /* ... without the controls that UTF-8 can spell: U+0080 to U+009F,
     * and the line and paragraph separators U+2028 and U+2029 */
    for (i = 0; i + 1 < n; i++) {
        FZ_REQUIRE(!(p[i] == 0xC2 && p[i + 1] >= 0x80 && p[i + 1] <= 0x9F), "no C1 control in a log line");
        if (i + 2 < n)
            FZ_REQUIRE(!(p[i] == 0xE2 && p[i + 1] == 0x80 && (p[i + 2] == 0xA8 || p[i + 2] == 0xA9)),
                       "no line or paragraph separator in a log line");
    }
    str$free1_dx(&out);
}

/* ---- json_text_append ---------------------------------------------------- */
static int any_member(void *ctx, const struct dsc$descriptor *key, const json_val *v)
{
    (void) ctx; (void) key; (void) v;
    return 1;
}

/* Text from the worker goes into the answers for an editor's page as the
 * inside of a JSON string. Whatever the text is, a document made around
 * it must be one - the product's own parser, which takes nothing that
 * RFC 8259 does not, is asked - and what was appended must end where it
 * was meant to: no quotation mark without a backslash before it. */
static void check_json_text(const struct dsc$descriptor *in, size_t max)
{
    static const char head[] = "{\"k\":\"", tail[] = "\"}";
    $DESCRIPTOR_D(out);
    static unsigned char doc[DSC_MAX + 16];
    size_t i, n, at;
    FZ_REQUIRE($VMS_STATUS_SUCCESS(json_text_append(&out, in, max)), "json_text_append succeeds");
    n = out.dsc$w_length;
    FZ_REQUIRE(n <= 2 * (max + 3), "at most every character of the cut text with a backslash");
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char) out.dsc$a_pointer[i];
        FZ_REQUIRE(c >= 0x20 && c != 0x7F, "no control character in the string");
        if (c == '\\') {
            FZ_REQUIRE(i + 1 < n && (out.dsc$a_pointer[i + 1] == '\\' || out.dsc$a_pointer[i + 1] == '"'),
                       "a backslash is followed by the mark or the backslash it stands before");
            i++;
        } else {
            FZ_REQUIRE(c != '"', "no quotation mark without its backslash");
        }
    }
    at = sizeof head - 1;
    memcpy(doc, head, at);
    if (n) memcpy(doc + at, out.dsc$a_pointer, n);
    memcpy(doc + at + n, tail, sizeof tail - 1);
    FZ_REQUIRE(json_members(T64(doc, at + n + sizeof tail - 1), any_member, NULL), "a document around the string is JSON");
    str$free1_dx(&out);
}

/* ---- xml_esc_append ----------------------------------------------------- */
static void check_xml(const struct dsc$descriptor *in)
{
    static const char *const entity[] = { "&amp;", "&lt;", "&gt;", "&quot;", "&#39;" };
    $DESCRIPTOR_D(out);
    const char *p;
    size_t i, n;
    FZ_REQUIRE($VMS_STATUS_SUCCESS(xml_esc_append(&out, in)), "xml_esc_append succeeds");
    p = out.dsc$a_pointer;
    n = out.dsc$w_length;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char) p[i];
        FZ_REQUIRE(c != '<' && c != '>' && c != '"' && c != '\'', "no markup character survives escaping");
        FZ_REQUIRE(c >= 0x20 || c == '\t' || c == '\n' || c == '\r', "no control character that XML 1.0 forbids");
        if (c == '&') {
            unsigned e;
            int known = 0;
            for (e = 0; e < 5; e++) {
                size_t el = strlen(entity[e]);
                if (n - i >= el && memcmp(p + i, entity[e], el) == 0) known = 1;
            }
            FZ_REQUIRE(known, "every ampersand begins one of the five replacements");
        }
    }
    str$free1_dx(&out);
}

/* ---- url_enc_append / url_dec ------------------------------------------- */
static void check_percent(const struct dsc$descriptor *in)
{
    $DESCRIPTOR_D(enc);
    $DESCRIPTOR_D(dec);
    size_t i;
    /* three bytes for one: keep the encoded form inside a descriptor */
    if (in->dsc$w_length > DSC_MAX / 3) return;
    FZ_REQUIRE($VMS_STATUS_SUCCESS(url_enc_append(&enc, in)), "url_enc_append succeeds");
    for (i = 0; i < enc.dsc$w_length; i++) {
        char c = enc.dsc$a_pointer[i];
        FZ_REQUIRE((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
                   c == '.' || c == '_' || c == '~' || c == '%',
                   "an encoded string is unreserved characters and escapes");
    }
    if (fz_has_byte(in, 0, 0)) {
        /* an encoded NUL is refused, and out stays as it was */
        FZ_REQUIRE(!$VMS_STATUS_SUCCESS(url_dec(&dec, &enc, 0)) && dec.dsc$w_length == 0, "an encoded NUL is refused");
    } else {
        FZ_REQUIRE($VMS_STATUS_SUCCESS(url_dec(&dec, &enc, 0)) && fz_same(&dec, in), "decoding gives the bytes back");
        FZ_REQUIRE($VMS_STATUS_SUCCESS(url_dec(&dec, &enc, 1)) && fz_same(&dec, in), "also as a form value");
    }
    /* the input itself as something to decode: accepted or refused, and
     * never longer than it was */
    if ($VMS_STATUS_SUCCESS(url_dec(&dec, in, 1)))
        FZ_REQUIRE(dec.dsc$w_length <= in->dsc$w_length, "decoding never makes a string longer");
    str$free1_dx(&enc);
    str$free1_dx(&dec);
}

/* ---- b64_append --------------------------------------------------------- */
static int b64_value(char c, int url_safe)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == (url_safe ? '-' : '+')) return 62;
    if (c == (url_safe ? '_' : '/')) return 63;
    return -1;
}

static void check_base64(const uint8_t *data, size_t size, int url_safe)
{
    $DESCRIPTOR_D(out);
    size_t i, n, k = 0, body;
    unsigned acc = 0, bits = 0;
    if (size > 40000) size = 40000;                       /* four bytes for three */
    FZ_REQUIRE($VMS_STATUS_SUCCESS(b64_append(&out, T32(data, size), url_safe)), "b64_append succeeds");
    n = out.dsc$w_length;
    if (url_safe) FZ_REQUIRE(n == (size * 4 + 2) / 3, "URL-safe base64 has no padding");
    else FZ_REQUIRE(n == (size + 2) / 3 * 4, "base64 is padded to a multiple of four");
    body = n;
    while (body && out.dsc$a_pointer[body - 1] == '=') body--;
    FZ_REQUIRE(n - body <= 2, "at most two padding characters");
    for (i = 0; i < body; i++) {
        int v = b64_value(out.dsc$a_pointer[i], url_safe);
        FZ_REQUIRE(v >= 0, "only characters of the alphabet");
        acc = (acc << 6) | (unsigned) v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            FZ_REQUIRE(k < size && data[k] == (uint8_t) (acc >> bits), "base64 decodes to the bytes it was given");
            k++;
        }
    }
    FZ_REQUIRE(k == size, "all of them");
    str$free1_dx(&out);
}

/* ---- param_get ---------------------------------------------------------- */
static int ascii_ieq(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char) (x + 32);
        if (y >= 'A' && y <= 'Z') y = (char) (y + 32);
        if (x != y) return 0;
    }
    return 1;
}

/*
 * The plain reading of "a=1&b=2", as text.h describes param_get(): pairs
 * between '&', the name up to the first '=', compared without regard to
 * case; the value percent-decoded (and '+' a blank in a form); -1 for a
 * value that does not decode and for a name that occurs twice with two
 * values. The value, when there is one, is left in val (class D).
 */
static int plain_lookup(const struct dsc$descriptor *qs, const char *name, int form, struct dsc$descriptor *val)
{
    const char *p = qs->dsc$a_pointer;
    size_t n = qs->dsc$w_length, nl = strlen(name), start = 0;
    int found = 0;
    $DESCRIPTOR_D(one);
    while (start <= n) {
        size_t end = start, eq;
        while (end < n && p[end] != '&') end++;
        eq = start;
        while (eq < end && p[eq] != '=') eq++;
        if (end > start && eq - start == nl && ascii_ieq(p + start, name, nl)) {
            struct dsc$descriptor raw;
            dsc_view(&raw, eq < end ? p + eq + 1 : p + end, eq < end ? end - eq - 1 : 0);
            if (!$VMS_STATUS_SUCCESS(url_dec(&one, &raw, form))) { found = -1; break; }
            if (found && !fz_same(&one, val)) { found = -1; break; }
            str$copy_dx(val, &one);
            found = 1;
        }
        start = end + 1;
    }
    str$free1_dx(&one);
    return found;
}

static void check_params(const struct dsc$descriptor *qs)
{
    /* names the server asks for, and two that test the comparison (a
     * blank at the end, no name at all) */
    static const char *const names[] = { "WOPISrc", "access_token", "t", "wopisrc ", "" };
    unsigned i;
    int form;
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        for (form = 0; form < 2; form++) {
            struct dsc$descriptor name = tv(names[i]);
            $DESCRIPTOR_D(got);
            $DESCRIPTOR_D(want);
            int rc = param_get(qs, &name, form, &got);
            int ref = plain_lookup(qs, names[i], form, &want);
            FZ_REQUIRE(rc == 1 || rc == 0 || rc == -1, "param_get answers 1, 0 or -1");
            FZ_REQUIRE(rc == ref, "param_get finds a parameter exactly when a plain reading does");
            if (rc == 1) FZ_REQUIRE(fz_same(&got, &want), "and with the same value");
            else FZ_REQUIRE(got.dsc$w_length == 0, "without a value, val is left alone");
            str$free1_dx(&got);
            str$free1_dx(&want);
        }
    }
}

/* ---- fwd_clients -------------------------------------------------------- */

/* ":" and one to five digits, up to the end of the string */
static int ref_port(const char *p)
{
    size_t n = strlen(p), i;
    if (n < 2 || n > 6 || p[0] != ':') return 0;
    for (i = 1; i < n; i++)
        if (p[i] < '0' || p[i] > '9') return 0;
    return 1;
}

/* One entry the second way: brackets and port taken off with the string
 * functions, the address given to inet_pton. addr gets the address in
 * lower case. */
static int ref_entry(const char *s, size_t n, char *addr, size_t room)
{
    char t[128], *p = t, *q;
    unsigned char bin[16];
    size_t colons = 0, i;
    if (n == 0 || n >= sizeof t || memchr(s, 0, n)) return 0;
    memcpy(t, s, n);
    t[n] = 0;
    if (t[0] == '[') {
        q = strchr(t, ']');
        if (!q) return 0;
        *q = 0;
        if (q[1] && !ref_port(q + 1)) return 0;
        p = t + 1;
        if (inet_pton(AF_INET6, p, bin) != 1) return 0;
    } else {
        for (i = 0; i < n; i++) colons += t[i] == ':';
        if (colons == 1) {
            q = strchr(t, ':');
            if (!ref_port(q)) return 0;
            *q = 0;
        }
        if (inet_pton(colons > 1 ? AF_INET6 : AF_INET, p, bin) != 1) return 0;
    }
    if (strlen(p) >= room) return 0;
    for (i = 0; p[i]; i++) addr[i] = p[i] >= 'A' && p[i] <= 'F' ? (char) (p[i] + 32) : p[i];
    addr[i] = 0;
    return 1;
}

static void check_fwd(const struct dsc$descriptor *in)
{
    $DESCRIPTOR_D(out);
    static char addrs[FWD_MAX][64];     /* more entries than FWD_MAX bytes can hold */
    char want[FWD_SHOWN * 66 + 8];
    const char *s = in->dsc$a_pointer;
    size_t n = in->dsc$w_length, i = 0, count = 0, k;
    int ok = n > 0 && n <= FWD_MAX, got;
    /* the list the second way: split at the commas, blanks and tabs off */
    while (ok) {
        size_t j = i, a, b;
        while (j < n && s[j] != ',') j++;
        a = i;
        b = j;
        while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
        if (!ref_entry(s + a, b - a, addrs[count], sizeof addrs[0])) ok = 0;
        else count++;
        if (j == n) break;
        i = j + 1;
    }
    got = fwd_clients(&out, in);
    FZ_REQUIRE(got == ok, "fwd_clients takes a header exactly when every entry is an address to inet_pton");
    if (!got) {
        FZ_REQUIRE(out.dsc$w_length == 0, "of a header that is not a list of addresses nothing is shown");
    } else {
        want[0] = 0;
        if (count > FWD_SHOWN) strcat(want, "..., ");
        for (k = count > FWD_SHOWN ? count - FWD_SHOWN : 0; k < count; k++) {
            strcat(want, addrs[k]);
            if (k + 1 < count) strcat(want, ", ");
        }
        FZ_REQUIRE(out.dsc$w_length == strlen(want) && !memcmp(out.dsc$a_pointer, want, strlen(want)),
                   "what is shown is the last addresses of the list, without ports and brackets, in lower case");
        for (k = 0; k < out.dsc$w_length; k++) {
            char c = out.dsc$a_pointer[k];
            FZ_REQUIRE((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == ':' || c == '.' || c == ',' ||
                       c == ' ', "only what addresses and their list are made of reaches the log");
        }
    }
    str$free1_dx(&out);
}

/* ---- wopi_token_ok -------------------------------------------------------- */
static int b64token_char(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
           c == '_' || c == '~' || c == '+' || c == '/';
}

static void check_token(const struct dsc$descriptor *in)
{
    static const $DESCRIPTOR(k_bearer, "Bearer ");
    const unsigned char *p = (const unsigned char *) in->dsc$a_pointer;
    size_t n = in->dsc$w_length, body = n, first, i, at = 0;
    int ok;
    $DESCRIPTOR_D(auth);
    /* the plain reading: 1*b64char *"=" - the "=" from the end, then the
     * first byte before them that is not one of the characters */
    while (body > 0 && p[body - 1] == '=') body--;
    for (first = 0; first < body && b64token_char(p[first]); first++) {}
    ok = wopi_token_ok(in, &at);
    FZ_REQUIRE(ok == (body > 0 && first == body), "wopi_token_ok agrees with a plain reading of RFC 6750's b64token");
    if (!ok) FZ_REQUIRE(at == (body > 0 ? first : n), "a refused token: the first byte that does not fit is named");
    if (ok) {
        for (i = 0; i < n; i++)
            FZ_REQUIRE(p[i] > 0x20 && p[i] < 0x7F, "a token taken has no control character, space or byte beyond ASCII");
        FZ_REQUIRE($VMS_STATUS_SUCCESS(str$concat(&auth, &k_bearer, in, DSC_END)) && http_field_ok(&auth, 0),
                   "a token taken makes an Authorization value that may be sent as it is");
    }
    str$free1_dx(&auth);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct dsc$descriptor in = fz_view(data, size);
    fz_setup();
    {
        FZ_BEGIN();
        check_log(&in, 16);
        check_log(&in, 200);
        check_log(&in, LOG_LINE_MAX);
        FZ_REQUIRE(utf8_valid_dx64(T64(data, size)) == fz_utf8_ok(data, size), "utf8_valid agrees with the standard's table");
        check_json_text(&in, 16);
        check_json_text(&in, 120);
        check_xml(&in);
        check_percent(&in);
        check_base64(data, size, 0);
        check_base64(data, size, 1);
        check_params(&in);
        check_fwd(&in);
        check_token(&in);
        FZ_END();
    }
    return 0;
}
