# Security model

A WOPI server receives bearer tokens for users' documents, fetches those
documents from internal servers and runs a large document parser
(LibreOffice) on content anyone can upload. Each of those is an attack
surface; this is how each is handled. (The longer account this file had
up to 1.0.1960 is in the repository's history.)

## Trust boundaries

| Party | Trusted for | Not trusted for |
|---|---|---|
| Browser | nothing | everything it sends: WOPISrc, src, form fields, paths |
| WOPI host (allowed) | its answers about its own files | the file contents; CloseUrl, HostEditUrl; JSON shape |
| Document | nothing | it is assumed hostile |
| LibreOffice | rendering | it is assumed exploitable by a document |
| Administrator | the configuration | – |

## Requests from browsers

- **HTTP.sys** parses HTTP and terminates TLS (Schannel); header size and
  connection timeouts are the kernel driver's. The service limits request
  bodies to 64 KiB and request heads to 256 KiB.
- **WOPISrc** goes through a strict URL parser (`src/common/url.c`):
  http(s) only, no user-info, no fragment, no raw non-ASCII, no backslash,
  no numeric host spelling but a canonical dotted quad. It must match
  `AllowedHosts`, and its path must be the address of a WOPI file as
  MS-WOPI defines it - otherwise anybody could make the server send a
  request to any path on an allowed host. No segment is `.` or `..`, also
  not as `%2e`, and no `%2f` or `%5c` hides a separator. Two different
  WOPISrc values in one request are refused.
- The **access token** arrives in the form body (never in a GET), is
  copied into the session and wiped from the request buffers. It is never
  logged and never sent back to the browser, and the memory holding it is
  overwritten before it is freed. It must have the shape of a Bearer
  token (RFC 6750, 2.1), or the launch is refused: it goes as it is into
  the `Authorization` header of every request to the host, and a CR LF in
  it once began a header of the sender's choosing, signed with this
  server's proof key (security review of 2026-12-20, finding 1). Every
  header the WOPI client makes is checked again where it is made: a
  control character there is a program error and stops the process.
- The browser holds only a **session id**: 256 random bits, compared in
  constant time, in the URL path (cookies would be third-party in the
  host's iframe).
- **No web application firewall on the sessions.** Behind nginx with
  libmodsecurity, ModSecurity has to be off for `/oo/s/` (README, "Network
  zones"): what an open document sends there is document content, and
  with ModSecurity on, saving fails. There the server's own checks stand:
  the session id, the 64 KiB limit, the form of each request and the
  sandboxed worker. ModSecurity stays on for the rest of `/oo/`.
- **Pages** that show a document contain no script. CSP: `default-src
  'none'`, styles and frames from our origin only, `frame-ancestors`
  limited to the allowed hosts, `form-action 'none'`, `base-uri 'none'`.
  Every response: `nosniff`, `Referrer-Policy: no-referrer`,
  `Cache-Control: no-store`, HSTS. The start page, the editor frame and
  the broadcast frame each load one script file from our origin; no page
  has inline script. Only static files, addressed with the build's
  version, may be cached.
- **Error pages** say which side to look at and carry a reference; what a
  host answered, what LibreOffice reported, paths and names are in the
  log line with the same reference.
- Every value from the host shown in a page is HTML-escaped. **CloseUrl**
  and **HostEditUrl** become links only as https URLs of an allowed host.

## The log

One line per request, without query string or token; session ids are
shortened to six characters. Text from outside - a file name from
CheckFileInfo, the host's `X-WOPI-ServerError`, what the worker reports -
passes through one function before it reaches the log file or the Event
Log: control characters become `?`, and a message is cut after 8192
bytes. A crafted file name cannot add lines of its own.

What a worker reports - why it failed, where its threads waited, which
fonts were missing - is text from inside the sandbox. The worker writes
it into files in its job directory; the service reads a bounded number of
bytes of a plain file, after the worker has ended, for the log line and
nothing else. The looking is done by the worker on itself: walking
through the memory of a process a document may have taken over is no work
for the process that holds the keys.

`X-Forwarded-For` is shown in a request line only if all of it is IP
addresses, rewritten from what was parsed. It decides nothing: no rule of
this server looks at it. `/hosting/health` and `/hosting/heartbeats.ashx`
tell anybody who can reach the server whether the service runs and
whether it is healthy - its last self-test passed, and its node of a
farm has quorum -, not which of the two is wrong, nor why.

## Requests to WOPI hosts (SSRF)

- Only to allowed hosts; every address the name resolves to, and the
  address WinHTTP actually connected to, must not be loopback, link-local
  (including 169.254.169.254), multicast or unspecified. Private ranges
  are allowed: hosts are internal servers. An IPv6 address that carries
  an IPv4 address is judged by the one inside.
- The token is sent in the URL, as hosts expect it, and as
  `Authorization: Bearer`, as MS-WOPI requires.
- **No redirects** (a redirect would carry the token elsewhere), no
  automatic Windows logon (the service would answer NTLM/Kerberos
  challenges with the machine account), no cookies, no proxy
  auto-detection.
- TLS 1.2 or 1.3, certificate validated against the Windows trust store.
- Every request is signed with the **proof key** (RSA 2048, PKCS#1 v1.5,
  SHA-256), current and previous key, with a timestamp.
- Responses are size-limited while reading (CheckFileInfo 1 MiB, GetFile
  `MaxFileSizeMB`). CheckFileInfo must be strictly valid JSON in UTF-8;
  duplicate members that the server reads are refused.

## Online Viewers (documents opened by their address)

`/op/view.aspx?src=<address>` makes the server fetch a document for
whoever asks – request forgery by design. The server:

- opens nothing unless `OnlineViewerHosts` (empty by default) lists it;
- parses URLs with the strict parser of WOPISrc, under the HTTP client's
  address checks; the GET is anonymous (no token, no proof, no logon, no
  cookies) and follows no redirect; https unless `OnlineViewersAllowHttp`;
- accepts file share paths only in a strict form (`viewer.c`,
  `unc_check`): a server name by the URL host rules, plain Windows names
  (no `..`, no streams, no device names), no administrative shares; the
  path is opened as a plain file only (no directory, no reparse point);
- requires a supported extension and content matching it; the size limit
  applies while reading.

The SMB client logs on to a listed file server with the computer account:
whatever *Authenticated Users* and *Domain Computers* may read there,
every visitor of the start page can open. Viewer sessions have a quarter
of `MaxSessions` and half of the places that prepare documents; the
request rate of one client is not limited (see "Residual risks").

## Proof keys

CNG machine keys of the Microsoft Software Key Storage Provider, created
non-exportable by setup. ACL: SYSTEM and Administrators full control, the
service use. `wopisvc rotate-proof-keys` makes a new current key; the
previous one stays published as "old", and every request is signed with
both. A host keeps the key it read from discovery - SharePoint until
`Update-SPWOPIProofKey` is run there: after one rotation it still
verifies, after a second it does not ([HOSTS.md](HOSTS.md)). The keys
stay through an upgrade and an uninstall (`uninstall --purge` deletes
them).

## Documents and LibreOffice

A document is assumed to be crafted to exploit LibreOffice. In order:

1. **Content check**: the file's signature must match its extension (ZIP,
   OLE2, `{\rtf`, `%PDF-`). LibreOffice sniffs content and would
   otherwise route an HTML page named `.docx` through its HTML import.
2. **Profile**: a fresh LibreOffice profile per job with macros disabled,
   active content off, links to other files and URLs never updated, Calc
   formulas never recalculated on load, no update check, no OpenCL,
   rendering in memory. Do not install a Java runtime on the server.
3. **Batch mode**: LibreOffice never waits for an answer.
4. **Sandbox**, one process per conversion (next section): a job object
   (one process, memory and CPU-time limits, no clipboard, desktop,
   global atoms or other windows); a token without privileges, with
   restricting SIDs, at low integrity; no console (that would be a second
   process, conhost.exe, under the worker's token); mitigation policies
   (no extension points, no remote images, forced ASLR, heap termination,
   no child processes); a Windows Firewall rule that blocks all outbound
   traffic of lokworker.exe; no inherited handles; DLLs only from
   System32, the program's and LibreOffice's directories.
5. **Afterwards**: the service opens the result only if it is a plain
   file (no link, junction or second hard link - a worker could plant one
   to make the service serve another file), checks that it is a PDF, and
   deletes the input and the profile at once. Cleanup never follows
   reparse points.

**Fonts for the workers.** The service copies the files of its font
directory (`FontsDir`) into every job directory. They are an
administrator's files in a directory as closed as the data directory:
whoever can write there chooses what every worker parses. The service
does not parse them. `FontAliases` goes into each job's profile - the
file whose other lines switch macros off, which LibreOffice drops if it
cannot read it - so only names that are text go in, escaped.

## What a compromised worker can and cannot do

The worker runs as the service account - the account that owns the data
directory and may use the proof keys. What separates it from the service
is its token and the firewall rule. With the defaults:

**Files and registry.** The token carries restricting SIDs: Windows
grants an access only if the object allows it to the service account
*and* to one of the listed SIDs - a SID made for this one worker, the SID
of the workers' window station and desktop, Everyone, BUILTIN\Users,
RESTRICTED and the logon session.

- The worker's SID is granted on its own job directory and nowhere else;
  only there can it write (low integrity label).
- The data directory, the log, other job directories and the proof keys
  grant none of these SIDs: the worker cannot read them.
- What every local user may read, the worker may read: Windows,
  LibreOffice, fonts, HKLM - and any other file on the server whose
  permissions include *Users* or *Everyone*. Do not keep such files on
  this server if they matter.

**Window station and desktop.** LibreOffice creates windows even when it
only converts, so a worker needs the window station and desktop of the
service's logon session, which Windows creates for the service account
alone. (The restricted workers of 0.2.390 ended while Windows was still
starting them, exit code 0xC0000142; the console and these two objects
were the causes found.) At start the service grants a SID that only
workers carry what a program needs to have windows of its own - no hooks,
no clipboard, no new desktops - and gives the desktop the low integrity
label. The workers do not have a desktop each: what one may do to the
windows of another or of the service is limited by the job object.

**Processes.** The service process and every other worker grant access to
SYSTEM, Administrators and the service account only: a worker cannot
open, read or end them.

**Network.** The firewall rule blocks every connection lokworker.exe
makes itself. The service checks at every start that Windows Firewall is
on and the rule in effect, and writes an error to the Event Log if not
(where Group Policy makes local rules ineffective: that it cannot tell).
Not covered, because the worker does not make these connections itself:

- **File shares.** A path like `\\server\share` is opened by Windows' SMB
  client, which logs on as the computer account. A compromised worker can
  read and write what that account may on any file server it can reach,
  and can carry data out that way. Limit outbound SMB (TCP 445) from this
  server - to the file servers in `OnlineViewerHosts` if file share
  viewers are used, to nothing otherwise - and keep the WebClient
  (WebDAV) service disabled.
- **Name lookups** are made by the DNS Client service and carry a few
  bytes out to whoever runs the domain asked for. Only a resolver that
  answers internal names alone closes that.

**Each restriction has a switch** (`SandboxRestrictedSids`,
`SandboxLowIntegrity`, `SandboxMitigations`); one that is off is reported
at every start. With `SandboxRestrictedSids=0` the worker can read what
the service account can: the log, other users' documents, the memory of
other workers.

## Editing and broadcast

Both are off by default (`EnableEditing`, `EnableBroadcast`). **Editing
is not ready for production use:** the code review of 2026-11-29 found
defects that end edit sessions and lose work. Those with a bearing on
security are fixed; of the others, some are still open (the README lists
what editing does and does not do yet). What is built:

- **One worker per document.** Everybody who edits a document shares one
  LibreOffice process in the sandbox above, each with a view of their
  own. A worker is never given a second document: what one leaves in a
  LibreOffice cannot reach another.
- **The session id is the credential** for a session's tiles, input and
  save. It is in the path of those requests and in an attribute of the
  editor page, never in a cookie or a script.
- **What an editor may send** is what the editor page sends, all of it
  checked before any is applied, by the service and again by the worker:
  keys (Shift and Ctrl only with the keys that move the cursor - with
  others they would reach LibreOffice's own shortcuts, which nobody has
  reviewed for a shared server); the mouse; commands by their exact names
  from one list for each kind of document (`wf_uno_allowed`), each of
  which was watched to open no dialog; a value for one of a fixed set of
  things, held to its form and bounds; text to paste (well-formed UTF-8,
  as plain text - HTML and pictures of a clipboard are not passed on); a
  presentation's picture (a PNG, JPEG, GIF or BMP by its first bytes,
  stored under a name of the service's); tiles within fixed bounds.
- **No command name and no argument name ever comes from a page.** The
  page says which thing and the value; the command and its arguments are
  written by the worker (`wf_arg_command`). That is how
  `.uno:InsertGraphic?FileName:string=...` stays out: LibreOffice knows
  hundreds of commands, among them ones that take a file name, and none
  but the listed ones is passed on.
- **Formulas** are switched off where they act, not looked for where they
  are typed: the workers' LibreOffice never updates links, so a formula
  that refers to a file of the server gets `Err:540` and nothing of the
  file, and `WEBSERVICE` and `DDE` get nothing.
- **What an editor is told** comes from the sandbox and is treated as
  that: text a document can choose (a font's name, a cell's content) is
  cut, cleaned and written as the inside of a JSON string, and the page
  puts it in as text, never as markup.
- **Locks and saves.** A document has one lock on the host. Its id is the
  HMAC-SHA-256 of the WOPISrc under a key of this server: a host hands a
  lock id to other WOPI clients and may log it, so it must open nothing
  here. If the host has dropped the lock, it is kept only if the file
  still has the version last seen here; otherwise the session ends for
  every editor - a save would replace a change nobody here has seen.
  Every save is a PutFile with the token of the user who saved, of the
  file the worker wrote, opened as a plain file or not at all. A document
  that was only opened is not saved.
- **One file under two addresses is two documents**; the host's lock
  refuses the second. Joining by the lock id is not done: whoever knows
  a lock id could put it on a file of his own and be let into the editing
  of a document he has no right to change.
- **Broadcast** shows the converted PDF. Only the session the host
  launched as the presenter sets the slide; attendees can read which
  slide is shown and nothing else.

**Reading views.** A document that is viewed is shown by an edit worker
too (`ReadingViewDocuments`). Its session takes no input but what selects
- a request with anything else in it is refused whole, and paste and save
do not exist for it; not the mouse either, because the readers of one
version share one document. It reads with GetFile, takes no lock and
never calls PutFile. Online Viewer sessions never get one. The page of a
meeting is written for the browser of the Skype for Business client,
which does not apply `Content-Security-Policy`; the page holds what the
policy would hold it to all the same.

## The random number service (entropyd)

The package installs the entropy daemon of the base library as a second
service (its design: `base/entropyd/README.md`).

- **No rights.** It runs as `NT AUTHORITY\LocalService`, not as SYSTEM.
- **Its settings are where only administrators write**, the values of its
  service's own key. A value that is not what it should be is **never
  replaced by a default**: the daemon does not start, and says which.
- **Nobody else's service is touched**, and a daemon that does not start
  does not stop the server's installation: it is a warning in
  `install.log`, and the server's log says whose random numbers it uses.

Every random byte the server uses - session ids, the key of the lock ids,
the names of the job directories, the workers' SIDs - is asked for in one
place (`rnd.c`), which asks the daemon and takes Windows' generator
(`BCryptGenRandom`) when the daemon gives none. A block of random bytes
is the daemon's or Windows', never part one and part the other, and the
log says at every start and every change which it is.

- **Whose pipe it is.** A named pipe belongs to whoever makes it first;
  while the daemon does not run, any local program could. The server asks
  a pipe only if its owner is LocalService, SYSTEM or the administrators,
  which an unprivileged program cannot make itself. What remains: another
  service that runs as LocalService could take the name while the daemon
  is down, and gets no more than the chance to hand the server bytes.
- **The pipe's server cannot act as the service**: the server opens the
  pipe as an anonymous client.
- **A daemon that hangs costs seconds, once**: a read or a write has two
  seconds, and a daemon that gave nothing is asked again after a pause.
- **Time servers** go into the generator's additional input and are never
  credited as entropy: NTP without NTS is not authenticated.

## Fonts given to browsers (OneNote)

The pages of a OneNote view are drawn by the browser, and the server
gives them its fonts (`OneNoteWebFonts`; 0 turns it off).

- **No path of the system is reachable.** A request names a font by a
  number; the file read for it is `<number>.woff2` in the service's own
  directory. No part of a request and no part of a font's path is ever
  part of a path that is opened.
- **What is served is what this run of the service wrote.** The directory
  is removed and created at every start, closed to all but SYSTEM, the
  Administrators and the service, and there is no cache. A copy is sent
  only if it is a plain file of the length and sum the service wrote.
- **A font file is data from outside**: every offset and length in it is
  compared with the file before anything is read there (`webfont.c`). No
  outline is interpreted - that is the browser's, in its own sandbox.
- **Only to a session** of a OneNote view, and only what a font's maker
  allows: a font whose embedding is restricted is named in the
  stylesheet, not sent.

## The service

- Virtual account `NT SERVICE\OpenOfficeOnlineServer`; only
  `SeChangeNotifyPrivilege` remains in its token. Quoted service path.
- The program folder holds no DLL, and the programs would not use one:
  they are linked with `/DEPENDENTLOADFLAG:0x800`, so Windows takes the
  DLLs they import from System32 and from nowhere else. The tests and the
  pipeline check that the package holds none.
- The language DLLs are in folders of their own, where no search for an
  imported DLL looks. They hold a string table and no code, and are
  loaded as data: a DLL with code put there would not run. Their texts
  are escaped where they go into a page.
- `%ProgramData%\Systime\Open Office Online Server` has a protected ACL:
  SYSTEM, Administrators, the service. Job directories add the SID of
  their worker and are removed when the session ends, at service stop and
  at service start.
- URL reservations grant the service SID exactly "listen" on its
  prefixes; setup never replaces a certificate binding of another
  application (IIS).
- A certificate setup makes itself (README, "The self-signed
  certificate"): RSA 4096, not exportable, its key open to SYSTEM, the
  Administrators and the service. It is also put among the
  computer's trusted roots, because a self-signed certificate is accepted
  nowhere else. What bounds that entry is the certificate itself: basic
  constraints say it is no authority, key usage has no certificate
  signing, the only extended usage is server authentication - its key
  vouches for the names in it and nothing more, also in the hands of a
  compromised service. Setup never replaces or removes a certificate it
  did not make.
- Restart on failure twice, then the service stays down: a crash loop is
  a bug to investigate.

## Code

- C on vmsrt: strings are descriptors with explicit lengths, in zone
  blocks with guard words; the allocator examines an entry of its lists
  before it follows a link or believes a size. No C library memory or
  string functions, and nothing else of the C library but a handful of
  system calls, each with its reason. A program error stops the process.
- Request memory lives in a per-thread zone reset after every request.
- The portable core is tested on Linux under AddressSanitizer and
  UndefinedBehaviorSanitizer. Ten fuzz targets state what must hold for
  every input of the parsers of outside data; the nightly pipeline runs
  them under libFuzzer. The Windows-only code is compiled and checked for
  Windows (`test/wincheck.sh`) but has run under no sanitizer.
- No program takes anything of `base/src/crypto`, the mail client's
  cryptography: the server uses CNG, Schannel and BCryptGenRandom, and
  the farm its own `farm_crypto.c`. `test/wincheck.sh` fails if a program
  begins to - a use of it is a decision that needs a review of its own.

## Residual risks, accepted (security review of 2026-12-20)

The review found one gap, closed since (the access token, above). The
rest is known and accepted for now, each for the reason given.

**Hostile content from this server's own origin.**

- *A host's PDF* is shown as it came, after a check of its first five
  bytes, in a frame of this origin; its scripts, links and actions are
  the browser's PDF viewer's to run. `Content-Security-Policy: sandbox`
  is not sent: Chromium's PDF viewer does not run in a sandboxed
  document. Office Online Server is in the same position.
- *The HTML of a OneNote section* is written by the worker, in the
  sandbox, and served as it is under a policy that allows no script, no
  form and nothing loaded, in an opaque origin. A worker that a crafted
  section has taken over can draw what it likes there - a false sign-in
  box, a link to another site - and nothing more. The service does not
  check that HTML: such a check would be a parser of what a compromised
  worker writes, running outside the sandbox.

**The worker's sandbox** is the product's real residual risk. A document
that exploits LibreOffice lands in a process that

- runs under the same user SID as the service: one Windows bypass of the
  restricting-SID check or of the integrity label lands in the account
  that holds every token and the proof keys;
- has Everyone and Users among its restricting SIDs (LibreOffice did not
  start without them);
- shares one window station and desktop with the service and every other
  worker;
- is kept off the network by a firewall rule on the program, which does
  not cover file shares or name lookups;
- has no AppContainer.

What to do, in order: block outbound TCP 445 from this server at the
network, now; switch on the two process mitigations not used yet (dynamic
code prohibited, strict handle checks), which the self-test tries at
every start; then an AppContainer, once LibreOffice's needs are measured.

**The self-signed certificate among the trusted roots** ("The service").
`tools\Test-SelfSignedRoot.ps1` signs a certificate for another name with
the key and has Windows build its chain; `PASS` means that Windows
refuses it, as it should.

**No rate limit per client.** Every launch costs the server one signed
CheckFileInfo; the gate bounds conversions, not launches. Where the
server can be reached from outside the intranet, limit `/oo/` and `/op/`
at the reverse proxy.

**The farm's transport has no forward secrecy.** The keys of a circuit
come from the cluster password and two public nonces: whoever records the
traffic and learns the password later can read it. The password is always
generated (about 180 bits), and the traffic is the lock manager's
messages, not documents.

**The session id is the credential** for a document's tiles, PDF and
input, and stands in the URL path. `Referrer-Policy: no-referrer` and
`Cache-Control: no-store` limit where it can go; it is the design of
Office Online Server.

## Known limitations of this version

- The browser's PDF viewer offers download, print and the clipboard;
  documents with `DisablePrint`, `DisableExport`, `RestrictedWebViewOnly`
  or `ProtectInClient` are therefore refused instead of shown.
- For a plain-http Online Viewer download (`OnlineViewersAllowHttp=1`)
  the address the client connected to is checked after the request has
  been sent: if the name of a listed host can be made to resolve to a
  refused address in between, one anonymous GET reaches that address; its
  answer is not read.
- A document is fetched with GetFile; CheckFileInfo's `FileUrl` is unused.
- A certificate setup made itself is replaced only by `install`, within
  30 days of its end; `wopisvc status` shows the day.
- Sessions live in the memory of the server that created them: a load
  balancer has to keep a session's requests there; a restart ends them.
