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
 * plat.h - the platform layer of the entropy daemon and of its client: every
 * call into the operating system, and nothing else. Linux and macOS in
 * plat_posix.c, Windows in plat_win.c.
 *
 * The rest of the daemon passes descriptors and numbers only; here the
 * system's interfaces get the addresses and the structures they ask for,
 * each at its call. A string the system wants NUL-terminated (a path, a
 * host name) is copied into a buffer of the platform's context with the NUL
 * behind it first - never passed as the caller's pointer.
 *
 * One listening endpoint and one connection at a time: the daemon answers
 * one request after the other (each takes well under a millisecond), the
 * client makes one request per connection.
 *
 * Errors: what the system refuses is a data error of the environment -
 * ENT$_SYSERR, ENT$_NETERR, ENT$_TIMEOUT, ENT$_NOTSUP - logged and handled
 * by the caller. A string longer than the system's buffer for it (a socket
 * path of more than 100 bytes, a host name of more than 255) is a program
 * error: the configuration is the program's.
 */
#ifndef ENTD_PLAT_H
#define ENTD_PLAT_H

#include "entd.h"

/* log levels */
#define PLAT_INFO  0u
#define PLAT_WARN  1u
#define PLAT_ERROR 2u

/* Prepares the platform: the stop signals (SIGTERM, SIGINT; Windows: the
 * console's Ctrl+C and the service's stop), SIGPIPE ignored, the network
 * (Winsock). SS$_NORMAL or ENT$_SYSERR. */
unsigned int plat_init(void);

/* Windows: runs the daemon as a service when the service control manager
 * started it - the service's main calls entd_serve (the program's loop)
 * and reports its states; returns when the service has stopped:
 * SS$_NORMAL, or ENT$_NOTSUP when the process was not started as a service
 * (run from a console). POSIX: ENT$_NOTSUP (systemd and launchd run the
 * daemon as a plain process).
 *
 * The service is "starting" until entd_serve calls plat_serving, and a
 * loop that ends with a failure ends the service with an error of its own
 * that says which (PLAT_EXIT_...): Windows then says "did not start,
 * service-specific error 1" at the start, where it said "started" of a
 * daemon that found too little entropy a second later and was gone. */
unsigned int plat_service(void);

/* what a Windows service that could not start reports as its
 * service-specific error (sc query entropyd; the System event log) */
#define PLAT_EXIT_LOWENT 1u    /* the start check measured less entropy than the credit claims */
#define PLAT_EXIT_NOISE  2u    /* the jitter source failed its start-up test */
#define PLAT_EXIT_SYSTEM 3u    /* the system refused a call: the endpoint could not be opened */
#define PLAT_EXIT_CONFIG 4u    /* a setting or the command line makes no sense */
#define PLAT_EXIT_OTHER  5u    /* anything else: the Application event log says what */

/* the daemon's loop, defined by the program (entropyd.c): what the service
 * runs */
unsigned int entd_serve(void);

/* Called by the loop once the pool is made and the endpoint open: the
 * daemon serves from here on. Windows: the service reports "running".
 * POSIX: nothing to tell. */
void plat_serving(void);

/* 1 once a stop was asked for */
int plat_stop_requested(void);

/* asks for a stop (the service's control handler, the tests) */
void plat_request_stop(void);

/* A line to the log: standard error (the journal under systemd, the log of
 * launchd; a console, a file or a pipe on Windows), the Application event
 * log for a Windows service - and for a Windows process that has no
 * standard error, which is a service before it has reached the service
 * control manager: what it has to say then (a setting it cannot make
 * sense of) is the one line the administrator needs. */
void plat_log(unsigned int level, const struct dsc$descriptor *msg);

/* The daemon's settings as the system keeps them for it. Windows: the
 * values of the service's own key in the registry,
 * HKLM\SYSTEM\CurrentControlSet\Services\entropyd\Parameters - read at
 * every start of the program, as the defaults the command line is laid
 * over: what an administrator changes there holds from the next start of
 * the service on, and the service needs no command line. POSIX: there are
 * none (the unit file of systemd and the property list of launchd have the
 * command line). The setting name as text into out: a number as its
 * decimal digits, a string as it is. The bytes written; 0 if there is no
 * such setting, or it is empty; PLAT_SETTING_BAD if there is one and it is
 * neither a number nor a string of ASCII that fits out - a setting that
 * is there is meant, so the caller says so and does not start. */
#define PLAT_SETTING_BAD (~(uint64_t) 0)
uint64_t plat_setting(const struct dsc$descriptor *name, const struct dsc64$descriptor *out);

/* What the system said to the last call of this layer that it refused, as
 * text into out: the call's name and the system's number
 * ("CreateNamedPipeW: Windows error 5", "bind: errno 98"). The bytes
 * written; 0 if no call was refused. For the log, behind the daemon's own
 * words: "the endpoint could not be opened" does not say why. */
uint64_t plat_error(const struct dsc64$descriptor *out);

/* the operating system's generator into out (up to 4096 bytes): getrandom,
 * getentropy, BCryptGenRandom. SS$_NORMAL or ENT$_SYSERR (out zeroed). */
unsigned int plat_os_random(const struct dsc64$descriptor *out);

/* the wall clock as an NTP timestamp (seconds since 1900, fraction) */
uint64_t plat_ntp_now(void);

/* a monotonic clock in milliseconds */
uint64_t plat_mono_ms(void);

/* The host's name and the process id, as text, into out; the bytes
 * written. For the DRBG's personalization string. */
uint64_t plat_hostinfo(const struct dsc64$descriptor *out);

/* A snapshot of the machine's network and disk counters into out (as much
 * as fits); the bytes written, 0 if none could be read. Linux:
 * /proc/net/dev, /proc/diskstats, /proc/interrupts; macOS: the interfaces'
 * counters; Windows: the interface table and the disk's performance
 * counters with its queue depth. */
uint64_t plat_counters(const struct dsc64$descriptor *out);

/* One NTP exchange with host (a name or address) on port 123: req (48
 * bytes) sent, the answer into the first 48 bytes of ans (56 bytes) and its
 * arrival time (plat_ntp_now, taken at once) into the last 8, big-endian.
 * SS$_NORMAL, ENT$_BADNTP (an answer of another length), ENT$_TIMEOUT,
 * ENT$_NETERR. */
unsigned int plat_ntp_exchange(const struct dsc$descriptor *host, const struct dsc64$descriptor *req,
                               const struct dsc64$descriptor *ans, uint64_t timeout_ms);

/* The kernel's own pool fed with block, crediting bits (Linux: the ioctl
 * RNDADDENTROPY, which needs CAP_SYS_ADMIN; macOS: written to /dev/random,
 * mixed in without credit). SS$_NORMAL, ENT$_NOTSUP (Windows), ENT$_SYSERR. */
unsigned int plat_feed_kernel(const struct dsc64$descriptor *block, unsigned int bits);

/* Raw bytes into a new file at path, or appended to it when append is 1
 * (the --raw mode). SS$_NORMAL or ENT$_SYSERR. */
unsigned int plat_write_file(const struct dsc$descriptor *path, const struct dsc64$descriptor *data, unsigned int append);

/* bytes to standard output (the --get mode) */
void plat_stdout(const struct dsc64$descriptor *data);

/* The daemon's endpoint at path: a Unix domain socket (the old one removed
 * first; mode 0666 - anyone may ask for random bytes, as anyone may read
 * /dev/urandom), or a named pipe on Windows (\\.\pipe\<path>, open to the
 * authenticated users). SS$_NORMAL or ENT$_SYSERR. */
unsigned int plat_listen(const struct dsc$descriptor *path);

/* Waits up to timeout_ms for a client: SS$_NORMAL with its connection open,
 * ENT$_TIMEOUT, or ENT$_SYSERR. */
unsigned int plat_accept(uint64_t timeout_ms);

/* The process id of the client of the accepted connection, 0 if the
 * system does not say: who asked, for the log. */
uint64_t plat_conn_peer(void);

/* the endpoint closed (and the socket file removed) */
void plat_unlisten(void);

/* the end, before the program exits: what is open closed, the platform's
 * context wiped and given back - after it, nothing of plat.h but plat_init */
void plat_done(void);

/* The client's side: connects to the daemon's endpoint at path. SS$_NORMAL
 * or ENT$_SYSERR (no daemon). */
unsigned int plat_connect(const struct dsc$descriptor *path);

/* The open connection (accepted or connected): reads exactly buf's length
 * within timeout_ms - SS$_NORMAL, ENT$_TIMEOUT, ENT$_SYSERR (closed early);
 * writes all of buf - SS$_NORMAL or ENT$_SYSERR; closes it. The daemon's
 * side closes only when the client has what was written, or has had the
 * time for it: on Windows a pipe that is disconnected throws away what
 * its other end has not read yet (until 2026-12-23 the answer was lost
 * that way: the client read its first byte and found the pipe gone). */
unsigned int plat_conn_read(const struct dsc64$descriptor *buf, uint64_t timeout_ms);
unsigned int plat_conn_write(const struct dsc64$descriptor *buf);
void plat_conn_close(void);

#endif
