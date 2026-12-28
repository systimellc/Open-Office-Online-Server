# Security model

A WOPI server receives bearer tokens for users' documents, fetches those
documents from internal servers and runs a large document parser
(LibreOffice) on content anyone can upload. Each of those is an attack
surface; this is how each is handled.

## Trust boundaries

| Party | Trusted for | Not trusted for |
|---|---|---|
| Browser | nothing | everything it sends: WOPISrc, src, form fields, paths |
| WOPI host (allowed) | its answers about its own files | the file contents; CloseUrl, HostEditUrl; JSON shape |
| Document | nothing | it is assumed hostile |
| LibreOffice | rendering | it is assumed exploitable by a document |
| Administrator | the configuration | – |

## Requests from browsers

- **HTTP.sys** parses HTTP and terminates TLS (Schannel). Header size and
  connection timeouts are enforced by the kernel driver before the service
  sees anything; the service adds a 64 KiB limit on request bodies (the
  frame form) and a 256 KiB limit on request heads.
- **WOPISrc** is parsed by a strict URL parser (`src/common/url.c`): http(s)
  only, no user-info, no fragment, no raw non-ASCII, no backslash, and no
  numeric host spelling other than a canonical dotted quad. Then it must
  match `AllowedHosts`, and its path must be the address of a WOPI file as
  MS-WOPI defines it: a segment that begins with `wopi`, then `files`, then
  the id (`/_vti_bin/wopi.ashx/files/<id>`, `/owa/<mailbox>/wopi/files/...`).
  Without that, anybody could make the server send a request to any path
  on an allowed host. No segment may be `.` or `..`, also not spelled
  `%2e`, and no `%2f` or `%5c` may hide a separator: the path the host
  resolves is the one that was checked. Two different WOPISrc values in
  one request are refused rather than resolved.
- The **access token** arrives in the form body (never accepted in a GET),
  is copied into the session and then wiped from the request buffers. It is
  never logged and never sent back to the browser. Session memory holding it
  is overwritten before it is freed.
- The token must have the **shape of a Bearer token** (RFC 6750, 2.1:
  letters, digits, `- . _ ~ + /`, then any `=`; `wopi_token_ok`), or the
  launch is refused with 400 and a log line that names the place and the
  value of the first byte that does not fit - nothing else of the token.
  The token goes, as it is, into the `Authorization` header of every
  request the session makes to the host; before 1.0.1420 nothing but an
  encoded NUL was refused, and a CR LF in the token (`%0D%0A` in the
  form) ended that header and began one of the sender's choosing, signed
  with this server's proof key (security review of 2026-12-20, finding 1).
  The same rule holds a token the host writes into the Url of a notebook's
  section (`child_src`). Every header the WOPI client makes is checked
  again where it is made (`add_hdr`) and where the HTTP client reads it to
  join the lines (`http_hname`, `http_hval`): a control character there is
  a value that was not checked where it came in - a program error, and
  the process stops with its stack. The hosts this server serves send
  JSON Web Tokens (base64url and dots), which the rule takes.
- The browser holds only a **session id**: 256 random bits (from the
  entropy daemon, and from BCryptGenRandom when the daemon gives none:
  "The random number service", below), compared in constant time, in the URL path (cookies would be third-party
  in the host's iframe).
- **No web application firewall on the sessions.** Behind nginx with
  libmodsecurity, ModSecurity has to be off for `/oo/s/` (README, "Network
  zones"): what an open document sends there - keys, pasted text, saved
  paragraphs, pictures - is document content, and with ModSecurity on,
  saving documents fails. On the sessions the server's own checks are what
  stands: the session id above, the 64 KiB limit on bodies, the form of
  each request, and the sandboxed worker that reads and writes the
  documents. ModSecurity stays on for the rest of `/oo/`, where the
  launches come in.
- The pages that show a document contain **no script**. CSP:
  `default-src 'none'`, styles from our origin only, frames from our origin
  only, `frame-ancestors` limited to the allowed hosts, `form-action
  'none'`, `base-uri 'none'`. Every response: `nosniff`, `Referrer-Policy:
  no-referrer`, `Cache-Control: no-store`, HSTS. Nothing is kept by a
  browser but the static files of a build under that build's address
  and, asked about every time, the discovery document. Three pages
  have a script - the start page, and the editor and broadcast frames
  where those are enabled; each loads one file from our origin, and no
  page has inline script.
- The exception is the **start page**: one script (`start.js`, the copy
  buttons) from our origin, no inline script, `form-action 'self'`,
  `frame-ancestors 'none'`. Without the script the page still works.
- Scripts, the style sheet and images are addressed with the version of
  the build in their path (`/oo/static/<version>/...`) and may be cached;
  a new build has new addresses, so no browser runs an old script against
  a new server. Pages are never cached.
- **Error pages** say which side to look at and carry a reference, nothing
  else: what a host answered, what LibreOffice reported, paths and names
  are in the log line with the same reference.
- Every value from the host shown in a page (file name, brand) is
  HTML-escaped; **CloseUrl** becomes a link only if it is an https URL of an
  allowed host (no `javascript:`), and so does **HostEditUrl** ("Edit in
  browser" in the bar of a view) - which is shown only where the edit
  launch would edit, so it never leads a user to an editor the server
  would refuse them.

## The log

One line per request, without query string or token; session ids are
shortened - to six characters, followed by what was asked of the session
(`/oo/s/6Cozdv.../events`). (A health probe that is told `OK` leaves none:
a monitor asks every few seconds. Nor do an editor's polls, tiles, input
and selections that were answered with 200 in under a second: they are
counted, and the editor's line when it leaves says how many.) Text that comes from outside - a file name from
CheckFileInfo, the host's `X-WOPI-ServerError`, what the worker reports -
passes through one function before it is written to the log file or the
Event Log: control characters (also the C1 range and the Unicode line
separators) are replaced by `?`, and a message is cut after 8192 bytes. A
crafted file name cannot add lines of its own.

What the worker reports is the one text that comes from inside the
sandbox: why it failed, or - for a worker the service had to end - which
step it was in, where its threads were waiting and which windows it
showed. The worker writes that into a file in its job directory; the
service reads at most 4500 bytes of it, from a plain file only, after the
worker has ended, and uses it for the log line and nothing else. The
looking is done by the worker on itself, with a second thread, and not by
the service from outside: walking through the memory of a process that a
document may have taken over is no work for the process that holds the
keys. The names in such a line are read from the modules as they are
mapped in the worker - through reads that fail instead of faulting, with
counts capped at what the file format can hold, and tested against a
directory of nonsense; the walk through a thread's stack runs under an
exception handler. What a compromised worker gains by making all of that
lie is a wrong line in the log.

A worker that delivers says one thing more: which fonts the document
asked for and LibreOffice did not have (README, *Fonts*). Those names
come out of the document, so they are text from outside twice over. They
take the same road - a second small file, at most 1200 bytes of it read,
into the log line of the document and nowhere else, on one line whatever
is in it. Which of the names LibreOffice lists are really missing is
worked out by the worker, inside the sandbox: that takes reading
LibreOffice's list of fonts, which is text of the same origin.

**Fonts for the workers.** The service keeps a directory of font files
(`fonts` in the data directory, or `FontsDir`) and copies its files into
the job directory of every document, where the worker loads them for its
own process. What that adds:

- The font files are an administrator's. The directory is as closed as
  the data directory - a font file is parsed by Windows and by
  LibreOffice in every worker, so whoever can write there chooses what
  every worker parses. Inside a worker that is the position a document
  is in already; the worker stays what it is, a process that is not
  trusted.
- The service does not parse them. It reads the first sixteen bytes of a
  plain file (no link, no directory) to tell a font from something else,
  and copies. The copies get the access rights of the job directory; a
  worker cannot change the files they were copied from, and reads no
  other directory for them.
- A worker gets 256 files and 64 MB at most, however many there are.
- `FontAliases` goes into the profile of every job, an XML file whose
  other lines switch macros off. LibreOffice drops a profile it cannot
  read, so an entry that broke the file would take those lines with it:
  only pairs of names that are text (valid UTF-8, no control character,
  100 bytes at most) go in, escaped for XML, 32 at most, and if the table
  cannot be built the profile is written without it. The tests read the
  profile back with `<`, `&` and a quotation mark in a name.
- The lists of fonts that the self-test's first worker writes are text
  from the sandbox like its other notes: read from plain files after the
  worker has ended, a bounded number of bytes, every name cleaned as a
  log line is, into `logs\fonts.txt` and nowhere else.
- `wopisvc selftest` reads the list of fonts in `HKEY_CURRENT_USER` of
  the administrator who runs it and prints their names on that console.
  The service reads no user's registry and no user's profile.

**What the worker does to LibreOffice inside its own process.** On
Windows it has LibreOffice's main thread make its calls (README, *When
something does not work*, says why LibreOffice needs that). For this it
puts a window procedure of its own in front of the procedure of the
window LibreOffice keeps for its main loop, and posts that window a
message for each call. Both are done to a window of the worker's own
process - found among the windows of that process, and the job the worker
runs in lets it use no other process's windows - and neither needs a
right the worker would not have had anyway: the code that is called is
the worker's, in the worker's address space, with the worker's token.

**Fonts.** Before each self-test the service has Windows load the font
files that are installed for all users into its session (README, *Fonts*, says why a
service needs that). The list is the one under `HKEY_LOCAL_MACHINE` that
only administrators can write, and the files are the ones Windows itself
loads from it at its next start: the service asks for what Windows would
do anyway, sooner. It adds nothing to that list and takes nothing from
it. Fonts that one user installed for himself are in his profile and his
part of the registry; the service account cannot read either, and does
not try.

`/hosting/health` and `/hosting/heartbeats.ashx` answer anybody who can
reach the server. What they give away is whether the service runs and
whether its last self-test failed - not why.

A request line begins with the address the request came from. If the
request has an `X-Forwarded-For` header, the line begins with the
addresses of that header instead, followed by `via` and the address the
request came from. The header is text from whoever sent the request:

- it is shown only if all of it is IP addresses (with or without ports),
  rewritten from what was parsed - digits, `a` to `f`, `:`, `.`, and `, `
  between addresses; of a long list the last four. Several lines of the
  header are read as one list. Anything else, and more than 512 bytes or
  eight lines of it, is shown as `?`;
- it decides nothing. No rule of this server looks at it: not the host
  lists, not the session table, not the gate.

Whether it is true is the reverse proxy's doing, not this server's: a
client that reaches the server past the proxy, or a proxy that passes the
header on as it came, lets anybody choose the addresses before `via`. The
address after `via` is the one Windows reports for the connection.

## Requests to WOPI hosts (SSRF)

- Only to allowed hosts; every address the name resolves to, and the
  address WinHTTP actually connected to, must not be loopback, link-local
  (including 169.254.169.254), multicast or unspecified. Private ranges are
  allowed: hosts are internal servers. An IPv6 address that carries an
  IPv4 address is judged by the one inside (IPv4-mapped `::ffff:a.b.c.d`,
  NAT64 `64:ff9b::/96`, 6to4 `2002::/16`); the deprecated IPv4-compatible
  form `::a.b.c.d` is refused altogether.
- The token is sent in the URL, as hosts expect it, and as
  `Authorization: Bearer`, as MS-WOPI requires; every call carries an
  `X-WOPI-CorrelationId` (a random UUID, also the reference on an error
  page) so that both sides' logs can be matched.
- **No redirects** (a redirect would carry the token elsewhere), no
  automatic Windows logon (the service would answer NTLM/Kerberos challenges
  with the machine account), no cookies, no proxy auto-detection.
- TLS 1.2 or 1.3, certificate validated against the Windows trust store.
- Every request is signed with the **proof key** (RSA 2048, PKCS#1 v1.5,
  SHA-256), current and previous key, with a timestamp, as MS-WOPI defines.
- Responses are size-limited while reading (CheckFileInfo 1 MiB, GetFile
  `MaxFileSizeMB`). CheckFileInfo must be strictly valid JSON in UTF-8;
  duplicate members that the server reads are refused (different JSON
  parsers would disagree about them).

## Online Viewers (documents opened by their address)

`/op/view.aspx?src=<address>` makes the server fetch a document for
whoever asks – request forgery by design. The server:

- opens nothing unless `OnlineViewerHosts` lists the host (empty by
  default); Office Online Server has only an on/off switch for this;
- parses URLs with the same strict parser as WOPISrc; the HTTP client's
  address checks apply; the GET is anonymous (no token, no proof, no
  automatic logon, no cookies) and follows no redirect; https unless
  `OnlineViewersAllowHttp`;
- accepts file share paths only in a strict form (`src/common/viewer.c`,
  `unc_check`): a server name by the URL host rules (so no `\\?\` or
  `\\.\` device paths, no WebDAV `@SSL`/`@port` forms, no numeric
  spellings), plain Windows names (no `..`, no `:` streams, no trailing
  dots or blanks, no device names), no administrative shares (`C$`,
  `ADMIN$`, `IPC$`). The server name must resolve to an allowed address,
  and the path is opened as `\\?\UNC\...` (no Win32 normalisation), as a
  plain file only (no directory, no reparse point);
- requires a supported extension in the address and content matching it,
  as for WOPI documents; the size limit applies while reading.

The SMB client logs on to a listed file server with the computer account
on its own; that is why the list exists. *Authenticated Users* and *Domain
Computers* include that account: whatever those groups may read on a
listed file server, every visitor of the start page can open. Pages that
embed a viewer frame must be on a WOPI or viewer host (`frame-ancestors`).

What an anonymous visitor can use up is bounded, so that it is not taken
from the users of the document libraries:

- viewer sessions have a quarter of `MaxSessions`. When it is full, a new
  one replaces a viewer session that no request is using at that moment:
  the oldest whose document was never asked for, otherwise the one unused
  for longest. A session whose document is never asked for is dropped
  after two minutes;
- documents are prepared (downloaded, converted) by at most `Threads` - 2
  requests at a time, and viewer documents by at most half of those. A
  request beyond that gets a page that asks again after five seconds; it
  does not occupy a request thread while it waits.

The request rate of one client is not limited. Where the server can be
reached from outside the intranet, limit `/op/` at the reverse proxy.

## Proof keys

CNG machine keys of the Microsoft Software Key Storage Provider, created
non-exportable by setup. ACL: SYSTEM and Administrators full control,
`NT SERVICE\OpenOfficeOnlineServer` read (use). `wopisvc rotate-proof-keys` replaces the
old key and makes it current; the previous current key stays published as
"old", and every request is signed with both. The service picks the new
keys up without a restart.

A host verifies with the public key it read from discovery when it was
connected, and keeps that key: SharePoint until `Update-SPWOPIProofKey` is
run there. The second signature is for such a host - after one rotation it
still verifies, with the key it has; after a second one it does not. Run
the cmdlet after every rotation ([HOSTS.md](HOSTS.md)).

The keys stay on the computer through an upgrade and through an uninstall,
with the configuration: an installation that follows signs with the keys
the hosts know. `wopisvc uninstall --purge` deletes them. A server that is
set up on another computer has new keys, and the hosts have to read
discovery again.

## Documents and LibreOffice

A document is assumed to be crafted to exploit LibreOffice. Defences, in
order:

1. **Content check**: the file's signature must match its extension
   (ZIP for OOXML/ODF, OLE2 for the binary formats, `{\rtf` for RTF,
   `%PDF-` for PDF). LibreOffice sniffs content and would otherwise route,
   for example, an HTML page named `.docx` through its HTML import.
2. **Profile**: a fresh LibreOffice profile per job with macros disabled
   (security level 3 and execution off), active content off, links to other
   files and URLs never updated, Calc formulas never recalculated on load
   (`WEBSERVICE()`, `INDIRECT()`), no update check, no lock files, the
   printer a document names not looked for, no OpenCL, rendering in memory
   instead of through the graphics driver, no recovery copies. Java is not
   a profile setting: do not install a Java runtime on the server.
3. **Batch mode**: LibreOffice never waits for an answer (a damaged
   package would otherwise make it wait forever for "repair?").
4. **Sandbox** (one process per conversion) - see the next section for
   what it does and does not keep a compromised worker from:
   - job object: one process only, memory limit, CPU-time limit, no
     clipboard/desktop/global atoms/other windows, killed with the job
     (an edit worker, which lives for a session, has a memory limit of
     its own and no limit on CPU time; what bounds it is the deadline of
     each of its replies);
   - a token without privileges, with restricting SIDs, at low integrity;
   - no console: for a program without a window that would be a second
     process (conhost.exe) running under the worker's token;
   - mitigation policies: no extension points, no remote images, forced
     ASLR, heap termination, no child processes;
   - a Windows Firewall rule that blocks all outbound traffic of
     lokworker.exe;
   - minimal environment, no inherited handles; DLLs only from System32,
     the program's own directory and the LibreOffice directory (never the
     current or the job directory, never PATH).
5. **Afterwards**: the service opens the result only if it is a plain file
   (no symbolic link, junction or second hard link - the worker could plant
   one to make the service serve another file), checks that it is a PDF,
   and deletes the input and the profile at once. Cleanup never follows
   reparse points (a junction planted by the worker cannot redirect a
   deletion).

## What a compromised worker can and cannot do

The worker runs as the service account - the account that owns the data
directory and may use the proof keys. What separates it from the service
is its token and the firewall rule. With the defaults:

**Files and registry.** The token carries restricting SIDs: Windows grants
an access only if the object allows it to the service account *and* to one
of the listed SIDs - a SID made for this one worker, the SID of the
workers' window station and desktop, Everyone, BUILTIN\Users, RESTRICTED
and the logon session.

- The worker's SID is granted on its own job directory and nowhere else.
- The data directory, the log, other job directories and the proof keys
  grant none of these SIDs: the worker cannot read them. The log directory
  additionally carries a medium integrity label with "no read up".
- What every local user may read, the worker may read: Windows,
  LibreOffice, fonts, HKLM - and any other file on the server whose
  permissions include *Users* or *Everyone*. Do not keep such files on
  this server if they matter.
- It can write only where both checks grant it and the object carries the
  low integrity label: its job directory.

**Window station and desktop.** LibreOffice creates windows - hidden ones
- even when it only converts, so a worker needs the window station and
desktop it is started on: those of the service's logon session, which the
workers share with each other and with the service. Windows creates them
for the service account alone. At start the service therefore

- adds one entry to each of the two access control lists, for a SID that
  every worker has among its restricting SIDs and nobody else is given
  anything for (`S-1-0-2718281828-3141592653`, the same on every server).
  It grants what a program needs to have windows of its own: on the
  window station, reading attributes and the atom table; on the desktop,
  creating windows and menus and reading and writing objects. Not hooks
  (a hook runs the code of whoever sets it in other processes on the
  desktop), not the clipboard, not creating desktops, and no right to
  change the two objects;
- gives the desktop the low integrity label: a process cannot create a
  window on a desktop labelled above it.

Neither lets anybody else in - both lists still ask for the service
account as well. What a worker may do to the windows of another worker or
of the service is limited by the job object (no handle of a window outside
its job, an atom table of its own, no clipboard) and by the rights above.
The workers do not have a desktop each: that separation rests on the job
object.

**Processes.** The service process, and every other worker, grant access
to SYSTEM, Administrators and the service account only - and to that
worker's own SID. A worker cannot open, read or end the service or
another worker.

**Network.** The firewall rule blocks every connection lokworker.exe makes
itself. The service checks at every start (and `wopisvc selftest` on
request) that Windows Firewall is on for the active network profile and
that the rule is in effect, and writes an error to the Event Log if not.
Where Group Policy makes local rules ineffective, it says that it cannot
tell: the policy then has to contain the block. Not covered by a rule on
the program, because the worker does not make these connections itself:

- **File shares.** A path like `\\server\share` is opened by Windows' SMB
  client, which logs on as the computer account. A compromised worker can
  read and write what that account may on any file server it can reach,
  and can carry data out that way. Limit outbound SMB (TCP 445) from this
  server at the network or with a firewall rule of your own - to the file
  servers in `OnlineViewerHosts` if file share viewers are used, to
  nothing otherwise. Keep the WebClient (WebDAV) service disabled.
- **Name lookups** are made by the DNS Client service. A lookup carries a
  few bytes out to whoever runs the domain that is asked for. Only a
  resolver that answers internal names alone closes that.

**Each restriction has a switch** for the case that LibreOffice does not
run under it (`SandboxRestrictedSids`, `SandboxLowIntegrity`,
`SandboxMitigations`). The self-test tries each of them alone, says for
each whether the test document converts and if not why, and names the
ones that can stay on; a switch that is off is reported at every start.
With
`SandboxRestrictedSids=0` the worker can read whatever the service account
can: the log, other users' documents while they are being converted, the
memory of other workers.

**What has been seen on Windows, and what has not.** Version 0.2.390 on
Windows Server 2025: with all three restrictions switched off the worker
converted the test document; with any two of them on it ended while
Windows was still starting it (exit code 0xC0000142). Two causes were
found and removed - the worker's console, and the window station and
desktop that let in the service account only (see above). Version 0.2.430
on the same server: the self-test passes with all three restrictions on,
and a text document from SharePoint is converted and shown. Which of the
changes it took is not known: that installation had also had copies of
five DLLs of Windows from the build machine next to the programs (*The
service*, below), which went with the same version.

Passed with a text, that is. The same version converts no spreadsheet
and no presentation on that server - the worker does not come back, with
the print spooler running or stopped. The version after it, 0.2.440,
tried a spreadsheet in its self-test and, when that failed, tried it
again without the restrictions: it fails with them switched off as well,
so the sandbox is not the cause. What is, the same version's time-out
lines showed - two threads of LibreOffice waiting for each other, which
has nothing to do with rights (README, *When something does not
work*).

## Editing and broadcast

Both are off by default (`EnableEditing`, `EnableBroadcast`). **Editing
is not ready for production use:** the code review of 2026-11-29 found
defects that end edit sessions and lose work. Those with a bearing on
security are fixed; of the others, some are still open (the README lists
what editing does and does not do yet). What is built:

- **One worker per document.** Everybody who edits a document shares one
  LibreOffice process, each with a view of their own; that is what makes
  their changes visible to each other. The worker runs in the sandbox
  described above, holds this one document, and talks to the service
  over two pipes - its ends of them and the null device are the only
  handles it inherits.
- **Warm workers** (from 0.53.0; README, "Warm workers") change when a
  worker is started, not what it is. A warm worker is started before
  its document is known - the same program in the same sandbox, with a
  job directory, a SID and a profile of its own - and waits. Its first
  frame names its document: a file name in its own job directory, which
  the worker checks before it opens anything (lokworker.c, warm_open) -
  one separator, no further one, not `.` or `..`, at most 4096 bytes.
  Then it is that document's worker and ends with it: a warm worker is
  never given a second document, so what one document leaves in a
  LibreOffice cannot reach another, as before. Those that wait are ended
  after an hour, when there are more than the open documents call for,
  and when the service stops, and their job directories are deleted
  with them.
- **The session id is the credential** for a session's tiles (the
  document's content), its input and its save. It is in the path of those
  requests and in a `data-sid` attribute of the editor page, never in a
  cookie or a script.
- **What an editor may send** is what the editor page sends, up to 64
  events in a request - checked, all of them, before the first is
  applied:
  - *keys*: a Unicode character or a key code; Shift and Ctrl only with
    the eight keys that move the cursor, where they select and move by
    words, and Shift with Return and Tab - with any other key they would
    reach LibreOffice's own shortcuts, which nobody has reviewed for a
    shared server; no function key, but F2 in a spreadsheet (it edits
    the cell) and in a presentation (it edits the selected shape's text);
  - *the mouse*: a click or a move with the left button, at most a triple
    click, with Shift or with nothing. In a presentation (from 0.53.0) it
    drags shapes, and a release after a move counts as a change;
  - *commands* by their exact names, one list for each kind of document
    (`wf_uno_allowed`). Both kinds: bold, italic, underline,
    strikethrough, clear formatting, select all, undo and redo. A text,
    eleven more: sub- and superscript, the four alignments, bullets,
    numbering, the two indents, a page break. A spreadsheet (from
    0.30.580), twenty-three more: the six alignments, wrap text, merge
    and centre, five number formats and the two for decimals, rows and
    columns inserted and deleted, AutoSum, the two sorts, selecting a
    column and a row. A presentation (from 0.53.0), a list of its own of
    twenty-one: the text's formatting where Impress has the same command
    (bold, italic, underline, strikethrough, sub- and superscript, the
    four alignments, bullets, numbering), select all, undo and redo,
    Impress's clear formatting and its larger and smaller font, and a new,
    a duplicated and a deleted slide - which the worker does not pass on
    for the last slide, and the new and the duplicated not for a 256th
    slide. Each was sent to LibreOffice 24.2 and watched: it
    changes the document or the selection and opens no dialog - a dialog
    in a worker is a window nobody can answer, and the session of
    everybody in the document would wait for it. Left out after that:
    inserting and deleting cells and Backspace's "delete contents"
    (dialogs). Merge and centre asks when a cell but the first has
    content; LibreOffice closes that dialog unanswered and merges
    nothing;
  - *a value* for one of thirteen things: a font or a paragraph style (a
    name: well-formed UTF-8 of at most 100 bytes without control
    characters), a font size (1 to 999.9), the colour of the letters, of
    the highlight or of a spreadsheet's cells (0 to 16777215, or -1 for
    none), what a cell holds (as such a name, of at most 8 KB), a cell or
    a range to go to (`B7`, `A1:C4`, nothing else), and a workbook's
    sheets: one to go to, to add a sheet after or to delete - named by its
    place and its name (`2:Costs`), and acted on by the worker only where
    the sheet at that place has that name and is not hidden, as the view
    sees the workbook at that moment, so that a place that has moved with
    another editor's change deletes nothing nobody chose, and never the
    last sheet shown -, and a new name for the sheet shown (1 to 31
    characters, none of `[ ] : * ? / \`); a presentation's slide to go to
    (from 0.53.0), named as a sheet is and gone to only where the slide at
    that place has that name - by the view's part (`setPart`), not by a
    command. From 0.54.0 a presentation's ribbon: a shape or a text box
    by a name of the server's list, a table of at most 20 by 50, a layout
    of LibreOffice's sixteen, the slides' size (one of two), a slide's
    background colour, a slide moved (named as above), the notes page, a
    transition and its variant by their places in LibreOffice's gallery,
    a duration or a time of 0.01 to 60 seconds, an animation by its
    category and its row of the effects the page offers - each checked
    against those lists by the service and by the worker. Transitions and
    animations are set by events for the widgets of the view's sidebar,
    which the worker writes from those numbers alone; no page names a
    widget or an event. A text takes a text's, a spreadsheet a
    spreadsheet's, a presentation its own: the font, the size, the two
    colours, the slide and the ribbon's. The page says *which* and the
    value; the command and its arguments are written by the worker
    (`wf_arg_command`), a name as the inside of a JSON string. No command
    name and no argument name ever comes from a page - that is how
    `.uno:InsertGraphic?FileName:string=...` stays out, and it is also
    what keeps a dialog shut: `.uno:Color` with an argument of another
    name opens the colour picker;
  - *text to paste*: at most 65535 bytes of well-formed UTF-8, lines and
    tabs and no other control character. It reaches LibreOffice as plain
    text - or, into the cells of a spreadsheet, as an HTML table that the
    worker writes from it, every character of the text escaped: Calc
    opens a dialog for plain text of several lines. What a clipboard
    holds besides - HTML, pictures - would be content of unknown origin
    for LibreOffice's importers in a session that already has a
    document, and is not passed on;
  - *a presentation's picture* (from 0.54.0): uploaded in parts of at
    most 64 KB, in order, at most 16 MB in all, into the edit session's
    own folder under names of the service's; then looked at - its first
    bytes must be a PNG's, a JPEG's, a GIF's or a BMP's, or it is refused
    and the log says so - and written as `pic<n>.<ext>`, the one name the
    worker is told. A page cannot name a picture (the service refuses
    `WF_ARG_PICTURE` from it): what LibreOffice inserts is a file the
    service wrote and looked at, never a path of a page's;
  - *a spreadsheet's zoom and window* (`client`): a tile's zoom and an
    area below 2^30 twips, from which the worker writes the request for
    the headers itself;
  - *formulas* are what a user types into a cell, and the dangerous ones
    are switched off where they act, not looked for where they are
    typed - `INDIRECT` builds a reference from text at any time. The
    workers' LibreOffice never updates links (lo_profile.c): a formula
    that refers to a file of the server - `'file:///.../[x.xlsx]Sheet1'!A1`,
    directly or through `INDIRECT` - gets `Err:540` and nothing of the
    file (e2e.py tries both, in Excel's syntax, which the editor reads
    formulas in - and in which a LibreOffice without that setting reads
    the file -, with a file the worker can read), `WEBSERVICE`
    and `DDE` get nothing. `CELL("filename")` names the job directory the
    document was copied to; `INFO("system")` the operating system.

  LibreOffice knows hundreds of commands, among them ones that take a
  file name or other arguments; which of them LibreOfficeKit would refuse
  by itself has not been examined, so none but these is passed on:
  the service refuses everything else before it reaches the worker, and
  the worker checks again. Input for a view the worker does not know is
  refused. The numbers of a tile have bounds as well, checked in the same
  two places: at most 1024 pixels a side, at a zoom of 1 % to
  800 % and a position below 2^30 twips. LibreOffice never sees a value
  no page would send - one tile request for a single twip on 4096 x 4096
  pixels used to end the worker, and with it the session of everybody in
  the document.
- **What an editor is told** comes from the worker, which is to say from
  the sandbox, and is treated as that. The cursor, the selection and the
  size of the document are numbers and are written as numbers. The
  states of the commands (the name of a font, "Page 2 of 7"), a cell's
  address and content, the names of a workbook's sheets and the labels of
  its headers,
  and the names of fonts and styles are text that a document can choose: the
  service takes a state only for a command of its own table, cuts it,
  replaces what is no well-formed UTF-8 and every control character, and
  writes it as the inside of a JSON string; the page puts it into the
  ribbon as text, never as markup. The selected text - for the clipboard
  - is served as `text/plain` with `nosniff`, at most 4 MB of it, and
  only if it is well-formed UTF-8; it is content of the document, under
  the same credential as the document's tiles. A tile comes with a number
  for each band of its pixels, by which the page says what it already
  has; the number is made from the pixels, says nothing that the pixels
  do not, and is no secret.
- **Unsaved is what was typed, not what was repainted.** A document
  counts as changed - and is written back to its library by the server a
  minute later - when input that can change it was passed on: a
  character, a deletion, a command, a value, pasted text. Clicks, the
  keys that move the cursor and "select all" do not make it so - nor, in
  a spreadsheet, Return, Tab and F2, which go from cell to cell or start
  and end the editing of one (what was typed into it counted already),
  selecting a column or a row, or the name box. Two things the mouse
  does in a spreadsheet would change it - a dragged selection is moved,
  the corner of the cell cursor fills - and the page does not send them
  (a press inside a selection first selects the one cell, a press on
  the corner is moved off it). It is so
  from the moment the worker has taken such input, also when the request
  it came with fails afterwards (a later event refused, an answer that
  does not parse): a change the page was not told of is still a change,
  and is saved like any other. LibreOffice's reports of repainted areas, which is what counted before
  0.30, come for more than changes; a document that was only opened was
  saved back, under the name of whoever had looked at it.
- **The editor frame's policy** allows its own script and requests to our
  origin (`script-src 'self'`, `connect-src 'self'`), nothing inline and
  nothing foreign - no inline script and no style attribute, also not in
  the ribbon, whose markup is a file of the server's (`web/editor.html`)
  and the same for every document; the broadcast frame additionally
  frames the PDF from our origin. The page uses the clipboard only when
  its user copies, cuts or pastes - by the keys, where the browser hands
  the clipboard over for that moment, or by a button, where the browser
  decides whether a page may.
- **Locks and saves.** A document has one lock on the host, taken with
  the first editor's token and released when the last editor leaves or
  the worker fails. The id of that lock is `oos-` and the HMAC-SHA-256 of
  the document's WOPISrc under a key of this server (`lock.key` in the
  data directory, 32 random bytes made at the first start). A host stores
  a lock id, hands it to every other WOPI client in a conflict and may
  log it, so it must open nothing here - it used to be the first editor's
  session id, which opens everything that session may do. It is the same
  after a restart: a server that was stopped or failed finds its own lock
  on a document and renews it, instead of being told for half an hour
  that somebody else is editing. And it is this server's alone, also in a
  farm: two servers with the same id for a document would each renew the
  other's lock and overwrite each other's saves. While a document is
  open the lock is renewed every ten minutes, by the poll of whoever has
  it open. If the host turns out to have dropped it, it is taken again -
  and kept only if the file still has the version it was loaded from or
  last saved as; if the file changed meanwhile, or somebody else holds
  the lock, the session ends for every editor: a save from here would
  replace a change nobody here has seen.
  Every save is a PutFile with the token of the user who saved. In a farm
  only one server opens a document for editing at a time: the host's lock
  refuses the second (WOPI Lock, 409).
- **Broadcast** shows the converted PDF. The first presenter to open a
  show drives it; only that session can set the slide. Attendees follow:
  they can read the number of the current slide and cannot set it.

- **One file under two addresses is two documents.** A document is known
  here by its WOPISrc. The same file opened through another address of
  its library gets a session of its own, which the host's lock then
  refuses; the page says that the document is being edited in the
  browser elsewhere. Joining that session instead - the lock on the file
  would tell which - is deliberately not done: a lock id is nothing a
  host keeps from those who may only read a document, and whoever knows
  it can put it on a file of his own and open that one here. He would be
  let into the editing of a document he has no right to change.
- **What a save uploads** is the file the worker wrote, opened like
  every file a worker writes: a plain file, or not at all. A worker that
  has been taken over cannot put a link where its document belongs and
  have the service send the host a file only the service may read.

### The reading view

From 0.30.600 on a Word document that is viewed is shown by an edit
worker too (README, *The reading view*), and is on by default
(`ReadingViewDocuments`, 16). What keeps it a view:

- **Its session takes no input but what selects.** The router gives a
  reading view's session the load, its tiles, the poll, the page
  rectangles, the selected text (to copy it), input, close, the PDF and
  the PDF view - and answers 404 to paste, the lists, a spreadsheet's
  area and save, before any of them reaches a handler. Input from a
  reading view is held to what selects (input_event, wframe.h): the
  selection set at a point by LibreOfficeKit's `setTextSelection`, the
  keys that move the cursor with Shift, and three commands that select -
  all, a word, a sentence. No character, no mouse event, no other key,
  command or value: one of them in a request refuses the whole request
  (400). Not the mouse, because the readers of one version share one
  document: a press on selected text and a move would drag it, a click
  would tick a check box, a drag would shift a picture, and the others
  would see it. The page sends nothing else either; that is a second
  lock, not the first, and the worker checks keys, commands and
  selections again against its own lists.
- **No lock, no write.** It reads the file with GetFile, as the PDF view
  does, under the same `CheckFileInfo` checks; it takes no WOPI lock and
  never calls PutFile. A document whose host forbids
  printing or copying is refused as before.
- **Shared only with readers of the same version.** Readers share a
  worker when the host named the same `Version` of the same `WOPISrc` to
  each of them - the same bytes. The key of such a document is
  `read <length of the WOPISrc> <WOPISrc><version>`, which no editor's
  key (a WOPISrc) and no other reader's can be. Where the host names no
  version, a reader's document is keyed by his session id and shared with
  nobody.
- **A bounded cost.** Each document is a LibreOffice for as long as a
  page reads it. At most `ReadingViewDocuments` are open at once, beside
  the 256 places all documents share; beyond that, the page shows the
  PDF. Online Viewer sessions, which anybody can create, never get one.
- **Its errors stay apart from the PDF's.** Why a reading view's (or an
  editor's) document could not be opened is kept in a field of the
  session of its own (`edit_error`): the PDF of the same session (Print)
  reads its message without a lock once it is settled, and the two must
  never write one string at once. For the same reason the loads of one
  session run one after the other (a mutex of the session's): a page
  that sent two at once could otherwise have had two threads free one
  string twice - in an edit session as much as in a reading view.

### Workbooks in the reading view

From 0.30.650 a workbook that is viewed is shown by an edit worker too
(README, *Workbooks in the reading view*) - a reading view, with all of
the above, and what a spreadsheet adds:

- **No click, as for a text.** In a spreadsheet the mouse changes cells:
  a selection dragged with it is moved, the corner of the cell cursor
  fills what it is dragged over, a double click edits a cell, a click
  opens an AutoFilter's list and sets a filter. The page goes to the cell
  under the mouse by its name instead (`.uno:GoToCell`, made by the worker
  from a value it checks: a cell or a range of letters and digits).
- **What the session takes** (input_event, wframe.c): the keys that move
  the cell cursor, alone or with Shift and Ctrl (to the end of the data,
  to the sheet before or after), Return and Tab alone or with Shift -
  none of which edits a cell where none is being edited, and nothing
  starts the editing: no character, no F2, no Backspace, no Delete, no
  click; the values "where to go" and "which sheet" (wf_read_arg_ok) and
  no other; the commands that select all, a column, a row. A request with
  anything else in it is refused whole (400). Its session has the area
  and the headers of the grid (`client`), which a text's reader has not,
  and no pages; paste, the lists and save do not exist for it.
- **A view of one's own.** Each reader has their own cell cursor and
  sheet; what one does is seen by nobody else, and selecting changes
  nothing that is saved - and nothing is ever saved.

### Presentations and meetings

From 0.30.640 a presentation that is viewed, and a presentation shared in
a meeting of Skype for Business (`present`, `attend`), is shown by an
edit worker as well (README, *Presentations*) - as a reading view, with
everything above, and:

- **Nothing of a reader reaches the view at all.** The readers of a
  presentation - presenter and attendees included - share one view of it
  (doc_attach): a slide is painted as the part it is (`paintPartTile`),
  whatever slide the view is on. Their sessions have the load, the tiles,
  the poll, the PDF, the PDF view and close, and a meeting's the slide
  and the state - and 404 for input, the selected text and the pages,
  which a text's reader has. A reader who leaves does not close the view
  the others see; it ends with the worker.
- **A slide is one of those there are.** The service takes a slide's
  number up to 4095 (as any part), and the worker refuses one beyond the
  presentation's last before LibreOffice sees it.
- **Who drives a meeting.** Only a session the host launched as the
  presenter (`present`) sets the slide, compared in constant time; from
  0.30.640 it is the one that arrived last. An attendee can read which
  slide is shown and nothing else. A page that is left (close) leaves the
  meeting, so a presenter's page that is gone no longer drives it.
- **The meeting's page in an old browser.** The page is written for the
  browser of the Skype for Business client, Internet Explorer's engine,
  and asks for its newest mode (`X-UA-Compatible: IE=edge`). That browser
  does not apply `Content-Security-Policy`; the page holds what the policy
  would hold it to all the same - no inline script, no style attribute,
  requests to its own origin only, every text from the server or the
  document put in with `textContent` - so nothing depends on the policy
  being applied there. The frame it shows the PDF in, where it shows the
  PDF, is of its own origin.
- **A presentation that is edited** (from 0.53.0) is not a reading view:
  each editor has a view of their own, as in a text, and the rules for
  editors above. The pictures of the slides beside the slide are painted
  by a view of the worker's that no page names and no input reaches
  (`lokworker.c`, `g_thumb`); the reports of changed areas that view and
  the load-time view are sent are not taken - they are moved from slide
  to slide for the painting. One of more than 256 slides is not edited.

## The random number service (entropyd, from 1.0.1800)

The package installs the entropy daemon of the base library as a second
service (README, "The random number service"; the daemon's design and
its own Zero Trust rules are in `base/entropyd/README.md`). What the
installation adds to that:

- **No rights.** The service runs as `NT AUTHORITY\LocalService` with the
  one privilege every program has (`SeChangeNotifyPrivilege`), not as
  SYSTEM: it makes a pipe, reads a timer and counters, and may send NTP
  questions.
- **Its settings are where only administrators write** (from 1.0.1830):
  the values of the service's own key,
  `HKLM\SYSTEM\CurrentControlSet\Services\entropyd\Parameters`. The
  daemon reads them at every start and, as LocalService, cannot change
  them; its service has no command line. (Until 1.0.1820 the settings
  were words in the service's command line, written by the installation
  from values of the server's key.) What it reads is data from outside to
  it, as its command line is: a number is digits within its bounds, a
  name is printable ASCII within its room, a list of time servers is one
  to four names without a blank - and a value that is not is **never
  replaced by a default**: the daemon does not start and says which value
  it was. A random number generator that runs on a setting nobody chose
  is worse than one that does not run, because nobody looks.
- **What the installation writes there is checked first**, and more
  narrowly than the daemon checks: a time server is letters, digits, full
  stops, hyphens and colons; the pipe's name is letters, digits, full
  stops, hyphens and underscores; neither begins with a hyphen
  (`policy_entd_hosts`, `policy_entd_pipe`, tested in `unit`). A value
  that is not stops the installation, with its name.
- **Nobody else's service is touched.** A service `entropyd` that this
  installation did not make is neither changed nor removed, and neither
  are its settings (`EntropydService` in the configuration, which only
  administrators can write, says whose it is).
- **It cannot stop the server's installation**, and a daemon that does
  not start is a warning in `install.log` - from 1.0.1830 with the
  reason, which the daemon's service ends with as an error number of its
  own. A server that is installed without its random number service is a
  state an administrator has to be able to see: the installation's log
  says it, the service is not running, and the server's own log says
  that its random numbers come from Windows.
- **The daemon is a program by itself**; the server's programs do not
  link it. From
  1.0.1830 the server asks it, through its pipe, with a client of its own
  (`winrnd.c`: the protocol is four bytes there and a status byte and the
  bytes back).

### The server's random numbers (from 1.0.1830)

Every random byte the server uses - session ids, the key of the lock
ids, the names of the job directories, the workers' SIDs, the ids of its
requests to a host - is asked for in one place (`rnd.c`), which asks the
daemon and takes Windows' generator (`BCryptGenRandom`) when the daemon
gives none. `check_projects.py` fails on a source that calls either
generator itself.

- **Why both.** The daemon's bytes rest on a noise source this product
  measures, health-tests and conditions itself, as NIST SP 800-90B asks;
  Windows' generator is a good one that the product cannot look into.
  The server must not stop because a second service is down, and it must
  not use anything weaker than Windows' generator: so that is the one
  that stands in, and nothing else ever does. A block of random bytes is
  the daemon's or Windows', never part one and part the other.
- **It is never silent about which.** The log has a line at every start
  and at every change, as a warning when the daemon gives none - once for
  an outage, with the reason. A server that runs on Windows' generator
  for weeks because a service did not start is visible in its log from
  the first minute.
- **Whose pipe it is.** A named pipe belongs to whoever makes it first.
  While the daemon runs, that is the daemon: it makes the first instance
  of its pipe, and only one, so no other program can have a pipe of that
  name. While it does not run, any local program can - and would be
  asked for the random numbers behind the server's session ids and keys.
  The server therefore asks a pipe only if its owner is LocalService
  (the daemon's account), SYSTEM or the administrators. Windows lets a
  program give an object only an owner the program itself is (or one it
  holds the right to restore files for), so an unprivileged program
  cannot make such a pipe. What remains: another service that runs as
  LocalService could take the name while the daemon is down. Such a
  service is not an unprivileged program, and it gets no more than the
  chance to hand the server bytes; the server gives it no rights (next
  point).
- **The pipe's server cannot act as the service.** By default the server
  of a pipe may impersonate its client. The server opens the pipe as an
  anonymous client (`SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS`), and
  from 1.0.1830 so does the daemon's own client (`entropyd --get`).
- **The pipe's name is checked before it is part of a path.** It comes
  from the daemon's setting `Pipe`; the server takes it only if it is a
  pipe's name (letters, digits, full stops, hyphens, underscores): a
  value with a backslash would be a path to another device.
- **A daemon that hangs costs seconds, once.** Every read and write on
  the pipe has two seconds; a daemon that gave nothing is not asked again
  for five seconds, then ten, twenty, forty and a minute, and then by one
  request, not by all that arrive. The requests in between do not wait.
- **What the daemon's log shows of it.** The first request the daemon
  serves, and - where its setting `LogRequests` is on - every one, with
  the client's process id. That switch is off by default: any local user
  may ask the daemon, and with it each of them could write events at
  will.

### Time servers

The daemon may be given up to four NTP servers. Their answers - each
one's difference to the machine's clock and, from 1.0.1830, the servers'
differences to each other - go into the generator's additional input and
are **never credited as entropy**: NTP without NTS is not authenticated
and crosses the network in the clear, so whoever is on the path can read
an answer and delay it. The generator's strength is what the jitter
source was measured to deliver on the machine, checked at every start;
the time servers can add to its unpredictability and cannot be used to
claim more. An answer is checked as untrusted data (48 bytes, a server's
answer to the timestamp the daemon sent, whose low bits are random so
that an off-path attacker cannot forge one), and the differences are
subtracted unsigned: a hostile server's timestamps cannot make the
arithmetic overflow.

## Fonts given to browsers (OneNote, from 1.0.1760)

The pages of a OneNote view are drawn by the browser, and the server
gives them its fonts (README, "Fonts for the pages of OneNote"). A server
that hands out files invites three things: being made to hand out a file
it was not meant to, handing out a file somebody else put where it looks,
and reading a hostile file with the service's rights. What is done about
each:

- **No path of the system is reachable.** The service reads the font
  files - the Windows font directory, LibreOffice's, `FontsDir` - at its
  start and serves none of them. A request names a font by a number of
  one to four digits; the file read for it is `<number>.woff2` in the
  service's own directory `webfonts` below the data directory. No part of
  a request and no part of a font's path is ever part of a path that is
  opened. A number is looked up in a table the service holds in memory;
  one that was never given out is 404 before any file is touched.
- **What is served is what this run of the service wrote.** The directory
  is removed and created at every start - a link in its place is removed,
  not followed - and removed at the stop; no copy is taken over from an
  earlier run, and there is no cache to go wrong. It is created closed,
  in one call: SYSTEM, the Administrators and the service's account;
  protected against inheritance from above; inherited below. A worker is
  not let in. The service writes into no file that exists there, keeps
  the length and a sum of every copy in memory, opens a copy only as a
  plain file with one name (no link, no second hard link), and sends it
  only if length and sum are those it wrote. The sum (FNV-1a, 64 bits)
  tells a changed file from an unchanged one; it is not a signature, and
  does not have to be: who can write into that directory is the service
  itself or an administrator.
- **A font file is data from outside.** It is read by code that compares
  every offset and length in it with the file before anything is read
  there (`src/common/webfont.c`), through the accessors that stop the
  process on a read outside a descriptor (coding standard 21) - so a
  mistake of that code is a stop, not a read of other memory. The reader
  is run on damaged font files under the sanitizers (`make
  check-webfont`). Only the directory, the names, three numbers of the
  `OS/2` and `head` tables, the list of character maps and the ranges of
  a variable font's axes are read; no outline is interpreted - that is the browser's, in its own sandbox. The
  copy holds the font's tables as they are; a font whose tables lie over
  one another is not copied, so a copy is never larger than its font.
  The files read are an administrator's: the fonts installed in Windows
  for all users, LibreOffice's, and `FontsDir`.
- **Only to a session.** The stylesheet and the fonts are answered below
  `/oo/s/<session>/` of a OneNote view and are 404 for everything else.
  `Access-Control-Allow-Origin: *` on a font is needed by the sandboxed
  page of a view that reads, which has no origin, and gives nothing to
  anyone without the session's address.
- **Only what a font's maker allows.** A font whose embedding permission
  is *restricted*, or of which *only bitmaps* may be embedded, is not
  copied - wherever its file lies, the server's own font directory
  included, and whatever is configured (from 1.0.1790; 1.0.1780 copied
  every font of the own directory). A font that allows embedding is
  copied: *installable*, *editable*, *preview and print*. The log line of
  every start counts the last kind, and `logs\webfonts.txt` marks each.
- **A copy never takes the place of a font.** A rule declares a font
  under a name of its own (the family's name and ` @face`), and a page
  names the family first. The server's stylesheet cannot change how a
  font the reader has is drawn (1.0.1760 could, and did: it declared the
  copies under the families' names).
- **A font that may not be given is named, not sent** (from 1.0.1810). So
  that a browser finds a font the reader has installed - the browsers on
  Windows often do not know it by the family's name OneNote uses -, every
  rule begins with the font's full name and its PostScript name
  (`local()`), and a font the server keeps back has a rule with these
  names alone. A session's stylesheet thereby tells which fonts the
  server has that it may not give: their families, weights and styles
  and those two names, read from the font files and let through only as
  letters, digits, spaces, hyphens, underscores and full stops - no file
  name, no path, no outline. A page in such a font says the family
  anyway. A font the server does not have at all is declared by the
  page, from its name; the name comes from the notebook, is one a style
  attribute may carry (the same characters, without the full stop, at
  most 31), and the server checks that again where it writes the rule.
  `local()` fetches nothing: the page's policy (`font-src 'self'`) is
  unchanged, and the page of a server that gives no fonts has no
  `font-src` at all and finds the reader's own font all the same (tried
  in Chromium, also in the sandbox of a view that reads).

- **Not kept by browsers.** The stylesheet and the copies are answered
  with `Cache-Control: no-store` (from 1.0.1790): the number of a copy
  means another font after the next start of the service.

`OneNoteWebFonts` 0 turns all of it off. Residual: the copies take the
disk space of the fonts while the service runs (limits: 2048 fonts, 1024
MB, 64 MB a font file); the scan reads every font file at every start.

## The service

- Virtual account `NT SERVICE\OpenOfficeOnlineServer`; only `SeChangeNotifyPrivilege`
  remains in its token.
- Quoted service path (unquoted paths with blanks are a classic local
  privilege escalation).
- The program folder holds no DLL, and the programs would not use one:
  both are linked with `/DEPENDENTLOADFLAG:0x800`, so Windows takes the
  DLLs they import from System32 and from nowhere else. Without that it
  looks next to the program first for every DLL that is not on its short
  list of known DLLs. This is no precaution against a far-fetched case:
  the first packages contained `bcrypt.dll`, `ncrypt.dll`, `crypt32.dll`,
  `winhttp.dll` and `httpapi.dll` as copies from the build machine, which
  Visual Studio's setup project had added on its own as dependencies of
  the programs - cryptography and network code that no Windows update
  would have reached. The package that replaced it names its four files
  one by one, the tests check that no DLL is among them
  (`check_projects.py`), the pipeline looks into the built package
  (`Test-SetupPackage.ps1`), and the flag makes the outcome independent of
  all three. (LibreOffice is loaded later, by its full
  path. For what *it* imports the worker's search order applies - the
  LibreOffice directory, the program folder, System32 - which is one more
  reason for the program folder to hold no DLL.)
- The language DLLs (`lang\<tag>\wopiui.dll`, README "Languages") are
  the package's only DLLs, and none of them is in the program folder:
  each is in a folder of its own below it, where no search for an
  imported DLL ever looks, under a name no program imports. They hold a
  string table and a version, no code, and the service loads them as
  data (`LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE |
  LOAD_LIBRARY_AS_IMAGE_RESOURCE`): their entry point is never called and
  nothing they would import is loaded - a DLL with code put there would
  not run either. Each is signed like the programs, the pipeline checks
  the signatures inside the package, and the service takes a DLL's texts
  only if it carries the fingerprint of the catalog the program was
  built with. The texts themselves are data: every one is escaped where
  it goes into a page (HTML, or JSON inside a script element that is not
  run), and only keys ending in `.html` may carry markup - the tags their
  English text has, which `mk_lang.py` checks for every catalog.
- `%ProgramData%\Systime\Open Office Online Server` has a protected ACL: SYSTEM, Administrators,
  the service. Job directories inherit it and add the SID of their worker;
  they are removed when the session ends, at service stop and at service
  start.
- The service's own process object grants access to SYSTEM, Administrators
  and the service account only (set at start).
- Stopping: the service asks Windows to be told of a system shutdown early
  (preshutdown). A stop ends running conversions and pending calls at
  once, waits for the request threads, and only then frees what they use.
- URL reservations grant the service SID exactly "listen" on its prefixes
  (`/hosting/`, `/oo/`, `/op/`, and `/` for the server's own host names); the certificate binding is an SNI binding with our own AppId,
  and setup never replaces a binding of another application (IIS).
- A certificate setup makes itself, for an installation that was given
  none (README, "The self-signed certificate"): RSA 4096 in the Microsoft
  Software Key Storage Provider, not exportable; the key's access list is
  SYSTEM and Administrators in full, the service account for use. The
  certificate is also put among the computer's trusted roots, because a
  self-signed certificate is accepted nowhere else. What bounds that entry
  is the certificate itself: basic constraints say it is no authority, key
  usage has no certificate signing, the only extended usage is server
  authentication - so its key vouches for the names in it and nothing more,
  also in the hands of a compromised service. (Tried with OpenSSL 3: it
  accepts the certificate for its own names and refuses a certificate
  signed with its key. Windows' chain building checks an issuer the same
  way - `CERT_TRUST_INVALID_BASIC_CONSTRAINTS`;
  `tools\Test-SelfSignedRoot.ps1` shows it on a server, see "Residual
  risks".) Setup knows its own certificates by the name of their key,
  not by what the registry says, and removes one -
  certificate, key and trusted-root entry - when another certificate has
  taken its place or with `uninstall --purge`. It never makes one where a
  certificate is bound already for the port or the name, and never
  replaces or removes a certificate it did not make.
- Restart on failure twice, then the service stays down: a crash loop is a
  bug to investigate.
- A request thread that gets an error from HTTP.sys logs it and goes on;
  only the end of the listener ends it.

## Code

- C on vmsrt: strings are descriptors with explicit lengths, built with
  STR$ routines into class D strings whose zone blocks carry guard words
  (an overrun is reported at the next STR$ call instead of corrupting the
  next string); blocks that are free or parked for reuse carry a keyed
  sum of their own, and the allocator examines an entry of its lists
  before it follows a link or believes a size (base/vmsrt/README.md, "The
  free list and the lookaside lists"); constants are `$DESCRIPTOR`s. The
  NUL-terminated UTF-16 text the Win32 API needs is also kept in
  STR$-allocated descriptors, so it gets the same checks. No C library
  memory/string functions (checked after every build), and nothing else
  of the C library but a handful of
  system calls (base/test/check_calls.py with test/calls-linux.txt and
  test/calls-windows.txt: every function of the C library is forbidden
  except those, each with its reason). Memory a Windows API or
  LibreOffice allocates for the program goes back through the owner's own
  function, at the place it was received (base/src/common/dsc.h,
  "Memory").
- Request memory lives in a per-thread zone reset after every request.
- The portable core is tested on Linux under AddressSanitizer and
  UndefinedBehaviorSanitizer (unit and end-to-end tests).
- Ten fuzz targets state what must hold for every input of the parsers
  of outside data (URLs and WOPISrc, JSON, text encodings, the access
  token, viewer links, the host policy, worker frames, the catalogs of
  texts, packaged OneNote sections, cobalt answers, FSSHTTP). They ran
  when a developer ran them; from 1.0.1420 on `azure-pipelines-nightly.yml`
  runs them under libFuzzer for half an hour each, every night, from the
  corpora of the nights before, on a Linux agent of the build server. The
  Windows-only code (sandbox, HTTP.sys, WinHTTP, CNG, the service) is
  compiled and checked for Windows (`test/wincheck.sh`) but has run under
  no sanitizer.
- No program takes anything of `base/src/crypto`, the mail client's
  cryptography in the base library: the server uses CNG, Schannel and
  BCryptGenRandom, and the farm its own `farm_crypto.c`.
  `test/wincheck.sh` fails if a program begins to take a member of it - a
  use of it is a decision that needs a review of its own.

## Residual risks, accepted (security review of 2026-12-20)

A review of the sources at 1.0.1391 found one gap that has been closed
since (the access token, "Requests from browsers"). What else it listed are
the risks below. They are known and accepted for now, each for the reason
given; where something can be done, it says what, in order.

**Hostile content from this server's own origin.** Two kinds of content
the threat model holds to be hostile reach the browser under this server's
origin without passing through LibreOffice or the service's own HTML:

- *A host's PDF* (a document whose extension is `.pdf`) is shown as it
  came, after a check of its first five bytes (`%PDF-`), in a frame of
  this origin under `frame-ancestors` alone. Its scripts, links and
  actions are the browser's PDF viewer's to run, which keeps them apart
  from the page. A `Content-Security-Policy: sandbox` on the PDF is not
  sent: Chromium's PDF viewer does not run in a sandboxed document, and
  the document would not be shown. Office Online Server is in the same
  position with a PDF.
- *The HTML of a OneNote section* is written by the worker, in the
  sandbox, and served as it is, under `default-src 'none'; img-src data:;
  style-src 'unsafe-inline'; sandbox allow-popups
  allow-popups-to-escape-sandbox`: no script, no form, nothing loaded from
  anywhere, an opaque origin. The two flags (from 1.0.1570) let a link of
  a page open in a page of its own, an ordinary one, as a link in OneNote
  opens: the view writes a link's target only for `http`, `https`,
  `mailto` and `ftp`, with `target="_blank"` and `rel="noopener
  noreferrer"` (`onehtml.c`, `link_open`), so the page opened gets no hold
  on the view and no address of it - the view's address names its
  session, and the server sends `Referrer-Policy: no-referrer` as well. No
  page opens without a click: there is no script to open one. A worker
  that a crafted section has taken over can draw what it likes there - a
  false sign-in box in inline CSS, a link that takes the frame, or a page
  of its own, to another site - and nothing more: no script runs, no data
  leaves. The service does not check that HTML
  against the few tags and attributes `onehtml.c` writes. Such a check
  would be a parser of what a compromised worker writes, running in the
  service, outside the sandbox - the one place this design keeps parsing
  of hostile bytes out of - and the browser holds the policy whatever the
  HTML says.

**The worker's sandbox.** Taken together, its limits are the product's
real residual risk: a document that exploits LibreOffice lands in a
process that

- runs under the same user SID as the service; what keeps it from the
  data directory, the log, the proof keys and the other workers is the
  restricting-SID check and the low integrity label - one Windows bypass
  of either lands in the account that holds every token and the proof
  keys;
- has Everyone and Users among its restricting SIDs: what those groups
  may read on the server, the worker may read (Chromium's strictest level
  uses the restricted SID and the logon SID alone; LibreOffice did not
  start that way);
- shares one window station and desktop with the service and every other
  worker; the job object's UI limits are what separate them;
- is kept off the network by a firewall rule on the program, which does
  not cover file shares or name lookups ("What a compromised worker can
  and cannot do");
- has no AppContainer.

What to do, in the order of what it brings: block outbound TCP 445 from
this server at the network (now - nothing in the product needs it unless
file share viewers are used); the two process mitigations not used yet -
dynamic code prohibited, strict handle checks - which the self-test tries
at every start from 1.0.1420 on and reports in its entry (README, "After
an upgrade, read the self-test"): they are switched on once servers have
shown that LibreOffice runs under them; then an AppContainer, which would
close the network, file shares and other processes with one mechanism and
take the place of the restricting SIDs, once LibreOffice's needs under it
are measured.

**The self-signed certificate among the trusted roots** ("The service"):
what bounds the entry is the certificate's own constraints. That Windows
holds them as OpenSSL does is tried by `tools\Test-SelfSignedRoot.ps1`,
which signs a certificate for another name with the key and has Windows
build its chain; run it on a server that made its own certificate:
`PASS` means that Windows refuses the certificate, as it should.

**No rate limit per client.** Every launch costs the server one signed
CheckFileInfo to the host; the gate bounds conversions, not launches.
Where the server can be reached from outside the intranet, limit the
launch addresses (`/oo/`) and `/op/` at the reverse proxy.

**The farm's transport has no forward secrecy.** The keys of a circuit
come from the cluster password and two public nonces: whoever records the
traffic and learns the password later can read it. The password is always
generated (31 random characters, about 180 bits), so guessing it is not a
concern, and the traffic is the lock manager's messages, not documents.
An X25519 exchange in the handshake would close it; that changes the
farm's protocol in the base library, which the mail client shares, and is
a change of its own.

**The session id is the credential** for a document's tiles, PDF and
input, and stands in the URL path. `Referrer-Policy: no-referrer` and
`Cache-Control: no-store` limit where it can go; it is the design of
Office Online Server.

## Known limitations of this version

- The browser's PDF viewer offers download, print and the clipboard;
  therefore documents with `DisablePrint`, `DisableExport`,
  `RestrictedWebViewOnly` or `ProtectInClient` are refused instead of
  shown.
- The worker's network block is a firewall rule on the program. It does
  not cover file shares and name lookups (see above).
- No AppContainer yet. It would close the network, file shares and other
  processes with one mechanism; it needs the worker's file and registry
  needs under Windows measured first.
- For a plain-http Online Viewer download (`OnlineViewersAllowHttp=1`) the
  address the client connected to is checked after the request has been
  sent. If the name of a listed host can be made to resolve to a refused
  address between the check of the name and the connection, one anonymous
  GET reaches that address; its answer is not read. With https the
  certificate is checked before any request data goes out.
- A document is fetched with GetFile; a `FileUrl` in CheckFileInfo is not
  used.
- A certificate setup made itself is replaced only by `install`, when it
  is run within 30 days of the certificate's end. A server that just runs
  lets it end; `wopisvc status` shows the day. And the computers that were
  told to trust the old one have to be told again.
- Sessions live in the memory of the server that created them. Several
  servers behind a load balancer need it to keep a session's requests on
  that server; a restart ends the sessions. Which server edits a document
  is decided by the host's lock; the servers share no storage.
