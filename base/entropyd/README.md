# entropyd - our random number source

The entropy daemon of the base library: random bytes for the programs on
a machine - the mail client, the Open Office Online Server - on Linux,
Windows and macOS. Written in C on vmsrt to the same coding standards and
memory model as the library (../README.md), from the published standards
(NIST SP 800-90A and SP 800-90B, RFC 5905 and RFC 4330).

Licence: GPL-3.0-only (COPYING), all of it. Up to the server's 1.0.1870
the parts a program links to ask the daemon for bytes - the client
(`entc`), the protocol (`proto`) and the platform layer (`plat`), with
the header they share (`entd.h`) - were LGPL-2.1-or-later, as the
library's random parts (`drbg`, `health`, `noise`) were; of what the
daemon is built from, vmsrt alone still is (../vmsrt/COPYING.LESSER).

## Inspired by haveged - a new implementation

entropyd is **only inspired by haveged**: it is a full reimplementation,
with no line of haveged's code, and with **new random sources**. What it
shares with haveged is the idea - the timing jitter of the processor
itself is a noise source every machine has, virtual machines included.
Everything else is new: the noise source, the SP 800-90B health tests,
the conditioning, the SP 800-90A Hash_DRBG that serves the bytes,
RDSEED, the further sources mixed into every request (the operating
system's generator, the difference to an NTP stratum-1 clock, the network
and disk counters of the virtual machine), the protocol, the start check,
and the code to our coding and memory standards.

## How it works

```
CPU timing jitter ──► health tests ──► SHA-512 ──► 512 bits of     ──┐
(the walk, noise.c)   RCT + APT,       576 bits     full entropy     │
                      start-up 1024    credited                      ├─► reseed ──► Hash_DRBG ──► request
RDSEED (if present) ─────────────────────────────► 256 bits        ──┘   (SHA-512, before    (1 .. 4096
                                                                           every request)      bytes)
mixed in, never credited:                                                    ▲
  the OS generator (32 bytes per request), the cycle counter and the        │
  clock, a SHA-512 digest of: the network, disk and interrupt counters  ────┘ additional input
  (every 10 s), each NTP server's answer, its arrival and its difference
  to the other servers (every 64 s)
```

- **The noise source** (`src/crypto/noise.c`): a walk through a table of
  256 KiB - 16 steps per sample, each step's address and branch depending
  on the value the step before read, the timer folded back into the table.
  How long a sample takes depends on the caches, the TLB, the branch
  predictor, the pipeline, interrupts and, on a virtual machine, on what
  the hypervisor does with the other guests. The low 8 bits of the cycle
  count of each sample are the sample the health tests, the start check
  and the assessment see; the whole count goes into the hash.
- **The health tests** (`health.c`, SP 800-90B 4.4): the Repetition Count
  Test and the Adaptive Proportion Test on every sample, at a false-alarm
  rate of 2^-20, with the start-up test of 1024 samples, which are not
  used.
- **Conditioning** (SP 800-90B 3.1.5.1.2): the samples that pass go into
  SHA-512 until 576 bits are credited - 64 more than its output, so the
  512 bits that come out have full entropy.
- **The DRBG** (`drbg.c`, SP 800-90A 10.1.1): Hash_DRBG over SHA-512,
  security strength 256 bits, instantiated from two conditioned blocks
  and RDSEED. Before every request it is reseeded from a fresh block -
  prediction resistance (`--reseed-every` relaxes it).
- **The additional input**: everything that is not credited goes in here,
  where it can only add: the operating system's generator, the cycle
  counter and the wall clock at the request, and a running SHA-512 of the
  network counters, the disk statistics - the I/O queue length and the
  time spent in I/O among them - and the interrupt counts (on a virtual
  machine they move with the packets the virtual network adapter
  receives), and of the NTP answers with their arrival times. Linux reads
  `/proc/net/dev`, `/proc/diskstats` and `/proc/interrupts`; Windows the
  interface table (`GetIfTable2`) and the disks' performance counters
  (`IOCTL_DISK_PERFORMANCE`, with the queue depth); macOS the interface
  counters (`getifaddrs`). Timing each packet itself would need a capture
  on the interface, with privileges and a parser of foreign data; the
  counters, read with the cycle counter beside them, carry the same
  movement without either.
- **NTP**: with `--ntp HOSTS` the daemon asks up to four servers - their
  names or addresses separated by semicolons, no blanks
  (`--ntp "ntp.metas.ch;ntp11.metas.ch"`; quote it for a shell, where a
  semicolon ends the command) - each once at the start and then every 64
  seconds, one after the other. The difference between a stratum-1 clock
  and the virtual machine's own moves with the network's delay, the
  host's scheduling and the drift of the guest's clock; and with more
  than one server each has a path of its own, so what one server's clock
  differs from another's by moves as well. Each good answer goes into the
  additional input with its arrival time, and behind it this server's
  offset less the last offset of each other server that answers. None of
  it is authenticated - anyone on the path sees it and can delay
  packets - so it is never credited; the answer is checked as untrusted
  data (`ntp.h`), the low 32 bits of our transmit timestamp are random,
  so an off-path attacker cannot forge one, and the offsets are
  subtracted unsigned, so a hostile server cannot make the arithmetic
  overflow. (The offset is reckoned from the time the request was sent.
  Until 2026-12-23 it was reckoned from the timestamp in the request, and
  was therefore off by up to half a second - by half of those random
  bits.)
- **The kernel's pool**: with `--feed-kernel` a fresh conditioned block
  goes to the kernel every 60 seconds - on Linux with `RNDADDENTROPY`,
  crediting 256 of its 512 bits (it needs `CAP_SYS_ADMIN`; without it the
  daemon says so once and serves on); on macOS written to `/dev/random`,
  mixed in without credit; Windows offers no way.

### Credit, and the start check

The daemon credits each jitter sample with the min-entropy given by
`--credit`, in quarter bits: 4 (1 bit per 8-bit sample) by default. The
right value is what an SP 800-90B assessment on the target machine
supports (below), with a margin. At start the daemon checks the claim on
the machine it runs on: 100,000 raw samples, their Most Common Value
estimate (SP 800-90B 6.3.1) with its 99% bound must reach the credit, or
the daemon does not start. A quick check, not the assessment - but it
refuses a claim the machine plainly does not deliver. Being a bound from a
sample, it cannot confirm more than about 7.6 bits per sample even for
perfect random bytes, so `--credit` stops at 30.

The log has what the check measured, whether it passed or not:

```
start check: the most common of the 256 values came 8323 times in 100000 samples - that supports a credit of up to 14 quarter bits per sample on this machine; 4 are credited
```

and for a credit the machine does not carry, as an error, `... a credit of
up to 12 quarter bits per sample on this machine; 30 are claimed: not
starting`. The number is what this one run of the check would have let
through; it moves from run to run (on the build machine between 12 and
17), so it is no assessment - but it tells an administrator whose daemon
does not start which side of the line the machine is on, and by how
much.

### Fail closed

When the jitter source fails a health test, the daemon serves nothing:
every request is answered with status 1, the client returns
`ENT$_UNHEALTHY`, and a program must not go on as if it had random bytes.
Every 10 seconds the daemon runs the start-up test again; when it passes
and the DRBG has been reseeded from it, the daemon serves again and logs
it. A false alarm comes about once in a million windows of 512 samples -
the price of catching a broken source quickly.

## Assessing a machine

```
entropyd --raw 1000000 samples.bin     # one million raw jitter samples
build/ea samples.bin                   # our estimators (tools/ea.c)
```

`tools/ea.c` implements the seven estimators SP 800-90B applies to the
8-bit samples themselves (6.3.1 and 6.3.5 to 6.3.10): Most Common Value,
t-Tuple, Longest Repeated Substring, MultiMCW, Lag, MultiMMC and LZ78Y;
the result is the smallest. Not in it: the three estimators of the
samples' bits (Collision, Markov, Compression, 6.3.2 to 6.3.4) and the
restart tests (3.1.4). NIST's own tool (SP800-90B_EntropyAssessment,
`ea_non_iid samples.bin 8`) has them all, reads the same file, and is the
reference for a formal claim. Set
`--credit` to at most half of four times the result: with 2.1 bits per
sample, 4 (1 bit) leaves a factor of two.

Measured on the build machine of this tree (a virtual machine on an Intel
Xeon at 2.3 GHz, two cores, RDSEED present), 1,000,000 samples in 0.16 s:

| Estimator | bits per sample |
|---|---|
| Most Common Value | 2.220 |
| t-Tuple | 2.108 |
| Longest Repeated Substring | 2.654 |
| MultiMCW prediction | 2.226 |
| Lag prediction | 2.629 |
| MultiMMC prediction | 2.218 |
| LZ78Y prediction | 2.223 |
| **minimum** | **2.108** |

So the default credit of 1 bit is about half of what this machine gives;
a reseed takes 576 samples and about 0.1 ms.

## Zero Trust in the design

- **No single source is trusted.** The 512 bits of jitter of each reseed
  alone are twice the DRBG's security strength; RDSEED (the processor
  vendor's generator) only adds, so the pool stands if it is broken or
  lies. The operating system's generator, NTP and the counters are mixed
  in and never credited - if they are weak, they cost nothing; if they are
  good, they add.
- **Every input from outside is data, and checked where it enters**: the
  NTP answer (length, mode, version, leap indicator, stratum, our
  originate timestamp), a client's request (4 bytes, nothing to
  negotiate), the command line (a wrong option is a data error with exit
  status 2; its strings are taken only of printable ASCII and within
  their room, before they reach the system).
- **The socket's path** comes from the command line and the daemon may run
  as root: it never removes anything at that path that is not a socket,
  and it does not take over the socket of a daemon that runs.
- **Memory only from the zones**: the pool, the DRBG's state, the bytes it
  serves live in contexts of the crypto zone, reached only through the
  checked primitives, and are wiped when freed - also the buffer of the
  kernel feed, which is not on the stack.
- **A program error ends the process** with a stack dump; only data errors
  are handled (the library's README, "Program errors and data errors").

## The protocol

One request, one answer, then the connection closes (`src/proto.h`):

```
request  'E', 1, n (two bytes, big-endian, 1 .. 4096)
answer   status: 0 the n bytes follow, 1 serving nothing now, 2 not a request
```

The endpoint is a Unix domain socket - `/run/entropyd.sock` on Linux,
`/var/run/entropyd.sock` on macOS, open to every local user - and on
Windows the named pipe `\\.\pipe\entropyd`, open to authenticated users,
local only.

A client reads its answer in two parts, the status byte and then the
bytes, and closes. On Windows the daemon therefore waits, a second at
the most, until the client has closed before it disconnects the pipe:
`DisconnectNamedPipe` throws away what the other end has not read yet.
(Until 2026-12-23 it disconnected at once - and no request on Windows
got its bytes: `--get` said "the daemon gave no random bytes".)

**Who is at the other end of a pipe.** A named pipe belongs to whoever
makes it first. The daemon makes the first instance of its pipe and only
one, so while it runs nobody else has a pipe of that name; while it does
not, anybody can. A client on Windows that matters should therefore do
what the Open Office Online Server's does (its `src/win/winrnd.c`): open
the pipe as an anonymous client (`SECURITY_SQOS_PRESENT |
SECURITY_ANONYMOUS`), so that the pipe's server cannot impersonate it,
and ask only a pipe whose owner is the account the daemon runs under,
SYSTEM or the administrators. The daemon's own client (`--get`,
`entc_get`) opens the pipe anonymously and does not check the owner: it
is a tool for an administrator at a console.

## Using it from a program

```c
#include "entc.h"   /* with plat.h: plat_init() once */

static const $DESCRIPTOR(sock, "/run/entropyd.sock");
unsigned int st = entc_get(&sock, &seed64);   /* SS$_NORMAL, ENT$_UNHEALTHY,
                                                 ENT$_TIMEOUT, ENT$_SYSERR, ENT$_BADREQ */
```

Best use: 64 bytes to seed a Hash_DRBG of the program's own (`drbg.h`),
its own operating system's generator mixed into the additional input, a
reseed from the daemon now and then. The daemon serves anyone on the
machine; a program that asks it for every byte depends on it for every
byte. On a failure the output is zeroed - the program stops what needed
the bytes.

## Running

```
entropyd [--socket PATH] [--credit Q] [--rdseed | --no-rdseed] [--reseed-every N]
         [--ntp HOST[;HOST...] | --no-ntp] [--log-requests | --no-log-requests]
         [--feed-kernel]
entropyd --raw N FILE                  raw samples for the assessment
entropyd --get N [--socket PATH]       N bytes (1 .. 4096) from the daemon, as hex
```

### Where the configuration comes from

Three things, one laid over the other: what is built in (credit 4, RDSEED
used, a reseed before every request, the platform's endpoint, no NTP
server, requests not logged one by one); then **the settings the system
keeps for the daemon**; then the command line.

Only Windows has such settings: the values of the service's own key,
`HKLM\SYSTEM\CurrentControlSet\Services\entropyd\Parameters`, read **at
every start** of the program:

| Value | Type | As the option |
|---|---|---|
| `Credit` | DWORD, 1 to 30 | `--credit` |
| `Rdseed` | DWORD, 0 or 1 | `--no-rdseed`, `--rdseed` |
| `ReseedEvery` | DWORD, 1 to 65536 | `--reseed-every` |
| `NtpServer` | REG_SZ: one to four hosts, separated by semicolons | `--ntp` |
| `Pipe` | REG_SZ: the pipe's name | `--socket` |
| `LogRequests` | DWORD, 0 or 1 | `--log-requests`, `--no-log-requests` |

So a Windows service needs no command line, and a change in the registry
holds from the next start of the service (`Restart-Service entropyd`). A
number may also be written as a string of digits. Only administrators
and SYSTEM write below `Services`; a daemon that runs as LocalService
reads its settings and cannot change them. On Linux and macOS the unit
file and the property list have the command line.

The options that say what the default says - `--rdseed`, `--no-ntp`,
`--no-log-requests` - are for a command line that is to win over a
setting: a test at a console on a machine whose service is set
otherwise.

A setting or an option the daemon cannot take - a credit of 0, a text
where a number belongs, five servers, a name that is not printable
ASCII - is **not replaced by its default**: the daemon says which one it
was and what it may be, and does not start (exit status 2).

### What it logs

The log goes to standard error (systemd's journal, launchd's log file; a
console, a file or a pipe on Windows); on Windows, run as a service, to
the Application event log (source `entropyd`) - and so does what a
Windows process without a standard error has to say, which is a service
before it has reached the service control manager.

- At the start: every value in use and where it came from (`(default)`,
  `(registry)`, `(command line)`); what the start check measured, against
  the credit (above); `serving at` and the endpoint.
- Where it does not start: which check refused, with the numbers; or the
  call the system refused and the system's error number (`the endpoint
  \\.\pipe\entropyd could not be opened: CreateNamedPipeW: Windows error
  5: not starting (does another entropyd serve it?)`, `bind: errno 98`).
- While it serves: `first request served: 32 bytes - the client is
  process 4711` - a daemon that never writes this line has not been
  asked by anybody -; every hour in which there were requests, the
  counts; with `--log-requests` every request, served or refused, with
  the client's process id where the system tells it (Linux, Windows) -
  for finding out who asks, not for every day: any local user can make
  requests, and each would be a line; a health failure and the recovery;
  each NTP server's coming and going, with its stratum, its offset and
  its difference to the others.
- At the stop: requests served and their bytes, requests refused,
  reseeds, health failures.

`--get` says why it has no bytes: at which endpoint it asked, and that
the daemon serves nothing now, refused the request, did not answer in
five seconds - or the call the system refused (`connect: errno 2`,
`CreateFileW: Windows error 2`: no daemon there).

### As a service

**A Windows service** is "starting" until the daemon has measured the
machine and opened its pipe, and "running" from then on. One that does
not get there ends with an error number of its own (`sc query entropyd`,
`SERVICE_EXIT_CODE`; the System event log):

| Service-specific error | The daemon did not start because |
|---|---|
| 1 | the start check measured less entropy than the credit claims |
| 2 | the jitter source failed its start-up test |
| 3 | the system refused a call: the pipe could not be opened |
| 4 | a setting or the command line makes no sense |
| 5 | anything else |

The Application event log has the reason in words. Its events have the
number 1; for the Event Viewer to show their text and not Windows' own
text for that number ("Incorrect function."), the source needs a message
file whose message 1 is `%1` - the Open Office Online Server's
installation registers its `wopisvc.exe` as that. Without one, the
daemon's line is in the event all the same, under *Details*.

- **Linux**: `make install` puts the daemon into `/usr/local/sbin` and
  `service/entropyd.service` into systemd: early in the boot, before
  `sysinit.target`, with `--feed-kernel`, root with `CAP_SYS_ADMIN` only and
  the rest of systemd's sandbox (the unit says what to change without the
  feed). Then `systemctl daemon-reload && systemctl enable --now entropyd`.
- **macOS**: `make install` puts `service/ch.bruli.entropyd.plist` into
  `/Library/LaunchDaemons`; then
  `launchctl bootstrap system /Library/LaunchDaemons/ch.bruli.entropyd.plist`.
- **Windows, with the Open Office Online Server**: its package carries
  `entropyd.exe` (its solution builds this project too) and installs it
  as the service `entropyd` under `NT AUTHORITY\LocalService`, without a
  command line, with the settings above as fields of its dialogs - all
  but `--feed-kernel`, which Windows has no way for - written into the
  service's key (the server's README, "The random number service"). That
  server takes its random numbers from the daemon. A service `entropyd`
  that is there already, installed as follows, is left alone by that
  package.
- **Windows, by hand**: build `Base.sln` (projects/entropyd.vcxproj), copy
  `entropyd.exe` to `C:\Program Files\entropyd\`, then, as administrator:

  ```
  sc.exe create entropyd binPath= "C:\Program Files\entropyd\entropyd.exe" start= auto obj= "NT AUTHORITY\LocalService"
  sc.exe description entropyd "Random number source (CPU jitter, SP 800-90A/B)"
  reg.exe add HKLM\SYSTEM\CurrentControlSet\Services\entropyd\Parameters /v Credit /t REG_DWORD /d 4
  sc.exe start entropyd
  ```

  The second-to-last line is a setting (above); none is needed.

  Started from a console, the same program runs in the foreground and
  stops on Ctrl+C.

## Building and checking

```
make            build/entropyd and build/ea
make check      check-syms, then the daemon with the sanitizers and
                entd_test against it, then ../test's whole check
make install    the daemon and its service file
```

- `check-syms`: the daemon's sources call nothing of the C library but
  the base library's few and the system calls `calls.txt` lists, each
  with its reason (gcc and clang, -O2 and -O0);
- `entd_test` (94 checks; 92 where it cannot bind NTP's port): the
  protocol and every malformed request; NTP with crafted answers - a good
  one with its stratum and offset, each check failing on its own; the
  pool - bytes, reseeds as configured, a credit the machine cannot
  deliver refused, and what the start check saw handed out either way;
  the program errors; the program itself - started on a socket of its own
  with the kernel feed and every request logged, asked for bytes through
  the client, sent malformed requests, a second daemon on the same socket
  refused, a file at the socket's path left alone, stopped with SIGTERM
  and its socket removed; **its log** - the values in use and where each
  came from, the start check's numbers (also for a credit that is
  refused), the endpoint, the first request and each one after it with
  the client's process id, the refused ones, the call the system refused
  where the endpoint cannot be opened or no daemon answers, the counts at
  the stop; **two NTP servers** at 127.0.0.1 and 127.0.0.2, ten and ten
  and a half seconds ahead, each asked at the start, with their offsets
  and their difference in the log (as root on Linux: NTP's port is a
  privileged one - elsewhere the two checks are left out, and a line says
  so); the lists of servers that are refused (five, an empty name, a
  blank); the command line's data errors; `--raw`; at the end, every
  context freed;
- `../test`: `rng_test` (227 checks: Hash_DRBG against NIST's 180 ACVP
  vectors, the health tests' cutoffs against SP 800-90B's table, a stuck
  and a biased source caught, the noise source and RDSEED), and the
  coding standards' checks, which take in `entropyd/src`.

## Status

- **Linux**: built and tested (gcc; clang for the symbol check), the
  kernel feed included (as root). The NTP exchange is tested with crafted
  answers and against two servers of the test's own on the loopback
  addresses; this build machine has no outbound NTP, so an exchange with
  a real time server has not run here.
- **macOS**: the macOS branches of `plat_posix.c` (`getentropy`,
  `getifaddrs`, `/dev/random`) are written but not yet compiled: there is
  no macOS here.
- **Windows**: `plat_win.c` (the named pipe with its security descriptor,
  `BCryptGenRandom`, the service control manager, the event log, the
  registry, the counters) compiles and links in Visual Studio 2022
  (`Base.sln`, Release x64), and runs on Windows Server 2025 as the
  Open Office Online Server's package installs it. On 2026-12-23, at a
  console, the daemon started, served, and asked an NTP server, and
  `--raw` wrote its samples; `--get` got no bytes and the service ended
  at its start. The first was the pipe disconnected too early (fixed,
  above); for the second the daemon now logs what it measured and which
  call was refused, reports "running" only when it serves, and ends with
  an error number that says why. With these changes (the server's
  1.0.1830, 2026-12-24) the project's owner saw the service start and
  serve, the server take its random numbers from the daemon, `--get`
  return bytes, and the settings of the earlier builds moved to the
  service's key. What had ended the service at its start is not known:
  the build that says why started. Since then the daemon is tested on
  Windows with every sprint, by the project's owner on his live system,
  as the service the package installs. Before a build goes there, its
  Windows code gets the type check of a compiler that targets Windows;
  `entd_test`, the daemon's own test program, is a POSIX program and
  tests the daemon on Linux.
- The systemd unit passes `systemd-analyze verify`; it has not run under
  systemd here, nor the launchd job under launchd.
- The daemon's path after a health failure (status 1 to every request,
  the retry after 10 seconds) is not exercised by a test: a healthy
  source cannot be made to fail from outside, and the product has no
  hook to fake it. The health tests themselves are tested with a stuck
  and a biased source (`rng_test`).
- `tools/ea.c` agrees with the expected results on data of known
  entropy (uniform bytes about 7.7 to 7.9 bits, a random walk 0.4, a
  period of 7 zero); a comparison with NIST's tool on the same files is
  still to do.

## Zero Trust: why everything here is our own

We implement everything ourselves, because:

- **we do not trust third-party code;**
- **we manage the memory ourselves** - vmsrt's zones and descriptors, no
  allocator or buffer handling of someone else's;
- **we use designs meant to work for years, not months;**
- **we write all code in C**, to keep full control over the application,
  with no dependency on libraries whose designers' and implementers'
  skills we cannot know.

So, writing code, we follow a principle of networks: **Zero Trust.**

## Secure by design

We write code **secure by design** - not by the rule "we do not fix it,
as long as nobody has found a leak". Others write code and wait for the
security CVE; we design the software so that it does not come. Security
starts at the first line of code: what is not designed in then cannot be
fixed in later.
