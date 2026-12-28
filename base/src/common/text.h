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
 * text.h - encodings: base64, XML/HTML escaping, URL percent-encoding,
 * query/form parameters, UTF-8 validation
 *
 * The *_append routines append to a class D string like STR$APPEND and
 * return a condition value (SS$_NORMAL, or the STR$ status of the append
 * that failed).
 */
#ifndef WOPI_TEXT_H
#define WOPI_TEXT_H

#include "dsc.h"

/* base64 (RFC 4648). url_safe: '-' and '_' instead of '+' and '/', no
 * padding - for session ids that appear in URL paths. */
unsigned int b64_append(struct dsc$descriptor *out, const struct dsc$descriptor *bytes, int url_safe);

/* Escapes & < > " ' for text and attribute values alike. Control
 * characters that XML 1.0 forbids (all below 0x20 except tab, LF, CR) are
 * replaced by '?': a file name from a WOPI host could contain them, and a
 * single one makes the whole discovery or HTML document invalid. */
unsigned int xml_esc_append(struct dsc$descriptor *out, const struct dsc$descriptor *in);

/* Percent-encodes every byte except the unreserved set A-Z a-z 0-9 - . _ ~
 * (RFC 3986), with upper-case hex digits. */
unsigned int url_enc_append(struct dsc$descriptor *out, const struct dsc$descriptor *in);

/* Percent-decodes into out (replacing its value). form: '+' means space
 * (application/x-www-form-urlencoded). SS$_BADPARAM for a malformed escape
 * and for an encoded NUL; out is then unchanged. */
unsigned int url_dec(struct dsc$descriptor *out, const struct dsc$descriptor *in, int form);

/*
 * Looks up a parameter in a query string or form body ("a=1&b=2"): the name
 * (an ASCII constant) is compared case-insensitively - hosts write WOPISrc
 * and wopisrc. Returns 1 and the decoded value in val, 0 if absent, -1 if
 * malformed or if the parameter is present twice with different values:
 * two WOPISrc values in one request must never be resolved by guessing
 * which one counts.
 */
int param_get(const struct dsc$descriptor *qs, const struct dsc$descriptor *name, int form,
              struct dsc$descriptor *val);

/*
 * A message as it may be written to a log: out receives a copy of in, at
 * most max bytes of it (the rest replaced by "..."), in which every
 * character that a reader of the log could take for the end of a line, or
 * a terminal for a command, is replaced by '?': the control characters
 * below 0x20 and 0x7F, the C1 controls (U+0080 to U+009F, among them NEL)
 * and the Unicode line and paragraph separators (U+2028, U+2029). Bytes
 * that are not UTF-8 at all are replaced too, each by a '?': the result is
 * always well-formed UTF-8, of the same length as what was kept.
 *
 * Log messages carry text from outside: a file name from a host (JSON
 * allows a line feed in BaseFileName), the host's X-WOPI-ServerError, parts
 * of a refused address. Written as received, such text could add lines to
 * the log that the server never wrote - a second "line" that says a host
 * was allowed, or an error that blames someone else. Both platforms call
 * this in plat_log(), so no caller has to remember it.
 */
/* Why 8192: the longest line there is reason to write whole is the report
 * of a self-test that failed - what a hanging worker saw of itself (up to
 * 4500 bytes, worker_says in app.c), and after it the tries of the
 * diagnosis and the conclusion, which is the part to act on and stands
 * last. 4096 cut exactly that. */
#define LOG_LINE_MAX 8192u
unsigned int log_clean(struct dsc$descriptor *out, const struct dsc$descriptor *in, size_t max);

/* A calendar date and a clock time as a platform's clock gives them (on
 * Windows the fields of a SYSTEMTIME), for the stamp at the beginning of a
 * log line. Numbers only: no descriptor, so not a control block. */
typedef struct log_time {
    unsigned year, month, day, hour, minute, second;
} log_time;

/* The widest offset of a local time from UTC there is: UTC+14:00 (the Line
 * Islands); the most westerly zone is UTC-12:00. A wider one is not a time
 * zone but a wrong answer. In minutes. */
#define LOG_OFFSET_MAX (14 * 60)
/* "YYYY-MM-DDTHH:MM:SS+hh:mm" (ISO 8601), the longest stamp */
#define LOG_STAMP_MAX 25u

/* 1 if local is the local time of the instant utc: both valid times, the
 * same second, and an offset of whole minutes no wider than LOG_OFFSET_MAX,
 * which goes to *minutes (east of Greenwich positive); else 0 and *minutes
 * 0. local may be NULL (no local time): 0. The operating system's answers
 * are checked here, not trusted: a local time that is not sane is not
 * written as one. */
int log_offset(const log_time *local, const log_time *utc, int *minutes);

/* 1 and, in *day, the number of the day t falls on - a count that goes up
 * by one from each day to the next, over the end of a month or a year alike,
 * so that the difference of two is the days between them - if t is a valid
 * time; else 0, and *day 0. For the age of a dated log: arithmetic the
 * program does itself, where it used to ask the system for it. */
int log_day(const log_time *t, long *day);

/* The stamp of a log line into out (class D): the local time with its
 * offset, "2026-12-13T02:17:05+01:00", when log_offset takes local as the
 * local time of utc; else UTC, "2026-12-13T01:17:05Z", when utc is valid;
 * else "0000-00-00T00:00:00Z", a day that does not exist - a clock that
 * gives no valid time is not written as if it had. The offset makes every
 * stamp one instant, also in the hour that comes twice when summer time
 * ends. STR$ status. */
unsigned int log_stamp(struct dsc$descriptor *out, const log_time *local, const log_time *utc);

/* Text from outside as the inside of a JSON string, appended to out
 * (class D): first made what a log line is (log_clean: well-formed UTF-8,
 * no control character, cut at max bytes), then with quotation mark and
 * backslash escaped - after the first step they are the only two
 * characters JSON does not take as they are. What is written between two
 * quotation marks stays between them. */
unsigned int json_text_append(struct dsc$descriptor *out, const struct dsc$descriptor *in, size_t max);

/* 1 if the string is well-formed UTF-8 (no overlongs, no surrogates,
 * <= U+10FFFF). Two forms, one per descriptor width: utf8_valid_dx for a
 * string, utf8_valid_dx64 for data that can be longer than one (a JSON
 * body, pasted text). */
int utf8_valid_dx(const struct dsc$descriptor *s);
int utf8_valid_dx64(const struct dsc64$descriptor *s);

/* UTF-8 <-> UTF-16 by the program itself: no MultiByteToWideChar and no
 * WideCharToMultiByte (text.c, "UTF-8 <-> UTF-16", says why). A UTF-16 text
 * is its bytes - two for a code unit, the low byte first.
 *
 * utf8_to_utf16_dx: s as UTF-16 with a code unit of 0 at its end, in the
 * class D string w16 - what Windows takes (winutil.h, W()). SS$_BADPARAM if
 * s is not well-formed UTF-8, STR$_STRTOOLON beyond 32766 units. s must not
 * be w16 and must not lie in w16's memory - w16 gets a new block, and its
 * old one is free when the text is read the second time: a program error,
 * which ends the process. (utf16_to_utf8_dx has no such condition: it
 * converts into a string of its own and copies that.)
 *
 * utf16_to_utf8_dx: the UTF-16 bytes w16 (no end unit is looked for) as
 * UTF-8 in out. A surrogate without its other half: SS$_BADPARAM - or, with
 * lenient, U+FFFD in its place. STR$_STRTOOLON beyond 65535 bytes of UTF-8. */
unsigned int utf8_to_utf16_dx(struct dsc$descriptor *w16, const struct dsc$descriptor *s);
unsigned int utf16_to_utf8_dx(struct dsc$descriptor *out, const struct dsc64$descriptor *w16, int lenient);

/*
 * The clients an X-Forwarded-For header names, for the log.
 *
 * A reverse proxy writes into this header the address it received a
 * request from. A proxy that finds the header already there appends to
 * it, so its value is one address or a list, the entry of the nearest
 * proxy last. out (class D) receives the addresses, separated by ", "; of
 * a list longer than FWD_SHOWN the last FWD_SHOWN after "..., " - the
 * last ones are those the nearest proxies wrote, the first ones what the
 * request brought along.
 *
 * Returns 1 if the header is a list of IP addresses and nothing else, 0
 * otherwise (out is then empty). What counts as an address is narrow on
 * purpose, because the text goes into the log as it stands: four decimal
 * numbers of 0 to 255 without leading zeros for IPv4; the notation of
 * RFC 4291 for IPv6 (groups of one to four hexadecimal digits, "::" once,
 * an IPv4 address in place of the last two groups); either with a port,
 * the IPv6 address then in brackets ("192.0.2.7:4711", "[2001:db8::7]",
 * "[2001:db8::7]:4711"). Blanks and tabs around an entry are skipped.
 * Ports and brackets are left out, letters come out in lower case. A
 * header of more than FWD_MAX bytes is not looked at.
 *
 * The header is what a request says about itself, not what the server
 * knows: whoever reaches the server directly can write anything there
 * that looks like an address. It is for showing, beside the address the
 * connection really came from - never for a decision.
 */
#define FWD_SHOWN 4
#define FWD_MAX   512u
int fwd_clients(struct dsc$descriptor *out, const struct dsc$descriptor *header);

#endif
