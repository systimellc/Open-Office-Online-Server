/*
 * Copyright (C) Bruli, 2026
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

/*
 * text.c - encodings (see text.h)
 */
#include "text.h"

/* Output is collected in a small stack buffer and appended in pieces: one
 * STR$APPEND per character would reallocate the destination each time. */
#define PIECE 96

/*
* Function: flush
*
* Description: Appends the k characters collected in t to out and sets *k to 0.
*              The STR$ status of the append (SS$_NORMAL when there was
*              nothing).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       t          char *            const           IN
*       k          size_t *          -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int flush(struct dsc$descriptor *out, const char *t, size_t *k)
{
    DSC_IN(out);
    struct dsc$descriptor piece;
    unsigned int st = SS$_NORMAL;
    if (*k) {
        dsc_view(&piece, t, *k);
        st = str$append(out, &piece);
    }
    *k = 0;
    return st;
}

/*
* Function: b64_append
*
* Description: base64 (RFC 4648). url_safe: '-' and '_' instead of '+' and '/',
*              no padding - for session ids that appear in URL paths.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       bytes      dsc$descriptor *  const           IN
*       url_safe   int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or bytes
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
unsigned int b64_append(struct dsc$descriptor *out, const struct dsc$descriptor *bytes, int url_safe)
{
    DSC_IN(out);
    DSC_IN(bytes);
    /* unsigned: the bytes are shifted into a number below */
    const unsigned char *p = (const unsigned char *) bytes->dsc$a_pointer;
    size_t n = bytes->dsc$w_length;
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

/*
* Function: xml_replacement
*
* Description: what xml_esc_append() writes for the byte c: the replacement, or
*              NULL when the byte stays as it is
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       c          unsigned char  -               IN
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

/*
* Function: xml_esc_append
*
* Description: Escapes & < > " ' for text and attribute values alike. Control
*              characters that XML 1.0 forbids (all below 0x20 except tab, LF,
*              CR) are replaced by '?': a file name from a WOPI host could
*              contain them, and a single one makes the whole discovery or HTML
*              document invalid.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       in         dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or in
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
unsigned int xml_esc_append(struct dsc$descriptor *out, const struct dsc$descriptor *in)
{
    DSC_IN(out);
    DSC_IN(in);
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
            /* into the string sized above; dsc_put refuses a piece that
             * would not fit, which the first pass has ruled out */
            dsc_put(&tmp, k, rep);
            k += rep->dsc$w_length;
        } else {
            tmp.dsc$a_pointer[k++] = (char) s[i];
        }
    }
    st = str$append(out, &tmp);
    str$free1_dx(&tmp);
    return st;
}

/*
* Function: unreserved
*
* Description: 1 if c is an unreserved character of RFC 3986 (letters, digits,
*              - . _ ~), which a URL carries without percent-encoding; else 0.
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       c          unsigned char  -               IN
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
static int unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '.' || c == '_' || c == '~';
}

/*
* Function: url_enc_append
*
* Description: Percent-encoding of everything but RFC 3986's unreserved
*              characters. Collected in a small buffer and appended in pieces:
*              an append to a class D string copies the string, so one append
*              per character would cost the square of the length (see
*              xml_esc_append).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       in         dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or in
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
unsigned int url_enc_append(struct dsc$descriptor *out, const struct dsc$descriptor *in)
{
    DSC_IN(out);
    DSC_IN(in);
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

/*
* Function: hexval
*
* Description: The value of the hex digit c (0..15), or -1 if c is none.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          char      -               IN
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
static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/*
* Function: url_dec
*
* Description: Percent-decodes into out (replacing its value). form: '+' means
*              space (application/x-www-form-urlencoded). SS$_BADPARAM for a
*              malformed escape and for an encoded NUL; out is then unchanged.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       in         dsc$descriptor *  const           IN
*       form       int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or in
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       The real length by STR$LEN_EXTR: the manual says what a length of 0 gives
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int url_dec(struct dsc$descriptor *out, const struct dsc$descriptor *in, int form)
{
    DSC_IN(out);
    DSC_IN(in);
    /* The result is never longer than the input: it is written into a
     * class D string of the input's length (STR$GET1_DX) and then copied
     * to out at its real length with STR$LEN_EXTR - one allocation for the
     * whole string, and out stays untouched when the input is malformed.
     *
     * STR$LEN_EXTR and not STR$LEFT, because the real length may be 0
     * (nothing was there to decode). For a length of 0 the OpenVMS manual
     * says what is copied: the null string. An end position of 0 is a
     * range that is none; for that the manual has a status
     * (STR$_ILLSTRSPE) and no word about what is copied. */
    static const int k_first = 1;              /* STR$ positions count from 1 */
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
    st = str$len_extr(out, &tmp, &k_first, &k);
    str$free1_dx(&tmp);
    return st;
bad:
    str$free1_dx(&tmp);
    return SS$_BADPARAM;
}

/*
* Function: param_get
*
* Description: Looks up a parameter in a query string or form body ("a=1&b=2"):
*              the name (an ASCII constant) is compared case-insensitively -
*              hosts write WOPISrc and wopisrc. Returns 1 and the decoded value
*              in val, 0 if absent, -1 if malformed or if the parameter is
*              present twice with different values: two WOPISrc values in one
*              request must never be resolved by guessing which one counts.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       qs         dsc$descriptor *  const           IN
*       name       dsc$descriptor *  const           IN
*       form       int               -               IN
*       val        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if qs, name or
*               val are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int param_get(const struct dsc$descriptor *qs, const struct dsc$descriptor *name, int form,
              struct dsc$descriptor *val)
{
    DSC_IN(qs);
    DSC_IN(name);
    DSC_IN(val);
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
* Function: utf8_seq
*
* Description: The length of the well-formed UTF-8 sequence that begins at p (n
*              bytes are there), or 0 if none does: no overlong forms, no
*              surrogates, nothing above U+10FFFF, no sequence cut off by the
*              end.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          unsigned char *  const           IN
*       n          size_t           -               IN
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

/*
* Function: log_clean
*
* Description: A copy of in that is safe as one line of the log, into out: cut
*              to max bytes at a character boundary with "..." appended, and
*              control characters (C0, DEL, C1), the line and paragraph
*              separators U+2028/U+2029 and bytes that are not UTF-8 replaced
*              with '?'. The STR$ status of building it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       in         dsc$descriptor *  const           IN
*       max        size_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or in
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
unsigned int log_clean(struct dsc$descriptor *out, const struct dsc$descriptor *in, size_t max)
{
    DSC_IN(out);
    DSC_IN(in);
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

/*
* Function: month_days
*
* Description: The number of days of month in year, in the Gregorian calendar:
*              a leap year is divisible by 4, and by 400 when it is divisible
*              by 100. 0 for a month that is none (not 1 to 12): no day is in
*              it.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       year       unsigned  -               IN
*       month      unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (log stamps in local time)
*   2026-12-13  Bruli       Claude       Checks the month itself: 0 days for a month that is none
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned month_days(unsigned year, unsigned month)
{
    static const unsigned char k_days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    unsigned leap = (year % 4u == 0u && year % 100u != 0u) || year % 400u == 0u, days = 0;
    /* the table is read for a month that is one, here where it is read */
    if (month >= 1u && month <= 12u) days = k_days[month - 1u] + (month == 2u ? leap : 0u);
    return days;
}

/*
* Function: log_time_valid
*
* Description: 1 if t is a time a stamp can be written of: a year of four
*              digits from 1601 (where Windows' calendar begins) to 9999, a
*              month and a day that exist in it (month_days: no day in a month
*              that is none), and a clock time - a second of 60 being a leap
*              second, which Windows reports to a process that asks for it.
*              Else 0.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       t          log_time *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (log stamps in local time)
*   2026-12-13  Bruli       Claude       Its Description: month_days checks the month itself
*
* Copyright: (C) Bruli, 2026
*
*/
static int log_time_valid(const log_time *t)
{
    return t->year >= 1601u && t->year <= 9999u && t->month >= 1u && t->month <= 12u && t->day >= 1u &&
           t->day <= month_days(t->year, t->month) && t->hour <= 23u && t->minute <= 59u && t->second <= 60u;
}

/*
* Function: log_day_number
*
* Description: The number of the day t falls on, counted from 1970-01-01 (the
*              days_from_civil of H. Hinnant: the year begun in March, so that
*              the leap day is the last day of a year, and 400-year eras of
*              146097 days). t is valid (log_time_valid), so the year less one
*              is at least 1600 and no step is negative. Only the difference of
*              two such numbers is used: the days between a local date and the
*              UTC date of one instant, over the end of a month or a year
*              alike.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       t          log_time *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (log stamps in local time)
*
* Copyright: (C) Bruli, 2026
*
*/
static long log_day_number(const log_time *t)
{
    unsigned m = t->month;
    unsigned y = t->year - (m <= 2u ? 1u : 0u);
    unsigned era = y / 400u, yoe = y - era * 400u;
    unsigned doy = (153u * (m > 2u ? m - 3u : m + 9u) + 2u) / 5u + t->day - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (long) era * 146097L + (long) doe - 719468L;
}

/*
* Function: log_day
*
* Description: 1 and, in *day, the number of the day t falls on
*              (log_day_number), if t is a valid time (log_time_valid); else 0,
*              and *day 0. The difference of two such numbers is the days
*              between two dates, over the end of a month or a year alike: the
*              age of a dated log is that, and needs no call into the system.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       t          log_time *  const           IN
*       day        long *      -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: the number of a day, for the age of a dated log (no FILETIME calls)
*
* Copyright: (C) Bruli, 2026
*
*/
int log_day(const log_time *t, long *day)
{
    int ok = log_time_valid(t);
    *day = ok ? log_day_number(t) : 0;
    return ok;
}

/*
* Function: log_offset
*
* Description: 1 if local is the local time of the instant utc, with the offset
*              in minutes in *minutes (east of Greenwich positive); else 0, and
*              *minutes 0. local may be NULL: the platform gave no local time.
*              The operating system's answer is checked, not trusted: both
*              times must be valid (log_time_valid); the seconds must be the
*              same, as every time zone is a whole number of minutes from UTC;
*              and the offset may be no wider than LOG_OFFSET_MAX, the widest
*              zone there is. The offset is the difference of the two as
*              minutes of their days and clocks (log_day_number), so a local
*              date a day before or after the UTC date - over a month's or a
*              year's end too - gives it as well.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       local      log_time *  const           IN
*       utc        log_time *  const           IN
*       minutes    int *       -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (log stamps in local time)
*
* Copyright: (C) Bruli, 2026
*
*/
int log_offset(const log_time *local, const log_time *utc, int *minutes)
{
    long m = 0;
    int ok = local && log_time_valid(local) && log_time_valid(utc) && local->second == utc->second;
    if (ok) {
        m = (log_day_number(local) - log_day_number(utc)) * 1440L +
            ((long) local->hour * 60L + (long) local->minute) - ((long) utc->hour * 60L + (long) utc->minute);
        ok = m >= -(long) LOG_OFFSET_MAX && m <= (long) LOG_OFFSET_MAX;
    }
    *minutes = ok ? (int) m : 0;
    return ok;
}

/*
* Function: put_digits
*
* Description: The n lowest decimal digits of v (at most 4), the most
*              significant first and with leading zeros, stored at place at of
*              room: the fields of a stamp are of fixed width (no formatting
*              library). 1, or 0 - room untouched - if room has no such place
*              (dsc_put checks it) or n is more than 4.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       room       dsc$descriptor *  -               IN/OUT
*       at         size_t            -               IN
*       v          unsigned          -               IN
*       n          unsigned          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if room is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (log stamps in local time)
*   2026-12-13  Bruli       Claude       Into a descriptor at a place dsc_put checks, not through a bare pointer
*
* Copyright: (C) Bruli, 2026
*
*/
static int put_digits(struct dsc$descriptor *room, size_t at, unsigned v, unsigned n)
{
    DSC_IN(room);
    char d[4];
    struct dsc$descriptor digits;
    unsigned i;
    int ok = n <= sizeof d;
    if (ok) {
        /* the digits, the last first: a loop over d, by the n just checked */
        for (i = n; i > 0u; i--) {
            d[i - 1u] = (char) ('0' + v % 10u);
            v /= 10u;
        }
        dsc_view(&digits, d, n);
        ok = dsc_put(room, at, &digits);
    }
    return ok;
}

/*
* Function: put_time
*
* Description: The digits of t into their places of a stamp in room that holds
*              its shape already ("0000-00-00T00:00:00..."): year, month, day,
*              hour, minute, second. t is valid (log_time_valid), so every
*              field has as many digits as its place. 1, or 0 if room has not
*              the places (put_digits).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       room       dsc$descriptor *  -               IN/OUT
*       t          log_time *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if room is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (log stamps in local time)
*   2026-12-13  Bruli       Claude       The digits into their places of a stamp that holds its shape already
*
* Copyright: (C) Bruli, 2026
*
*/
static int put_time(struct dsc$descriptor *room, const log_time *t)
{
    DSC_IN(room);
    return put_digits(room, 0u, t->year, 4u) && put_digits(room, 5u, t->month, 2u) &&
           put_digits(room, 8u, t->day, 2u) && put_digits(room, 11u, t->hour, 2u) &&
           put_digits(room, 14u, t->minute, 2u) && put_digits(room, 17u, t->second, 2u);
}

/*
* Function: log_stamp
*
* Description: The stamp at the beginning of a log line, into out (class D), in
*              ISO 8601: the local time with its offset from UTC,
*              "2026-12-13T02:17:05+01:00", when log_offset takes local as the
*              local time of utc. Else - no local time, or one that is not sane
*              - the UTC time, "2026-12-13T01:17:05Z", which is still the right
*              instant, when utc is valid; else "0000-00-00T00:00:00Z", a day
*              that does not exist (and no "??-": a trigraph in strict C): a
*              clock that gives no valid time is not written as if it had. The
*              offset is written although the log is read in one place: in the
*              hour that comes twice when summer time ends, it is what tells
*              the two apart. The STR$ status of the copy.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       local      log_time *        const           IN
*       utc        log_time *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (log stamps in local time)
*   2026-12-13  Bruli       Claude       Made in a field through dsc_put: its shape, then the digits; no bare pointers
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int log_stamp(struct dsc$descriptor *out, const log_time *local, const log_time *utc)
{
    DSC_IN(out);
    /* the shape of a stamp in UTC - and, as it stands, the stamp of a clock
     * that gave no valid time: a day that does not exist */
    static const $DESCRIPTOR(k_utc, "0000-00-00T00:00:00Z");
    static const $DESCRIPTOR(k_local, "0000-00-00T00:00:00+00:00");
    static const $DESCRIPTOR(k_minus, "-");
    char ts[LOG_STAMP_MAX];
    struct dsc$descriptor room, view;
    const struct dsc$descriptor *stamp = &k_utc;
    unsigned span;
    int minutes;
    /* The stamp is made in a field of the longest one's size: its shape
     * first, then the digits into their places - every store through
     * dsc_put, which checks it against the field. A store that had no place
     * would leave the stamp of no valid time, not a stamp half written. */
    dsc_view(&room, ts, sizeof ts);
    if (log_offset(local, utc, &minutes)) {
        span = (unsigned) (minutes < 0 ? -minutes : minutes);
        if (dsc_put(&room, 0u, &k_local) && put_time(&room, local) &&
            (minutes >= 0 || dsc_put(&room, 19u, &k_minus)) && put_digits(&room, 20u, span / 60u, 2u) &&
            put_digits(&room, 23u, span % 60u, 2u)) {
            dsc_part(&view, &room, 0u, k_local.dsc$w_length);
            stamp = &view;
        }
    } else if (log_time_valid(utc) && dsc_put(&room, 0u, &k_utc) && put_time(&room, utc)) {
        dsc_part(&view, &room, 0u, k_utc.dsc$w_length);
        stamp = &view;
    }
    return str$copy_dx(out, stamp);
}

/*
* Function: json_text_append
*
* Description: Text from outside as the inside of a JSON string, appended to
*              out (class D): first made what a log line is (log_clean:
*              well-formed UTF-8, no control character, cut at max bytes), then
*              with quotation mark and backslash escaped - after the first step
*              they are the only two characters JSON does not take as they are.
*              What is written between two quotation marks stays between them.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       in         dsc$descriptor *  const           IN
*       max        size_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or in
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
unsigned int json_text_append(struct dsc$descriptor *out, const struct dsc$descriptor *in, size_t max)
{
    DSC_IN(out);
    DSC_IN(in);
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

/*
* Function: valid_run
*
* Description: sequence by sequence through utf8_seq, which knows the rules;
*              one place decides what well-formed means for names, logs and
*              JSON alike
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          unsigned char *  const           IN
*       n          size_t           -               IN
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
static int valid_run(const unsigned char *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        size_t k = utf8_seq(p + i, n - i);
        if (k == 0) return 0;
        i += k;
    }
    return 1;
}

/*
* Function: utf8_valid_dx
*
* Description: 1 if the string s is well-formed UTF-8 (no overlong forms, no
*              surrogates, nothing above U+10FFFF), else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int utf8_valid_dx(const struct dsc$descriptor *s)
{
    DSC_IN(s);
    return valid_run((const unsigned char *) s->dsc$a_pointer, s->dsc$w_length);
}

/*
* Function: utf8_valid_dx64
*
* Description: 1 if the data that s describes is well-formed UTF-8 (no overlong
*              forms, no surrogates, nothing above U+10FFFF), else 0. The form
*              for data that can be longer than a string (a JSON body, pasted
*              text).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int utf8_valid_dx64(const struct dsc64$descriptor *s)
{
    DSC64_IN(s);
    return valid_run((const unsigned char *) s->dsc64$pq_pointer, s->dsc64$pq_pointer ? (size_t) s->dsc64$q_length : 0);
}

/* ---- UTF-8 <-> UTF-16 ---------------------------------------------------- */

/*
 * Inside the program text is UTF-8; Windows takes it and hands it back as
 * UTF-16. The two conversions were Windows' own - MultiByteToWideChar and
 * WideCharToMultiByte, a call into the operating system for every file
 * name, registry value and header, and with text that often comes from the
 * network. They are made here instead: it is arithmetic on bytes, and what
 * the program can do itself it does not ask the system for (the WOPI
 * server's README, coding standard 18).
 *
 * Both are strict, as the calls were with MB_ERR_INVALID_CHARS and
 * WC_ERR_INVALID_CHARS. UTF-8 that is not well-formed (utf8_seq: an
 * overlong form, a surrogate, a value above U+10FFFF, a sequence cut off)
 * is refused, so that no two different byte strings name the same file.
 * A surrogate without its other half is refused too - unless the caller
 * asks for U+FFFD in its place, for text that is only shown (the title of
 * a window in a report).
 *
 * A UTF-16 text is handled as its bytes: two for a code unit, the low byte
 * first. That is the order on every machine Windows runs on; and read and
 * written a byte at a time, the text needs no alignment (README, "Coding
 * standards", rule 12).
 */

/*
* Function: utf8_cp
*
* Description: The character (its Unicode scalar value) of the UTF-8 sequence
*              that begins at p, where n bytes are, into *cp. Returns the
*              number of bytes it takes, 1 to 4 - or 0, and *cp untouched, if
*              no well-formed sequence begins there (utf8_seq).
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          unsigned char *  const           IN
*       n          size_t           -               IN
*       cp         unsigned *       -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: UTF-8 to UTF-16 without a call into Windows
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t utf8_cp(const unsigned char *p, size_t n, unsigned *cp)
{
    size_t k = utf8_seq(p, n), j;
    if (k) {
        /* the first byte's own bits: all 7 of a single byte, else what is
         * left below the length marks - 5, 4 or 3 bits for 2, 3 or 4 bytes;
         * then 6 bits of every byte that follows */
        *cp = k == 1 ? p[0] : p[0] & (0xFFu >> (k + 1));
        for (j = 1; j < k; j++) *cp = (*cp << 6) | (p[j] & 0x3Fu);
    }
    return k;
}

/*
* Function: u16_store
*
* Description: Writes the code unit v into the two bytes at two, the low byte
*              first. That the two bytes are the caller's is the caller's to
*              see to.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       two        unsigned char *  -               OUT
*       v          unsigned         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: UTF-8 to UTF-16 without a call into Windows
*
* Copyright: (C) Bruli, 2026
*
*/
static void u16_store(unsigned char *two, unsigned v)
{
    two[0] = (unsigned char) (v & 0xFFu);
    two[1] = (unsigned char) ((v >> 8) & 0xFFu);
}

/*
* Function: utf8_to_utf16_dx
*
* Description: The UTF-8 string s as UTF-16 in w16 (class D): two bytes for a
*              code unit, the low byte first, and one more unit at the end that
*              is 0
*              - the form Windows takes. SS$_BADPARAM if s is not well-formed UTF-8
*              (utf8_seq), and w16 is as it was; STR$_STRTOOLON if the text
*              with its end does not fit a string (32766 units and the end do);
*              else the STR$ status of making the string. s must not be w16,
*              and must not lie in the memory of w16: the string gets a new
*              block and its old one goes back to the zone before the text is
*              read a second time. Only the calling code can make that mistake,
*              so it is a program error and ends the process.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w16        dsc$descriptor *  -               IN/OUT
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w16 or s are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: UTF-8 to UTF-16 without a call into Windows
*   2026-12-24  Bruli       Claude       Program error when the text is the string to be made, or lies in it
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int utf8_to_utf16_dx(struct dsc$descriptor *w16, const struct dsc$descriptor *s)
{
    DSC_IN(w16);
    DSC_IN(s);
    const unsigned char *p = (const unsigned char *) s->dsc$a_pointer;
    unsigned char *q;
    size_t n = s->dsc$w_length, i, k, units = 0, at = 0, room;
    size_t wn = w16->dsc$w_length;
    uintptr_t sa = (uintptr_t) s->dsc$a_pointer, wa = (uintptr_t) w16->dsc$a_pointer;
    uintptr_t sd = (uintptr_t) s, wd = (uintptr_t) w16;
    unsigned cp = 0;
    unsigned short bytes;
    unsigned int st;
    /* The text must not be the string that is made, and must not lie in its
     * memory. STR$GET1_DX below gives w16 a new block and the old one back
     * to the zone - always, also when the length stays the same -, and the
     * second pass would then read the text out of a block that is free (or,
     * with one descriptor for both, out of the new block of blanks). No
     * input can bring that about, only a call that is wrong: a program
     * error, which ends the process (coding standard 20) and is not turned
     * into a status. The places are compared as numbers; a string of no
     * bytes shares none with anything. */
    PROGRAM_ERROR_IF(wd == sd || (n != 0 && wn != 0 && sa < wa + wn && wa < sa + n),
                     "utf8_to_utf16_dx with a text that is the string to be made, or lies in its memory");
    /* first what it takes: a character above U+FFFF is two code units (a
     * surrogate pair), every other is one */
    for (i = 0; i < n; i += k) {
        k = utf8_cp(p + i, n - i, &cp);
        if (k == 0) return SS$_BADPARAM;
        units += cp >= 0x10000u ? 2 : 1;
    }
    if ((units + 1) * 2 > DSC_MAX) return STR$_STRTOOLON;
    bytes = (unsigned short) ((units + 1) * 2);
    st = str$get1_dx(&bytes, w16);
    if (!$VMS_STATUS_SUCCESS(st)) return st;
    q = (unsigned char *) w16->dsc$a_pointer;
    room = w16->dsc$w_length / 2;               /* in units; the last one is the end's */
    /* Then the units. The text is read a second time, and every sequence
     * and every place written to is checked again as if it had not been
     * seen: should the bytes have changed in between - they are another
     * thread's, then, and that is a fault of the program - the conversion
     * ends with an error instead of writing behind the string. */
    for (i = 0; i < n && $VMS_STATUS_SUCCESS(st); i += k) {
        k = utf8_cp(p + i, n - i, &cp);
        if (k == 0 || at + (cp >= 0x10000u ? 2 : 1) >= room) {
            st = SS$_BADPARAM;
            k = 1;
        } else if (cp >= 0x10000u) {
            /* above the 16 bits of a unit: 20 bits, ten in each half of a
             * surrogate pair, the high half first */
            cp -= 0x10000u;
            u16_store(q + 2 * at, 0xD800u | (cp >> 10));
            u16_store(q + 2 * at + 2, 0xDC00u | (cp & 0x3FFu));
            at += 2;
        } else {
            u16_store(q + 2 * at, cp);
            at += 1;
        }
    }
    if ($VMS_STATUS_SUCCESS(st) && at != units) st = SS$_BADPARAM;
    if ($VMS_STATUS_SUCCESS(st)) u16_store(q + 2 * at, 0);      /* the end */
    return st;
}

/*
* Function: utf16_cp
*
* Description: The character that begins at p in a UTF-16 text - two bytes for
*              a code unit, the low byte first; units of them are there, at
*              least one
*              - into *cp. Returns the number of units it takes: 1, or 2 for a
*              surrogate pair. A surrogate without its other half is, with
*              lenient, the character U+FFFD in one unit; without lenient the
*              return is 0.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          unsigned char *  const           IN
*       units      uint64_t         -               IN
*       lenient    int              -               IN
*       cp         unsigned *       -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: UTF-16 to UTF-8 without a call into Windows
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned utf16_cp(const unsigned char *p, uint64_t units, int lenient, unsigned *cp)
{
    unsigned u = (unsigned) p[0] | ((unsigned) p[1] << 8), v = 0, taken = 1;
    *cp = u;
    if (u >= 0xD800u && u <= 0xDFFFu) {
        /* a pair is a high half (D800-DBFF) with a low half (DC00-DFFF)
         * right behind it; anything else of that range stands alone */
        if (u <= 0xDBFFu && units > 1) v = (unsigned) p[2] | ((unsigned) p[3] << 8);
        if (v >= 0xDC00u && v <= 0xDFFFu) {
            *cp = 0x10000u + ((u - 0xD800u) << 10) + (v - 0xDC00u);
            taken = 2;
        } else {
            *cp = 0xFFFDu;
            taken = lenient ? 1 : 0;
        }
    }
    return taken;
}

/*
* Function: utf8_len
*
* Description: The number of bytes the character cp takes in UTF-8: 1 to 4.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       cp         unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: UTF-16 to UTF-8 without a call into Windows
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t utf8_len(unsigned cp)
{
    return cp < 0x80u ? 1 : cp < 0x800u ? 2 : cp < 0x10000u ? 3 : 4;
}

/*
* Function: utf8_store
*
* Description: Writes the character cp as UTF-8 at q. That the utf8_len(cp)
*              bytes there are the caller's is the caller's to see to.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       q          unsigned char *  -               OUT
*       cp         unsigned         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: UTF-16 to UTF-8 without a call into Windows
*
* Copyright: (C) Bruli, 2026
*
*/
static void utf8_store(unsigned char *q, unsigned cp)
{
    /* the bytes of a character: its length marks in the first, six bits in
     * each that follows, the highest bits first */
    static const unsigned char marks[5] = { 0, 0x00, 0xC0, 0xE0, 0xF0 };
    size_t k = utf8_len(cp), j;
    for (j = k - 1; j > 0; j--) {
        q[j] = (unsigned char) (0x80u | (cp & 0x3Fu));
        cp >>= 6;
    }
    q[0] = (unsigned char) (marks[k] | cp);
}

/*
* Function: utf16_to_utf8_dx
*
* Description: The UTF-16 text w16 - its bytes, two for a code unit, the low
*              byte first; an end unit of 0 is not looked for, a 0 is a
*              character like another - as UTF-8 in out. A text of no units
*              makes out empty. SS$_BADPARAM if the bytes are an odd number, or
*              if a surrogate stands without its other half and lenient is 0;
*              with lenient it becomes U+FFFD. STR$_STRTOOLON if the UTF-8 does
*              not fit a string; else the STR$ status of making it. out is
*              unchanged unless the status is a success.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc$descriptor *    -               IN/OUT
*       w16        dsc64$descriptor *  const           IN
*       lenient    int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or w16
*               are not a valid descriptor.
*               Can give the memory of out back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: UTF-16 to UTF-8 without a call into Windows
*   2026-12-13  Bruli       Claude       An empty text reaches the end like any other; room compared as what is left
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int utf16_to_utf8_dx(struct dsc$descriptor *out, const struct dsc64$descriptor *w16, int lenient)
{
    DSC_IN(out);
    DSC64_IN(w16);
    $DESCRIPTOR_D(t);
    const unsigned char *p = (const unsigned char *) w16->dsc64$pq_pointer;
    unsigned char *q;
    uint64_t units = p ? w16->dsc64$q_length / 2 : 0, i;
    size_t need = 0, at = 0, room;
    unsigned cp = 0, taken;
    unsigned short bytes;
    unsigned int st;
    if (p && (w16->dsc64$q_length & 1)) return SS$_BADPARAM;      /* half a code unit at the end */
    /* first what it takes */
    for (i = 0; i < units; i += taken) {
        taken = utf16_cp(p + 2 * i, units - i, lenient, &cp);
        if (taken == 0) return SS$_BADPARAM;
        need += utf8_len(cp);
        if (need > DSC_MAX) return STR$_STRTOOLON;
    }
    if (need == 0) {
        /* a text of no units: out is made empty */
        st = str$free1_dx(out);
    } else {
        /* Then the bytes, into a string of exactly that length. As in
         * utf8_to_utf16_dx, the second reading trusts nothing the first one
         * saw: a unit that has changed in between ends the conversion with
         * an error, and no byte is written behind the string. */
        bytes = (unsigned short) need;
        st = str$get1_dx(&bytes, &t);
        if (!$VMS_STATUS_SUCCESS(st)) return st;
        q = (unsigned char *) t.dsc$a_pointer;
        room = t.dsc$w_length;                  /* what the string holds, not what was asked for */
        for (i = 0; i < units && $VMS_STATUS_SUCCESS(st); i += taken) {
            taken = utf16_cp(p + 2 * i, units - i, lenient, &cp);
            if (taken == 0 || utf8_len(cp) > room - at) {
                st = SS$_BADPARAM;
                taken = 1;
            } else {
                utf8_store(q + at, cp);
                at += utf8_len(cp);
            }
        }
        if ($VMS_STATUS_SUCCESS(st) && at != need) st = SS$_BADPARAM;
        if ($VMS_STATUS_SUCCESS(st)) st = str$copy_dx(out, &t);
        str$free1_dx(&t);
    }
    return st;
}

/* ---- X-Forwarded-For ---------------------------------------------------- */

/*
* Function: fwd_dec
*
* Description: 1 if c is a decimal digit, else 0 (the X-Forwarded-For parser).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          char      -               IN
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
static int fwd_dec(char c) { return c >= '0' && c <= '9'; }
/*
* Function: fwd_hex
*
* Description: 1 if c is a hex digit (either case), else 0 (the X-Forwarded-For
*              parser).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          char      -               IN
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
static int fwd_hex(char c) { return fwd_dec(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

/* The parsers below take the piece they look at as a descriptor - a view
 * into the header made with dsc_part - and never as an address with a length
 * beside it: each one can then only see its own piece, whatever offsets the
 * caller computed, and dsc_part clamps a piece to the string it is cut from.
 * Inside a parser the bytes are read through p[i] with i below the piece's
 * length. */

/*
* Function: fwd_v4
*
* Description: a is four decimal numbers of 0..255, without leading zeros, with
*              dots between them
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int fwd_v4(const struct dsc$descriptor *a)
{
    DSC_IN(a);
    const char *s = a->dsc$a_pointer;
    size_t n = a->dsc$w_length, i = 0;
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

/*
* Function: fwd_v6
*
* Description: a is an IPv6 address as RFC 4291, 2.2 writes them: up to eight
*              groups of one to four hexadecimal digits, "::" at most once in
*              place of one or more groups, the last two groups optionally as
*              an IPv4 address. No zone ("%eth0"): that is a name, not part of
*              an address.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int fwd_v6(const struct dsc$descriptor *a)
{
    DSC_IN(a);
    const char *s = a->dsc$a_pointer;
    size_t n = a->dsc$w_length, i = 0, groups = 0;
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
            struct dsc$descriptor v4;
            dsc_part(&v4, a, start, n - start);
            if (!fwd_v4(&v4)) return 0;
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

/*
* Function: fwd_port
*
* Description: 1 if port is a colon and one to five decimal digits (the port
*              after an address in X-Forwarded-For), else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       port       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if port is not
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
static int fwd_port(const struct dsc$descriptor *port)
{
    DSC_IN(port);
    const char *s = port->dsc$a_pointer;
    size_t n = port->dsc$w_length, i;
    if (n < 2 || n > 6 || s[0] != ':') return 0;
    for (i = 1; i < n; i++)
        if (!fwd_dec(s[i])) return 0;
    return 1;
}

/*
* Function: fwd_entry
*
* Description: One entry of the list, without the blanks around it: 1 if it is
*              an address, with or without a port. If out is given, the address
*              is appended to it - without port and brackets, in lower case.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       entry      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or entry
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
static int fwd_entry(struct dsc$descriptor *out, const struct dsc$descriptor *entry)
{
    DSC_IN_OPT(out);
    DSC_IN(entry);
    const char *s = entry->dsc$a_pointer;
    size_t n = entry->dsc$w_length, i, colons = 0, last = 0;
    struct dsc$descriptor addr, port;
    int v6;
    if (n == 0) return 0;
    dsc_part(&addr, entry, 0, n);                   /* the whole entry, until a port is found */
    if (s[0] == '[') {
        /* "[address]" or "[address]:port" - the form for IPv6 only */
        for (i = 1; i < n && s[i] != ']'; i++) { }
        if (i == n) return 0;
        dsc_part(&addr, entry, 1, i - 1);
        if (i + 1 < n) {
            dsc_part(&port, entry, i + 1, n - i - 1);
            if (!fwd_port(&port)) return 0;
        }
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
            dsc_part(&port, entry, last, n - last);
            if (!fwd_port(&port)) return 0;
            dsc_part(&addr, entry, 0, last);
        }
        v6 = colons > 1;
    }
    if (!(v6 ? fwd_v6(&addr) : fwd_v4(&addr))) return 0;
    if (out) {
        /* 45 bytes is the longest an address gets (fwd_v6 has checked, and
         * an IPv4 address is at most 15); the test is repeated here because
         * this copy must not depend on a check made somewhere else */
        char t[46];
        struct dsc$descriptor v;
        const char *a = addr.dsc$a_pointer;
        size_t alen = addr.dsc$w_length;
        if (alen > sizeof t) return 0;
        for (i = 0; i < alen; i++) t[i] = a[i] >= 'A' && a[i] <= 'F' ? (char) (a[i] + ('a' - 'A')) : a[i];
        dsc_view(&v, t, alen);
        str$append(out, &v);
    }
    return 1;
}

/*
* Function: fwd_next
*
* Description: The next entry of the comma-separated list. *pos is where to go
*              on (0 at first) and moves past the entry and its comma; entry
*              becomes a view of the entry without the blanks and tabs around
*              it. Returns 0 after the last entry. "a," has two entries, the
*              second one empty: a comma separates, it does not end.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       list       dsc$descriptor *  const           IN
*       pos        size_t *          -               IN/OUT
*       entry      dsc$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if list is not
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
static int fwd_next(const struct dsc$descriptor *list, size_t *pos, struct dsc$descriptor *entry)
{
    DSC_IN(list);
    const char *s = list->dsc$a_pointer;
    size_t n = list->dsc$w_length, i = *pos, j;
    if (i > n) return 0;
    for (j = i; j < n && s[j] != ','; j++) { }
    *pos = j + 1;                                   /* n + 1 after the last */
    while (i < j && (s[i] == ' ' || s[i] == '\t')) i++;
    while (j > i && (s[j - 1] == ' ' || s[j - 1] == '\t')) j--;
    dsc_part(entry, list, i, j - i);
    return 1;
}

/*
* Function: fwd_clients
*
* Description: The client addresses of an X-Forwarded-For header, for the log,
*              into out: separated by ", ", of more than FWD_SHOWN only the
*              last FWD_SHOWN after "..., " (text.h says what counts as an
*              address and why). 1 if the header is a list of addresses and
*              nothing else; 0 and out empty otherwise, or for a header longer
*              than FWD_MAX.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       header     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or
*               header are not a valid descriptor.
*               Can give the memory of out back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int fwd_clients(struct dsc$descriptor *out, const struct dsc$descriptor *header)
{
    DSC_IN(out);
    DSC_IN(header);
    static const $DESCRIPTOR(k_sep, ", ");
    static const $DESCRIPTOR(k_more, "..., ");
    struct dsc$descriptor entry;
    size_t n = header->dsc$w_length, pos = 0, count = 0, skip, k = 0;
    str$free1_dx(out);
    if (n == 0 || n > FWD_MAX) return 0;
    /* first all of it is checked - one entry that is not an address, and
     * the header is not a list of addresses - then the part that is shown
     * is written */
    while (fwd_next(header, &pos, &entry)) {
        if (!fwd_entry(NULL, &entry)) return 0;
        count++;
    }
    skip = count > FWD_SHOWN ? count - FWD_SHOWN : 0;
    /* text for a log line: STR$ statuses are not checked (see dsc.h) */
    if (skip) str$append(out, &k_more);
    pos = 0;
    while (fwd_next(header, &pos, &entry)) {
        if (k++ < skip) continue;
        if (k > skip + 1) str$append(out, &k_sep);
        fwd_entry(out, &entry);
    }
    return 1;
}
