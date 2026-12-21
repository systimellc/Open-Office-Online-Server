# Connecting WOPI hosts

The server publishes its capabilities at `https://<server>/hosting/discovery`.
Every host must be in `AllowedHosts` (`contoso.com` admits `contoso.com`
and all its subdomains) and must trust the server's TLS certificate; the
server must trust the host's certificate (Windows trust store).

## A server with the self-signed certificate

A server that was installed without a certificate has made itself one
([README](../README.md#the-self-signed-certificate)). No host and no
browser trusts it until it is told to: until then `New-SPWOPIBinding`,
the discovery request of Exchange and of Skype for Business, and every
browser end with a certificate error.

On the server, `wopisvc status` prints the thumbprint. Export the
certificate - it leaves without its key:

```powershell
Export-Certificate -Cert Cert:\LocalMachine\My\<thumbprint> -FilePath oos.cer
```

On every host (each SharePoint, Exchange and Skype for Business server
that talks to this one) and on the computers of the users, as
administrator - or once for all of them by Group Policy (*Public Key
Policies > Trusted Root Certification Authorities*):

```powershell
Import-Certificate -FilePath oos.cer -CertStoreLocation Cert:\LocalMachine\Root
```

SharePoint keeps a list of trusted roots of its own, next to the one of
Windows. If it refuses the certificate although Windows accepts it (its
event 8311 names the certificate and says its root is not trusted), add
it there, in the SharePoint Management Shell:

```powershell
$cert = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2("C:\path\oos.cer")
New-SPTrustedRootAuthority -Name "Open Office Online Server" -Certificate $cert
```

A certificate setup makes ends after two years, and a new one has to be
handed out the same way. Where that is too much to keep up with, give the
server a certificate from the authority the hosts trust already:
`wopisvc install --cert=<thumbprint>`.

## SharePoint Server (2016, 2019, Subscription Edition)

Tested with **Subscription Edition** and **2019**: every update of this
server is tested with each of them on Windows Server 2025 before it is
published to the GitHub repository, in a single-server and in a
multi-server deployment (README, *On Windows, with SharePoint*). SharePoint Server 2016
takes the same commands, but the tests of each update are not made with
it.

On a SharePoint server, in the SharePoint Management Shell:

```powershell
New-SPWOPIBinding -ServerName oos.contoso.com
Set-SPWOPIZone -Zone "internal-https"
Get-SPWOPIBinding | Select Application, Action, Extension | Sort Application, Extension
```

SharePoint binds every action the discovery document lists. By default this
version lists `view`, `embedview`, `interactivepreview` (the preview in
search results and in the details pane) and `mobileView`, so documents open
read-only in the browser ("Open in browser" / clicking the document). From
0.30.600 on, a Word document opened that way is shown in the reading view
- as the editor shows it, read-only, with Print making a PDF (README, *The
reading view*); the previews (`embedview`, `interactivepreview`) and the
other formats stay PDFs. Nothing has to be bound again for it: the actions
are the same. With
`EnableEditing` set, discovery also lists `edit` - for `.docx`, `.docm` and `.odt`,
and from 0.30.580 on for `.xlsx` and `.ods` (with all their sheets from
0.30.590 on; 0.30.580 edited a workbook of one sheet), and from 0.53.0 on
for `.pptx` and `.odp`, the formats editing is offered for; with
`EnableBroadcast`
set, PowerPoint also lists `present` and `attend`. SharePoint reads
discovery when the binding is made: after turning either on, and after an
upgrade from a build that listed fewer actions (the first builds listed
`view` and `embedview` only), `Remove-SPWOPIBinding -All:$true` and
`New-SPWOPIBinding` again so SharePoint picks up the new actions - and then
`iisreset` on every SharePoint server that serves pages. The IIS worker
processes keep the bindings they read; until they are restarted they
answer `action=edit` with the view, and this server only sees
`POST /oo/view` (seen with SharePoint Subscription Edition: the new
bindings were listed by `Get-SPWOPIBinding`, and only `iisreset` made the
edit page open the editor).

Whether SharePoint has the `edit` action:

```powershell
Get-SPWOPIBinding -Action edit | Select Application, Extension
```

lists `Word` with `docx`, `docm` and `odt` when it has (`docm` from 0.30.540 on), `Excel` with `xlsx`
and `ods`, and - from 0.53.0 on - `PowerPoint` with `pptx` and `odp`; an upgrade to 0.53.0 needs the
binding made again, as above, for SharePoint to offer the editing of presentations. Then a document opened by
a click - for viewing - carries **Edit in browser** in its bar, which
leads to SharePoint's edit page (`HostEditUrl`), and the document
library's menu offers editing in the browser as well. Without the binding
SharePoint does not send `HostEditUrl`, and the view has no such button.

The editor (README, *Editing in the browser*) runs inside the frame the
library opens for it, on a desk, a tablet and a phone alike. One thing
there is the library's to decide, not this server's: whether a page in
that frame may use the clipboard by itself. Copying, cutting and pasting
with the keys works in every frame. The three buttons of the ribbon need
the frame to allow it (`allow="clipboard-read; clipboard-write"` on the
library's `iframe`); where it does not, a click on one of them says which
keys to press.

If the farm still has bindings of an Office Online Server, remove those
first (`Remove-SPWOPIBinding -All:$true`).

### OneNote notebooks (from 0.50, read-only; text edits as a test from 0.52)

With `EnableOneNote` set (`wopisvc install --onenote=1`, or the wizard's
checkbox), discovery lists the app OneNote. Bind again so that SharePoint
reads it, and check what it bound:

```powershell
Remove-SPWOPIBinding -All:$true
New-SPWOPIBinding -ServerName oos.contoso.com
Get-SPWOPIBinding -Application OneNote | Select Action, Extension, ProgId
iisreset
```

The list should name `view`, `edit`, `open` and `embedview`, each for the
progid `OneNote.Notebook` and for the extensions `one` and `onetoc2`, and
`editnew` for the progid (from 1.0.1560: the action SharePoint opens a
notebook it has just made with - "New", "OneNote notebook". Bound before
1.0.1560, SharePoint opened a new notebook with `view`, read-only, which
said "This notebook has no sections that can be shown" until the notebook
was opened again; bind again, as above, to get it). A
notebook in a document library then opens in this server instead of being
downloaded: SharePoint opens `WopiFrame.aspx?...&IsFolder=1` and posts the
notebook's folder (`.../wopi.ashx/folders/<id>`) to `/oo/onenote`.

What to look for in the server's log when a notebook is opened:

- `OneNote view ready: 3 of 3 sections, ...` - the view was made;
- `CheckFolderInfo failed` / `EnumerateChildren failed` with the status -
  SharePoint did not answer the folder calls (an older SharePoint, or a
  folder the user may not read);
- `OneNote: section skipped: <name>: ...` - the address SharePoint gave
  for a section was not used (another host, not a WOPI file);
- `GetFile failed` or `OneNote: section not shown: <name>: ...` with what
  the worker said - that section is shown as a line saying so, the others
  are shown.

The view is read-only: the edit action (the notebook's default in
SharePoint) shows it as well, with a note in the bar. Pictures and ink are
shown. OneNote's own clients and Office Online's OneNote speak FSSHTTP
(cobalt) with SharePoint; this server does not. Opening the notebook in the
OneNote application from SharePoint's menu does not involve this server at
all.

#### Trying the text edits (from 0.52, a test)

With `EnableOneNoteEditing` set as well (`wopisvc install
--onenote-editing=1`, the wizard's checkbox, or the registry value
`EnableOneNoteEditing` = 1 under `HKLM\SOFTWARE\Systime\Open Office
Online Server` and the service restarted) and `EnableEditing` on, the edit
action lets the text of paragraphs and titles be changed (README, *Editing
a section (a test)*). Discovery does not change, so the binding stays as
it is. Try it on a copy of a notebook: a notebook library of its own, or a
notebook copied into a test library.

A paragraph is saved when it is left; the top of the page says `Saved`,
or why not. For each save the server takes SharePoint's WOPI lock of the
section, fetches it, has the worker write the change into it, puts it
back under the lock, and gives the lock back - nothing is held while the
page is only open. In the log:

- `OneNote: section saved: <name>: <n> run(s), <bytes> bytes` - the
  section SharePoint now holds has the change (with versioning on, as a
  new version of it);
- `OneNote: section not saved: <name>: the section is locked by another
  program; its lock: ...` - somebody has the section open where it holds
  a WOPI lock; the page says `someone else has the section locked`;
- `OneNote: section not saved: <name>: the document library does not let
  this user change the section (...)` - CheckFileInfo of the section
  denied it (`UserCanWrite`, `ReadOnly`, `SupportsUpdate` or
  `SupportsLocks` said no - a user without write permission, say);
- `WOPI lock`, `GetFile failed`, `PutFile failed` or `WOPI unlock failed`
  with SharePoint's status - the step that failed;
- `OneNote: section not saved: <name>: a run changed elsewhere ...` - the
  section was changed (by OneNote, say) since the page was shown; open
  the notebook again.

Then open the section in OneNote (desktop, or Office Online's OneNote on
the other farm) and look at the changed text, and at the section's
version history in the library. What has not been tried yet: OneNote
working on the same section through FSSHTTP while the view saves it.
How SharePoint weighs FSSHTTP's own locks against a WOPI lock is not
written down: a save may be refused (`locked`), or OneNote may have to
merge it with its own edits - the log line and what OneNote shows
afterwards tell which.

### "Verifying signature failed"

Every request of this server to SharePoint is signed, and SharePoint
verifies the signature with the public key from the server's discovery
document. It reads that document when the binding is made and keeps the
key; it does not read it again when a signature stops verifying. Documents
then do not open, the log of this server says

```
WARN  CheckFileInfo failed: unexpected status (HTTP 500 from https://sp.contoso.com); host says: Verifying signature failed; ...
```

and SharePoint's ULS log has "Invalid Proof Signature" entries. The key
SharePoint holds is no longer the server's

- after the server was set up on **another computer**, or was removed with
  `wopisvc uninstall --purge` and installed again - new keys;
- after `wopisvc rotate-proof-keys` ran **twice** since SharePoint read
  the key. One rotation is covered: every request also carries a
  signature made with the previous key.

An upgrade keeps the keys, and so does an uninstall without `--purge`.
Have SharePoint read the keys again - on one SharePoint server of the
farm:

```powershell
Update-SPWOPIProofKey -ServerName oos.contoso.com
```

(`-ServerName` as it was given to `New-SPWOPIBinding`; without it the
cmdlet does this for every WOPI application of the farm.) The SharePoint
server has to reach `https://oos.contoso.com/hosting/discovery` for it.
Make it a step of every key rotation.

If the message stays, SharePoint computed the signed data from another
URL than this server signed. The log line goes on after the host's words
with what was signed - the URL in upper case up to `ACCESS_TOKEN=`, the
length of the token, the time stamp:

```
...; compare with the host's log what was signed: the URL 'HTTPS://SP.CONTOSO.COM/_VTI_BIN/WOPI.ASHX/FILES/0F3A...?ACCESS_TOKEN=' followed by the token (1128 bytes), and the time stamp 639316623734965981 [ref 6f1c...]
```

SharePoint's ULS log has the same request under that reference (its
correlation id); the entries about the proof show the URL and the token
length SharePoint used, where the trace level of the WOPI category lets
them through. `HTTP://` on one side and `HTTPS://` on the other, or two
different host names, come from what stands between the two servers: a
reverse proxy or load balancer that ends TLS in front of SharePoint, or an
alternate access mapping. SharePoint has to see the request under the
public URL it handed out.

## Exchange Server (2016, 2019, Subscription Edition)

In the Exchange Management Shell:

```powershell
Set-OrganizationConfig -WacDiscoveryEndpoint https://oos.contoso.com/hosting/discovery
Restart-WebAppPool MSExchangeOWAAppPool
```

(or per server: `Set-MailboxServer <name> -WacDiscoveryEndpoint ...`).
Outlook on the web then previews Word, Excel, PowerPoint and PDF
attachments through the server. The OWA mailbox policy decides who may use
it (`WacViewingOnPublicComputersEnabled`, `WacViewingOnPrivateComputersEnabled`).

## Skype for Business Server

Set `EnableBroadcast` (DWORD 1) so discovery lists the PowerPoint
`present`/`attend` actions, then make the server known to Skype for
Business in **Topology Builder** - Microsoft documents this as a topology
step, not a cmdlet ("Configure integration with Office Web Apps Server in
Skype for Business Server"):

1. Download the current topology and keep a copy.
2. Under *Skype for Business Server* > your site > *Enterprise Edition
   Front End pools*, open *Edit Properties* of the pool, tab *General*.
3. Under *Associate Office Web Apps Server* choose *New* and enter this
   server's name (`oos.contoso.com`). The discovery URL field fills in by
   itself. Leave the box for a server in an external network unchecked if
   the server is inside the same network zone.
4. Confirm both dialogs, repeat for every pool that is to use the server,
   then *Action* > *Publish Topology*.

The Front End servers report the outcome in their event log (source *LS
Data MCU*): 41034 and 41032 when discovery succeeded and PowerPoint
sharing is enabled, 41033 when it failed - then check from a Front End
server that `https://oos.contoso.com/hosting/discovery` loads without a
certificate warning.

A presentation shared in a meeting is shown synchronously: the presenter
drives the current slide and the attendees follow it. From 0.30.640 the
slides are painted by a LibreOffice of the server onto a canvas of the
page - HTML5, which is how the Subscription Edition shares a
presentation, in the browser built into the Skype for Business client
(Internet Explorer's engine, which shows no PDF). The page is written for
that browser: ECMAScript 5, and `X-UA-Compatible: IE=edge`, without which
it would show the page as Internet Explorer 7 did. It is a read-only view
of the slides, not PowerPoint itself: no animations or transitions, no
notes, no videos. Where the server cannot show the presentation that way
(`ReadingViewDocuments` is 0 or reached, or LibreOffice draws its slides
black - see README, "Presentations"), the page shows the PDF in a frame,
as up to 0.30.630; the browser of the Skype for Business client leaves
that empty, so watch the log for `reading view not opened` when a meeting
shows nothing.

The meetings count against `ReadingViewDocuments` (default 16): one
presentation shown in any number of meetings and reading views at once,
of one version, is one LibreOffice. The presenter who opens the page last
drives the meeting.

**Caveat:** this server's broadcast could not be tested against a live Skype
for Business deployment here (no SfB test harness in the build environment).
Skype for Business Server Subscription Edition is a current on-premises
product, so it is a supported target. The actions, endpoints and slide-sync
protocol are tested between presenter and attendee sessions, and the pages
in Chromium, with the script parsed as ECMAScript 5 (see the test suite) -
but not in the Skype for Business client's browser itself, and whether
your SfB build drives them has to be confirmed on your topology. Leave
`EnableBroadcast` off until you have verified a meeting there.

## Checking from the host side

- `https://oos.contoso.com/hosting/discovery` must load in a browser on the
  host machine without a certificate warning.
- Each request the server makes appears in
  `%ProgramData%\Systime\Open Office Online Server\logs\wopiserver.log` of the server; refused
  WOPISrc values, failed CheckFileInfo calls and conversion problems are also
  in the Application event log (source `OpenOfficeOnlineServer`).
- An error page of the server ends with a reference. The server's log line
  for that failure ends with the same `[ref ...]` and names the status the
  host answered with and, if the host sent them, its `X-WOPI-ServerError`
  and the name of the front end that answered. The reference is also the
  `X-WOPI-CorrelationId` of the call: search SharePoint's ULS log for it to
  see what SharePoint made of the same request.
- Hosts inside the network that reach the server under another name than
  browsers do: `wopisvc install --internal-url=https://<that name>` (the
  certificate has to carry both names), then make the binding with that
  name.
