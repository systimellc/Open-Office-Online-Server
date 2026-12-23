# Open Office Online Server – Release Notes

What each release brings, on a page; the newest first. The details are in
the [README](../README.md) and in [SECURITY.md](SECURITY.md).

## 1.0.1840 – 24 December 2026

Covers builds 1.0.1800 to 1.0.1840. (1.0.1840 itself adds these notes to
the source tree; its programs are those of 1.0.1830.)

**Status: release candidate.** The tests pass on Linux (entropy daemon 94,
unit 541, end-to-end 1054 checks). The Windows parts of 1.0.1820 and
1.0.1830 are compiled for Windows and not yet confirmed there – nor is the
reason the entropyd service ended at its start on the first test machine,
which this build logs.

### New

- **Random number service `entropyd`** (1.0.1800), a service of its own
  under LocalService: CPU timing jitter, health-tested (NIST SP 800-90B),
  served by a Hash_DRBG (SP 800-90A).
- **The server takes its random numbers from it** (1.0.1830), and from
  Windows' generator whenever the daemon gives none. The log says which at
  every start and at every change.
- **Up to four NTP servers** for the daemon (1.0.1830), separated by
  semicolons. Their offsets and the differences between them are mixed in,
  never credited as entropy.
- **OneNote fonts** (1.0.1810, 1.0.1820): an installed font is found under
  every spelling of its name; a font nobody has is drawn with one of its
  family, as OneNote for Windows does.

### Changed

- entropyd reads its settings **at every start** from
  `HKLM\SYSTEM\CurrentControlSet\Services\entropyd\Parameters`; the service
  has no command line. Change a value, restart the service.
- entropyd logs its values and their origin, what the start check
  measured, a failing call with Windows' error number, the first request
  and an hourly count – every request when `LogRequests` is 1.
- The service is "starting" until it serves, and ends with an error number
  that says why it did not (1 start check, 2 start-up test, 3 pipe, 4
  setting). Its events show their text in the Event Viewer.

### Fixed

- `entropyd --get` returned no bytes on Windows.
- A client that opened and closed the pipe at once could block the daemon.
- The NTP offset in the log was wrong by up to half a second.
- OneNote text in a locally installed font was drawn in a fallback font.

### Security

- The server asks only a pipe owned by LocalService, SYSTEM or the
  administrators, as an anonymous client: a program that takes the pipe's
  name while the daemon is down gets nothing.
- A daemon setting that makes no sense is never replaced by a default: the
  daemon does not start.

### Upgrading

- Settings of 1.0.1800 to 1.0.1820 (`EntropydCredit` and others) are moved
  automatically. New installer setting: `ENTROPYDLOGREQUESTS`. Time servers
  need outbound UDP 123.
- If entropyd does not start, the server runs on Windows' generator and
  warns; `sc query entropyd` and the Application log say why.
