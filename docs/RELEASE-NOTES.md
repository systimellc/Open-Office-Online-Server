# Open Office Online Server – Release Notes

What each release brings, the newest first. More:
[README](../README.md), [INSTALL.md](INSTALL.md), [SECURITY.md](SECURITY.md).

**Newest build: 1.0.2030 of 30 December 2026.** One answer of release
1's programs has changed: **`/hosting/heartbeats.ashx` says `true` or
`false`, both with HTTP 200** (before: `OK` or `UNHEALTHY`), `false`
also on a farm's node without quorum; a load balancer's check looks
for `true` ([INSTALL.md](INSTALL.md#6-a-farm-of-several-servers)). The log says
how a document was opened: by a warm worker or not.

## 1.0.1940 – 28 December 2026 – release 1

**Release 1, the first release of version 1.0**; its release candidate
was 1.0.1840 of 24 December. **All tests on Windows are done:** the
project's owner tests every sprint on a live system, Windows Server 2025
with SharePoint Server Subscription Edition and 2019 on premises.
Viewing, editing, co-authoring and OneNote pass, a farm of several
servers ran, entropyd gives the server its random numbers, and the
editor passed on a phone and against PowerPoint. On Linux the tests pass
(daemon 94, unit 550, end-to-end 1054 checks). Reports from other farms: GitHub issues.

**Connecting SharePoint**, in its Management Shell (`-ServerName`: the
name in the server's certificate; [HOSTS.md](HOSTS.md)):

```powershell
New-SPWOPIBinding -ServerName oos.contoso.com
Set-SPWOPIZone -Zone "internal-https"
```

### Since the release candidate

- **Licence: GPL-3.0-only**; the VMSRT run-time alone stays
  LGPL-2.1-or-later.
- **Three program mistakes that went unnoticed end the process now**
  (UTF-16 made in the string its text lies in, an oversized crypto
  context, a health-test sample over 8 bits); a fault report whose
  output hangs ends it after ten seconds.
- **VMSRT** uses no text routine of the C runtime, and **examines free
  and parked blocks before it uses them**: links and sizes an overflow
  wrote over are refused. An array descriptor has up to 255
  dimensions, as on OpenVMS (was 31).

### New and fixed in 1.0.1800 to 1.0.1840

- **Random number service `entropyd`**, a service of its own under
  LocalService: CPU timing jitter, health-tested (NIST SP 800-90B),
  served by a Hash_DRBG (SP 800-90A). **The server takes its random
  numbers from it**, and from Windows' generator whenever the daemon
  gives none; the log says which.
- **Up to four NTP servers** (outbound UDP 123): mixed in, never
  credited as entropy.
- **OneNote fonts:** an installed font is found under every spelling of
  its name; a font nobody has is drawn with one of its family.
- **Fixed:** `entropyd --get` returned no bytes on Windows; a client
  that opened and closed the pipe at once could block it; OneNote drew
  an installed font as a fallback font.
- **Secured:** the server asks only a pipe of LocalService, SYSTEM or
  the administrators; a daemon setting that makes no sense stops the
  daemon.
