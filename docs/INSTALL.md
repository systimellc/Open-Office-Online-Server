# Installing Open Office Online Server

How to install the server - one server, or a farm of several - from the
first prerequisite to the first document. Written for build 1.0.2000 and
later, for an administrator who has installed Microsoft's Office Online
Server before, and for one who has not.

The [README](../README.md) has the depth behind every step and is named
where it has more. Connecting SharePoint, Exchange and Skype for
Business is in [HOSTS.md](HOSTS.md).

1. [What you need](#1-what-you-need)
2. [Where the installer comes from](#2-where-the-installer-comes-from)
3. [One server: the wizard, page by page](#3-one-server-the-wizard-page-by-page)
4. [The random number service: every setting](#4-the-random-number-service-every-setting)
5. [After the installation](#5-after-the-installation)
6. [A farm of several servers](#6-a-farm-of-several-servers)
7. [How a farm works: votes, quorum, state transitions](#7-how-a-farm-works-votes-quorum-state-transitions)
8. [What is different from Microsoft's Office Online Server](#8-what-is-different-from-microsofts-office-online-server)
9. [When the installation fails](#9-when-the-installation-fails)

## 1. What you need

On every server:

| | What | Why, and what goes wrong without it |
|---|---|---|
| Windows | **Windows Server 2025, Desktop Experience, x64** | Server Core is not supported: LibreOffice's DLLs do not load without the desktop components |
| LibreOffice | **64-bit, installed for all users**, in the folder its installer proposes | It converts and edits the documents. Setup finds it through LibreOffice's own registry entry. No Java runtime is needed |
| A name | A DNS name under which browsers and hosts reach the server, `oos.contoso.com` | It is the server's address in every page and in the discovery document the hosts read. For a farm it is the name of the load balancer's address, the same on every server |
| A certificate | A TLS certificate for that name, with its private key, in *Local Computer \ Personal* (`LocalMachine\My`), from an authority the hosts and the browsers trust | Without one, setup makes a self-signed certificate - good for a first look, and then every host and every browser has to be given it ([README](../README.md#the-self-signed-certificate)). A farm needs a certificate of yours: the self-signed one is made on one computer, and its key cannot be exported |
| Rights | An account that is a local administrator | The wizard asks for administrator rights once |
| Network in | TCP 443 (or the port you choose) from the browsers - or the reverse proxy in front - and from the hosts | Setup opens the port in Windows Firewall; a firewall between the zones is yours |
| Network out | TCP 443 to the hosts (SharePoint, Exchange) | The server fetches and saves the documents there |
| Time | A clock that is right | Access tokens and signatures carry times |

Only for some installations:

| | What | When |
|---|---|---|
| A second LibreOffice, 25.2.7, unpacked beside the first | [README, "Workbooks on Windows"](../README.md#workbooks-on-windows) | Workbooks are to be **edited** and the installed LibreOffice is 25.8 or later, which draws no workbook in the editor |
| UDP 123 out to time servers | page 8 of the wizard | Time servers are named for the random number service |
| TCP 809 between the servers | [section 6](#6-a-farm-of-several-servers) | A farm |
| A load balancer that keeps a user on one server and can read a health check's answer | [section 6](#6-a-farm-of-several-servers) | A farm |
| Three servers | [section 7](#7-how-a-farm-works-votes-quorum-state-transitions) | A farm that survives the loss of one |

**Not needed:** a domain. The server may be a member of a workgroup, in
a network zone of its own
([README, "Network zones"](../README.md#network-zones)), and so may
every server of a farm. A farm of Office Online Server needs its
servers in a domain
([section 8](#8-what-is-different-from-microsofts-office-online-server)).

Find the certificate's thumbprint before you start - the wizard asks
for it:

```powershell
Get-ChildItem Cert:\LocalMachine\My |
    Format-List Subject, DnsNameList, NotAfter, HasPrivateKey, Thumbprint
```

## 2. Where the installer comes from

The source, and what is published of it, is at

**<https://github.com/systimellc/Open-Office-Online-Server>**

The installer is **one file, `OpenOfficeOnlineServer.exe`**: the
wizard, with the Windows Installer package `WopiServerSetup.msi` inside
it. Take it from the repository's releases
(<https://github.com/systimellc/Open-Office-Online-Server/releases>),
or build it from the source
([README, "Building the installer"](../README.md#building-the-installer)).

**Check the file before you run it.** The programs, the package and the
wizard are signed
([README, "Code signing"](../README.md#code-signing)). The signer's
certificate is named in the source by its SHA-256 fingerprint
(`base\tools\Sign-WopiFiles.ps1`, `$DefaultCertificateHash`):

```powershell
$s = Get-AuthenticodeSignature .\OpenOfficeOnlineServer.exe
$s.Status                    # Valid, where this computer trusts the issuer
$h = [Security.Cryptography.SHA256]::Create()
$d = $h.ComputeHash($s.SignerCertificate.RawData)
[BitConverter]::ToString($d) -replace '-'
# 959FC2B0E627CE84011B30BBCC10C003781112BD16A3F312CA2FBC676FC3E26C
```

A file without a signature, or with another signer, is not the
project's.

## 3. One server: the wizard, page by page

Start `OpenOfficeOnlineServer.exe`. It asks for administrator rights,
then leads through eleven pages with **Back** and **Next**. Three rules
hold on every page:

- **A field left empty keeps what is set** - on an update - **or takes
  the default** - on a first installation. On an update every field
  shows the current value, so Next, Next, Install changes nothing.
- **A checkbox is always written**, ticked or not: clearing one on an
  update turns the feature off.
- **Lists are separated by semicolons** - not by blanks, which can be
  part of an entry (*Times New Roman*), and not by commas.

The wizard checks nothing but that a number field holds digits. A value
that cannot be used stops the installation later, with its reason in
`install.log` ([section 9](#9-when-the-installation-fails)).

The second column is the property of the package: the name to use with
`msiexec` instead of the wizard
([Without the wizard](#without-the-wizard)).

### Page 0 - Open Office Online Server

Nothing to enter. **Extract package...** saves `WopiServerSetup.msi`
for Endpoint Configuration Manager or a script.

### Page 1 - Server addresses

*How browsers and hosts reach this server.*

| Field | Property | What it means | Empty |
|---|---|---|---|
| External URL | `EXTERNALURL` | The address users and hosts reach this server at: `https://` and the name, no path - `https://oos.contoso.com`. It is written into every page and into the discovery document, so it must be the name the certificate carries. In a farm: the farm's name, the same on every server | `https://` and this computer's DNS name |
| Internal URL (optional) | `INTERNALURL` | A second address, for hosts in the internal network that reach the server under another name (SharePoint's zone `internal-https`). The certificate must carry this name too. `none` removes it | no second address |
| HTTPS port | `PORT` | The TCP port the server listens on, 1 to 65535 | 443 |

### Page 2 - WOPI hosts

*Which hosts may open documents here.*

| Field | Property | What it means | Empty |
|---|---|---|---|
| Allowed WOPI hosts | `ALLOWEDHOSTS` | The domains of the hosts that may open documents here - SharePoint, Exchange, Skype for Business -, each with its subdomains: `contoso.com;fabrikam.net`. The server fetches documents from these and from nowhere else; a host that is not listed is refused | this computer's DNS domain |
| Online Viewer hosts (optional) | `ONLINEVIEWERHOSTS` | The web and file servers whose documents may be opened by their address, without a host (the Online Viewers, as Office Online Server has them): `contoso.com;fileserver01`. `none` turns them off again | off |
| Allow documents from http:// addresses | `VIEWERHTTP` | The Online Viewers also fetch from plain `http://` addresses, unencrypted | not ticked |

### Page 3 - Certificate

*The TLS certificate for HTTPS. Empty makes a self-signed one.*

| Field | Property | What it means | Empty |
|---|---|---|---|
| Certificate thumbprint | `CERTHASH` | The thumbprint - 40 hexadecimal digits, blanks may stay as they were copied - of the certificate in `LocalMachine\My` ([section 1](#1-what-you-need)). Setup binds it for the name of the External URL (and of the Internal URL) | on a first installation: a self-signed certificate, RSA 4096, two years |
| Certificate host | `CERTHOST` | **Leave it empty.** Setup records here for which name it bound the certificate, so that an uninstallation can remove the binding | - |

The certificate is bound **by name** (an SNI binding): whoever connects
has to name the server in the TLS handshake - a browser does, a reverse
proxy and a load balancer's health check have to be told
([README, "Network zones"](../README.md#network-zones)).

### Page 4 - Features

*What this server offers.* All off on a first installation except the
reading view: a new server shows documents and edits nothing.

| Field | Property | What it means | First installation |
|---|---|---|---|
| Allow editing documents in the browser | `EDITING` | Documents of the formats that can be saved - `.docx`, `.docm`, `.odt`, `.xlsx`, `.ods`, `.pptx`, `.odp` - can be edited in the browser; everything else stays view-only. Read "Known limitations" in [SECURITY.md](SECURITY.md) first | off |
| Allow Skype for Business presentations | `BROADCAST` | PowerPoint's present and attend actions: the slides shown to the attendees of a meeting | off |
| Show OneNote notebooks (read-only) | `ONENOTE` | OneNote is announced to the hosts and notebooks are shown | off |
| Edit the text of OneNote notebooks (test) | `ONENOTEEDIT` | Text changed in the view is saved. Needs the two boxes above | off |
| Reading-view documents at once | `READING` | How many documents may be open in the reading view at once, 0 to 256, each with a LibreOffice of its own; beyond that a document is shown as a PDF. 0 turns the reading view off | 16 |

**A host reads what the server offers once, when it is connected.**
After ticking or clearing one of the first four boxes on a server
SharePoint is bound to already, bind it again
([HOSTS.md](HOSTS.md)).

### Page 5 - LibreOffice and fonts

*Where LibreOffice and extra fonts are.*

| Field | Property | What it means | Empty |
|---|---|---|---|
| LibreOffice program dir | `LODIR` | The `program` folder of LibreOffice, `C:\Program Files\LibreOffice\program` | found through LibreOffice's registry entry |
| LibreOffice for workbooks (optional) | `WORKBOOKLODIR` | The `program` folder of a second LibreOffice that edits workbooks and shows presentations, where the first draws none - LibreOffice 25.8 and later on Windows ([section 1](#1-what-you-need)) | none |
| Extra fonts directory (optional) | `FONTSDIR` | A folder of font files every worker gets; setup also adds them to the fonts of Windows. Documents look as their authors meant them only with their fonts ([README, "Fonts"](../README.md#fonts)). Only administrators may be able to write to it | `fonts` in the data folder |
| Font aliases (optional) | `FONTALIASES` | Fonts that are drawn with other fonts, as `From=To`: `Helvetica=Arial;Calibri=Carlito` | none |

### Page 6 - Limits and logging

*Resource limits and the log files.*

| Field | Property | What it means | Empty |
|---|---|---|---|
| Largest document (MB) | `MAXFILEMB` | Larger documents are refused | 100 |
| Most sessions at once | `MAXSESSIONS` | Open documents; the Online Viewers have a quarter of them | 500 |
| Edit worker memory (MB) | `EDITMEM` | The memory limit of the LibreOffice that holds one document for a whole editing session; when it is reached, the session ends | 2048 |
| Reply time of an edit worker (s) | `EDITTIMEOUT` | The longest wait for one reply of an edit worker (three times as long for loading); a worker that misses it is ended, and its session with it | 60 |
| Log folder | `LOGDIR` | A folder **for the logs alone**, written in full (`D:\Logs\OOS`). It gets the access rights of the data folder **in place of** its own - do not name a folder that holds anything else | `logs` in the data folder |
| Days of rotated logs to keep | `LOGRETENTIONDAYS` | How many days the log of an earlier day is kept, 0 to 3650; 0 keeps them all | 30 |

### Page 7 - Sandbox and start page

*How tightly the document worker is confined.* The worker is the
program that reads the documents - the one a prepared document could
attack. **Keep the three boxes ticked**: with one cleared, every start
of the service writes a warning that names what was given up.

| Field | Property | What it means | First installation |
|---|---|---|---|
| Run the worker at low integrity | `LOWIL` | The worker runs at low integrity | ticked |
| Apply process mitigations | `MITIGATIONS` | Windows' process mitigation policies are applied to the worker | ticked |
| Restrict the worker token | `SIDS` | The worker reaches its own job folder and what every local user may read - not the log, other jobs, the proof keys or other workers | ticked |
| Start-page reservations | `STARTURLS` | **Leave it empty.** Setup records here which start-page addresses it reserved, so that it can release them again | - |

### Page 8 - Random numbers

*The entropy daemon (entropyd), installed as a service of its own.*
Six fields, and the page where a wrong value is most likely to stop an
installation. **On a first installation, change nothing here.**
[Section 4](#4-the-random-number-service-every-setting) explains every
field.

| Field | Property | In one line | Empty |
|---|---|---|---|
| Entropy credited per jitter sample (quarter bits) | `ENTROPYDCREDIT` | 1 to 30; what this computer's processor is claimed to deliver | 4 |
| Mix in the processor's RDSEED | `ENTROPYDRDSEED` | a checkbox; it only adds | ticked |
| Requests between two reseeds | `ENTROPYDRESEED` | 1 to 65536 | 1 |
| Log every request to the daemon | `ENTROPYDLOGREQUESTS` | a checkbox; an event for every request | not ticked |
| NTP servers | `ENTROPYDNTP` | up to four, single semicolons, no blanks | none |
| Pipe name | `ENTROPYDPIPE` | the name alone, no path | `entropyd` |

### Page 9 - Ready to install

**Install** starts the package. It copies the programs to
`C:\Program Files\Systime\Open Office Online Server` and runs
`wopisvc install` with the settings, which

1. writes the configuration to
   `HKLM\SOFTWARE\Systime\Open Office Online Server` - and stops here,
   before anything else is made, at a value that is not of its kind: a
   port of 0, a thumbprint of 39 digits, a credit of 31,
2. makes the service `OpenOfficeOnlineServer` under an account of its
   own, `NT SERVICE\OpenOfficeOnlineServer`,
3. makes the data folder
   `%ProgramData%\Systime\Open Office Online Server`,
4. registers the event source, reserves the server's addresses, opens
   the port in Windows Firewall and blocks the document worker's way
   out,
5. binds the certificate for the server's names - or makes the
   self-signed one first; a thumbprint that names no certificate with
   a private key in the computer's store stops it here,
6. makes the two proof keys with which the server signs its calls to
   the hosts, and starts the service,
7. makes the random number service `entropyd` and starts it - the one
   step that cannot fail the installation.

Every step is a line of `install.log` in the data folder.

### Page 10 - Installing

| The page says | What it means |
|---|---|
| *Open Office Online Server is installed.* | Go on with [section 5](#5-after-the-installation) |
| *... A restart is needed to finish.* | Installed; restart the server |
| *The install did not finish (code ...)* with two paths | A step failed: [section 9](#9-when-the-installation-fails) |
| *The install was not started.* | The wizard could not run the package: the temporary folder, memory, or settings too long for one command line |

### Without the wizard

Every field is a property of the package, so a script needs no wizard:

```
msiexec /i WopiServerSetup.msi /qn ^
    EXTERNALURL=https://oos.contoso.com ALLOWEDHOSTS=contoso.com ^
    CERTHASH=<thumbprint> EDITING=1
```

A value with blanks goes in double quotes. A checkbox is `1` or `0`.
`OpenOfficeOnlineServer.exe /?` lists every property with its meaning.

## 4. The random number service: every setting

**What it is.** The server needs random numbers nobody can guess: for
the ids of sessions, of locks and of requests. The package installs a
small service of its own for them, **entropyd**. It measures how long
the processor takes for the same piece of work, again and again: the
time differs each time by an amount no one can predict - the
processor's *timing jitter*. Each measurement is a **sample**, one
byte. The service tests the samples, and seeds a generator from them
that gives the random bytes
([README](../README.md#the-random-number-service-entropyd)).

**What can go wrong, and how badly.** Two different things:

| | What happens | How you see it |
|---|---|---|
| A value the daemon cannot take at all - outside its range, a word where a number belongs, five time servers | **The installation stops**, before a service is made | *The install did not finish*; `install.log` ends with `invalid --entropyd-...` and the value, then `install FAILED` |
| A value in range that this computer cannot carry - a credit higher than its processor's jitter gives | The installation finishes. **The daemon does not start**, and the server takes its random numbers from Windows instead - it works | `install.log`: `WARNING: the random number service entropyd did not start: ...`; the server's log says where its random numbers come from |

The defaults avoid both. A field left empty takes the default on a
first installation and keeps the current value on an update.

### Entropy credited per jitter sample (quarter bits)

Property `ENTROPYDCREDIT`, registry value `Credit`. **1 to 30. Default
4.**

How much unpredictability you claim for one sample, counted in quarter
bits: **4 is one bit**, 8 is two bits, 2 is half a bit. The daemon
gathers samples until what they are credited with is enough to seed
its generator; with a higher credit it needs fewer samples and is
faster, and it promises more about this computer's processor.

The daemon does not take the claim on trust. **At every start it
measures this computer** - 100,000 samples - **and does not start if it
finds less than the credit claims.** Its event in the Application log
says what it found:

```
start check: the most common of the 256 values came 8323 times in 100000 samples - that supports a credit of up to 14 quarter bits per sample on this machine; 4 are credited
```

| You enter | What happens |
|---|---|
| nothing | 4, one bit: about half of what the virtual machine this was built on delivers |
| a number from 1 to 30 that the computer carries | the daemon starts with it |
| a number from 1 to 30 that the computer does not carry | installed; the daemon does not start (service-specific error 1 or 2). Its event names the credit that would hold: `... supports a credit of up to 12 quarter bits per sample on this machine; 30 are claimed: not starting` |
| 0, 31 or more | **the installation stops**: `invalid --entropyd-credit (the quarter bits of entropy credited to a jitter sample, 1 to 30)` |

**What to enter: nothing.** Raise it only after you have measured the
computer (`base\entropyd\README.md`, "Assessing a machine"), and then
to **at most half** of what was measured. The number the start check
prints moves from start to start and is no measurement: it says on
which side of the line the computer is. If a daemon does not start at
4 - a virtual machine with a coarse timer -, set the credit to the
number its event names or less, and start the service.

### Mix in the processor's RDSEED

Property `ENTROPYDRDSEED`, registry value `Rdseed`. **A checkbox,
ticked by default.**

Many processors have a random number generator of their own, RDSEED.
Ticked, its output is mixed in where the processor has one. It **only
adds**: what the daemon credits is the jitter alone, so a generator in
the processor that were weak would cost nothing. Clear the box if your
rules allow no part of a processor vendor's generator in a key. A
checkbox cannot stop the installation; with `msiexec`, any value but
`1` or `0` does.

### Requests between two reseeds

Property `ENTROPYDRESEED`, registry value `ReseedEvery`. **1 to 65536.
Default 1.**

How often the daemon seeds its generator anew from fresh jitter. With
**1** it does so before every request: even somebody who had learned
the generator's state could not tell the next answer - *prediction
resistance*. A higher number answers many requests faster and gives
that up for the requests in between.

| You enter | What happens |
|---|---|
| nothing | 1 |
| 1 to 65536 | taken |
| 0, more than 65536 | **the installation stops**: `invalid --entropyd-reseed-every (the requests between two reseeds, 1 to 65536)` |

**What to enter: nothing.** The server asks for a few random bytes per
session, and a reseed takes a fraction of a millisecond.

### Log every request to the daemon

Property `ENTROPYDLOGREQUESTS`, registry value `LogRequests`. **A
checkbox, not ticked by default.**

Ticked, every request for random bytes becomes an event of the
Application log, with the process id of the program that asked - the
way to find out who uses the daemon. Not for every day: each request
is an event. Not ticked, the log has the first request served and a
count for every hour with requests.

### NTP servers

Property `ENTROPYDNTP`, registry value `NtpServer`. **Optional, up to
four. Default: none.**

Time servers the daemon asks every 64 seconds. What each one's clock
differs from this computer's by, and from the other servers' clocks, at
the moment its answer arrives is something nobody outside sees
exactly; it is **mixed in and never credited** - an NTP answer crosses
the network unsigned. So time servers can only add, and the page may
stay empty. Where you name some: the best clocks you can reach
(stratum 1), and UDP 123 open from the server to each.

**The way the list is written is strict, and a list that breaks it
stops the installation:**

| Rule | Right | Stops the installation |
|---|---|---|
| names or addresses, separated by **single semicolons** | `ntp.metas.ch;ntp11.metas.ch` | `ntp.metas.ch, ntp11.metas.ch` (comma) |
| **no blanks** anywhere | `ntp1.contoso.com;ntp2.contoso.com` | `ntp1.contoso.com; ntp2.contoso.com` |
| one to four | four servers | a fifth |
| nothing before or after the last name | `10.1.2.3` | `10.1.2.3;` and `a;;b` |
| letters, digits, full stops, hyphens, colons only; 255 characters in all | `2001:db8::123` | `ntp://ntp.contoso.com`, `ntp.contoso.com/` |

`none` - the word - removes the servers that are set. The message of a
list that is refused: `invalid --entropyd-ntp (one to four hosts' names
or addresses, separated by semicolons - letters, digits, full stops,
hyphens, colons - or none)`.

A server that does not answer stops nothing: it adds nothing, the
daemon serves all the same, and its events say when a server comes and
goes. In a network zone without a way to a time server, leave the field
empty.

### Pipe name

Property `ENTROPYDPIPE`, registry value `Pipe`. **Default `entropyd`.**

Programs ask the daemon through a named pipe, `\\.\pipe\` and this
name. The server reads the name when it starts and asks there.

| You enter | What happens |
|---|---|
| nothing | `entropyd` |
| letters, digits, full stops, hyphens, underscores - 100 at most | taken |
| anything else - a backslash, a blank, the whole `\\.\pipe\entropyd` | **the installation stops**: `invalid --entropyd-pipe (...)` |
| a name another program's pipe has already | installed; the daemon does not start (service-specific error 3, `CreateNamedPipeW: Windows error 5`) |

**What to enter: nothing.** Another name is for a computer on which a
second entropyd runs.

### Checking it, and changing it later

```
sc query entropyd
"C:\Program Files\Systime\Open Office Online Server\entropyd.exe" --get 32
```

The first shows the service running; the second prints 32 random bytes
from it. The Application event log, source `entropyd`, has what the
daemon runs with and where each value came from.

A daemon that did not start ends its service with a number that
`sc query entropyd` shows as `SERVICE_EXIT_CODE`:

| Number | What refused | What to do |
|---|---|---|
| 1 | the start check: less entropy per sample than `Credit` claims | set `Credit` to what the event names, or less |
| 2 | the jitter source failed its test at this credit | the same |
| 3 | the pipe could not be opened | another program has a pipe of that name |
| 4 | a setting makes no sense | the event names it |

The settings are the values of the service's own key,
`HKLM\SYSTEM\CurrentControlSet\Services\entropyd\Parameters`, and the
daemon reads them at every start. To change one: change the value and
`Restart-Service entropyd` - or run the wizard again, which shows what
the key holds.

A computer that has a service `entropyd` this installation did not
make is left as it is: the fields of this page do not reach it.

## 5. After the installation

Check the server, in this order:

1. `https://oos.contoso.com/hosting/discovery` in a browser shows an
   XML document. If it does not: the name, the port, the certificate.
2. As administrator:

   ```
   cd "C:\Program Files\Systime\Open Office Online Server"
   wopisvc status
   wopisvc selftest
   ```

   `status` prints the build, the state of the service, the
   configuration and the certificate with its last day. `selftest` has
   the running service convert its built-in documents inside the
   sandbox: it is the proof that LibreOffice works here.
3. `https://oos.contoso.com/hosting/heartbeats.ashx` says `true`.

Then connect the hosts ([HOSTS.md](HOSTS.md)). For SharePoint, in its
Management Shell:

```powershell
New-SPWOPIBinding -ServerName oos.contoso.com
Set-SPWOPIZone -Zone "internal-https"
```

Where things are:

| | |
|---|---|
| Programs | `C:\Program Files\Systime\Open Office Online Server` |
| Configuration | `HKLM\SOFTWARE\Systime\Open Office Online Server` ([README, "Configuration"](../README.md#configuration)) |
| What setup did | `%ProgramData%\Systime\Open Office Online Server\install.log` |
| The server's log | `%ProgramData%\Systime\Open Office Online Server\logs\wopiserver.log`, and the Application event log |
| Services | `OpenOfficeOnlineServer`, `entropyd` |
| Farm cmdlets | the PowerShell module `WopiFarm` |

**An update** is the same wizard, started again: every field shows what
is set ([README, "Upgrading"](../README.md#upgrading)). **Uninstalling**
keeps the configuration, the proof keys and a certificate setup made,
so that a later installation goes on where this one stopped;
`wopisvc uninstall --purge`, before the package is removed, takes those
too.

## 6. A farm of several servers

A farm is several servers behind one name, so that the users have a
server when one of them is down. A load balancer in front gives each
user to one of the servers; the servers know of each other and agree
on who belongs.

**Read [section 7](#7-how-a-farm-works-votes-quorum-state-transitions)
first if "quorum" is a new word.** The short form: a farm of **three**
survives the loss of one server. **Two servers are not a cluster** - of
two, one has the only vote, and when that one stops, the other is
without quorum and tells the load balancer to send it no users either.

### What a farm needs beyond section 1

| | |
|---|---|
| The same build on every server | the installer of section 2 |
| The same External URL on every server | the farm's name, which resolves to the load balancer |
| The same certificate on every server | for the farm's name, imported with its private key into `LocalMachine\My` on each |
| The same settings on every server | hosts, features, fonts, LibreOffice: **each server keeps its own configuration** - the farm does not copy it. A server that offers what the others do not shows up as a document that opens on one day and not on the next |
| Names | every server needs a computer name of its own, and a DNS name the other servers can resolve |
| TCP 809 between the servers | the farm's own port. Windows Firewall gets its rule from the commands below; a firewall between the servers is yours |
| A load balancer | below |

### Step by step

**1. Install every server as in section 3** - each one complete, each
with the same answers. Check each on the server itself, with
`wopisvc status` and `wopisvc selftest`: the checks of section 5 that
use a browser go to the farm's name, and that will be the load
balancer.

**2. On the first server, make the farm.** PowerShell, as
administrator:

```powershell
$farm = New-WopiFarm
$farm.ClusterGroupNumber
[Net.NetworkCredential]::new('', $farm.ClusterPassword).Password
```

This prints two things, and **both are needed again on every server
that joins, now and later: keep them where passwords are kept.**

| | What it is |
|---|---|
| **Cluster group number** | a number from 1 to 4095 that names this farm. Two farms in one network have two numbers and do not mix |
| **Cluster password** | 31 characters, made by the command. A server proves with it that it belongs, and every message between the servers is encrypted with a key made from it. On each server it is kept sealed for that computer, readable by SYSTEM, the administrators and the service |

The server is now a farm of one, and its service runs as a node.

**3. On every other server, join** - through any server that is a
member already; none is the master:

```powershell
Join-WopiFarm -MachineToJoin oos1.contoso.com -ClusterGroupNumber 1234 `
    -ClusterPassword (Read-Host -AsSecureString)
```

The command asks for the password without showing it; it never stands
on a command line. Join one server at a time, and wait for each to be
a member (step 4) before the next.

After the second server the command says that the farm has an even
number of servers and that the newest has no vote until another joins:
that is as it should be, and the third server puts it right.

**4. Look at the farm**, on any server:

```powershell
$f = Get-WopiFarm
$f | Format-List SeenBy, State, ExpectedVotes, Quorum, Votes
$f.Machines | Format-Table
```

| | Should be |
|---|---|
| `State` | `MEMBER` |
| `ExpectedVotes`, `Quorum` | for three servers 3 and 2 ([the table in section 7](#the-numbers-for-every-size-of-farm)) |
| `Votes` | the votes of the servers that are up: 3 |
| `Machines` | every server, `Member` true, `Circuit` *this node* or *circuit open* |

**5. Set up the load balancer.**

| | Set it to |
|---|---|
| Servers | every server of the farm, HTTPS on the server's port. TLS goes through to the servers, or the balancer ends it and opens a new TLS connection that **names the farm's name** - the certificate is bound by name |
| Persistence | **a user's requests stay on one server**: an open document lives in one server's memory. A user who lands on another server meanwhile is told that the session is not there |
| Health check | HTTPS, **GET** `/hosting/heartbeats.ashx`, with the farm's name as the server name, healthy when the answer **contains `true`** |

The health check deserves care. The server answers `true` or `false`,
**both with HTTP 200**: a check that looks only at the status takes
every answer for healthy and never takes a server out. `false` means:
the server's last self-test failed, its service is stopping, or **its
node has lost quorum** - it is cut off from the majority of the farm
and must get no users. On a Kemp LoadMaster the word goes into *Reply
200 Pattern* and the name into *HTTP/1.1 Host*, with *Use HTTP/1.1* on
([README, "Is it healthy?"](../README.md#when-something-does-not-work)).

**6. Connect the hosts to the farm's name**, as in section 5.

### The same without PowerShell

The cmdlets call the service's program, and so can you:

```
wopisvc farm create [--address=HOST] [--port=N]
wopisvc farm join --machine=HOST[:PORT] --group=N [--address=HOST] [--port=N]
wopisvc farm show [--machine=NAME]
wopisvc farm leave [--machine=NAME] [--force]
```

`farm join` reads the password from its standard input. `--address`
and `--port` (`-Address`, `-Port` of the cmdlets) say where the other
servers reach this one, if not at its DNS name and port 809 - a server
whose DNS name the others cannot resolve gives its address here.

### Living with a farm

| | What to do |
|---|---|
| Restart a server, install an update on it | Nothing for the farm. A server that stops leaves its circuits; the others remove it after 20 seconds and go on, if they still have quorum. When it starts again it finds the others by itself and joins. **One server at a time**, and `Get-WopiFarm` says `MEMBER` on it before the next |
| A server is gone for good | On any member: `Remove-WopiFarmMachine -MachineName OOS3`. Only this lowers the number of votes the farm expects; a server that is merely down still counts |
| A server leaves | On that server: `Remove-WopiFarmMachine`. It serves on its own afterwards |
| Add a server | Step 3, with the group number and the password you kept |
| The last servers of a farm that is taken down cannot tell anyone | `wopisvc farm leave --force` |
| `%CNXMAN, Quorum lost, blocking activity` in a server's log | The server reaches fewer than a quorum of votes: look for what is down or cut off. It answers `false` to the load balancer and waits; nothing needs to be done on it. It goes on by itself when enough of the farm is back |

Every message of the farm is in the server's log, each beginning with
`%CNXMAN`.

### What a farm does not do in this version

- **An open document is on one server.** People who edit one document
  together do so on the server that has it. A user whom the load
  balancer gives to another server meanwhile is told by the host's lock
  that the document is being edited elsewhere, and can open it when the
  first server has given the lock back.
- **Every server has proof keys of its own.** The server signs each
  call to a host with its proof keys. Setup makes them on every
  computer, in its key store, where they cannot be exported; the farm
  does not carry them from server to server. A host that verifies the
  signatures - SharePoint does - keeps the public key it read from
  `/hosting/discovery` when it was bound, which behind one name is the
  key of the one server that answered then. Calls signed by the other
  servers do not verify: their documents do not open, and the log has
  `Verifying signature failed`
  ([HOSTS.md](HOSTS.md#verifying-signature-failed)). With such a host
  the farm serves through the server whose keys the host holds; when
  another server has taken over, the host has to read the keys again
  (`Update-SPWOPIProofKey -ServerName oos.contoso.com`).
- **Each server has its own configuration**, as said above.

## 7. How a farm works: votes, quorum, state transitions

The farm is built as an OpenVMS Cluster is, with its words and its
rules. They are few, and each answers one question.

### The question a cluster has to answer

Three servers, and the network between them breaks: one is cut off,
two still see each other. Each side sees servers that do not answer.
From the inside, *the others are dead* and *the network is broken*
look the same.

If each side now went on alone, there would be two farms of one name,
each deciding by itself who may change a document. That is called a
**split brain**, and it is how data is lost. A cluster's first rule is
that this cannot happen: **of the parts a farm can break into, at most
one goes on.**

### Votes and quorum

The farm settles it by counting.

- A server that counts has **one vote**.
- A part of the farm may work only while the servers in it hold **more
  than half** of all votes. That number is the **quorum**.

Two parts cannot both hold more than half. So the larger part goes on,
and the smaller one - which cannot know whether the others are dead or
merely out of reach - steps back and waits: it grants nothing in the
farm, and it answers `false` to the load balancer's health check, so
that no user is sent to it.

The formula is OpenVMS's:

```
QUORUM = (VOTES + 2) / 2, rounded down
```

| Votes | Quorum | Votes that may be lost |
|---|---|---|
| 1 | 1 | 0 |
| 3 | 2 | 1 |
| 5 | 3 | 2 |
| 7 | 4 | 3 |

**Why the number of votes is always odd.** Four votes would need three
to go on: a farm of four that breaks into two and two has no part with
quorum, and everything stops - for one vote more than three, nothing
is gained. So the farm hands out an odd number of votes, by itself:
**every server has a vote, except - when the number of servers is
even - the newest.** Nobody chooses votes, and a server without one
serves like the others.

**Two numbers you will see.** `EXPECTED_VOTES` is the number of votes
the farm's configuration holds: all voting servers, up or not. A
server that starts does not know yet who is there, and reckons the
quorum from it. `VOTES` is what the members of the running farm hold
together. The quorum of a running farm is reckoned from the higher of
the two - so **a server that fails lowers nobody's quorum.** Only a
server that is *removed* from the farm does, because its vote leaves
`EXPECTED_VOTES`.

### The numbers for every size of farm

| Servers | With a vote | `EXPECTED_VOTES` | Quorum | The farm goes on without |
|---|---|---|---|---|
| 1 | 1 | 1 | 1 | - |
| 2 | 1 (the first) | 1 | 1 | the second server. Without the first, the second has no vote to count: it is without quorum |
| 3 | 3 | 3 | 2 | any one |
| 4 | 3 | 3 | 2 | any one; two only if one of them is the server without a vote |
| 5 | 5 | 5 | 3 | any two |
| 6 | 5 | 5 | 3 | any two; three only if one of them is the server without a vote |
| 7 | 7 | 7 | 4 | any three |

A farm has up to 63 servers.

### Forming the farm

A server whose service starts says

```
%CNXMAN, Waiting to form or join the farm
```

and opens a connection - a **circuit** - to every other server of its
configuration. Each side proves with the cluster group number and the
cluster password that it belongs; every message is encrypted.

- If a farm is running, the server asks to be let in, and the members
  take it in by a state transition (below).
- If none is running - all servers were started together -, the
  servers that reach each other form one **as soon as they hold a
  quorum of the expected votes**. Of three servers, the first waits;
  when the second is up, the two hold two votes of three, and form the
  farm; the third joins them.

That is why a single server of a farm of three, started alone, is no
member until a second one is up: it cannot know that it is not the one
cut off. (While it waits, its state is `FORMING` and its health check
says `true`: `false` is the answer of a member that has lost its
quorum.)

### A state transition

The members of a farm all hold the same list of who belongs. Every
change of that list - a server joins, leaves, fails or comes back - is
**one step that all take together**, a *state transition*:

1. One server proposes the new list: the **coordinator**. It is the
   server with the lowest number among those that reach each other -
   whichever that is at the time. There is no master to name and none
   to lose.
2. The others accept.
3. The change takes effect only when the servers that accepted it hold
   a quorum - under the list as it was, and those that stay under the
   list as it will be. So no two parts of a farm ever change the list
   at the same time.
4. Every member rebuilds its record of the farm's locks, and goes on.

In the log of OOS1, the first of three servers to be started, when
OOS2 comes up and the two form the farm:

```
%CNXMAN, Waiting to form or join the farm
%CNXMAN, Established connection to system OOS2
%CNXMAN, Now a farm member -- system OOS1
%CNXMAN, Completing farm state transition, members: OOS1 OOS2
```

### When a server fails

Two times decide, and both are OpenVMS's, with their names:

| | | |
|---|---|---|
| `TIMVCFAIL` | 16 seconds | A circuit that has carried nothing for this long counts as broken: `%CNXMAN, Lost connection to system OOS2` |
| `RECNXINTERVAL` | 20 seconds | A server that has not come back within this time is removed by a state transition: `%CNXMAN, Removed from the farm system OOS2` |

So a server that is out of reach for a few seconds - a network that
stumbles - is not removed at all. One that stays away is out of the
list about half a minute later, and one that was restarted is taken in
again by another state transition when it is back. The others go on -
if they hold a quorum.

### When the quorum is lost

Three servers, and two of them stop. The third holds one vote where
two are needed:

```
%CNXMAN, Lost connection to system OOS2
%CNXMAN, Lost connection to system OOS3
%CNXMAN, Quorum lost, blocking activity
```

It does **not** stop its service, and nobody switches another server
off. It grants nothing, answers `false` to the load balancer's health
check - so no user is sent to it -, and waits. When enough of the farm
is back, it goes on by itself:

```
%CNXMAN, Established connection to system OOS2
%CNXMAN, Proposing reconfiguration of the farm
%CNXMAN, Completing farm state transition, members: OOS1 OOS2
```

or, where the votes come back while it waits, `%CNXMAN, Quorum
regained, resuming activity`.

### When the network breaks

Three servers; OOS3 is cut off from the other two, and all three run.

- OOS1 and OOS2 hold two votes: quorum. After the two times above
  they remove OOS3 and go on.
- OOS3 holds one vote: `Quorum lost, blocking activity`. It answers
  `false`; the load balancer sends its users to the other two.
- The network comes back. OOS3 hears that the farm went on without it.
  What it knew is out of date, so it does not carry on from there: it
  ends itself, `%CNXMAN, Removed from the farm, CLUEXIT`. Windows
  starts the service again after a minute, and the server joins the
  farm as a new member.

### What you see

| `State` in `Get-WopiFarm` | The server |
|---|---|
| `FORMING` | waits to form or join the farm |
| `STATE TRANSITION` | has accepted a change of the list that is not complete yet |
| `LOCK REBUILD` | is a member and rebuilds its record of the locks |
| `MEMBER` | is a member, with quorum: the state to see |
| `QUORUM LOST` | is a member without quorum: it waits, and answers `false` to the health check |
| `STOPPED` | has left the circuits |

A server answers `Get-WopiFarm` in every state - also without quorum,
which is when its view is needed most.

## 8. What is different from Microsoft's Office Online Server

For an administrator who knows Office Online Server. What is said of
it here is from Microsoft's documentation: [Plan Office Online
Server][ms-plan], [Deploy Office Online Server][ms-deploy].

[ms-plan]: https://learn.microsoft.com/officeonlineserver/plan-office-online-server
[ms-deploy]: https://learn.microsoft.com/officeonlineserver/deploy-office-online-server

| | Office Online Server | Open Office Online Server |
|---|---|---|
| Make a farm | `New-OfficeWebAppsFarm`, with the URLs, the certificate's name and the features as its parameters | The installer sets URL, certificate and features on each server; `New-WopiFarm` makes the farm and has nothing to be told |
| Add a server | `New-OfficeWebAppsMachine -MachineToJoin` | `Join-WopiFarm -MachineToJoin -ClusterGroupNumber -ClusterPassword` |
| **What lets a server in** | Its place in Active Directory: the servers of a farm have to be members of a domain | **The cluster group number and the cluster password.** No domain: the servers may stand in a workgroup, in a zone of their own |
| Remove a server | `Remove-OfficeWebAppsMachine` | `Remove-WopiFarmMachine`; with `-MachineName` for a server that is gone |
| Look at the farm | `Get-OfficeWebAppsFarm`, `Get-OfficeWebAppsMachine` | `Get-WopiFarm` |
| A first server the others depend on | The farm is made on its first server, and the others join that one; Microsoft's own instructions for rebuilding a farm speak of the parent machine and its child machines | None. A server joins through any member, the coordinator is whoever has the lowest number at the time, and every server holds the whole configuration |
| Settings | of the farm: `Set-OfficeWebAppsFarm` | of each server: set them the same on every one |
| Traffic between the servers | port 809 | port 809 as well, so that the firewalls need no new rule; the farm's own protocol, every message encrypted with a key from the cluster password |
| What draws the documents | Microsoft's own applications | LibreOffice, in a sandbox, one process per document |

New for an administrator who comes from there:

- **The cluster password.** There is one, and it has to be kept: every
  server that ever joins needs it.
- **Quorum.** A part of the farm without the majority of the votes
  steps back and says so to the load balancer. This is why a farm
  wants three servers, and why two are no better than one
  ([section 7](#7-how-a-farm-works-votes-quorum-state-transitions)).
- **One more reason for `false`.** The health check is the one made
  for Office Online Server: `/hosting/heartbeats.ashx`, answered with
  `true` or `false` and HTTP 200. Here a server also says `false`
  while it is without quorum.
- **What a farm does not do yet**
  ([section 6](#what-a-farm-does-not-do-in-this-version)): an open
  document is on one server, and every server has proof keys of its
  own.

The commands on the hosts are the same: SharePoint is bound with
`New-SPWOPIBinding`, and does not know which of the two it talks to.

## 9. When the installation fails

*The install did not finish* names two logs. **The reason is in the
last lines of `install.log`** in
`%ProgramData%\Systime\Open Office Online Server`; Windows Installer's
own log only says that the step ended with an error. The log ends with
`install FAILED`, and the line before it names the value.

| `install.log` says | The field | What it wants |
|---|---|---|
| `invalid port: ...` | HTTPS port | a number from 1 to 65535 |
| `invalid --internal-url (https://name[:port]): ...` | Internal URL | `https://` and a name; or `none` |
| `invalid certificate thumbprint: ...` | Certificate thumbprint | 40 hexadecimal digits |
| `certificate not found in LocalMachine\My` | Certificate thumbprint | the certificate in the computer's store, not the user's |
| `certificate has no private key on this machine` | Certificate thumbprint | the certificate imported with its key |
| `invalid number for ...` | a number field of pages 4 and 6 | reading view 0 to 256; log days 0 to 3650 |
| `invalid --entropyd-credit ...` | Entropy credited per jitter sample | 1 to 30 |
| `invalid --entropyd-reseed-every ...` | Requests between two reseeds | 1 to 65536 |
| `invalid --entropyd-ntp ...` | NTP servers | one to four, single semicolons, no blanks ([section 4](#ntp-servers)) |
| `invalid --entropyd-pipe ...` | Pipe name | the name alone: letters, digits, full stops, hyphens, underscores |

Correct the field and run the wizard again.

Not failures of the installation, though they look like one at first:

| | |
|---|---|
| `WARNING: the random number service entropyd did not start` | The server is installed and works; its random numbers come from Windows. [Section 4](#checking-it-and-changing-it-later) |
| The browser warns about the certificate | The self-signed certificate: every computer that connects has to be given it ([README](../README.md#the-self-signed-certificate)), or the server a certificate they trust |
| The start page says that opening documents by their address is turned off | No Online Viewer hosts are set (page 2). Documents of the hosts open all the same |
| `wopisvc selftest` fails | LibreOffice: [README, "When something does not work"](../README.md#when-something-does-not-work) |
