# Open Office Online Server – Release Notes

What each release brings, on a page; the newest first. Details:
[README](../README.md) and [SECURITY.md](SECURITY.md).

## 1.0.1940 – 28 December 2026 – release 1

**Release 1, the first release of version 1.0**; its release candidate
was 1.0.1840 of 24 December. **All tests on Windows are done:** the
project's owner tests every sprint on a live system, Windows Server 2025
with SharePoint Server Subscription Edition and 2019 on premises.
Viewing, editing, co-authoring and OneNote pass, a farm of several
servers ran, entropyd gives the server its random numbers, and the
editor passed on a phone and against PowerPoint. On Linux the tests pass
(daemon 94, unit 550, end-to-end 1054 checks). Reports from other farms:
GitHub issues ([what a report needs](../README.md#release-1)).

**Connecting SharePoint**, in the SharePoint Management Shell
(`-ServerName` is the name in the server's certificate; more in
[HOSTS.md](HOSTS.md)):

```powershell
New-SPWOPIBinding -ServerName oos.contoso.com
Set-SPWOPIZone -Zone "internal-https"
```

### Since the release candidate

- **Licence: GPL-3.0-only**; the VMSRT run-time alone stays
  LGPL-2.1-or-later.
- **Three program mistakes that went unnoticed end the process now:**
  UTF-16 made in the string its text lies in, an oversized crypto
  context, a health-test sample over 8 bits.
- **A fault report whose output hangs** ends the process after ten
  seconds.
- **VMSRT formats and writes its own text:** no text routine of the C
  runtime in it.
- **VMSRT examines free and parked blocks before it uses them** (place
  and keyed sum): links and sizes an overflow wrote over are refused.
  An array descriptor has up to 255 dimensions, as on OpenVMS (was 31).

### New in 1.0.1800 to 1.0.1840

- **Random number service `entropyd`**, a service of its own under
  LocalService: CPU timing jitter, health-tested (NIST SP 800-90B),
  served by a Hash_DRBG (SP 800-90A).
- **The server takes its random numbers from it**, and from Windows'
  generator whenever the daemon gives none; the log says which.
- **Up to four NTP servers** (outbound UDP 123): mixed in, never
  credited as entropy.
- **OneNote fonts:** an installed font is found under every spelling of
  its name; a font nobody has is drawn with one of its family.

### Fixed and secured

- `entropyd --get` returned no bytes on Windows; a client that opened
  and closed the pipe at once could block the daemon.
- OneNote text in a locally installed font was drawn in a fallback font.
- The server asks only a pipe of LocalService, SYSTEM or the
  administrators.
- A daemon setting that makes no sense gets no default: the daemon does
  not start.
