# Open Office Online Server

A WOPI server - the protocol of Microsoft's Office Online Server - for
SharePoint Server, Exchange Server and Skype for Business Server, on
premises. It shows Office documents in the browser and lets several
people edit them together. Written in C on the VMSRT run-time, it runs
as a Windows service; LibreOffice draws the documents, and OneNote
notebooks are read by a library of the server's own.

| | |
|---|---|
| Hosts | SharePoint Server 2016, 2019, Subscription Edition; Exchange Server; Skype for Business Server |
| Does | viewing, editing in the browser with co-authoring, OneNote, Online Viewers, PowerPoint broadcast, a farm of several servers |
| Formats | doc docm docx dot dotm dotx odt rtf · ods xls xlsb xlsm xlsx · odp pot potm potx pps ppsm ppsx ppt pptm pptx · pdf · one onetoc2 |
| Platform | Windows Server 2025, Desktop Experience, x64; LibreOffice |
| Licence | GPL 3; the VMSRT run-time LGPL 2.1 |

- **Viewing**: texts, workbooks and presentations as the editor shows
  them, read-only; the other formats as a PDF.
- **Editing in the browser** (`EnableEditing`): `.docx`, `.docm`,
  `.odt`, `.xlsx`, `.ods`, `.pptx`, `.odp`, with a ribbon, on a desk, a
  tablet or a phone; several people edit one document together.
- **OneNote** (`EnableOneNote`): LibreOffice does not know the format,
  so the server reads and writes notebooks itself, from Microsoft's Open
  Specifications. A notebook the server has changed stays a notebook
  the OneNote app for Windows opens.
- **Online Viewers**: documents of web and file servers opened by their
  address; **broadcast**: a presentation shown in a Skype for Business
  meeting.
- **43 languages**, chosen by what the browser asks for.

**Every font your documents use.** Documents are drawn on the server,
with the fonts the server has: those of Windows and of LibreOffice, the
fonts a document embeds, and every font file an administrator copies
into the server's font folder - a corporate typeface, a licensed face, a
school script. Nothing is installed on the users' computers.

**About 80,000 lines of code, written within one month.** A product of
this range in so little code and so little time is the result of design
from deep experience. The aim of the design is to get the most out of
the least code.

**How the code is written.** Bruli designs: the architecture, what each
change is to do, and the rules the code is written to
([Coding standards](#coding-standards)). Claude writes the code to that
design and to those rules, with its comments, tests and documentation.
The architect reviews it before it is published. The rules are strict so
that code written by an AI can be reviewed line by line and nothing in
it has to be taken on trust - and so that tools can hold the code to
them, which they do in every build.

**Every build is tested on Windows by the project's owner** before it is
published: on a live system with SharePoint on premises and with the
OneNote app for Windows
([On Windows, with SharePoint](#on-windows-with-sharepoint)).

## Documentation

| | |
|---|---|
| [docs/INSTALL.md](docs/INSTALL.md) | installing step by step: the wizard, the random number service, a farm, quorum explained |
| [docs/HOSTS.md](docs/HOSTS.md) | connecting SharePoint, Exchange, Skype for Business |
| [docs/SECURITY.md](docs/SECURITY.md) | the security model |
| [docs/RELEASE-NOTES.md](docs/RELEASE-NOTES.md) | what each release brings |
| [base/README.md](base/README.md), [base/vmsrt/README.md](base/vmsrt/README.md), [base/entropyd/README.md](base/entropyd/README.md) | the base library, the VMSRT run-time, the entropy daemon |

The rest of this page is what an administrator or a developer has to
be told. How the server works is documented where it is made: in the
code, by the rules of the [coding standards](#coding-standards).

## Installing

[docs/INSTALL.md](docs/INSTALL.md) is the guide. In one line: run
`OpenOfficeOnlineServer.exe`, the wizard, or the package it carries,
`msiexec /i WopiServerSetup.msi /qn EXTERNALURL=https://oos.contoso.com
ALLOWEDHOSTS=contoso.com CERTHASH=<thumbprint>`.

### The self-signed certificate

Where no certificate is named, setup makes one: RSA 4096, two years, for
the server's names, its key not exportable, and trusted on this computer.
Every other computer that connects - hosts and browsers - has to be
given it, or the server a certificate they trust
(`wopisvc install --cert=<thumbprint>`):

```powershell
Export-Certificate -Cert Cert:\LocalMachine\My\<thumbprint> -FilePath oos.cer
Import-Certificate -FilePath oos.cer -CertStoreLocation Cert:\LocalMachine\Root
```

Setup renews it when it ends within 30 days, and removes it once a
certificate of yours is bound. `tools\Test-SelfSignedRoot.ps1` checks
that its key cannot vouch for other names.

### Upgrading

Install the package of a later build over the installed one:

```
cmd /c "net stop OpenOfficeOnlineServer & msiexec /i WopiServerSetup.msi /qn"
```

A field left empty keeps its setting. The configuration, the proof keys,
the certificate and its binding stay. The package must come from a build
with version numbers of its own ([Version numbers](#version-numbers)).

### Network zones

The server may stand in a zone of its own, outside the domain, behind a
reverse proxy. It needs TCP 443 in from the proxy and from the hosts, and
TCP 443 out to the hosts. The certificate is bound **by name**: the
proxy has to name the server in its TLS handshake. With nginx:

```
proxy_pass                    https://10.20.30.40;
proxy_ssl_server_name         on;
proxy_ssl_name                oos.contoso.com;
proxy_ssl_verify              on;
proxy_ssl_trusted_certificate /etc/nginx/contoso-ca.pem;
proxy_set_header Host            oos.contoso.com;
proxy_set_header X-Forwarded-For $remote_addr;
```

With ModSecurity (libmodsecurity) on the proxy, two settings matter:

```
location /oo/ {
    modsecurity_rules 'SecAuditLogParts ABIJDEFHZ';
    include /etc/nginx/oos-proxy.conf;
}
location /oo/s/ {
    modsecurity off;
    include /etc/nginx/oos-proxy.conf;
}
```

- **`modsecurity off` for `/oo/s/`**, or saving documents fails:
  everything an open document sends goes there - typed and pasted text,
  saves, pictures -, which is what the OWASP rules look for. The server
  checks these requests itself: a random 256-bit session name, bodies of
  at most 64 KB, documents touched only by the sandboxed worker.
- **`SecAuditLogParts ABIJDEFHZ` for `/oo/`** - every part but `C`, the
  request body. The body of the request that opens a document holds the
  user's access token; with the default, `ABCFHZ`, the audit log has it
  in clear.

Only `/oo/` has to be published; `/` and `/op/` only for the start page
and the Online Viewers.

## Configuration

`HKLM\SOFTWARE\Systime\Open Office Online Server`, read when the service
starts. Setup writes it, and [docs/INSTALL.md](docs/INSTALL.md) explains
every value the wizard asks for. The values it does not ask for:

| Value | Default | |
|---|---|---|
| `SessionIdleMinutes` | 30 | a session nobody asks anything of ends |
| `Threads` | 16 | request threads |
| `ConversionTimeoutSec` | 120 | limit of one conversion |
| `WorkerMemoryMB` | 2048 | memory limit of a conversion |
| `WarmWorkers`, `WarmWorkersPercent` | 3, 10 | LibreOffices kept started for the next document: at least, and for every hundred open documents |
| `OneNoteWebFonts` | 1 | the pages of OneNote get the server's fonts ([Fonts](#fonts)) |
| `DataDir` | `%ProgramData%\Systime\Open Office Online Server` | jobs, logs, `install.log` |
| `LoggingLevel` | 3 | 1 errors, 2 warnings, 3 information, 4 debug, 5 trace |

`AllowHttp` and `AllowLoopbackHosts` exist for the tests: a start with
one of them set, or with a sandbox value of 0, writes a warning.

```
wopisvc status               build, service state, configuration, certificate
wopisvc selftest             the running service tests itself
wopisvc console              run in the foreground (stop the service first)
wopisvc rotate-proof-keys    new proof key; then Update-SPWOPIProofKey
wopisvc install [...]        what the package runs; again after changes
wopisvc uninstall [--purge]
wopisvc farm create | join | leave | show
```

## The farm

Several servers behind a load balancer form a farm: an OpenVMS Cluster
of servers that share nothing, with the OpenVMS distributed lock manager
on it - nodes, votes, quorum, state transitions, a cluster group number
and a cluster password, no master. [docs/INSTALL.md](docs/INSTALL.md)
sets one up (section 6) and explains it from the beginning (section 7);
`base/vmsrt/README.md` has the implementation.

## The random number service (entropyd)

The package installs a second service, **entropyd**: the processor's
timing jitter, health-tested, conditioned and served by a Hash_DRBG
(NIST SP 800-90A and 800-90B). The server takes its random numbers from
it, and from Windows' generator whenever the daemon gives none; its log
says which. Settings: [docs/INSTALL.md](docs/INSTALL.md), section 4.
How it works: [base/entropyd/README.md](base/entropyd/README.md).

## Fonts

LibreOffice draws with the font a document names where the worker has
one: of LibreOffice, embedded in the document, of Windows, or one of the
server's own - every `.ttf`, `.otf` and `.ttc` file in `FontsDir`.
Where it has none it takes another font, and the log names the fonts it
did not find. `FontAliases` (`Helvetica=Arial`) draws one font with
another.

**The pages of OneNote** are drawn by the browser and get the server's
fonts as web fonts. For security no file of the system is served: the
service writes copies at every start into a closed folder of its own, a
request names a copy by a number, and a font whose licence does not
allow embedding is left out.

## When something does not work

- `wopisvc status` and `wopisvc selftest`: the configuration, and the
  proof that LibreOffice converts inside the sandbox.
- The log: `logs\wopiserver.log` in the data folder, one file per day,
  one line per request, never a token; warnings and errors also in the
  Application event log. An error page shows a reference that is in the
  log.
- What setup did: `install.log` in the data folder.
- How a document was opened: every document of the editor and of the
  reading view has a line `document opened for ...` in the log. It says
  whether a warm worker took it - a LibreOffice kept started for the
  next document - or why none did, and what the open spent its time on.
  A warm worker that ended while it waited is a warning, with its last
  note.

**Is it healthy?** Two addresses for a monitor or a load balancer, both
answered with one word as plain text and HTTP 200:

| | `true` | otherwise |
|---|---|---|
| `/hosting/health` | the service answers | no answer |
| `/hosting/heartbeats.ashx` | it also does its work: not stopping, the last self-test passed, and its node of a farm has quorum | `false` |

A check has to look for the word `true`: the status is 200 for `false`
as well. A probe told `true` leaves no line in the log.

## Workbooks on Windows

LibreOffice 25.8 and later on Windows draw no workbook in the editor
([tdf#174143](https://bugs.documentfoundation.org/show_bug.cgi?id=174143)).
Until that is fixed, a second LibreOffice edits workbooks and shows
presentations beside the installed one:

1. Download LibreOffice 25.2.7 for Windows x86-64 from
   `downloadarchive.documentfoundation.org`.
2. Unpack it without installing:
   `msiexec /a LibreOffice_25.2.7.2_Win_x86-64.msi /qb
   TARGETDIR="C:\Program Files\LibreOffice 25.2"`
3. Set `WorkbookLibreOfficeProgramDir` to its `program` folder and
   restart the service.

## Building

Visual Studio 2022 or 2026 with the workload **Desktop development with
C++**, the components **C++ Clang Compiler for Windows** and **MSBuild
support for LLVM (clang-cl) toolset**, and the **WiX Toolset v3.14**.
Open `WopiServer.sln`, choose **Release | x64**, build:

```
bin\x64\Release\wopisvc.exe, lokworker.exe, entropyd.exe
bin\x64\Release\lang\<tag>\wopiui.dll
installer\wix\bin\Release\WopiServerSetup.msi   the package
bin\x64\Release\OpenOfficeOnlineServer.exe     the wizard, the package inside
```

The build log should be free of warnings. `tools\Install-WopiBuildPrereqs.ps1`
prepares a build computer.

### Building the installer

Two projects: `WopiServerSetupWix` makes the package, `wopisetup` the
wizard that carries it. The wizard holds no install logic, only the
pages and the call of `msiexec`.

### Version numbers

Windows Installer decides by numbers whether a package replaces what is
installed, so every build that is installed anywhere needs a version
higher than every build before it and a ProductCode of its own. A Git
checkout has developer values (1.0.0). `tools\Set-BuildVersion.ps1`
gives a build its numbers - the project `BuildVersion` runs it before
every build -, and `tools\mkarchive.py` makes a source archive that has
them. A build shows its version, `1.0.2030`, in the footer of the start
page and on the editor's File tab.

### Code signing

A Release build signs and timestamps the programs, the language DLLs,
the PowerShell module, the package and the wizard, in three steps - a
key on a USB token asks for its PIN three times. The certificate is
named by its SHA-256 fingerprint in `base\tools\Sign-WopiFiles.ps1`. On
a computer without it the build says that it did not sign, and goes on.

### Build pipeline

`azure-pipelines.yml` builds, checks and publishes on Azure DevOps
Server with a Windows agent; `azure-pipelines-nightly.yml` runs the
tests and the fuzzing on a Linux agent.

## Coding standards

The rules the code is written to. Each names the tool that checks it,
where a tool can.

**1. Language.** C on VMSRT. Code, comments and documentation are in
English only.

**2. Comments say why.** A comment explains why the code is the way it
is - the constraint, the failure it prevents, the measurement behind a
number - and not what the next line does. A comment is checked against
the code it stands at when it is written and when that code changes: a
comment that is wrong is a fault like a wrong line of code.

**3. Function headers.** Every function of the program, of the setup
wizard and of VMSRT carries a header in this form:

```c
/*
* Function: known_header
*
* Description: The number HTTP.sys gives the request header name in
*              KnownHeaders, for the headers the server reads; -1 for any
*              other name (it is then among the unknown headers).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int known_header(const struct dsc$descriptor *name)
```

The Description and the Change history are written by hand: what the
function does and returns, and a line for every change - the date, the
designer, the coder and what was changed. The rest is a statement
about the code, and such a statement written by
hand is wrong the first time the code changes: `base/tools/fnheader.py`
derives it, and `make check` fails when a header no longer matches its
function.

- *Parameters*: the type as declared, `const` or `volatile`, and the
  direction. **IN**: the function only reads it. **OUT**: the first
  thing the function does with it is to write it. **IN/OUT**: it reads
  what the caller gave and changes it.
- *Side effects*: what the function changes beyond its parameters and
  its return value - file-scope variables by name, files, processes, the
  registry, services, the Event Log, the process stopped on an invalid
  descriptor - directly and, marked "Through ...", by the functions it
  calls.

`python3 -I base/tools/fnheader.py --config standards.json --write`
writes the headers and the checks of rule 15 after a change; `--check`
is what `make check` runs.

**4. Strings are descriptors.** Every string is a `struct dsc$descriptor`
handled by the VMSRT STR$ routines; constants are
`static const $DESCRIPTOR(name, "text")`, strings the program builds are
class D, values taken out of other memory are class S views (`dsc_view`,
`dsc_part`), which are never a STR$ destination. No string constant is a
C array. (`base/src/common/dsc.h`; checked by `base/test/check_dsc.py`.)

**5. A string is passed as its descriptor, by reference** - never as
`dsc$a_pointer` with a length beside it. A descriptor's pointer is taken
out only by the routines that implement strings, by a byte loop over one
string that is bounded by that string's own length, and at a call into
something that knows no descriptors (the operating system,
LibreOfficeKit). A place to write characters to is passed the same way.
(Checked by `base/test/check_dsc.py`.)

**6. Calls into the system and LibreOfficeKit.** A callee that takes a
length is given the descriptor's own. A callee that wants a C string is
given the pointer by an accessor that checks the terminating NUL -
`dsc_z`, `dsc_zk`, `W()` / `dsc_z16` - and gets an empty string if the
check fails. A callee that takes an address and no length is called only
after the length it will use has been checked against the descriptor of
the block.

**7. Data longer than 65535 bytes is a 64-bit descriptor**
(`struct dsc64$descriptor`), passed by reference like a string, and
never an address with a length. No function of the program takes an
address followed by a length, except the listed routines that make
descriptors and the doors where memory arrives from outside. (Checked by
`base/test/check_dsc.py`; the exceptions, each with its reason, are in
`standards.json`.)

**8. The type says the form of a descriptor.** `struct dsc$descriptor *`
is a 32-bit string and goes to STR$; `struct dsc64$descriptor *` is
64-bit data and goes to the `dsc64_` routines and `buf`. No routine
decides by looking into a descriptor which of the two it was given.

**9. A descriptor is zeroed as a whole before its fields are set**
(`dsc_view`, `dsc_init`), so the padding between its class and its
pointer holds no leftovers.

**10. Memory comes from VMSRT zones** - `LIB$GET_VM` / `LIB$FREE_VM` and
STR$ - and from nothing else. A request's memory is in the request's
zone, a worker frame's in the frame's; memory that belongs to
LibreOffice or Windows goes back through their own function, in the
function that received it.

**11. No C library for memory or strings.** No `memcpy`, `memset`,
`strlen`, `malloc`, `printf` ... in `src\` or `base\`; copies and fills
go through `LIB$MOVC5` (inside STR$) or `LIB$MOVC5_64` (`mem_move`,
`mem_fill`). No aggregate is zero-initialised with `= { 0 }` and no
structure larger than 32 bytes is copied by assignment, because
compilers turn both into `memset` / `memcpy` calls. (Checked by
`base\tools\check-syms.ps1`, `make check-syms`,
`base/test/check_calls.py` and `test/wincheck.sh`.)

**12. Multi-byte values are read and written a byte at a time** (`ld_` /
`st_` helpers, `mem_move`), never through a pointer of a wider type cast
onto a byte buffer: an unaligned access faults on some machines and
costs a split load on the others.

**13. Lengths are checked where they are used.** A read or a write at an
offset goes through a routine that checks it against the descriptor;
sums that could wrap are written as comparisons with what is left
(`n > max - len`, not `len + n > max`).

**14. Every status is checked** where the result decides what the server
does or sends (`$VMS_STATUS_SUCCESS`). A reason for a failure is a
constant descriptor that is pointed at or a class D string, never text
copied into a buffer the caller sized.

**15. Descriptor parameters are validated.** Every function that reads a
descriptor it is given checks it at its head, before anything else:
`DSC_IN(d)` / `DSC64_IN(d)`, and `DSC_IN_OPT` / `DSC64_IN_OPT` where
NULL is an allowed value - which it is only where the function is in
fact given one. A descriptor the function makes (OUT) is not checked.
`fnheader.py` writes the checks.

An invalid descriptor is a fault of the program, not of its input: the
process is stopped at once with a report - file, line, parameter, the
descriptor's fields and the call stack - in the log and the Event Log.

```
%DSC-F-BADDSC, invalid descriptor at ../src/common/text.c:714: s
-DSC-I-FIELDS, expected a 32-bit descriptor: length 3, dtype 14, class 99, pointer 0x000055dfcfe9c180
-DSC-I-FRAME, #0 unit+0x000000000018477f
```

A segmentation fault - a write into a guard page as much as any other -
gets a report of the same kind (`%DSC-F-ACCVIO`), and then the process
ends as it would have without the report: nothing is handled and
nothing goes on. The report's own functions are not checked - a check
there would report a fault while one is being reported.

**16. Safe before fast.** Where a check costs time, the check stays.

**17. The normal course of a function has no jumps.** What a function
does when all goes well reads from top to bottom as branches and loops,
and it ends at its end: its result is in a variable, and the one
`return` that gives it back is its last statement. A loop ends by its
condition, so there is no `break` out of a loop and no `continue`.

What leaves early is only the path that is not part of that course - a
failure, a refusal, or the order to stop: by a `return` with the
failure, or by a `goto` that leads forward, to the place where the
function gives back what it holds. An answer is not a failure: "not
found", "no" and "nothing to do" are results, and they reach the end
like any other.

(Checked by `base/test/check_jumps.py`, as far as a program can: no
`goto` leads to a label above it; in the sources brought to the whole
rule - the list "strict" in `standards.json` - there is no `continue`,
no `break` out of a loop, and the number of early `return`s is the
number a reviewer has looked at.)

How far the code is: the `goto`s are done in every source. The whole
rule holds in the server's `fsshttp.c`, `proof.c` and `lo_profile.c` so
far (`check_jumps.py` compares this sentence with the server's list); in
the base library it holds in VMSRT's core, in all of the cryptography
and in the entropy daemon. The other sources are brought to the rule a
module at a time, and what is written new is written to the whole rule.

**18. A call into the operating system is on the list.** Every function
outside this source tree that the Windows programs call stands in
`test/os_calls.txt`, with what it is for and the objects that call it.
What a program can do itself it does not ask the system for, and what
the system hands back is checked where it is received (rule 13).
Every call into the system is a way in: the programs use it because
they must, and believe it no further than they have to. (Checked by
`test/check_oscalls.py`, which `test/wincheck.sh` runs.)

**19. A structure that holds descriptors is a control block.** A
structure that holds descriptors is not valid until its `_init` routine
has run. So it is a control block, as RMS's FAB and RAB are on OpenVMS:

- its first member is a `blk_head`: the block id (one per type,
  `BLK$K_...`) and the block length, with a half that must be zero;
- whatever makes the block sets the head first (`blk_init`);
- every function it is passed to checks the head at its head, with the
  descriptors: `BLK_IN(u, url_t)`, `BLK_IN_OPT` where NULL is allowed;
- a block that is given back has its head zeroed.

A head that is wrong is a program error, as an invalid descriptor is
(`%DSC-F-BADBLK`). In the server 50 types are control blocks
(`base/test/check_dsc.py` counts them against this sentence, and fails
on a structure that should be one and is not).

**20. A program error is never handled; only data errors are.** What
comes from outside - a request, a host's answer, a file, the worker's
output - and is not what it should be is a data error: a status, a
refusal, a reason in the log. A condition that only this program's own
code can bring about - an invalid descriptor or control block, a count
that disagrees with itself - is a program error: it is not turned into
a status nobody could act on, it ends the process with a report and a
stack dump (`PROGRAM_ERROR_IF`, `%DSC-F-BUGCHECK`), so that the fault is
found and fixed. The end is certain: a report has ten seconds, then the
process is ended all the same.

**21. Memory is reached through its descriptor, never through an address
with an offset.** A buffer overflow is an address and an offset that
nobody held against the length - `p[i]`, `p + n`, `*p++`. So the product
has none of them: no subscript, no pointer arithmetic, no address handed
on with a count beside it. What it reads and writes it reaches through
the descriptor of the memory, with the accessors of
`src/common/dscacc.h`: bytes and numbers (`rd_u8`, `rd_le32`, `wr_u8`
...), characters (`ch_at`, `ch_put`, `w_at`, `w_put`), and tables as
array descriptors (`arr_view`, `arr_get`, `arr_put`, `arr_ref`). Every
accessor holds the offset or the index against the descriptor, and one
outside it is a
program error (rule 20); where the place comes from outside - an offset
in a file, a count in a request - the code checks it first and the data
error is a status.

An address is still passed where it names one object: a control block,
a record, a GUID. The accessors' own subscripts stand between `#pragma
clang unsafe_buffer_usage begin` and `end` in `dscacc.h`, and nowhere
else. (Checked by `test/check_buffers.py`, which compiles the sources
with clang's `-Wunsafe-buffer-usage`.) The whole product is brought to
the rule; the base library has its own review to come.

**22. The scripts of the pages are documented like the program.** What
a browser runs - `web\slides.js`, `web\editor.js`, `web\onenote.js` - is
code of the product like the C sources:

- rules 1 and 2 hold as they stand;
- every function that has a name carries the header of rule 3, in the
  form a script allows - the datatypes written by hand;
- the script's state is documented where it is declared: every variable
  of the script that a function changes has a comment that says what it
  holds;
- the head of each script says what the page is, what it is written for
  and what it asks of the server;
- rule 17 holds for what is written new.

`tools/jsheader.py` derives what is a statement about the code and
checks the rest (`--write`, `--check` in `make check`). The scripts are
served as they are, comments included: security before speed.

**Outside the rules, on purpose:** the setup wizard, a user interface
around `msiexec`, keeps to rules 1 to 3 and 11; the tests are plain C
harnesses, which never use `memset` either.

## Testing

On Linux, the portable core with the real LibreOffice and a mock host:

```
cd test
make check
```

It runs the unit tests, the checks of the coding standards, the checks
of the projects and the package, and the end-to-end tests - viewing,
editing and OneNote, also in Chromium. `sh wincheck.sh <mingw headers>`
compiles the Windows code and holds its calls against
`test/os_calls.txt`. The base library, VMSRT with its farm and the
entropy daemon have tests of their own (`base/test`, `base/vmsrt`,
`base/entropyd`), and there are fuzz targets for what reads files and
requests.

### On Windows, with SharePoint

All tests on Windows are done, with every sprint, by the project's
owner: on Windows Server 2025 with SharePoint Server Subscription
Edition and SharePoint Server 2019, each in a single-server and in a
multi-server deployment, and with the OneNote app for Windows for the
notebooks the server has changed. A build that does not pass is not
published.

## Security

[docs/SECURITY.md](docs/SECURITY.md) has the model. In short:

- TLS and HTTP parsing by HTTP.sys; outgoing calls by WinHTTP, TLS 1.2
  and later, certificates checked, no redirects.
- Documents are fetched only from allowed hosts; every address a name
  resolves to is checked.
- Every document is read by a worker in a sandbox: one process per
  document, a restricted token at low integrity, mitigation policies,
  memory and CPU limits, no network.
- The access token stays on the server: a browser holds a random
  session name, and no token is in an address or in the log.
- Proof keys are machine keys that cannot be exported.
- No script in the pages that show a document, a strict content
  security policy, and no answer a browser may keep.
- The service has one privilege; its data folder is closed to everybody
  but SYSTEM, the administrators and the service.

Security reports: the issues of the GitHub repository.

## Licence

Copyright (C) Bruli, 2026. Free software under the **GNU General Public
License, version 3** (`COPYING`). One part is under another licence:
**VMSRT**, the OpenVMS run-time in `base\vmsrt`, is under the **GNU
Lesser General Public License, version 2.1 or later**
(`base\vmsrt\COPYING.LESSER`). The package installs both texts.

## The source tree

```
src\common\     the portable server core (also built and tested on Linux)
src\win\        the Windows layer: service, HTTP.sys, WinHTTP, CNG, sandbox, setup
src\worker\     lokworker: one LibreOffice per process
src\one\        the OneNote library
web\            the pages and scripts of the editors and viewers
lang\           the texts, one catalog per language
installer\      the package (WiX), the wizard, the PowerShell module WopiFarm
projects\       the Visual Studio projects
base\           the base library: VMSRT (base\vmsrt), strings and data
                (base\src\common), the entropy daemon (base\entropyd),
                the checks of the coding standards (base\tools, base\test)
tools\          build and generator scripts
test\           the Linux test build, unit and end-to-end tests, fuzz targets
docs\           the guides
standards.json  what the checks of the coding standards hold the server to
```
