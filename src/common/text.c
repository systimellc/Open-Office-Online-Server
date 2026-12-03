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
 * text.c - encodings (see text.h)
 */
#include "text.h"

/* Output is collected in a small stack buffer and appended in pieces: one
 * STR$APPEND per character would reallocate the destination each time. */
#define PIECE 96

static unsigned int flush(struct dsc$descriptor *out, const char *t, size_t *k)
{
    struct dsc$descriptor piece;
    unsigned int st = SS$_NORMAL;
    if (*k) {
        dsc_view(&piece, t, *k);
        st = str$append(out, &piece);
    }
    *k = 0;
    return st;
}

unsigned int b64_append(struct dsc$descriptor *out, const unsigned char *p, size_t n, int url_safe)
{
    /* the two alphabets of RFC 4648 (section 4 and 5), 64 characters each,
     * indexed through the descriptor's pointer */
    static const $DESCRIPTOR(std, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
    static const $DESCRIPTOR(url, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_");
    const char *a = url_safe ? url.dsc$a_pointer : std.dsc$a_pointer;
    char t[PIECE];
    size_t i, k = 0;
    unsigned int st;
    for (i = 0; i + 2 < n; i += 3) {
        unsigned v = ((unsigned) p[i] << 16) | ((unsigned) p[i + 1] << 8) | p[i + 2];
        if (k + 4 > sizeof t && !$VMS_STATUS_SUCCESS(st = flush(out, t, &k))) return st;
        t[k++] = a[(v >> 18) & 63];
        t[k++] = a[(v >> 12) & 63];
        t[k++] = a[(v >> 6) & 63];
        t[k++] = a[v & 63];
    }
    if (k + 4 > sizeof t && !$VMS_STATUS_SUCCESS(st = flush(out, t, &k))) return st;
    if (n - i == 1) {
        unsigned v = (unsigned) p[i] << 16;
        t[k++] = a[(v >> 18) & 63];
        t[k++] = a[(v >> 12) & 63];
        if (!url_safe) { t[k++] = '='; t[k++] = '='; }
    } else if (n - i == 2) {
        unsigned v = ((unsigned) p[i] << 16) | ((unsigned) p[i + 1] << 8);
        t[k++] = a[(v >> 18) & 63];
        t[k++] = a[(v >> 12) & 63];
        t[k++] = a[(v >> 6) & 63];
        if (!url_safe) t[k++] = '=';
    }
    return flush(out, t, &k);
}

/* what xml_esc_append() writes for the byte c: the replacement, or NULL
 * when the byte stays as it is */
static const struct dsc$descriptor *xml_replacement(unsigned char c)
{
    static const $DESCRIPTOR(amp, "&amp;");
    static const $DESCRIPTOR(lt, "&lt;");
    static const $DESCRIPTOR(gt, "&gt;");
    static const $DESCRIPTOR(quot, "&quot;");
    static const $DESCRIPTOR(apos, "&#39;");
    static const $DESCRIPTOR(ctl, "?");
    switch (c) {
    case '&':  return &amp;
    case '<':  return &lt;
    case '>':  return &gt;
    case '"':  return &quot;
    case '\'': return &apos;
    default:   return (c < 0x20 && c != '\t' && c != '\n' && c != '\r') ? &ctl : NULL;
    }
}

unsigned int xml_esc_append(struct dsc$descriptor *out, const struct dsc$descriptor *in)
{
    /* Two passes: how long the escaped text is, then one string of that
     * length, filled and appended. Appending piece by piece is simpler and
     * was how this worked, but every append to a class D string copies
     * the whole string: a text of nothing but '<' cost the square of its
     * length - half a second of processor time for a file name of 64 KB,
     * which a WOPI host may send. (The fuzz target of this file ran at a
     * hundred inputs a second because of it.) */
    $DESCRIPTOR_D(tmp);
    const unsigned char *s = (const unsigned char *) in->dsc$a_pointer;
    size_t i, k = 0, n = in->dsc$w_length, total = 0;
    unsigned short len;
    unsigned int st;
    for (i = 0; i < n; i++) {
        const struct dsc$descriptor *rep = xml_replacement(s[i]);
        total += rep ? rep->dsc$w_length : 1u;
    }
    if (total == 0) return SS$_NORMAL;
    if (total > DSC_MAX) return STR$_STRTOOLON;
    len = (unsigned short) total;
    if (!$VMS_STATUS_SUCCESS(st = str$get1_dx(&len, &tmp))) return st;
    for (i = 0; i < n; i++) {
        const struct dsc$descriptor *rep = xml_replacement(s[i]);
        if (rep) {
            mem_move(tmp.dsc$a_pointer + k, rep->dsc$a_pointer, rep->dsc$w_length);
            k += rep->dsc$w_length;
        } else {
            tmp.dsc$a_pointer[k++] = (char) s[i];
        }
    }
    st = str$append(out, &tmp);
    str$free1_dx(&tmp);
    return st;
}

static int unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '.' || c == '_' || c == '~';
}

unsigned int url_enc_append(struct dsc$descriptor *out, const struct dsc$descriptor *in)
{
    static const $DESCRIPTOR(hx, "0123456789ABCDEF");
    char t[PIECE];
    size_t i, k = 0;
    unsigned int st;
    for (i = 0; i < in->dsc$w_length; i++) {
        unsigned char c = (unsigned char) in->dsc$a_pointer[i];
        if (k + 3 > sizeof t && !$VMS_STATUS_SUCCESS(st = flush(out, t, &k))) return st;
        if (unreserved(c)) {
            t[k++] = (char) c;
        } else {
            t[k++] = '%';
            t[k++] = hx.dsc$a_pointer[c >> 4];
            t[k++] = hx.dsc$a_pointer[c & 15];
        }
    }
    return flush(out, t, &k);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

unsigned int url_dec(struct dsc$descriptor *out, const struct dsc$descriptor *in, int form)
{
    /* The result is never longer than the input: it is written into a
     * class D string of the input's length (STR$GET1_DX) and then copied
     * to out at its real length with STR$LEFT - one allocation for the
     * whole string, and out stays untouched when the input is malformed. */
    $DESCRIPTOR_D(tmp);
    const char *s = in->dsc$a_pointer;
    size_t i, n = in->dsc$w_length;
    unsigned short len = (unsigned short) n;
    int k = 0;
    unsigned int st;

    if (!$VMS_STATUS_SUCCESS(st = str$get1_dx(&len, &tmp))) return st;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (c == '%') {
            int h, l;
            if (i + 2 >= n) goto bad;              /* need two hex digits */
            h = hexval(s[i + 1]);
            l = hexval(s[i + 2]);
            if (h < 0 || l < 0) goto bad;
            c = (char) (h * 16 + l);
            if (c == '\0') goto bad;       /* an encoded NUL is never legitimate */
            i += 2;
        } else if (c == '+' && form) {
            c = ' ';
        }
        tmp.dsc$a_pointer[k++] = c;
    }
    st = str$left(out, &tmp, &k);
    str$free1_dx(&tmp);
    return st;
bad:
    str$free1_dx(&tmp);
    return SS$_BADPARAM;
}

int param_get(const struct dsc$descriptor *qs, const struct dsc$descriptor *name, int form,
              struct dsc$descriptor *val)
{
    static const $DESCRIPTOR(amp, "&");
    static const $DESCRIPTOR(eq, "=");
    $DESCRIPTOR_D(first);
    $DESCRIPTOR_D(dec);
    int n = qs->dsc$w_length, start = 1, found = 0, rc = 0;

    /* start, amp, e: positions counting from 1, as STR$POSITION reports
     * them; dsc_part takes 0-based offsets, hence the "- 1" */
    for (;;) {
        int a = str$position(qs, &amp, &start);
        int end = a ? a : n + 1;                 /* one past the pair */
        int e;
        struct dsc$descriptor pair, key, raw;
        dsc_part(&pair, qs, (size_t) (start - 1), (size_t) (end - start));
        start = end + 1;
        if (pair.dsc$w_length == 0) {            /* "&&" or a trailing '&' */
            if (!a) break;
            continue;
        }
        e = str$position(&pair, &eq, NULL);
        dsc_part(&key, &pair, 0, e ? (size_t) (e - 1) : pair.dsc$w_length);
        /* the length check first: STR$CASE_BLIND_COMPARE pads with blanks */
        if (key.dsc$w_length == name->dsc$w_length && str$case_blind_compare(&key, name) == 0) {
            dsc_part(&raw, &pair, e ? (size_t) e : pair.dsc$w_length, DSC_MAX);
            if (!$VMS_STATUS_SUCCESS(url_dec(&dec, &raw, form))) { rc = -1; goto done; }
            if (found) {
                if (str$compare_eql(&first, &dec) != 0) { rc = -1; goto done; }
            } else if (!$VMS_STATUS_SUCCESS(str$copy_dx(&first, &dec))) {
                rc = -1;
                goto done;
            }
            found = 1;
        }
        if (!a) break;
    }
    if (found) rc = $VMS_STATUS_SUCCESS(str$copy_dx(val, &first)) ? 1 : -1;
done:
    str$free1_dx(&first);
    str$free1_dx(&dec);
    return rc;
}

/*
 * The length of the well-formed UTF-8 sequence that begins at p (n bytes
 * are there), or 0 if none does: no overlong forms, no surrogates, nothing
 * above U+10FFFF, no sequence cut off by the end.
 */
static size_t utf8_seq(const unsigned char *p, size_t n)
{
    unsigned c, cp, min;
    size_t k, j;
    if (n == 0) return 0;
    c = p[0];
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) { k = 1; cp = c & 0x1F; min = 0x80; }
    else if (c >= 0xE0 && c <= 0xEF) { k = 2; cp = c & 0x0F; min = 0x800; }
    else if (c >= 0xF0 && c <= 0xF4) { k = 3; cp = c & 0x07; min = 0x10000; }
    else return 0;
    if (k >= n) return 0;                     /* sequence cut off */
    for (j = 1; j <= k; j++) {
        if ((p[j] & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (p[j] & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    return k + 1;
}

unsigned int log_clean(struct dsc$descriptor *out, const struct dsc$descriptor *in, size_t max)
{
    static const $DESCRIPTOR(k_more, "...");
    struct dsc$descriptor part;
    size_t n = in->dsc$w_length, i;
    unsigned int st;
    int cut = n > max;
    unsigned char *p;
    if (cut) {
        /* not in the middle of a UTF-8 sequence: the first byte left out
         * must not be a continuation byte (10xxxxxx). A sequence has at
         * most three of them; where more follow each other the text is not
         * UTF-8, and going back further would only shorten it. */
        int back;
        n = max;
        for (back = 0; back < 3 && n && ((unsigned char) in->dsc$a_pointer[n] & 0xC0) == 0x80; back++) n--;
    }
    dsc_part(&part, in, 0, n);
    st = cut ? str$concat(out, &part, &k_more, DSC_END) : str$copy_dx(out, &part);
    if (!$VMS_STATUS_SUCCESS(st)) return st;
    /* The copy is ours and is changed in place, character by character;
     * the appended dots are not looked at (i < n). What is no character at
     * all - a byte that does not begin a well-formed UTF-8 sequence - is
     * replaced as well, byte by byte. Text from outside is not always
     * UTF-8 (a header of a WOPI host need not be), and in the 8-bit
     * character sets the bytes 0x80 to 0x9F are the C1 controls
     * themselves: 0x9B alone is "control sequence introducer" to a
     * terminal that is not in UTF-8 mode. A log line is therefore
     * well-formed UTF-8 whatever came in, and what reads it need not
     * guess. */
    p = (unsigned char *) out->dsc$a_pointer;
    i = 0;
    while (i < n) {
        size_t k = utf8_seq(p + i, n - i);
        if (k == 0) {
            p[i++] = '?';
            continue;
        }
        if (k == 1 && (p[i] < 0x20 || p[i] == 0x7F)) {
            p[i] = '?';
        } else if (k == 2 && p[i] == 0xC2 && p[i + 1] <= 0x9F) {
            p[i] = p[i + 1] = '?';                      /* U+0080 - U+009F */
        } else if (k == 3 && p[i] == 0xE2 && p[i + 1] == 0x80 && (p[i + 2] == 0xA8 || p[i + 2] == 0xA9)) {
            p[i] = p[i + 1] = p[i + 2] = '?';           /* U+2028, U+2029 */
        }
        i += k;
    }
    return SS$_NORMAL;
}

unsigned int json_text_append(struct dsc$descriptor *out, const struct dsc$descriptor *in, size_t max)
{
    static const $DESCRIPTOR(k_bs, "\\");
    $DESCRIPTOR_D(clean);
    struct dsc$descriptor run;
    size_t from = 0, i;
    unsigned int st = log_clean(&clean, in, max);
    /* runs of characters that go as they are, each mark with a backslash
     * in front of it */
    for (i = 0; $VMS_STATUS_SUCCESS(st) && i <= clean.dsc$w_length; i++) {
        if (i < clean.dsc$w_length && clean.dsc$a_pointer[i] != '"' && clean.dsc$a_pointer[i] != '\\') continue;
        if (i > from) {
            dsc_part(&run, &clean, from, i - from);
            st = str$append(out, &run);
        }
        if (i < clean.dsc$w_length && $VMS_STATUS_SUCCESS(st)) st = str$append(out, &k_bs);
        from = i;
    }
    str$free1_dx(&clean);
    return st;
}

int utf8_valid(const unsigned char *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        size_t k = utf8_seq(p + i, n - i);
        if (k == 0) return 0;
        i += k;
    }
    return 1;
}

/* ---- X-Forwarded-For ---------------------------------------------------- */

static int fwd_dec(char c) { return c >= '0' && c <= '9'; }
static int fwd_hex(char c) { return fwd_dec(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

/* the n bytes at s are four decimal numbers of 0..255, without leading
 * zeros, with dots between them */
static int fwd_v4(const char *s, size_t n)
{
    size_t i = 0;
    int part;
    for (part = 0; part < 4; part++) {
        unsigned v = 0;
        size_t d = 0;
        while (i < n && d < 3 && fwd_dec(s[i])) {
            v = v * 10u + (unsigned) (s[i] - '0');
            i++;
            d++;
        }
        if (d == 0 || v > 255 || (d > 1 && s[i - d] == '0')) return 0;
        if (part < 3) {
            /* a fourth digit is not a dot either */
            if (i >= n || s[i] != '.') return 0;
            i++;
        }
    }
    return i == n;
}

/* the n bytes at s are an IPv6 address as RFC 4291, 2.2 writes them: up to
 * eight groups of one to four hexadecimal digits, "::" at most once in
 * place of one or more groups, the last two groups optionally as an IPv4
 * address. No zone ("%eth0"): that is a name, not part of an address. */
static int fwd_v6(const char *s, size_t n)
{
    size_t i = 0, groups = 0;
    int gap = 0;
    if (n < 2 || n > 45) return 0;
    if (s[0] == ':') {
        if (s[1] != ':') return 0;
        gap = 1;
        i = 2;
        if (i == n) return 1;                       /* "::" */
    }
    for (;;) {
        size_t start = i, d = 0;
        while (i < n && d < 4 && fwd_hex(s[i])) {
            i++;
            d++;
        }
        if (d == 0) return 0;
        if (i < n && s[i] == '.') {
            /* from the start of this group on it is an IPv4 address: it
             * stands for two groups and is the end */
            if (!fwd_v4(s + start, n - start)) return 0;
            groups += 2;
            break;
        }
        groups++;
        if (i == n) break;
        if (s[i] != ':') return 0;                  /* also: a fifth digit */
        i++;
        if (i == n) return 0;                       /* one ':' at the end */
        if (s[i] == ':') {
            if (gap) return 0;
            gap = 1;
            i++;
            if (i == n) break;                      /* ends in "::" */
        }
    }
    return gap ? groups <= 7 : groups == 8;
}

/* ":" and one to five digits */
static int fwd_port(const char *s, size_t n)
{
    size_t i;
    if (n < 2 || n > 6 || s[0] != ':') return 0;
    for (i = 1; i < n; i++)
        if (!fwd_dec(s[i])) return 0;
    return 1;
}

/* One entry of the list, the n bytes at s without the blanks around it:
 * 1 if it is an address, with or without a port. If out is given, the
 * address is appended to it - without port and brackets, in lower case. */
static int fwd_entry(struct dsc$descriptor *out, const char *s, size_t n)
{
    const char *a = s;
    size_t alen = n, i, colons = 0, last = 0;
    int v6;
    if (n == 0) return 0;
    if (s[0] == '[') {
        /* "[address]" or "[address]:port" - the form for IPv6 only */
        for (i = 1; i < n && s[i] != ']'; i++) { }
        if (i == n) return 0;
        a = s + 1;
        alen = i - 1;
        if (i + 1 < n && !fwd_port(s + i + 1, n - i - 1)) return 0;
        v6 = 1;
    } else {
        for (i = 0; i < n; i++) {
            if (s[i] == ':') {
                colons++;
                last = i;
            }
        }
        /* one colon: "address:port", which without brackets can only be
         * an IPv4 address; more than one: an IPv6 address */
        if (colons == 1) {
            if (!fwd_port(s + last, n - last)) return 0;
            alen = last;
        }
        v6 = colons > 1;
    }
    if (!(v6 ? fwd_v6(a, alen) : fwd_v4(a, alen))) return 0;
    if (out) {
        /* 45 bytes is the longest an address gets (fwd_v6 has checked) */
        char t[46];
        struct dsc$descriptor v;
        for (i = 0; i < alen; i++) t[i] = a[i] >= 'A' && a[i] <= 'F' ? (char) (a[i] + ('a' - 'A')) : a[i];
        dsc_view(&v, t, alen);
        str$append(out, &v);
    }
    return 1;
}

/* The next entry of a comma-separated list in the n bytes at s. *pos is
 * where to go on (0 at first) and moves past the entry and its comma; the
 * entry, without the blanks and tabs around it, is the *en bytes at *e.
 * Returns 0 after the last entry. "a," has two entries, the second one
 * empty: a comma separates, it does not end. */
static int fwd_next(const char *s, size_t n, size_t *pos, const char **e, size_t *en)
{
    size_t i = *pos, j;
    if (i > n) return 0;
    for (j = i; j < n && s[j] != ','; j++) { }
    *pos = j + 1;                                   /* n + 1 after the last */
    while (i < j && (s[i] == ' ' || s[i] == '\t')) i++;
    while (j > i && (s[j - 1] == ' ' || s[j - 1] == '\t')) j--;
    *e = s + i;
    *en = j - i;
    return 1;
}

int fwd_clients(struct dsc$descriptor *out, const struct dsc$descriptor *header)
{
    static const $DESCRIPTOR(k_sep, ", ");
    static const $DESCRIPTOR(k_more, "..., ");
    const char *s = header->dsc$a_pointer, *e = NULL;
    size_t n = header->dsc$w_length, pos = 0, en = 0, count = 0, skip, k = 0;
    str$free1_dx(out);
    if (n == 0 || n > FWD_MAX) return 0;
    /* first all of it is checked - one entry that is not an address, and
     * the header is not a list of addresses - then the part that is shown
     * is written */
    while (fwd_next(s, n, &pos, &e, &en)) {
        if (!fwd_entry(NULL, e, en)) return 0;
        count++;
    }
    skip = count > FWD_SHOWN ? count - FWD_SHOWN : 0;
    /* text for a log line: STR$ statuses are not checked (see dsc.h) */
    if (skip) str$append(out, &k_more);
    pos = 0;
    while (fwd_next(s, n, &pos, &e, &en)) {
        if (k++ < skip) continue;
        if (k > skip + 1) str$append(out, &k_sep);
        fwd_entry(out, e, en);
    }
    return 1;
}
