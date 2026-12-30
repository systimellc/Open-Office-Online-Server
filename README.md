# Open Office Online Server 1.0 – C on vmsrt, Windows service, LibreOffice back end

A WOPI server (the protocol of Office Online Server) for SharePoint Server,
Exchange Server and other WOPI hosts, written in C on the vmsrt runtime and
running as a Windows service. Documents are rendered by LibreOffice -
except OneNote notebooks: LibreOffice does not support that format, so the
server reads OneNote files itself, with a library of its own (`src/one`,
written from Microsoft's Open Specifications; see
[The OneNote view](#the-onenote-view)).

It covers the service, the installer, document **viewing**, in-browser
**editing** with concurrent **co-authoring** - since 0.30 with a ribbon, on
a desk, a tablet or a phone ([Editing in the browser](#editing-in-the-browser)) -,
a server **farm** that shares nothing ([The farm](#the-farm)),
PowerPoint **broadcast** for Skype for Business, and the font extension.
It is tested on both sides: the portable core on Linux, by the tests of
this tree, and the product on Windows, where **all tests are done** -
every sprint is tested by the project's owner on a live system with
SharePoint on premises and with the OneNote app for Windows before its
build is published
([On Windows, with SharePoint](#on-windows-with-sharepoint); see also
[Status](#status)).

**All of this is about 80,000 lines of code, written within one month.**
A product of this range - a WOPI server that shows and edits documents
with several people at once, a library for OneNote, a farm with a lock
manager of its own, an installer, a run-time and a random number
service - in so little code and in so little time is the result of
design from deep experience. The aim of the design is to get the most
out of the least code: what is written is reviewed by its architect,
and a line that was never written needs no review.
[Lines of code](#lines-of-code) has the count.

**This is release 1, the first release of version 1.0.** Its release
candidate was published on 24 December 2026.
[Release 1](#release-1) says what the tests on Windows showed, what has
changed since the candidate, and what a report from your farm needs.

What each release brings, on a page, the newest first:
[docs/RELEASE-NOTES.md](docs/RELEASE-NOTES.md).

**Every font your documents use - which Office Online Server does not
offer.** Documents are drawn on the server, by LibreOffice, with the fonts
the server has: those of Windows and of LibreOffice, the fonts a document
embeds, and every font file an administrator copies into the server's font
directory (`.ttf`, `.otf`, `.ttc`; [Fonts](#fonts)) - a corporate
typeface, a licensed face such as Frutiger or Bembo, the Swiss school
scripts. The reading view, the editor and the PDF show the text in those
fonts, and the editor's font list offers them by name among Windows' own -
on the first server the Swiss school script CH1 Schulschrift and its cuts,
which no Windows has. Nothing is installed on the users' computers,
nothing is restarted, and the next document has a new font. Office Online
Server works with the fonts of Windows; for fonts of one's own Microsoft
describes only a workaround - `.otf` files alone (`.ttf` files do not
work), installed by an administrator on every server of the farm and on
every user's computer, and missing from the font list, where a user has to
type a font's exact name ([Microsoft Q&A,
2021](https://learn.microsoft.com/en-ie/answers/questions/241968/how-to-add-more-fonts-to-office-online%28office-web)).
A Word document in the fonts of a company or a school is shown here in
those fonts; Office Online Server, as a rule, shows it in others.

**How the code is written.** The project is run as a software project of
a large team would be, with an AI doing the work that repeats:

- **Bruli designs**: the architecture, what each change is to do, and the
  rules the code is written to - Systime's coding standards
  ([Coding standards](#coding-standards)).
- **Claude writes the code** to that design and to those standards: the
  code, its comments, its tests and its documentation.
- **The architect reviews it** at the end, before it is published.

The change history of every function names the designer and the coder
(rule 3 of the coding standards). The standards are strict on purpose.
Code written to them is tight, reads well, and can be reviewed by a human
software engineer line by line: every string goes by its descriptor,
memory only comes from the runtime's zones, a program error stops the
process, and there are no jumps but on the way out of an error. That is
what keeps the risks of code written by an AI small: nothing in it has to
be taken on trust, and what a reviewer would have to guess at is not
allowed. The code is structured and commented so that the gap between
what it says and what it does is as small as it can be: each function
has a header that says what it does and why, and each comment says why
the code is as it is. A fault is then found, understood and corrected
quickly, by whoever reads it. The standards are also made so that a tool
can hold the code to them - the checks named with each rule run in
`make check` - rather than so that anyone has to take it on trust that
they were kept.

The work follows DevOps and SecOps in an agile way: it is done in sprints,
each with a goal and a time it is to be done in, and each ends with a
result that can be reviewed - the code with its tests passing, a source
archive that builds as it is, and the documentation brought up to date.
Security is part of every sprint, not a step after it: what the server
takes from outside is checked where it comes in, the operating system is
called as little as possible ([Calls into the operating system](#calls-into-the-operating-system)),
and every update is tested on SharePoint before it is published (see
*Tested* below).

| | |
|---|---|
| Hosts | SharePoint Server (view, embedview; edit with `EnableEditing`), Exchange Server (attachment preview) |
| Start page | **Open Office Online Server**: links and embed code for documents on web servers and file shares (Online Viewers, off by default) |
| Formats | doc docm docx dot dotm dotx odt rtf · ods xls xlsb xlsm xlsx · odp pot potm potx pps ppsm ppsx ppt pptm pptx · pdf · one onetoc2 (OneNote, read by the server itself; `EnableOneNote`; pages edited as in OneNote Online - outlines, pictures, the ribbon - with `EnableOneNoteEditing`) |
| Platform | Windows Server 2025, Full Desktop, x64 (Server Core unsupported - LibreOffice's DLLs will not load there) |
| Tested | every update, before it is published to the GitHub repository: on Windows Server 2025 with SharePoint Server Subscription Edition and SharePoint Server 2019, each in a single-server and in a multi-server deployment ([On Windows, with SharePoint](#on-windows-with-sharepoint)) |
| Build | Visual Studio 2022 or 2026, ClangCL toolset, WiX Toolset v3 |
| Licence | GPL-3.0-only; the VMSRT run-time (`base\vmsrt`) LGPL-2.1-or-later ([Licence](#licence)). Copyright (C) Bruli, 2026 |

## Lines of code

The project is 80,247 lines of code, written within one month: every
line of the programs and of the base library that is neither blank nor a
comment, counted in build 1.0.1970.

| Part | Language | Files | Lines of code |
|---|---|---:|---:|
| Server (`wopisvc.exe`): `src\common`, `src\win` | C | 47 | 23,681 |
| OneNote library: `src\one` | C | 14 | 14,384 |
| LibreOffice worker (`lokworker.exe`): `src\worker` | C | 4 | 6,575 |
| Editors and viewers in the browser: `web\*.js` | JavaScript | 3 | 7,276 |
| Their pages and style sheet: `web\*.html`, `web\editor.css` | HTML, CSS | 7 | 797 |
| Setup wizard: `installer\wrapper` | C | 1 | 1,004 |
| Setup package and the farm's cmdlets: `installer\wix`, `installer\powershell` | WiX, PowerShell | 4 | 720 |
| Base library, strings and data: `base\src\common` | C | 10 | 2,522 |
| Base library, cryptography: `base\src\crypto` | C | 45 | 10,557 |
| VMSRT run-time: `base\vmsrt` | C | 35 | 10,114 |
| Random number service (`entropyd.exe`): `base\entropyd\src` | C | 13 | 2,503 |
| Resource scripts and the message table | RC, MC | 4 | 114 |
| **All of it** | | **187** | **80,247** |

71,340 of the lines are C (5,101 of them in headers) and 7,276
JavaScript. The same files hold 116,984 lines of comment, nearly three
for every two lines of code: a comment says why the code is as it is
([Coding standards](#coding-standards)).

A line counts if something is left of it when comments and white space
are taken away; a comment mark inside a string is part of the string.
`cloc` 2.12 gives the same numbers for these files, but for 16 comment
lines of the message file, which it takes for code.

Not counted, because it is not the application: the tests (41,834 lines
of code in 94 files), the build tools and generators (3,598), the files
a generator writes (`web_assets.h`, `uitext_gen.h`, `selftest_docs.h`,
`brand_assets.h`, `onetags.css`, `Languages.wxs`, `lang\rc\`), the
language catalogs, the projects and the documentation. Counted, though
the server's programs take none of it: the cryptography of the base
library, the mail client's. The random number service is built on its
generator.

## Contents

```
COPYING                        the licence: the GNU General Public License 3 (see "Licence")
base\vmsrt\COPYING.LESSER      the licence of the VMSRT run-time alone: the GNU Lesser General Public License 2.1
WopiServer.sln                 solution: 4 C projects, the base library, the language DLLs, the package, the wizard, BuildVersion
azure-pipelines.yml            build pipeline for Azure DevOps Server (see "Build pipeline")
azure-pipelines-nightly.yml    nightly tests and long fuzzing on a Linux agent (see "Build pipeline")
standards.json                 where the base library's checks of the coding standards look in the server, and the
                               server's exceptions, each with its reason (base\tools\standards.py)
projects\                      vmsrt_core (the farm), wopicore, wopisvc, lokworker (.vcxproj), common.props
projects\wopiui.vcxproj        lang\<tag>\wopiui.dll: the texts of one language (see "Languages")
projects\languages.vcxproj     builds it for every language of projects\languages.props
installer\wix\Product.wxs           WiX v3 source -> WopiServerSetup.msi, the one package of the product
installer\wix\Options.wxs           its settings pages: a field or checkbox for every property, each explained
installer\wix\Languages.wxs         the language DLLs in the package (made by tools\mk_lang.py)
installer\wix\WopiServerSetupWix.wixproj  the WiX MSBuild project that builds that MSI
installer\wrapper\wopisetup.c       the branded wizard (OpenOfficeOnlineServer.exe) that runs the MSI it carries; /?, /extract
installer\wrapper\wopisetup.vcxproj, .rc, .manifest  its project and resources: icon, embedded MSI, manifest
installer\systime.ico, banner.bmp, dialog.bmp, license.rtf  the product icon, the pictures and the licence of the MSI's pages
installer\powershell\WopiFarm\    the PowerShell module of the farm (New-/Join-WopiFarm, Remove-WopiFarmMachine, Get-WopiFarm)
base\                          the base library the server shares with the mail client, one tree in both
                               (base\README.md): vmsrt 0.4.0 (base\vmsrt: the Windows port, with OTS$MOVE3/MOVE5
                               and STR$ANALYZE_SDESC_64 added, STR$ held against the OpenVMS manual, and the farm:
                               an OpenVMS Cluster with its lock manager, base\vmsrt\src\vrt_farm.h); strings and
                               data (base\src\common: dsc, text, buf, url, json); the mail client's
                               cryptography (base\src\crypto - the server uses none of it: CNG, Schannel and
                               the farm's farm_crypto.c; test\wincheck.sh fails if a program takes any of it);
                               the entropy daemon (base\entropyd; base\projects\entropyd.vcxproj builds
                               entropyd.exe, in this solution too: the package installs it as a service of
                               its own, "The random number service"); the checks of the coding
                               standards (base\tools\fnheader.py, base\test\check_*.py, base\tools\check-syms.ps1);
                               code signing (base\tools\Sign-WopiFiles.ps1, see "Code signing");
                               base\projects\base.vcxproj builds it as one static library
src\common\                    portable server core (also built and tested on Linux); wopiblk.h: its control block ids;
                               dscacc.h: the accessors every byte and element is reached through (coding standard 21)
src\win\                       Windows layer: service, HTTP.sys, WinHTTP, CNG, sandbox, setup
src\worker\                    lokworker: one LibreOfficeKit conversion per process, or one document that is edited
web\                           the page of the editor: editor.html, sheet.html, deck.html, reader.html, editor.css, editor.js
lang\                          the texts of the pages: en-US.lang, the source, and one catalog per language
tools\Set-BuildVersion.ps1     gives a build version numbers of its own (see "Version numbers")
projects\BuildVersion.vcxproj  runs it before every build of the solution (nothing to compile)
tools\Test-BuildStamp.ps1      WiX project, before it builds: no package from a tree without such numbers
tools\mkarchive.py             makes a source archive that has them already
tools\mk_selftest_docs.py      makes the workbook and the presentation of the self-test, as a header (src\common\selftest_docs.h)
tools\mk_onetags.py            draws OneNote's note tags: makes web\onetags.css
tools\mk_license.py            makes the licence page of the package's dialogs (installer\license.rtf) from COPYING
tools\jsheader.py              the function headers of the scripts in web\: writes what follows from the code, checks the rest (coding standard 22)
tools\mk_web_assets.py         writes the files of web\ into the program, as a header (src\common\web_assets.h)
tools\mk_lang.py               makes from lang\*.lang the text table, the string tables, the list of languages
tools\Test-SetupPackage.ps1    build pipeline: shows and checks what the built package does on an upgrade
tools\Test-SelfSignedRoot.ps1  on a server: does Windows refuse a certificate signed with the key of setup's own one?
tools\Install-WopiBuildPrereqs.ps1   prepares the build agent (Visual Studio, Clang tools, WiX Toolset)
test\                          Linux test build, unit and end-to-end tests, fuzz targets, wincheck.sh
docs\HOSTS.md                  connecting SharePoint, Exchange, Skype for Business
docs\SECURITY.md               the security model in detail
docs\RELEASE-NOTES.md          what each release brings, on a page, the newest first
```

## Licence

Copyright (C) Bruli, 2026. Open Office Online Server is free software
under the **GNU General Public License, version 3** (`COPYING`): the
service, the worker, the wizard and the package, the entropy daemon, the
base library's modules and its cryptography, the scripts and pages in
`web\`, the tools and the tests. Their sources say so, each in the head
of its file (`SPDX-License-Identifier: GPL-3.0-only`).

One part is under another licence. **VMSRT**, the OpenVMS run-time in
`base\vmsrt` that every program here is linked with, is under the **GNU
Lesser General Public License, version 2.1 or (at your option) any later
version** (`base\vmsrt\COPYING.LESSER`; `LGPL-2.1-or-later` in the head of
each of its files).

| | licence | its text |
|---|---|---|
| `base\vmsrt` | LGPL-2.1-or-later | `base\vmsrt\COPYING.LESSER` |
| everything else | GPL-3.0-only | `COPYING`; the same text as `base\COPYING` and `base\entropyd\COPYING`, for the parts that are also built by themselves |

The package installs both texts beside the programs, as `COPYING.txt`
and `COPYING.LESSER.txt`. The licence page of its dialogs is the first
of them, behind a few lines that name the second
(`installer\license.rtf`, which `tools\mk_license.py` makes of
`COPYING`; `make check` compares). `check_projects.py` holds the notice
of every file against the place the file is in - a source moved into
`base\vmsrt` or out of it with the notice it came with fails there - and
wants one in every C source and header.

The release candidate (RC0, 1.0.1840) was LGPL-2.1-or-later throughout,
the entropy daemon excepted, which has been GPL-3.0-only from its first
version. The licence was changed for release 1.

## Strings and memory

A server is meant to run for years without a restart. In the 1980s that
was usual: systems ran for ten years, on operating systems that handed
out memory in zones - OpenVMS among them, where vmsrt's routines come
from. Two faults end a long life sooner than anything else: memory that
is overwritten past the end of a buffer, and memory that is lost a little
at a time until there is none left. The strategy against both takes up
what those systems did, made stricter, and is one of the reasons for the
whole design: every byte
the server allocates comes from a **memory zone** (vmsrt, `LIB$GET_VM`
in a zone made with `LIB$CREATE_VM_ZONE`), never from the C library.

- **Buffer overflows are detected, not trusted to luck.** vmsrt frames
  every block with a header (its size, its zone, a checksum keyed with a
  random secret of the zone and the block's address) and a trailer of
  two keyed check words directly after the bytes asked for. Every call
  that touches a block checks it and its neighbours; with
  `VRT_VM_CHECK=full`, which the tests run with, every call checks the
  whole zone. A write one byte past the end is found at the next call,
  returned as a VMS status (`LIB$_BADTAGVAL`), and the damaged block is
  not touched - instead of corrupting something else silently and
  crashing somewhere later. Blocks that are not allocated are examined
  as well: a free block and a block parked for reuse keep the links of
  their lists where an overflow of the block in front lands, so each of
  them carries a keyed sum of its own, and the allocator examines an
  entry - its place and its sum - before it takes it, follows its links
  or merges it with a neighbour (`base/vmsrt/README.md`, "The free list
  and the lookaside lists"). A zone's memory is its own mapping, never
  executable, with a guard page behind every area (and behind every other
  mapping of vmsrt): an overflow cannot plant code there or run on into
  memory that is not the zone's (`base/vmsrt/src/vm_zone.c`, "Why this
  design"). The guard allows no access at all - not read-only: a read
  running past a buffer is the same fault as a write. The first byte
  written or read behind the end faults in the processor's page
  translation, an ordinary segmentation fault: it is reported with its
  stack and ends the process (rule 15), never caught and survived - it is
  a fault in the program, to be fixed.
- **Leaks are bounded by freeing zones, not blocks.** Memory belongs to
  a zone with a lifetime, and the zone is given back as a whole: each
  request thread's zone is reset after every request, the editing
  worker's after every frame it answers. A path that forgets to free a
  block loses it for one request, not for the life of the service. That
  is not a theory: a tile buffer of 262 KB once stayed behind for every
  tile, until the job's memory limit ended the worker; with the zone
  reset after each frame nothing a frame allocates can outlive it. The
  tests count what the zones of a server still hold when it stops
  (`test/testsrv.c`: `zones at exit: nothing in use`) and fail for every
  block that is left.

The descriptors below do the rest: the length of every string and every
piece of data travels with its address, so a callee cannot read or write
past what its caller owns in the first place.

Every string is a VMS descriptor (`struct dsc$descriptor`, from vmsrt's
`descrip.h`) handled with the STR$ routines, called directly
(`str$copy_dx`, `str$concat`, `str$position`, `str$compare_eql` …), and
every status is checked with `$VMS_STATUS_SUCCESS` wherever it changes
what the server does:

- constants are `static const $DESCRIPTOR(name, "text")` - at the top of a
  file when several functions use them, inside the function otherwise;
- strings the server builds are class D (`$DESCRIPTOR_D(name)`), allocated
  by STR$ in its own zone, where every block carries guard words that STR$
  checks before it reads, writes or frees the string;
- values from requests are class S views (`dsc_view`, `dsc_part`) into the
  request buffer; a view is only ever a source, never a STR$ destination.

Windows names and text are UTF-16 and NUL-terminated, as the Win32 API
wants them, and they too live in descriptors: constants are
`static const DESCRIPTOR_W(name, L"text")` (the length includes the NUL),
converted text and API output buffers are class D descriptors allocated by
STR$ (`dsc_to_w`, `dsc_get_w`), so they get the same guard checks. The
server works in UTF-8 and converts at the API call; `W(d)` passes such a
descriptor to a Win32 function. The conventions are written out in
`base/src/common/dsc.h` and `src/win/winutil.h`.

A string goes from one function to another as a descriptor, by reference -
never as its `dsc$a_pointer` with a length beside it. The length then
travels with the address and a callee cannot read or write past what its
caller owns; a piece of a string is passed as a view (`dsc_part`), which is
clamped to the string it is cut from. `dsc$a_pointer` itself is left to
three kinds of code (`base/src/common/dsc.h`, "a string's bytes"):

- the routines that implement strings (`dsc.c`, `text.c`, `buf.c`);
- a byte loop over one string inside one function, bounded by that
  string's own length - the parsers and validators;
- a call into something that knows no descriptors: Windows, the few system
  calls of the worker, LibreOfficeKit. Where the callee takes a length
  (`WriteFile`, HTTP.sys), it is given the descriptor's. Where it wants a
  C string, the pointer is handed out by an accessor that **checks** the
  terminating NUL: `dsc_z` for a string built to end in one, `dsc_zk` for
  a `$DESCRIPTOR` constant, `W(d)` / `dsc_z16` for UTF-16. A string that
  fails the check is replaced by an empty one - the callee fails on an
  empty name; it does not read on through memory.

A descriptor's length is a word: a string holds at most 65535 bytes. Data
that can be longer - a response body, a file's contents, a tile's pixels, a
frame of the editing worker, a OneNote section and the text of its runs,
text LibreOffice returns -
is **not** passed as an address with a length beside it either. It is
described by a **64-bit descriptor** (`struct dsc64$descriptor`, DSC64$ in
the OpenVMS Calling Standard; `base/src/common/dsc.h`, "data past 65535 bytes")
and goes by reference like any string:

- views (`dsc64_view`, `dsc64_part`, `dsc64_of`, `dsc64_from_z`) describe
  memory somebody else owns; a part is clamped to what it is cut from;
- the type says the form: `struct dsc$descriptor *` is a string, for STR$;
  `struct dsc64$descriptor *` is data, for the `dsc64_` routines, which do
  for data what STR$ does for strings (`dsc64_find` for `STR$POSITION`,
  `dsc64_eq` for `STR$COMPARE_EQL`). A piece that is a string value becomes
  a 32-bit view (`dsc64_text`), refused if it is longer than a string.
  vmsrt's STR$ routines do not tell the two forms apart by looking at the
  descriptor, as OpenVMS does: on this port a 32-bit descriptor has compiler
  padding where the 64-bit form has its mark, and a one-character string
  with -1 left in that padding was read as a 64-bit descriptor - found by
  the fuzz tests (`base/vmsrt/src/str.c`, `src_of`);
- reads and writes at an offset are checked against the descriptor
  (`dsc64_get`, `dsc64_put`);
- a 64-bit string the program allocates comes from **`LIB$GET_VM_64` in a
  vmsrt zone** and goes back through `LIB$FREE_VM_64` (`dsc64_get1`,
  `dsc64_free1`; the growing one is `buf`, `base/src/common/buf.h`) - never from
  the C library. vmsrt puts a checked header and trailer around the block
  and verifies the zone, so a write past the end of a body or a pixel
  buffer is found by the allocator; `LIB$FREE_VM_64` is given the length
  the block was allocated with and refuses another.

Text that comes the other way - what LibreOffice hands back, in its own
memory and of any length - gets a 64-bit view at the place it arrives
(`dsc64_from_z`: measured there, once) and is passed on as that. Where
LibreOffice is handed memory of ours without a length - `paintTile` writes
width x height x 4 bytes to an address - the length is checked against the
block's descriptor before the call. A reason for a failure is never copied
into a caller's buffer: it is a constant descriptor that is pointed at
(`ONE_WHY` in `src/one`), or a class D string.

One program stands outside most of this, on purpose: the setup wizard
(`installer/wrapper/wopisetup.c`, built as `OpenOfficeOnlineServer.exe`). It is a user interface around
`msiexec`, holds no install logic and is not part of the service; it uses
the C runtime for formatting and wide-character text, into fixed buffers,
with every formatted text checked for having fitted (`fmt_w`). Its memory
is VMSRT's, as the service's is - no C memory function: its few buffers
(the msiexec command line, a path, the text of `/?`) come from VMSRT's
default zone (`vm_get`, `vm_put`: `LIB$GET_VM`, `LIB$FREE_VM` - up to
0.53.0 from `malloc`), and it zeroes its Win32 structures with
`LIB$MOVC5_64` (`zero_out` - up to 0.52.0 with `memset`). vmsrt's
`movc.c`, `vm_zone.c`, `str.c` and `fatal.c` (the report of a program
error) are compiled into it. `test/check_projects.py` holds the wizard's
source free of C memory functions, and, on the Windows objects wincheck
makes, checks that the wizard and those four sources need nothing else
of the tree.

Every copy goes through `LIB$MOVC5` (directly, or inside STR$) or, for
data longer than a descriptor, through `LIB$MOVC5_64` (via `mem_move` and
`mem_fill`). `LIB$MOVC5_64` is vmsrt's MOVC5 for lengths a word cannot
count: MOVC5 has not been a machine instruction since the VAX, so vmsrt
emulates it, with source and destination as **64-bit descriptors** - the
length travels with the address here too - and with MOVC5's rules: the
result is as if the whole source were read before the first byte is
written, so source and destination may overlap in either direction, and
the rest of the destination is filled with the fill byte (0 zeroes it; a
source of length 0 is a pure fill). It also refuses a range that runs past
the end of the address space before it writes anything. Up to 0.52.0 a
long copy was cut into `LIB$MOVC5` pieces of 65535 bytes, and with
overlapping ranges the order of the pieces had to be right as well - a
rule kept twice, in `mem_move` and in vmsrt's own helpers; now it is kept
once, in one routine of `base/vmsrt/src/movc.c`, which `LIB$MOVC3` and
`LIB$MOVC5` reach through `LIB$MOVC5_64` as well. On x86-64 that routine
hands long blocks to the processor's own block instructions - `REP MOVSB`
moves, `REP STOSB` fills - written as two lines of inline assembler; what
is short, lies within a cache line of its source, or has to be moved
highest byte first stays a byte loop in C, and so does every decision
(`base/vmsrt/README.md`, "How the bytes are moved", has the measurements).
Memory comes from vmsrt zones only: each request thread has its own zone,
which is reset after every request.

No C library memory or string function is used: no `memcpy`, `memset`,
`strlen`, `malloc` … in `src\` or `base\`. Compilers turn byte loops back
into such calls (GCC does it at -O2 for a `strlen`-style loop, clang for a
fill loop), so all code is compiled with `-fno-builtin`, and
`base\tools\check-syms.ps1` runs after every build and fails it if any object
refers to one of those functions.

What the server code still takes from the C runtime is the program start-up
only; it formats numbers, time stamps and IP addresses itself. vmsrt
does the same - its core since 1.0.1910, the farm's sources since
1.0.1920: every text it puts together - the report of a program error,
the message about a damaged block, the listing of a zone, the farm's
configuration, its listing and its messages - it builds byte by byte
and hands to the system, and its one setting on Windows,
`VRT_VM_CHECK`, it reads from the system's environment
(`base\vmsrt\README.md`, "What VMSRT takes from the C library").

Since 0.30.550 the tests check this the other way round: not "none of
these names", but "nothing of the C library except what is listed, with
the reason". The base library's `base/test/check_calls.py` takes every
function the C library exports (Linux) or declares in its headers
(Windows, `test/wincheck.sh`) and fails for each one the product's objects
call, at -O2 and -O0. It allows what the base library itself needs - the
system calls of its fault report - and what the server adds, each with
its reason, from `test/calls-linux.txt` and `test/calls-windows.txt`. What
remains is a handful of system calls - `open`, `read`, `write`, `close`,
`access`, the clock, a mutex, `dlopen` for LibreOffice and `_exit` in the
worker on Linux; `_exit` and the compiler's `__try` handler on Windows.

Memory that is not the program's has its owner named where it is
received, and goes back the owner's way: strings LibreOfficeKit returns
(its `freeError`), and what a Windows API allocates for its caller
(`LocalFree` after `ConvertStringSecurityDescriptorToSecurityDescriptorW`
and `ConvertSidToStringSidW`, `CoTaskMemFree` after `SHGetKnownFolderPath`,
`FreeAddrInfoW`, `SysFreeString` for the firewall's BSTRs). Where an API
can write into the caller's memory instead, it does. The list, and why one
allocator, is in `base/src/common/dsc.h` ("Memory").

## Coding standards

The rules the code in `src\` is written to - and, by rule 22, the scripts
of the pages in `web\`. Each says where it is spelled
out and, where a tool can check it, which one does. The section above
gives the reasons at length; this is the list.

**1. Language.** C on vmsrt. Code, comments and documentation are in
English only.

**2. Comments say why.** A comment explains why the code is the way it
is - the constraint, the failure it prevents, the measurement behind a
number - and not what the next line does. A comment is checked against
the code it stands at when it is written and when that code changes: a
comment that is wrong is a fault like a wrong line of code.

**3. Function headers.** Every function of the program, of the setup
wizard and of vmsrt carries a header in this form:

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
designer (who designed the change), the coder (who wrote the code) and
what was changed. `make check` fails on a history line without these four
columns. The rest is a statement about the code, and a statement
about code that is written by hand is wrong the first time the code changes
and the comment does not - so the base library's `base/tools/fnheader.py`
derives it, and `make check` fails when a header no longer matches its
function:

- *Parameters*: the type as declared (`struct` left out), `const` or
  `volatile` of what a pointer points to (of the value itself for a
  parameter passed by value), and the direction. **IN**: the function only
  reads it. **OUT**: the first thing the function does with it (a test for
  NULL aside) is to write it - it makes the value, the caller's variable
  need hold nothing yet (`dsc_view`, `mem_fill`, an empty class D string
  filled by STR$). **IN/OUT**: it reads what the caller gave and changes
  it.
- *Side effects*: what the function changes beyond its parameters and its
  return value - file-scope variables by name, memory of a parameter given
  back, files, pipes and sockets written, processes started or ended, the
  registry, services, certificates and the HTTP.sys configuration, the
  Event Log, LibreOfficeKit called, callbacks called, the process stopped on
  an invalid descriptor - directly and, marked "Through ...", by the
  program's functions it calls. Memory taken from and given back to a
  vmsrt zone is not listed: that is the library's state, the same for every
  caller. vmsrt's own functions are described within vmsrt; their effects
  are not repeated in the program's headers.

`python3 -I base/tools/fnheader.py --config standards.json --write` (from
the root of the tree) writes the headers and the checks of rule 15 after a
change, and adds a header to a new function, with a
history line naming the day, `--designer` and `--coder` (by default
Bruli, who designs, and Claude, who codes), taking its description from the
comment above it or from the comment at its prototype; `--check` is what
`make check` runs.

**4. Strings are descriptors.** Every string is a `struct dsc$descriptor`
handled by the vmsrt STR$ routines; constants are
`static const $DESCRIPTOR(name, "text")`, strings the program builds are
class D, values taken out of other memory are class S views (`dsc_view`,
`dsc_part`), which are never a STR$ destination. No string constant is a C
array. (`base/src/common/dsc.h`; checked by `test/check_dsc.py`.)

**5. A string is passed as its descriptor, by reference** - never as
`dsc$a_pointer` with a length beside it. A descriptor's pointer is taken
out only by the routines that implement strings (`dsc.c`, `text.c`,
`buf.c`), by a byte loop over one string inside one function that is
bounded by that string's own length, and at a call into something that
knows no descriptors (the operating system, LibreOfficeKit). A place to
write characters to is passed the same way: a function that is to fill a
field takes the field's descriptor and stores through `dsc_put`, which
checks the place - not a `char *` whose length the caller knows and the
callee believes. (Checked by `base/test/check_dsc.py`, for `const char *` and
`char *` parameters alike.)

**6. Calls into the system and LibreOfficeKit.** A callee that takes a
length is given the descriptor's own. A callee that wants a C string is
given the pointer by an accessor that checks the terminating NUL -
`dsc_z`, `dsc_zk`, `W()` / `dsc_z16` - and gets an empty string if the
check fails. A callee that takes an address and no length at all
(`paintTile`) is called only after the length it will use has been checked
against the descriptor of the block.

**7. Data longer than 65535 bytes is a 64-bit descriptor**
(`struct dsc64$descriptor`), passed by reference like a string, and never
an address with a length: bodies, file contents, pixels, frames, OneNote
sections, their pictures and the text of their runs, text LibreOffice
returns. No function of the program takes an
address followed by a length, except the listed routines that make
descriptors and the doors where memory arrives from outside. (`dsc.h`,
"data past 65535 bytes"; checked by `base/test/check_dsc.py`, whose
list of exceptions, each with its reason, is the server's `standards.json`.)

**8. The type says the form of a descriptor.** `struct dsc$descriptor *`
is a 32-bit string and goes to STR$; `struct dsc64$descriptor *` is 64-bit
data and goes to the `dsc64_` routines and `buf`. No routine decides by
looking into a descriptor which of the two it was given: on this port a
32-bit descriptor has compiler padding where the 64-bit form has its mark.
(`base/vmsrt/src/str.c`, `src_of`.)

**9. A descriptor is zeroed as a whole before its fields are set**
(`dsc_view`, `dsc_init`), so the padding between its class and its pointer
holds no leftovers.

**10. Memory comes from vmsrt zones** - `LIB$GET_VM` / `LIB$FREE_VM` and
STR$ - and from nothing else. A 64-bit string the program allocates comes
from `LIB$GET_VM_64` in a zone and goes back through `LIB$FREE_VM_64` with
the length it was allocated with (`dsc64_get1`, `dsc64_free1`, `buf`). A
request's memory is in the request's zone, a worker frame's in the
frame's; memory that belongs to LibreOffice or Windows goes back through
their own function, in the function that received it.

**11. No C library for memory or strings.** No `memcpy`, `memset`,
`strlen`, `malloc`, `printf` ... in `src\` or `base\`; copies and fills go
through `LIB$MOVC5` (inside STR$) or `LIB$MOVC5_64` (`mem_move`,
`mem_fill`). No aggregate
is zero-initialised with `= { 0 }` and no structure larger than 32 bytes
is copied by assignment, because compilers turn both into `memset` /
`memcpy` calls. The few system calls that remain are listed with their
reasons. (Checked by `base\tools\check-syms.ps1`, `make check-syms`,
`base/test/check_calls.py` and `test/wincheck.sh`, in optimised and
unoptimised objects.)

**12. Multi-byte values are read and written a byte at a time** (`ld_` /
`st_` helpers, `mem_move`), never through a pointer of a wider type cast
onto a byte buffer: file formats and frames are byte-aligned, an unaligned
access faults on some machines and costs a split load on the others. A
buffer that an API fills with a structure is declared with the alignment
of that structure.

**13. Lengths are checked where they are used.** A read or a write at an
offset goes through a routine that checks it against the descriptor
(`dsc_put`, `dsc_part`, `dsc64_get`, `dsc64_put`, `dsc64_part`); sums that
could wrap are written as comparisons with what is left
(`n > max - len`, not `len + n > max`).

**14. Every status is checked** where the result decides what the server
does or sends (`$VMS_STATUS_SUCCESS`). A reason for a failure is a
constant descriptor that is pointed at or a class D string, never text
copied into a buffer the caller sized.

**15. Descriptor parameters are validated.** Every function that reads a
descriptor it is given checks it at its head, before anything else:
`DSC_IN(d)` / `DSC64_IN(d)`, and `DSC_IN_OPT` / `DSC64_IN_OPT` where NULL
is an allowed value (`dsc.h`, "checked descriptor parameters"). Valid is:
for a string, the data type text and class S - a pointer, or no pointer
and the length 0, and an end that does not wrap the address space - or
class D - empty, or a block of STR$'s zone that is intact and has exactly
the descriptor's length (vmsrt `src_of`: a longer length would let a read
run past the block, where its trailer check does not look); for 64-bit
data, the MBO and MBMO marks, class S, data type text, and the same rules
for pointer and length. A descriptor the function makes (OUT) is not
checked: it has nothing to be valid yet. Arrays of descriptors (the
`argv` of a program) are checked where an element is used.

NULL is an allowed value - and the check the `_OPT` form - only where the
function is in fact given one: it asks for NULL itself, or a caller hands
it NULL, or hands on a parameter of its own that may be NULL *at that
call*. A caller that has left on NULL before the call, has put something
in its place, or makes the call only in a branch that needs the parameter
hands on no NULL, and the callee's check is the strict one
(`base/tools/fnheader.py`, `guarded`). And an optional parameter that its
function reads without asking is a NULL dereference waiting for its
caller: `fnheader.py --check` fails on it. (Up to 0.53.1090 a nullable
parameter of any caller made the callee's optional: 77 of 127 optional
checks stood in functions that never ask, 31 of which read the parameter
at once. They are strict now, or no longer optional by mistake.) The base
library's functions are checked by the base's own run; a call of the
server that hands NULL to one of them where the base checks strictly
fails the server's run - the check is the base's to change, not the
server's to write.

An invalid descriptor is a fault of the program, not of its input, and
the process is stopped at once with a report - continuing would act on
memory nobody can vouch for. The report names the file, line and
parameter, the descriptor's fields and the call stack (module + offset,
and the symbol where there is one):

```
%DSC-F-BADDSC, invalid descriptor at ../src/common/text.c:714: s
-DSC-I-FIELDS, expected a 32-bit descriptor: length 3, dtype 14, class 99, pointer 0x000055dfcfe9c180
-DSC-I-FRAME, #0 unit+0x000000000018477f
...
```

The service writes it to its log and the first line to the Event Log; a
worker into its `.err` note, which the service puts into its log line about
the failed job; anything else to the standard error stream. Windows then
ends the process with `RaiseFailFastException` (Windows Error Reporting
keeps a dump when configured to), Linux with a trap (`SIGILL`, a core file
where enabled).

A **segmentation fault** gets a report of the same kind - `SIGSEGV` or
`SIGBUS` on Linux, an access violation (or in-page error) that nobody
handled on Windows - a write into a guard page as much as any other
(`dsc.h`, `dsc_fault_init`):

```
%DSC-F-ACCVIO, access violation (SIGSEGV): write to 0x00007f1e9a028000, instruction at unit+0x00000000002260d8
-DSC-I-FRAME, #0 unit+0x00000000002260d8
-DSC-I-FRAME, #1 unit+0x00000000002261ed
...
```

The first line says what the instruction did (write to, read from,
execute at) to which address, and where the instruction is; the frames
are the faulting thread's, from that instruction on (Windows: unwound
from the fault's context with `RtlVirtualUnwind`). It goes where the
report of a descriptor goes; a worker adds the step it was in
(`-DSC-I-STEP, loading the document`). Then the process ends as it would
have without the report: the signal's default action (a core file where
enabled), or Windows Error Reporting with `STATUS_ACCESS_VIOLATION` as
the exit code - nothing is handled and nothing goes on. The report is
built without STR$ and allocates nothing: the fault may have come while
the thread held a zone's lock. Should its output still wait for such a
lock, the process is ended after ten seconds all the same (`SIGALRM`, or
`TerminateProcess` with the exception's code). The service, each worker
(again after LibreOffice has started, which sets crash handling of its
own) and the test server set it up at their start.

The fault report's own functions are not checked - a check
there would report a fault while one is being reported - and vmsrt is not
either: it is a library shared with other programs, which checks every
descriptor its STR$, LIB$MOVC5_64 and array routines are given in its own
way - and treats a bad one the same: as a program error, which ends the
process with a report (vmsrt's README, "Program errors"). dsc_fault_init
gives vmsrt this program's report (`VRT$SET_FATAL_HANDLER`, `vrt_fatal` in
`dsc.c`), so vmsrt's first line ("%STR-F-ILLSTRCLA, illegal string class -
STR$COPY_DX: ...") comes into the service's log and the worker's note,
followed by the descriptor's fields and the stack dump, and the process
stops as on any other fault. `dsc_ok` asks vmsrt with `VRT$STR_CHECK`,
which answers with a status and ends nothing.

**16. Safe before fast.** Where a check costs time, the check stays.

**17. The normal course of a function has no jumps.** What a function
does when all goes well reads from top to bottom as branches and loops,
and it ends at its end: its result is in a variable, and the one `return`
that gives it back is its last statement. A loop ends by its condition - a
search has its "found" in it, a walk its status -, so there is no `break`
out of a loop and no `continue`: what does not apply to a turn of the loop
is the other branch of an `if`. A second try is a second call
(`doc_attach`) or a loop that says how often.

What leaves early is only the path that is not part of that course - a
failure (a parameter that cannot be used, no memory, an error of the
system, input that cannot be converted), a refusal, or the order to stop
(`plat_stopping`): by a `return` with the failure, or by a `goto` that
leads forward, to the place where the function gives back what it holds.
A jump does not skip code that does not apply, does not end the function
with its good result, and does not go back. An answer is not a failure:
"not found", "no" and "nothing to do" are results, and they reach the end
like any other.

(Checked by the base library's `base/test/check_jumps.py`, as far as a
program can. In every source: no `goto` leads to a label above it, and no
label is left without one. In the sources that have been brought to the
whole rule - the list "strict" in `standards.json`, each with its number
and why - there is no `continue`, no `break` out of a loop, and the
number of early `return`s is the number a reviewer has looked at, each of
them a failure; a new one changes the number, and is looked at. Whether a
jump leaves for a failure is the reviewer's to check.)

How far the code is: the `goto`s are done in every source. The whole rule
holds in the server's `fsshttp.c`, `proof.c` and `lo_profile.c` so far
(`check_jumps.py` compares this sentence with the server's list); in the
base library it holds in vmsrt's movc, ots, descrip, str and fatal, in
all of the cryptography and in the entropy daemon (the base's own list,
`base/standards.json`). The other sources still have early returns,
`break`s and `continue`s on their normal paths (`python3 -I
base/test/check_jumps.py --config standards.json --list <source>` names
them), and are brought to the rule a module at a time - and what is
written new, in whatever source, is written to the whole rule.

**18. A call into the operating system is on the list.** Every function
outside this source tree that the Windows programs call stands in
`test/os_calls.txt`, in the section that says what it is for, with the
objects that call it. What a program can do itself it does not ask the
system for, and what the system hands back is checked where it is
received (rule 13). A new call needs a new line in that list, where a
review sees it; a line that nothing calls any more has to go. (Checked by
`test/check_oscalls.py`, which `test/wincheck.sh` runs; [Calls into the
operating system](#calls-into-the-operating-system) has the reasons and
what is still to do.)

**19. A structure that holds descriptors is a control block.** A
descriptor is valid from the line that declares it (`$DESCRIPTOR_D`); a
structure that holds descriptors - or holds structures that do - is not:
C gives a local variable no value, and until the structure's `_init`
routine has run its descriptors are what the stack held. So such a
structure is a control block, as RMS's FAB and RAB are on OpenVMS
(`dsc.h`, "control blocks"):

- its first member is a `blk_head`: the block id (`FAB$B_BID`; one per
  type, `BLK$K_...` - the server's in `src/common/wopiblk.h`, numbered
  from `BLK$K_PROGRAM`, the base library's own in `dsc.h` below it) and
  the block length (`FAB$B_BLN`, the size of the structure), with a half
  that must be zero;
- whatever makes the block - its `_init` routine (`url_init`, `buf_init`,
  `rq_begin`, `onestore_open`, ...), or the code that fills a slot of a
  table - sets the head first (`blk_init`), after zeroing the block if it
  does;
- every function it is passed to checks the head at its head, with the
  descriptors: `BLK_IN(u, url_t)`, `BLK_IN_OPT` where NULL is allowed.
  `base/tools/fnheader.py` writes the checks, as it writes `DSC_IN` - for
  every parameter that points to a control block, except in a function
  that makes the block it is given, and except arrays of blocks (each
  element is made and checked where it is used) - and notes each check it
  adds in the function's change history;
- a local variable of such a type goes through what makes it before any
  other statement uses it (`base/test/check_dsc.py`, its fifth rule: the first
  use is `blk_init`, a call of a function that makes the block, or a
  copy of a whole block into it);
- a block that is given back has its head zeroed (`free_session`), so
  that a pointer somebody kept finds no block at the next check;
- a structure that holds a descriptor or a control block by value and has
  no head fails `base/test/check_dsc.py` (its sixth rule) - the type that
  should be a control block and is not. A pointer to a descriptor is not
  a descriptor held.

A head that is wrong is a program error, as an invalid descriptor is: the
block was never made, was overwritten, or is a block of another type. The
process stops with the same kind of report (rule 15):

```
%DSC-F-BADBLK, invalid control block at ../src/one/onemodel.c:807: o
-DSC-I-FIELDS, block id 0, mbz 0, block length 0 - expected block id 32, mbz 0, block length 352
-DSC-I-FRAME, #0 one_pkg_edit_test+0x000000000011bf3e
...
```

(That one came from the tests while the heads went in: a redeclared
object whose slot was zeroed again without its head.) OpenVMS answers
such a block with `RMS$_FAB` to a program that can still decide; here
the error is in this program's own code, and there is nobody to decide.
A block copied whole out of a table (`arr_get`, rule 21) is made as one
copied with `mem_move` is: its head comes with it (`check_dsc.py` is told
so in `standards.json`, "copy_ok").
In the server 50 types are control blocks (`check_dsc.py` counts the
server's against this sentence): `rq`, `session`, `config`,
`cfi`, `wopi_trace`, `http_get`, the frame reader `wfrd`, the documents,
shows, warm workers, notebooks and who is editing of `app.c`, the OneNote library's
stores, nodes, documents, packages, tables of contents, the builders and
walks that hold its tables (rule 21), what a new page's request is
made of, what a change reads of who wrote a page's paragraphs, what
one change does with a page's ink, what a page's copy reads of its
page and what a change of a page's level reads of its section, and the
setup's options. The base library has its own - `url_t`,
`buf` and `json_val`, and the contexts of its cryptography - numbered
below `BLK$K_PROGRAM`, so that no type of the server has the id of one of
the base's, nor of the mail client's, which numbers its own the same
way. Why the
length too: an id alone is two bytes that garbage matches once in 65536;
with the length and the zero half, eight bytes have to agree. The test
builds fill uninitialised locals with a pattern
(`-ftrivial-auto-var-init=pattern`), which never matches; the Windows
release build does not, because clang then calls `memset` for larger
locals, and rule 11 forbids that - there the head and `check_dsc.py` do
the work.

**20. A program error is never handled; only data errors are.** What
comes from outside - a request, a host's answer, a file, the worker's
output - and is not what it should be is a data error: a status, a
refusal, a reason in the log. A condition that only this program's own
code can bring about - a writer whose two passes disagree, more objects
than were counted, a property set that does not fit the limits the
caller checked, an invalid descriptor or control block - is a program
error: it is not turned into a status nobody could act on, it ends the
process with a report and a stack dump (`PROGRAM_ERROR_IF` in `dsc.h`,
`%DSC-F-BUGCHECK`), so that the fault is found and fixed (the base
library's README, "Program errors and data errors"). Such a check names
the invariant and why it holds where it stands. And the end is certain:
a report has ten seconds, then the process is ended with
`%DSC-F-NOREPORT` in place of what was not written - it does not keep
running in a state its code cannot be in because the report's output
waits for something (`report_begin` in `dsc.c`).

**21. Memory is reached through its descriptor, never through an address
with an offset.** A buffer overflow is an address and an offset that
nobody held against the length - `p[i]`, `p + n`, `*p++`. So the product
has none of them: no subscript, no pointer arithmetic, no address handed
on with a count beside it. What it reads and writes it reaches through the
descriptor of the memory, with the accessors of `src/common/dscacc.h`:

- bytes and numbers of a string or an image: `rd_u8`, `rd_le32`, `rd_be16`,
  ... and `wr_u8`, `wr_le32`, ... - one byte at a time, so that no value is
  read from an address that may not be aligned for it (rule 6); `rd_eq`
  compares a part, `rd_get` copies one into a local object (a GUID, a
  record), `wr_set` stores one; `rd_try` reads where the place comes from
  a file and may be wrong;
- characters of a 32-bit descriptor: `ch_at`, `ch_put`; the UTF-16 units
  of a wide text of Windows: `w_at`, `w_put`; a wide text the system
  hands over with a NUL and no length is measured once, by `wz_len`, and
  from then on its length travels with it;
- an address the system writes into a block of ours together with what
  it points to (HTTP.sys's request: its headers, its URL and its body are
  in the receive buffer) is taken only once `dsc64_holds` has found what
  it points to inside the bytes the system wrote; one that leaves them is
  a request without that part, never memory that is read;
- a table is an array descriptor (`DSC$K_CLASS_A`: the element length and
  the size in bytes beside the address), made by `arr_view` (the caller's
  storage, `ARR_OF` for a fixed array, `$ARRAY` for a constant table) or
  `arr_get1` (zone memory; `arr_grow`, `arr_free1`); an element is copied
  out with `arr_get` and back with `arr_put`, a number with `arr_u32`,
  `arr_sz`, ...; a part of a table is a view of its own (`arr_head`,
  `arr_tail`); a table of elements too large to copy (a new object of a
  property set, some 45 KB) hands out the address of one element by
  `arr_ref`, which is used as that one object, by its fields.

Every accessor holds the offset or the index against the descriptor, and
one outside it is a program error (rule 20): the process stops with
`%DSC-F-BUGCHECK` and a stack dump ("a read outside its descriptor", "an
index outside its array"). Where the place comes from outside - an offset
in a file, a count in a request - the code checks it first and the data
error is a status (`rd_try` and `rd_eq` answer "no" there), as always.

An address is still passed where it names one object: a control block, a
record, a GUID (`const uint8_t (*g)[16]`, an array of a fixed size by its
address). It goes into a view (`dsc64_view`, `arr_view`) and into the
system's calls (rule 13) - nowhere else is it combined with a number.

The accessors' own subscripts stand between `#pragma clang unsafe_buffer_usage
begin` and `end` in `dscacc.h`, and nowhere else. (Checked by
`test/check_buffers.py` in `make check`: it compiles the sources with
clang's `-Wunsafe-buffer-usage`, which reports every subscript and every
piece of pointer arithmetic, and fails on any in the sources brought to the
rule - the list "strict" in `standards.json` under "check_buffers" - and on
the pragma outside the accessors.)

How far the code is: the whole product is brought to the rule - the
OneNote library (`src/one`: the readers of the files a host sends, the
model, the writers and the page HTML), the worker (`src/worker`), the
service (`src/common`: requests, sessions, configuration, discovery, proof
keys, tiles, the editing frames, the texts of the pages, the notebooks)
and its Windows code (`src/win`: the HTTP.sys listener, the HTTP client,
the sandbox, the proof keys, setup, the log and the service).
`check_buffers.py` holds every one of them to it (on Linux in `make
check`, for Windows in `test/wincheck.sh`). The base library
(`base/src/common`) has its own review to come.

**22. The scripts of the pages are documented like the program.** What a
browser runs - `web\slides.js`, `web\editor.js`, `web\onenote.js` - is
code of the product like the C sources, and whoever reads it has the same
questions: what does this function do, what is it given, what does it
change besides, who changed it when - and what is this variable that six
functions write. Comments beside the lines do not answer them. So, from
1.0.1650:

- rules 1 and 2 hold as they stand: English and ASCII, and comments that
  say why - which browser lacks what, the failure a line prevents, the
  measurement behind a number - checked against the code when they are
  written and when the code changes;
- **every function that has a name carries the header of rule 3**, in the
  form a script allows:

```js
  /*
  * Function: touched
  *
  * Description: Notes that the outline box holds something the section does not,
  *              and has it sent a second and a half after the last such note -
  *              while its user types the timer is set anew with every key, so
  *              that a change goes when the typing stops (flush; leaving the
  *              outline sends it at once). Nothing for a box that is no outline
  *              of the section yet: a new one is sent when it is left (newBox).
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       box        Element or null  IN
  *
  * Side effects: Changes dirty and timer.
  *               Starts the timer that sends, in place of the one before.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function touched(box) {
```

  A function has a name when it is declared, assigned to a name or a
  property, or names itself. One without - a listener, a callback, a
  function called where it stands - is part of the function it stands in
  and is explained there; so is a function assigned to a handler of the
  browser's (`x.onload = function`). A script declares no types and has no
  `const`: the *Datatype* is written by hand (`string`, `number`,
  `Element`, `Array of ...`, `object (stroke)` for a record of the script,
  whose fields are said where it is made), and what a function gives back
  is said in its Description, as in C;
- **the script's state is documented where it is declared.** A header
  that says "Changes dirty and timer." is worth what the reader finds when
  he looks the two up: every variable that belongs to the script itself
  and that a function changes is declared with a comment that says what it
  holds, and what its values mean where that is not plain (`0: none`);
- the head of each script says what the page is, what it is written for
  (ECMAScript 5 for `slides.js` and `onenote.js`, `check_es5.py`), and what
  it asks of the server: every address, and what the answer is;
- rule 17 holds for what is written new.

As in rule 3, the Description, the datatypes and the Change history are
written by hand, and what is a statement about the code is derived from
the code - by `tools/jsheader.py`, with the parser `check_es5.py` uses
(acorn): which functions there are; the parameters and their order; each
one's direction - **IN/OUT** where the function changes the object the
parameter refers to or one reached from it (sets a property, calls a
method that changes its object, puts it into the page or takes it out,
or hands it to a function of the script that does), **IN** where it only
reads it; a script cannot write its caller's variable, so there is no
OUT -; and the first sentence of the Side effects, "Changes a, b and
c.", which names the variables outside the function that it writes. What
follows that sentence is written by hand: the requests sent, the timers
started, the focus and the selection moved, the browser's storage.

`python3 -I tools/jsheader.py --write` (from the root of the tree) writes
the derived parts after a change and gives a new function a header - its
description from the comment above it, its datatypes as `?` - and `--check`
is what `make check` runs: it fails on a function without a header, on a
header that no longer matches its function, on a description or a
datatype nobody wrote, on a history line without its four columns, and
on a variable of the state without a comment. The tool writes comments
and nothing else, and proves it each time: the script it would write is
parsed, and replaces the old one only if it is the same program, token
for token. Where Node.js or acorn is not installed the check says so and
passes, as `check_es5.py` does.

What it costs: the scripts are served as they are, comments included
(`tools/mk_web_assets.py`: what a browser is sent is what is in the
repository), and the headers nearly double them - 390 KB became 734 KB
for the three together, 115 KB to 171 KB where a proxy in front of the
server compresses. A browser fetches each once for a version of the
server (`/oo/static/<version>/`, `immutable`).

The comments stay in what is served. That was decided on 22 December 2026
with this cost known - security before speed: what a browser runs is the
file that was reviewed, byte for byte, and whoever opens the script in the
browser's developer tools reads the reasons beside the code. A step that
took the comments out would put a program between the repository and the
browser whose output nobody reads, and nothing is built that way.

Writing a header means reading the function, and reading all 479 of them
found faults, which went with the same version. In a meeting, a slide the
presenter went to was told to the server once: where that request was not
answered - a proxy that was busy, a connection that broke - the attendees
stayed on the slide before until the presenter moved again; it is told
again now until the server has it. A tile the server did not paint was
asked for 21 times in a row by a presentation's reading view, 41 times by
the editor and the other reading views, and then never again: the slide
kept a hole until the window changed its size, a text until the document
changed or its zoom did; now the page asks again when the slide is come
to anew, or the window scrolled. The small picture of a slide that was given up that way stayed
empty also when its slide changed. A document whose opening could not
even be asked for left the editor saying that it was being opened. A
picture's file that could not be read was dropped without a word, in the
presentation's editor and on a OneNote page alike. Ctrl+1 on several To
Do boxes of which one was ticked already wrote that one as ticked anew,
with the time of the others. Four comments said what the code does not
do (`slides.js`: what `wake` holds; `editor.js`: a header's press
described above the function that finds a header, the window's size
described as the layout's; `onenote.js`: that Save leaves a new outline
alone, which it sends), two variables were declared and never used, and
a counter was kept that nothing read. One more fault showed when all the
checks ran at once and the server was slow, and went with 1.0.1660: a
presenter who went to a slide before the page had learnt where the show
was - the first thing it asks - was taken back there, with the attendees,
when the answer came.

**Outside the rules, on purpose:** the setup wizard
(`installer/wrapper/wopisetup.c`), a user interface around `msiexec` that
uses the C runtime for text, keeps to rules 1 to 3 and to rule 11 (its
memory is VMSRT's, see "Strings and memory"); the tests are plain C
harnesses - which fill memory with `mem_fill` or VMSRT's `vrt$$fill`,
never with `memset` (`test/check_projects.py` looks at every C source of
the tree for it), and index what they check by hand (rule 21 is the
product's: `test/one_test.h` gives the OneNote tests the image's address,
which the library no longer hands out).

**Status of these rules.** All of them are what the code is - rules 17
and 21 in full only in the sources their checks list so far, as said there
- and the checks named with them enforce them in `make check` (and
`test/wincheck.sh` for the Windows code).

## Calls into the operating system

Every call into the operating system is a way in: for a fault of the
system, for whoever has got hold of it, for data that is not what it says
it is. The programs use the system because they must, and believe it no
further than they have to - the way they treat the network. Three things
follow from that.

**As few calls as the programs can do with.** What a program can do
itself, it does itself:

- Memory is taken from the system a region at a time (`VirtualAlloc`) and
  handed out by vmsrt's zones. It is moved, filled and compared by vmsrt
  (`LIB$MOVC5_64`), and strings are STR$'s - nothing of that is the C
  runtime's (rules 10 and 11). Of all the functions of the C runtime the
  product's own objects call one, `_exit`; vmsrt calls three more: `abort`
  behind a report, the clock and `errno`. None formats, parses or writes
  text: vmsrt puts its lines together itself, hands them to `WriteFile`
  and reads `VRT_VM_CHECK` with `GetEnvironmentVariableA`.
- Text is turned from UTF-8 into UTF-16 and back by the programs
  themselves (`utf8_to_utf16_dx` and `utf16_to_utf8_dx` in `text.c`). That
  used to be Windows' `MultiByteToWideChar` and `WideCharToMultiByte`,
  called for every file name, registry value and header - with text that
  often comes from the network, for work that is arithmetic on bytes. The
  conversions are strict, as those calls were asked to be: UTF-8 that is
  not well-formed and a surrogate without its other half are refused.
- The byte order of a port or an address is written as its bytes;
  `htons`, `ntohs` and `htonl` are not called.
- The log's times come from one reading of the clock - the UTC time, and
  the local time of that instant - and the local time is checked before
  it is used (a valid date, the same second, no further from UTC than the
  widest time zone): the stamp of a line, the day a line is filed under
  and the age of an archived log all take it from there (`log_now` in
  `winplat.c`). How many days lie between an archive's date and today is
  counted by the program (`log_day` in `text.c`), where `GetLocalTime`,
  `SystemTimeToFileTime` and `FileTimeToSystemTime` were called for it.

**Each call is known.** `test/os_calls.txt` is the inventory: every
function outside the source tree that the objects of the service, the
worker and vmsrt refer to when they are compiled for Windows - 287 at
present. 269 of them leave a symbol in an object; 18 the worker looks up
by name at run time, in user32 and GDI as LibreOffice brings them into the
process, and in LibreOffice itself. Each stands in a section that says
what it is for, with the objects that call it. `test/check_oscalls.py`,
run by `test/wincheck.sh`, compares the list with the objects in both
directions: a call that is not on the list fails the check, and so does a
line that nothing calls any more. The list grows only where somebody
writes a line into it. (The numbers in this section are compared with the
list by the same check.)

Where the calls are: 216 functions are called by the service's Windows
layer (`src\win`) - 46 of them by `setup.c` alone, which installs the
service, the certificate, the firewall rules and the fonts; 67 by the
worker; 45 by vmsrt, its core and the farm. The portable core
(`src\common`) calls the system in one place, the report of a fault
(`dsc.c`).

The list is made from the objects as `test/wincheck.sh` compiles them, on
Linux, against the headers of mingw-w64. It says which functions the
sources call; the import tables of the programs Visual Studio builds can
differ from it by what the compiler and the Windows SDK add of their own.

**What comes back is not believed.** A count the system returns is
compared with the room it was given before a byte is used (`WinHttpReadData`
in `httpclient.c`: "WinHTTP's count is its claim"). So is what HTTP.sys
hands back for a request (`httpsys.c`): its count of the bytes it wrote
must lie within the buffer the service gave it - a request where it does
not is answered 400 and logged -, and every pointer and length of the
`HTTP_REQUEST` - the URL, each header's name and value, the table of the
other headers, the table of the pieces of the body and each piece, the
address of the client - is checked against those bytes (`dsc64_holds`)
before it becomes a string; what is not inside them is taken as not there
(a header is missing, a body cannot be had). Text the system wrote
into a buffer is read up to its end mark, but never past the buffer
(`dsc_from_wd`), and it is converted by the program's own strict
converter, which refuses what is not UTF-16. The worker looks for the end
of an argument no further than a command line can be long.

**What is still to do.** This is a first step, and the list says where
the next ones are:

- `setup.c` is part of the service's program. The 46 functions only it
  calls - COM for the firewall, the certificate store, the service control
  manager, fonts, shell folders - are in the import table of the process
  that serves requests, which never calls them. A program of its own for
  setup would take them, and the libraries they come from, out of the
  service.
- Text of Windows whose room is known is still read to its end mark alone
  in some places (`dsc_from_w(..., -1)` and `w_len`: the name of a
  directory entry, an argument of the setup command).
- Several functions for one thing: `FindFirstFileW` beside
  `FindFirstFileExW`, `GetFileAttributesW` beside `GetFileAttributesExW`,
  `RegQueryValueExW` beside `RegGetValueW`, `RegSetKeyValueW` beside
  `RegSetValueExW`, `getaddrinfo` beside `GetAddrInfoW`, and three clocks.
- The calendar: `FileTimeToSystemTime`, `SystemTimeToFileTime` and
  `GetSystemTime` are arithmetic on a count of time; only the local time
  of the log needs Windows.

(What stood here as the last entry up to 1.0.1910 is done: vmsrt formatted
its diagnostics, the farm's configuration and its listing with the C
runtime's `snprintf`, wrote messages with `fprintf` and read
`VRT_VM_CHECK` with `getenv`. It puts its lines together itself now,
hands them to `WriteFile`, and asks `GetEnvironmentVariableA`; the list
has no function of the C runtime's text routines left.)

## Building

Visual Studio 2022 or 2026 with:

- workload **Desktop development with C++**,
- components **C++ Clang Compiler for Windows** and **MSBuild support for
  LLVM (clang-cl) toolset**,
- for the installer, the **WiX Toolset v3.14** build tools and its Visual
  Studio extension - see [Building the installer](#building-the-installer).

Open `WopiServer.sln`, choose **Release | x64**, build the solution. Every
build gives the tree version numbers of its own before anything is
compiled: the project `BuildVersion` runs `tools\Set-BuildVersion.ps1
-PreBuild`, and every other project depends on it ([Version
numbers](#version-numbers)). The result:

```
bin\x64\Release\wopisvc.exe, lokworker.exe      the programs
bin\x64\Release\lang\<tag>\wopiui.dll          the texts of each language (42 DLLs, see "Languages")
bin\x64\Release\OpenOfficeOnlineServer.exe     the wizard, with the package inside - what is handed out
installer\wix\bin\Release\WopiServerSetup.msi   the package
```

On a machine that has the code-signing certificate all of them are signed and
timestamped by the build itself; on any other the build says that it did
not sign, and goes on (see [Code signing](#code-signing)).

The build log should be free of warnings. One thing keeps it that way, and
the log itself shows that it is in effect:

- **The linker is Microsoft's `link.exe`**, not the `lld-link` the ClangCL
  toolset would take: `lld-link` prints several hundred warnings per
  program about the debug records of Microsoft's C runtime, and has no
  option to leave them out. The log says `wopisvc: linking with link.exe,
  /DEPENDENTLOADFLAG:0x800` (and the same for `lokworker`), and
  `wopisetup: linking with link.exe` for the wizard, whose project repeats
  the step (it does not import `common.props`) and leaves the flag out -
  what it imports is loaded from System32 or through its manifest anyway.
  The flag makes Windows look for the DLLs the programs import in System32
  only - never next to the programs, where it otherwise looks first. To link
  with `lld-link` as the first builds did, set the environment variable
  `WopiLinker` to `lld` before Visual Studio is started (or
  `/p:WopiLinker=lld`); the flag is then left out, because older versions
  of `lld-link` do not know it. `projects\common.props` has the details.

### Building the installer

Two projects of the solution make the installer. What is handed out is
the second, the wizard - or the package it carries, which installs on its
own as well:

| Project | Makes | Needs |
|---|---|---|
| `WopiServerSetupWix` (`installer\wix\WopiServerSetupWix.wixproj`) | `installer\wix\bin\Release\WopiServerSetup.msi`, the package: it installs, and started by hand shows a page for each group of settings | WiX Toolset v3.14 (the build tools) and the *WiX v3 - Visual Studio 2022 Extension*, without which Visual Studio cannot load the project; .NET Framework 3.5, which the WiX setup asks for; a tree that has its version numbers ([Version numbers](#version-numbers)) |
| `wopisetup` (`installer\wrapper\wopisetup.vcxproj`) | `bin\x64\Release\OpenOfficeOnlineServer.exe`: the wizard, with the package inside | the package next to its resource script, in `installer\wrapper\` |

The package lays down the three programs - `wopisvc.exe`, `lokworker.exe`
and, from 1.0.1800, `entropyd.exe`, the entropy daemon of the base
library, which the solution builds from `base\projects\entropyd.vcxproj`
into the same directory -, the icon and the two licences (`COPYING.txt`,
the GNU General Public License 3 of the programs, and
`COPYING.LESSER.txt`, the GNU Lesser General Public License 2.1 of the
VMSRT run-time they are linked with - [Licence](#licence)), and runs
`wopisvc install` / `wopisvc uninstall` as SYSTEM; it takes every setting
as a public property ([why the settings reach the
install](#why-the-settings-reach-the-install)). Up to 0.50 there was a
second package, made by a Visual Studio setup project
(`installer\WopiServerSetup.vdproj`). Its dialogs came from Visual
Studio's templates - twelve text fields and no checkbox that can be
cleared - so it could not offer every setting to someone who starts the
package by hand. It has been retired; its packages are replaced by this
one like any older version (same UpgradeCode).

**The settings pages of the package** (`installer\wix\Options.wxs`). Started
by hand, the package shows, between the licence and the ready page, a page
for each group of settings: a field for every property, a checkbox for each
one that is on or off, and under each a line that says what it stands for -
the same line `OpenOfficeOnlineServer.exe /?` gives. Pages with a list say
how one is written: entries separated by semicolons, not by blanks (a
blank can be part of an entry, as in the font name *Times New Roman*) and
not by colons (a colon is part of an address: `https://`, a port as in
`:8443`, an IPv6 address). An empty field keeps what is set, or takes the
default on a first installation, as an empty property does. A checkbox
cannot be empty: it starts as the command line, the registry (an update)
or the server's default has the setting, and Next writes 1 or 0 - so
clicking through keeps the server that is there. In a quiet installation
(`/qn`, which is what the wizard runs) none of this runs.

**The wizard carries the package of this build.** The WiX project signs the
package it has built and copies it to `installer\wrapper\` (target
`CopyMsiToWrapper`), and `wopisetup` depends on it in the solution, so
"Build the solution" ends with a wizard that carries the package of this
build. `wopisetup` refuses to build with a package that is missing or that
is older than `wopisvc.exe`: a package cannot be older than a program it
contains, so such a file was left there by an earlier build. Without the
check it would be embedded without a word, and the new wizard would install
an old build. The build log names the file that is embedded.

The sign order is programs → MSI → wizard, in three steps, and the two
projects of the installer keep to it themselves: the WiX project signs
everything the package packs before it packs it - the three programs, the
language DLLs, the PowerShell module, in one call - and the package when it
is built (so the wizard carries a signed package), the wizard's project
`OpenOfficeOnlineServer.exe` last. `base\tools\Sign-WopiFiles.ps1` signs
each the same way; only what it is pointed at changes
([Code signing](#code-signing)).

**The numbers of the package** are those of the build ([Version
numbers](#version-numbers)): when it builds, the project reads the version
and the ProductCode from `src\common\version.h`, the file
`Set-BuildVersion.ps1` stamps, and it runs `tools\Test-BuildStamp.ps1`, so
that it refuses a tree without numbers of its own. WiX gives every package
it builds a PackageCode of its own. By hand, with the numbers given instead
of read:

```
msbuild installer\wix\WopiServerSetupWix.wixproj /p:Configuration=Release /p:Platform=x64 ^
    /p:WopiVersion=0.52.670 /p:WopiProductCode={GUID}
```

`Product.wxs` uses three files of `installer\` for its pages: `license.rtf`
(the licence page: `COPYING` behind a few lines that name the licence of
VMSRT, made by `tools\mk_license.py`), `banner.bmp` (500×70, which
Windows Installer fits to the banner of WiX's pages) and `dialog.bmp`
(493×312, the background of the first and the last page). To take WiX's
stock pictures instead, remove the three `WixVariable` lines at the foot of
`Product.wxs`.

Only the four files named in `Product.wxs` go into the package. WiX
packages nothing it is not told to - so the DLLs of Windows that the setup
project once took from the build machine (it "detected" what the programs
depend on) cannot get in, and there is no list of exclusions to keep up to
date.

`Product.wxs` and `Options.wxs` cannot be compiled on Linux. What the test
suite does with them: they are read by a strict XML parser - the WiX
compiler refuses two hyphens inside a comment, which is how the first
version of `Product.wxs` came to be one that never built -, the command
line and properties are compared with the wizard and `wopisvc`, and every
field, help text, checkbox and page link of the settings pages with the
wizard's table and `setup.c` (`check_projects.py`, 6 and 6b). Both files
are also valid against the schema of WiX v3 (`wix.xsd`; checked by hand).

**The wizard's command line.**

```
OpenOfficeOnlineServer.exe                    the wizard
OpenOfficeOnlineServer.exe /?                 every property of the package, what it stands for,
                                              how lists are written, how to get the package out
OpenOfficeOnlineServer.exe /extract <file>    saves the package as <file>
```

`/?` writes to a file or a pipe when its output is redirected
(`OpenOfficeOnlineServer.exe /? > options.txt`, `... /? | more`), and shows
a window otherwise. `/extract` is what the button *Extract package* on the
first page does, for a script or a deployment tool: `start /wait
OpenOfficeOnlineServer.exe /extract C:\Deploy\WopiServerSetup.msi`, exit
code 0 when the package was saved, otherwise the Windows error (one line
says which, where there is an output or a console). Neither needs
administrator rights: the manifest asks for none (`asInvoker`), and the
wizard asks for them itself before it shows a page - it starts itself
again elevated, one UAC prompt. A program that Windows elevates on start
would get no redirected output and no console from a prompt that is not
elevated.

**The wizard by hand.** After the package is in `installer\wrapper\`:
compile the resources, then the program, with its manifest embedded by the
linker (it is not in the resource script - there, and added by the project
as well, it is a duplicate the linker refuses), and no UAC entry of the
linker's own (the manifest states the level):

```
rc /nologo /I src\common installer\wrapper\wopisetup.rc
cl /nologo /W4 /O2 /MT /DUNICODE /D_UNICODE /I src\common installer\wrapper\wopisetup.c ^
   installer\wrapper\wopisetup.res /link /SUBSYSTEM:WINDOWS ^
   /MANIFEST:EMBED /MANIFESTUAC:NO /MANIFESTINPUT:installer\wrapper\wopisetup.manifest ^
   user32.lib gdi32.lib comctl32.lib comdlg32.lib advapi32.lib shell32.lib ^
   /OUT:bin\x64\Release\OpenOfficeOnlineServer.exe
```

`OpenOfficeOnlineServer.exe` needs no files beside it: the package travels
inside it.

### Version numbers

Windows Installer decides by numbers, not by content, whether a package
replaces what is installed (`src/common/version.h` has the rules): a
package with the ProductCode of the installed product is not installed
over it, a deployment tool that detects the product by its ProductCode
reports such a package as installed without running it, and a program is
only replaced by one with a higher file version. Every build that is
installed anywhere therefore needs numbers of its own - a version
`<major>.<minor>.<build>` that is higher than that of every build before
it, and a new ProductCode.

A Git checkout does not have them. It carries the developer values:
version 1.0.0, commit `dev`, one ProductCode. They come from one of three
places:

| Built from | Numbers | Build number |
| --- | --- | --- |
| a source archive (`tools/mkarchive.py`) | in the archive already | ten times the number of commits, below 20000 |
| the build pipeline | `tools\Set-BuildVersion.ps1 -Build <counter> -Commit <hash>`, before it compiles | a `counter()` variable that starts at 20000 |
| a build of the solution (a checkout, an archive, a tree built again) | `tools\Set-BuildVersion.ps1 -PreBuild`, run by the project `BuildVersion` before anything is compiled | one more than the tree has |

- **A source archive** is the tree with its numbers in it: unpack, open
  the solution, build. The same commit always gives the same archive and
  the same numbers; a later commit gives higher ones. Building it counts
  on from them, one per build: an archive leaves room for nine builds
  before its numbers reach those of the next commit's archive.
- **Every build of the solution** counts on by one before anything is
  compiled: the project `BuildVersion` (`projects\BuildVersion.vcxproj`,
  nothing to compile) runs `tools\Set-BuildVersion.ps1 -PreBuild` in its
  pre-build step, and every other project of the solution depends on it.
  So no two builds share their numbers, and nothing has to be run by hand.
  The script can still be run by hand, in the directory of the solution:

  ```
  powershell -NoProfile -ExecutionPolicy Bypass -File tools\Set-BuildVersion.ps1
  ```

  The package gets the numbers of the same build: the WiX project reads
  them from `version.h` when it builds, after the stamp. (The retired
  Visual Studio setup project was built from what Visual Studio had
  loaded, and needed a step of its own to put this build's numbers into
  its package.)
- **The pipeline's** packages are newer than every package built from an
  archive (its counter starts above their numbers) and replace them; a
  server that has a pipeline build is not taken back to an archive build
  by accident, because Windows Installer refuses the lower number. The
  pipeline stamps in a step of its own, with its counter and its commit,
  and sets `WOPI_BUILD_STAMPED`; `BuildVersion` then keeps those numbers.

The script writes the version, the commit and a new ProductCode, which it
prints, into `version.h` (the file versions of the programs, the
User-Agent, what the server reports about itself, and the version and
ProductCode of the package). WiX gives each package a new PackageCode
itself. The stamped file is for building, not for committing. To raise
major or minor, edit `version.h`.

**A release has a name beside its number.** `WOPI_VERSION_LABEL` in
`version.h` names the release the builds belong to: `-rc1` for a first
release candidate, `-rc2` for a second, the empty string for the release
itself - which is what release 1 has. It is set by hand when a release is
named; no script writes it. Wherever a person reads the version, number
and label stand together - a candidate shows `1.0.1880-rc1`, the release
`1.0.1970`: in the footer of the start page and on the editor's File
tab; with the commit in `wopisvc status`, the start message, the first
line of each run in `install.log` and the self-test's file; in the first
line of the wizard's `/?`; and in the name of a source archive - so that
nobody takes a candidate for the release. Whatever is compared is the
number alone: the versions of the package and of the files (Windows
Installer replaces a candidate by the release because the release has
the higher number), the address of the pages' files,
`X-WOPI-ClientVersion` and the User-Agent towards a host, and the
version strings in the programs' file properties. The unit test holds
the label to its form - a hyphen, then lower-case letters, digits and
dots - because it is written into pages as it stands, and
`check_stamp.py` compiles the header as a candidate's tree has it.

**The package is not built from a tree with the developer values.**
Before it packages, the WiX project runs `tools\Test-BuildStamp.ps1`,
which ends the build with an explanation if the build number is 0. This
is there
because the mistake makes no noise: such a package builds, "installs"
and is reported as installed, and the server goes on running the build it
had - which is how a server came to run a fault for a day after it had
been repaired. A developer package for a machine on which nothing is
installed can still be built: set the environment variable
`WOPI_DEV_PACKAGE` to `1` before Visual Studio is started.

After the package has been built,
`tools\Test-SetupPackage.ps1 -Path <msi> -ExpectVersion <version> -ExpectProductCode <code>`
reads it: it fails if the package does not carry the stamped numbers or
installs a file that is not the product's, and prints the files and the
values the WiX toolset writes from `MajorUpgrade` - which installed
versions the package replaces, and at which point of the installation.

### Code signing

A Release build of the solution signs what it produces, in three steps:

1. everything the package packs, before it is packed: `wopisvc.exe`,
   `lokworker.exe`, `entropyd.exe`, the 42 language DLLs and the two files
   of the PowerShell module - 47 files, in one call (target
   `WopiSignPacked` in the WiX project);
2. `WopiServerSetup.msi`, when the WiX project has built it (target
   `CopyMsiToWrapper`) - by then the package contains the signed files;
3. `OpenOfficeOnlineServer.exe`, the wizard, when it has been built with
   the package inside (target `WopiSign` in `wopisetup.vcxproj`).

All three go through `base\tools\Sign-WopiFiles.ps1`, which runs `signtool`
with SHA-256 and a timestamp - once for all the files of a call - and then
looks at each file itself: the step succeeds only if every file carries
the signature of the certificate and a timestamp. A file that does not is
given to a further run by itself, the timestamp servers asked in turn,
each twice at most.

The steps are three calls because of where a key can be. With the key on
a USB token, Windows asks for the token's PIN in every `signtool` process
that uses it: it keeps a PIN for the process that gave it, and no longer.
Up to 1.0.1940 every program was signed by its own project after its link
step, in a call of its own - 49 calls for a build, and 49 PIN prompts,
several at once for the language DLLs, which are built side by side. Three
is the least there can be: the package has to hold signed files, and the
wizard a signed package.

So a program is signed when it is packed, not when it is linked.
`wopisvc.exe` built by itself is unsigned until the WiX project has been
built; to sign a file by hand:

```
powershell -NoProfile -ExecutionPolicy Bypass -File base\tools\Sign-WopiFiles.ps1 -Path bin\x64\Release\wopisvc.exe
```

The script is the base library's. `base\projects\common.props` calls it
for the base's own program (`entropyd.exe`) when `Base.sln` builds it, so
that the base library signs what it builds by itself; in this solution
the daemon is signed in step 1 with the rest.

- **The certificate** is named by its SHA-256 hash, `$DefaultCertificateHash`
  at the top of the script (`959FC2B0...`) - the hash of the certificate's
  DER encoding, what a certificate viewer calls its SHA-256 fingerprint. It
  is not the "Thumbprint" of the certificate dialog of Windows, which is
  the SHA-1 hash; a value of 40 hex digits is refused with that hint. The
  certificate is looked for, with its private key, in the personal
  certificate store of the account that builds, then in that of the
  computer, and a file counts as signed only if its signer has that SHA-256
  hash. `signtool` itself selects a certificate by the SHA-1 hash alone;
  the script hands it the SHA-1 hash of the certificate it found, so there
  is still one setting. A renewed certificate has a new hash; that line is
  the one to change. The SHA-256 hashes of the certificates in the stores:

  ```
  Get-ChildItem Cert:\CurrentUser\My, Cert:\LocalMachine\My | ForEach-Object { $_.Subject; [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($_.RawData)) -replace '-', '' }
  ```
- **The timestamp** comes from an RFC 3161 server: the first of
  `$DefaultTimestampUrls` that answers (DigiCert's, then Sectigo's). There
  is no switch for signing without one - an untimestamped signature stops
  counting on the day the certificate expires - so the machine that builds
  needs HTTP access to a timestamp server, the one address a build needs.
  `signtool` asks the server directly; it does not use the proxy that is
  configured for the user.
- **Whether it signs** is decided by the environment variable `WOPI_SIGN`:
  `required` (the build fails if a file cannot be signed and timestamped),
  `auto` (sign if the certificate is on the machine, otherwise warn and go
  on) or `off`. Without the variable a Release build is `auto` and a Debug
  build `off`, so the solution still builds on a machine that does not
  have the certificate - and its programs come out unsigned, with a
  warning `WOPISIGN` in the error list for each of the three steps. The
  warning lists the
  code-signing certificates with their private key that are on the
  machine, with their SHA-256 hashes: a hash copied from the wrong place
  shows there as the hash of the certificate that is there. The pipeline
  sets `required`.
- `WOPI_SIGN_THUMBPRINT` (the SHA-256 hash, as above) and
  `WOPI_SIGN_TIMESTAMP` (several servers separated by `;`) replace the
  certificate and the servers for one machine or one pipeline;
  `WOPI_SIGNTOOL` names `signtool.exe` where it is
  not found by itself (it comes with the Windows SDK of the C++ workload).

A file that already carries the signature and its timestamp is left alone:
building again without changes signs no program and no language DLL a
second time. (The copies of the PowerShell module are made anew with
every build, so that no signed copy of an older source is packed, and are
signed with every build.) To check files by hand:

```
powershell -NoProfile -ExecutionPolicy Bypass -File base\tools\Sign-WopiFiles.ps1 -Verify -Path bin\x64\Release\wopisvc.exe
```

With `-Package <msi>` the package is unpacked (an administrative
installation into a temporary directory) and the programs inside it are
checked as well.

**The certificate on a USB token.** A code-signing certificate whose key
lives on a USB token (or a smart card) is used the same way:

- The token has to be plugged in, and its software (the token's client,
  or Windows' Certificate Propagation service for a token with a smart
  card driver) has to have put the certificate into the personal store of
  the account that builds. Then the command above lists it, and the script
  finds it by its SHA-256 hash like any other; the key stays on the token.
- `signtool` asks for the token's PIN, in a dialog of Windows or of the
  token's software - once in each of its processes, which is three times
  for a build: for what the package packs, for the package, for the
  wizard. That holds for a key whose PIN may be kept: a token can also
  ask before every signature, whatever the process (on a YubiKey the PIN
  policy "always", the default of PIV slot 9c; `ykman piv keys info 9c`
  shows a slot's policy). Such a key asks 49 times for a build, as every
  key on a token did up to 1.0.1940. The policy is the key's, set when it
  is generated; nothing in the build changes it.
- If the key cannot be used - the token not plugged in, the PIN prompt
  cancelled or answered wrongly - the script starts no further run: every
  run would ask for the PIN once more, and wrong PINs lock a token.
  Without `WOPI_SIGN` (a Release build) that is a warning and the files
  stay unsigned, with `WOPI_SIGN=required` an error. Within its one run
  `signtool` itself goes on to the next file after such an error, and a
  token may ask again for each: who cancels the prompt because nothing is
  to be signed cancels the build as well, and builds with `WOPI_SIGN=off`.
- A build that runs as a service - the pipeline's agent - cannot answer a
  PIN prompt. Signing in the pipeline with the key on a token needs the
  token at the agent and a token software that lets the agent's account
  use the key without a prompt; the script does nothing of its own for
  that.

### Build pipeline

`azure-pipelines.yml` is the pipeline for Azure DevOps Server
(on-premises, 2019 or later, Git repository) with one self-hosted Windows
agent: stamp the version, build the solution with MSBuild - the programs,
the package and the wizard, signed by the build in its three steps -,
check the
package and the signatures, publish the four files with a
`build-info.txt` that names the version, the commit and the new
ProductCode. A run in which a file cannot be signed or timestamped fails
and publishes nothing.

1. Prepare the agent machine with `tools\Install-WopiBuildPrereqs.ps1`
   (from an offline Visual Studio layout and the WiX Toolset installer
   `wix314.exe`; its description says how to make the layout, how to
   register the agent, and what signing needs: the certificate
   with its key for the build account, and HTTP access to a timestamp
   server). Run the agent service under an ordinary build account.
2. In Azure DevOps Server: *Pipelines*, *New pipeline*, *Azure Repos Git*,
   the repository, *Existing Azure Pipelines YAML file*,
   `/azure-pipelines.yml`. Set the pool name in the file to the pool the
   agent is in.

The pipeline uses no `VSBuild` or `MSBuild` task and demands no
`visualstudio` capability: those know only the Visual Studio versions the
server knew when it was last patched. Its steps are scripts that find
Visual Studio with `vswhere`. (The retired Visual Studio setup project
needed `devenv.com` and a setting per build account; the WiX package builds
with MSBuild like everything else.)

`azure-pipelines-nightly.yml` is a second pipeline, for a self-hosted
Linux agent (an Ubuntu VM is enough; its header lists the packages): every
night `make check-all` - the unit and end-to-end tests under the
sanitizers, the ThreadSanitizer build, the warm workers - and the ten fuzz
targets under libFuzzer for half an hour each, from the corpus the nights
before kept in a directory outside the workspace. A finding fails the run
and is published with it. Create it like the first one, from
`/azure-pipelines-nightly.yml`, once such an agent exists; the build
pipeline does not depend on it.

## Installing

Prerequisites on the server:

1. **Windows Server 2025 with the Full (Desktop Experience) installation.**
   Server Core is not supported: LibreOffice's DLLs will not load without the
   Desktop components they depend on.
2. **LibreOffice** (64-bit, installed for all users, in a directory every
   local user may read - the default). The service finds it through
   LibreOffice's own registry entry; `LibreOfficeProgramDir` overrides
   that. No Java runtime: conversions need none, and whether LibreOffice
   starts one is not a setting the server can pin down.
3. A DNS name under which hosts and browsers reach the server, e.g.
   `oos.contoso.com`. If none is given, setup takes the computer's own.
4. For production, a **TLS certificate** for that name in *Local Computer \
   Personal* (`LocalMachine\My`), with its private key, from an authority
   the hosts and the browsers trust. If none is given, setup makes a
   self-signed one ([below](#the-self-signed-certificate)).

Run **`OpenOfficeOnlineServer.exe`**, the wizard. It asks for administrator rights once,
then takes you through the settings a page at a time - addresses, hosts,
certificate, features, LibreOffice and fonts, limits and logging, sandbox,
the random number service - and installs. On an **update** it reads the current configuration from the
registry and fills every field with it, so Next, Next, Install keeps the
installation as it is. Every field may stay empty; an empty field keeps the
current value on an update, or takes the default on a first installation
(the defaults are [below](#configuration)).

The wizard does not install anything itself. It carries the MSI inside it
and, on Install, runs that package quietly with the fields as properties -
so the wizard is only a face, and the MSI is the installer. Its first page
has an **Extract package** button that saves the MSI to a path you choose,
for Endpoint Configuration Manager or a script; from a command prompt,
`start /wait OpenOfficeOnlineServer.exe /extract C:\Deploy\WopiServerSetup.msi`
does the same. The extracted MSI takes the same settings as the properties
below; started by hand, it shows a page for each group of them, with a
field or a checkbox for every one. `OpenOfficeOnlineServer.exe /?` lists
them all with what each stands for ([The wizard's command
line](#building-the-installer)).

Every setting the wizard collects is a property of the MSI, so a scripted
or Configuration-Manager install needs no wizard:

```
msiexec /i WopiServerSetup.msi /qn ^
    EXTERNALURL=https://oos.contoso.com ALLOWEDHOSTS=contoso.com ^
    CERTHASH=<thumbprint> PORT=443 EDITING=1 ONLINEVIEWERHOSTS=contoso.com
```

`msiexec /i WopiServerSetup.msi /qn` on its own is enough too: it ends with
a server that runs on the defaults, and
`%ProgramData%\Systime\Open Office Online Server\install.log` says which
values it chose. The properties, by the wizard page they appear on:

| Page | Property | Sets ([Configuration](#configuration)) | Example |
|---|---|---|---|
| Addresses | `EXTERNALURL` | `ExternalUrl` | `https://oos.contoso.com` |
| | `INTERNALURL` | `InternalUrl` | `https://oos.internal` |
| | `PORT` | `Port` | `443` |
| Hosts | `ALLOWEDHOSTS` | `AllowedHosts` (domain + subdomains) | `contoso.com;fabrikam.net` |
| | `ONLINEVIEWERHOSTS` | `OnlineViewerHosts`; `none` turns them off | `contoso.com;fileserver01` |
| | `VIEWERHTTP` | `OnlineViewersAllowHttp` (`1`/`0`) | `1` |
| Certificate | `CERTHASH` | `CertThumbprint`; empty makes a self-signed one | `a909502d…a32a7b` |
| | `CERTHOST` | `CertBindingHost` | `oos.contoso.com` |
| Features | `EDITING` | `EnableEditing` (`1`/`0`) | `1` |
| | `BROADCAST` | `EnableBroadcast` (`1`/`0`) | `1` |
| | `ONENOTE` | `EnableOneNote` (`1`/`0`): notebooks shown read-only; see [Configuration](#configuration) | `0` |
| | `ONENOTEEDIT` | `EnableOneNoteEditing` (`1`/`0`): a test - the OneNote view's edit action saves changed text; needs `EDITING` and `ONENOTE` | `0` |
| | `READING` | `ReadingViewDocuments` (`0` = off) | `8` |
| LibreOffice/fonts | `LODIR` | `LibreOfficeProgramDir` | `C:\Program Files\LibreOffice 25.2\program` |
| | `WORKBOOKLODIR` | `WorkbookLibreOfficeProgramDir` | |
| | `FONTSDIR` | `FontsDir` | `C:\oos-fonts` |
| | `FONTALIASES` | `FontAliases` | `Calibri=Carlito` |
| Limits/logging | `MAXFILEMB` | `MaxFileSizeMB` | `300` |
| | `MAXSESSIONS` | `MaxSessions` | `100` |
| | `EDITMEM` | `EditWorkerMemoryMB` | `1024` |
| | `EDITTIMEOUT` | `EditTimeoutSec` | `1800` |
| | `LOGDIR` | `LogDirectory`: a folder for the logs alone | `D:\Logs\OOS` |
| | `LOGRETENTIONDAYS` | `LogRetentionDays` (`0` = keep all) | `30` |
| Sandbox/start page | `LOWIL` | `SandboxLowIntegrity` (`1`/`0`) | `1` |
| | `MITIGATIONS` | `SandboxMitigations` (`1`/`0`) | `1` |
| | `SIDS` | `SandboxRestrictedSids` (`1`/`0`) | `1` |
| | `STARTURLS` | `StartPageUrls` | |
| Random numbers | `ENTROPYDCREDIT` | `Credit` of the entropy daemon's own key: what it credits a jitter sample with, in quarter bits (`1` to `30`); see [The random number service](#the-random-number-service-entropyd) | `4` |
| | `ENTROPYDRDSEED` | `Rdseed` (`1`/`0`): the processor's RDSEED mixed in | `1` |
| | `ENTROPYDRESEED` | `ReseedEvery`: requests between two reseeds (`1` to `65536`) | `1` |
| | `ENTROPYDLOGREQUESTS` | `LogRequests` (`1`/`0`): every request to the daemon an event, with the asking process | `0` |
| | `ENTROPYDNTP` | `NtpServer`: up to four NTP servers, separated by semicolons; `none` removes them | `ntp.metas.ch;ntp11.metas.ch` |
| | `ENTROPYDPIPE` | `Pipe`: the name of the daemon's pipe below `\\.\pipe\` | `entropyd` |

A value that is given always wins; a later installation keeps what is set
where a field is empty. A boolean from a checkbox - of the wizard, or of
the package's own pages - is always written (`1` or `0`), so clearing a
checkbox on an update turns that feature off. On a first installation the
boxes start as the defaults of the server: the three sandbox restrictions
ticked, the optional features not, and RDSEED mixed into the random
numbers.

**Lists** (`ALLOWEDHOSTS`, `ONLINEVIEWERHOSTS`, `FONTALIASES`,
`STARTURLS`) separate their entries with semicolons: not with blanks, which
can be part of an entry (the font name *Times New Roman*), and not with
colons, which are part of an address (`https://`, a port as in `:8443`, an
IPv6 address). A value with blanks goes in double quotes on the msiexec
command line: `FONTALIASES="Helvetica=Arial;Times=Times New Roman"`.

The start page says "Opening documents by their address is turned off on
this server" while `OnlineViewerHosts` is empty: after a first installation
(also one after `wopisvc uninstall --purge`, which removes the
configuration) until a host is given. An update, and an uninstall without
`--purge`, keep it.

#### Why the settings reach the install

The package builds the command line of `wopisvc install` from its
properties - `--external-url=[EXTERNALURL] --port=[PORT]` and so on, every
option, each once. An option whose property is empty arrives without a
value, and that means: keep what is set. Three things keep a value on its
way, and each is there because it went wrong without it - the first two in
the package of the Visual Studio setup project, which has been retired for
them as well:

- **No placeholder names.** The dialogs of the Visual Studio setup project
  were made from templates. A template's text boxes set properties named
  `EDITA1`…`EDITA4`, `EDITB1`…, and the template gives each of those the
  value `1`. Up to 0.50.1 the package named them on the command line, in
  front of the properties with names of their own, so that a command line
  written for an older package would still work. The effect was that every
  field left empty was installed as `1`; and in a quiet installation -
  which is what the wizard runs - all of them were (next point). `wopisvc
  install` then wrote `1` as `ExternalUrl`, as `AllowedHosts` and as
  `Port`, and stopped at a certificate with the thumbprint `1`. The
  placeholder names are gone, and so is the rule in `wopisvc` that let the
  first of two values stand.
- **A dialog field is its own property.** For every field of a dialog
  Visual Studio generated an action that assigned the field's start value
  to the field's property (`CustomTextA_SetProperty_EDIT1` and its
  siblings). It ran in a quiet installation too, where no dialog is shown
  and the property holds what the command line gave: an empty start value
  deleted it there. A field of the WiX package's pages is bound to the
  property itself, with no start value and no action: it shows what the
  command line gave, or nothing. What its pages set - a checkbox's 1 or 0
  - they set when Next is pressed, in the dialogs, and a quiet
  installation has none.
- **Values are not quoted.** `--log-dir="D:\Logs\"` loses its closing
  quote: the C runtime that splits the command line of `wopisvc` reads
  `\"` as a quote that is part of the value, and the options behind it are
  swallowed. Without quotes a value with blanks - a path, a thumbprint
  copied with its blanks - arrives as several words, and `wopisvc install`
  puts every word that does not begin with `--` back onto the value before
  it.

In the WiX package the properties are also declared `Secure="yes"`. That
matters when an installation is started by somebody who is not an
administrator and approved with another account: Windows Installer hands
only secure public properties to the elevated half then. An
administrator's installation passes all of them - and so does the wizard,
which asks for administrator rights before it starts anything.

`test/check_projects.py` holds all of this in place, together with the
names along the way: wizard field, property and page field of the
package, option of `wopisvc install`, registry value. What it cannot do is build a package:
should one ever pass the name of a property where its value belongs -
`--port=[PORT]`, as it stands in the package -, `wopisvc install` stops
before it writes anything and says so.

The installer (custom action `wopisvc install`, running as SYSTEM) sets up
the service `OpenOfficeOnlineServer` under the virtual account `NT SERVICE\OpenOfficeOnlineServer`,
the URL reservations, the certificate binding (an SNI binding for the
External URL's host name - what `netsh http add sslcert hostnameport=...`
makes, and `netsh http show sslcert` shows), firewall rules, the Event Log
source, the data directory and the proof keys, then starts the service. From
1.0.1800 its last step makes the entropy daemon a service of its own and
starts it ([The random number service](#the-random-number-service-entropyd)) -
the one step that cannot fail the installation. Every step is
written to `%ProgramData%\Systime\Open Office Online Server\install.log`; a step that
fails says why there, and the installation ends with `install FAILED`. The
data directory is made with the folder it is in, `%ProgramData%\Systime`,
where that is missing - before 1.0.1390 only the data directory itself was
made, so that the first installation on a computer without that folder
failed, without a word of why and without an `install.log`.

Check it: open `https://oos.contoso.com/hosting/discovery` in a browser,
and run

```
"C:\Program Files\Systime\Open Office Online Server\wopisvc.exe" status
"C:\Program Files\Systime\Open Office Online Server\wopisvc.exe" selftest
```

`status` prints the build, the state of the service, the configuration and
the certificate: its thumbprint, its last day, and whether setup made it.
`selftest` has the running service convert its built-in documents inside
its sandbox and check that the worker's network block is in effect - see
[When something does not work](#when-something-does-not-work).

If hosts inside the network reach the server under another name than
browsers do, give that name too: `wopisvc install
--internal-url=https://oos.corp.contoso.com` sets `InternalUrl` and binds
the certificate for that name as well (the certificate has to carry both
names); `--internal-url=none` removes it again.

Then connect the hosts: [docs/HOSTS.md](docs/HOSTS.md).

**Uninstall** removes the service, the reservations, the binding and the
firewall rules, and keeps what the other computers have been told about:
the configuration, the proof keys - the hosts hold their public half - and
a certificate setup made, though not that certificate's entry among the
trusted roots, which a later `install` puts back. An installation that
follows goes on where this one stopped.
`wopisvc uninstall --purge` (before the package is removed) removes the
configuration, the proof keys and the certificate too.

### Connecting SharePoint

Once the service runs and SharePoint's servers reach
`https://oos.contoso.com/hosting/discovery`, the farm is bound to it - on
one SharePoint server, in the SharePoint Management Shell:

```powershell
New-SPWOPIBinding -ServerName oos.contoso.com
Set-SPWOPIZone -Zone "internal-https"
Get-SPWOPIBinding | Select Application, Action, Extension | Sort Application, Extension
```

`-ServerName` is the name in the server's certificate, the one the
discovery document is published under - not a computer name of the
internal network. `New-SPWOPIBinding` reads the discovery document and
binds every action it lists; `Set-SPWOPIZone` chooses which of its two
zones SharePoint sends browsers to (`internal-https` or
`external-https` - both are HTTPS, the server has no other); the third
line shows what was bound.

When the server's features change - OneNote switched on, editing
switched on -, the discovery document lists other actions, and
SharePoint has to read it again:

```powershell
Remove-SPWOPIBinding -All:$true
New-SPWOPIBinding -ServerName oos.contoso.com
iisreset
```

An upgrade keeps the server's keys, and nothing has to be bound again.
After the server was set up on another computer, or removed with
`wopisvc uninstall --purge` and installed again, its keys are new, and
SharePoint reads them with `Update-SPWOPIProofKey -ServerName
oos.contoso.com`
([When something does not work](#when-something-does-not-work)).
Exchange, Skype for Business, and each host in detail:
[docs/HOSTS.md](docs/HOSTS.md).

### The random number service (entropyd)

From 1.0.1800 the package installs a second service: **entropyd**, the
entropy daemon of the base library (`base\entropyd`, with a README of its
own that says how it works and what it rests on - NIST SP 800-90A and
800-90B). It gives random bytes to the programs on the machine: the
timing jitter of the processor, health-tested, conditioned and served by a
Hash_DRBG, with the processor's RDSEED, Windows' own generator, the
network and disk counters and, where time servers are named, their
differences to the machine's clock and to each other mixed in. From
1.0.1830 the server takes its own random numbers from it
([The server's random numbers](#the-servers-random-numbers)).

What the installation does (`wopisvc install`, step 7, the last;
`setup.c`, `entropyd_install`):

- `entropyd.exe` is a file of the package, beside `wopisvc.exe`, and
  under the licence of the server's programs (`COPYING.txt`; the release
  candidate installed the daemon's licence by itself, as
  `COPYING.entropyd.txt`). The daemon is a program by itself; the
  server's programs do not link it.
- It becomes the service `entropyd` - the name the daemon gives its
  service -, started with Windows, under **`NT AUTHORITY\LocalService`**
  with the one privilege every program has, and restarted after a minute,
  twice, if it ends unexpectedly. It needs no rights: it makes a pipe,
  reads the processor's timer and a few counters, and may ask time
  servers.
- The service has **no command line** (from 1.0.1830). Its settings are
  the values of its own key in the registry, and the daemon reads them
  **at every start**.
- Its events are made readable: the installation registers the source
  `entropyd` of the Application log with `wopisvc.exe` as its message
  file.

#### Its settings

`HKLM\SYSTEM\CurrentControlSet\Services\entropyd\Parameters` - the
service's own key. They are **every setting the daemon has on Windows**;
its option to feed the kernel's pool is not among them, because Windows
has no way for that.

| Value | Type | Property, and option of `wopisvc install` | Default | What it is |
|---|---|---|---|---|
| `Credit` | DWORD | `ENTROPYDCREDIT`, `--entropyd-credit=` | 4 | the min-entropy the daemon credits each jitter sample with, in quarter bits, 1 to 30: 4 is one bit. What a machine really gives is measured with the daemon's own assessment (`base\entropyd\README.md`, "Assessing a machine"); the credit should be at most half of it. At its start the daemon measures the machine and **does not start if it finds less than the credit claims** - its event then says which credit the machine would carry |
| `Rdseed` | DWORD | `ENTROPYDRDSEED`, `--entropyd-rdseed=` | 1 | the processor's RDSEED is mixed in where there is one. It only adds - the jitter alone carries the full strength -, so 0 is for someone who wants no bit of the processor vendor's generator in it |
| `ReseedEvery` | DWORD | `ENTROPYDRESEED`, `--entropyd-reseed-every=` | 1 | the requests between two reseeds from fresh jitter, 1 to 65536. 1 reseeds before every request (prediction resistance); more is faster and gives that up |
| `NtpServer` | REG_SZ | `ENTROPYDNTP`, `--entropyd-ntp=` | none | **up to four** NTP servers, best stratum-1 clocks, their names or addresses separated by semicolons, without blanks (`ntp.metas.ch;ntp11.metas.ch`). Each is asked once at the start and then every 64 seconds, one after the other. What goes into the generator's additional input: each server's answer, and from 1.0.1830 what its clock differs from the other servers' clocks by ([below](#time-servers)). `none` as the option's value removes them. The daemon needs outbound UDP 123 to each |
| `Pipe` | REG_SZ | `ENTROPYDPIPE`, `--entropyd-pipe=` | `entropyd` | the name of the daemon's pipe, `\\.\pipe\` and this name. The server reads this value when it starts and asks the daemon there; any other program that asks the daemon has to be told another name |
| `LogRequests` | DWORD | `ENTROPYDLOGREQUESTS`, `--entropyd-log-requests=` | 0 | 1: every request for random bytes becomes an event, with the asking program's process id - to find out who asks. Any local user can make requests, so this is not a setting for every day. 0: the first request served is an event, and a count every hour in which there were requests |

**Changing one.** Change the value and start the service again
(`Restart-Service entropyd`): that is all. Until 1.0.1820 these settings
were values under the server's key, and the installation made the
service's command line of them once - a change in the registry reached
the daemon only through another `wopisvc install`. Only administrators
and SYSTEM can write below `Services`; the daemon, as LocalService, reads
its settings and cannot change them.

The daemon lays three things over each other: what is built in (the
defaults above), then these values, then its command line - which a
service no longer has, but a daemon started at a console for a test does
(`entropyd.exe --credit 2 --log-requests`; the options are in
`base\entropyd\README.md`). The first two events of every start say what
it runs with and where each value came from:

```
starting: credit 10 quarter bits per sample (registry), RDSEED off (registry), reseed every 10 (registry)
endpoint \\.\pipe\entropyd (default), NTP ntp.metas.ch;ntp11.metas.ch (registry), every request logged: no (default)
```

A value the daemon cannot take - a credit of 0, a text where a number
belongs, five servers - is not replaced by a default: the daemon does not
start, and its event names the value and what it may be.

**Through the installation.** `wopisvc install --entropyd-credit=6`
(every other setting stays) writes the value into that key and starts the
daemon again; the dialogs of the package and of the wizard show what the
key holds. A value the daemon would refuse stops the installation before
it changes anything, with a line that names it. On a first installation
the three numbers and `LogRequests` are written with their defaults, so
that they can be found.

**Where they are kept when there is no service.** The service's key goes
with the service. `wopisvc uninstall` therefore takes the settings into
the server's key first - `EntropydCredit`, `EntropydRdseed`,
`EntropydReseedEvery`, `EntropydNtpServer`, `EntropydPipe`,
`EntropydLogRequests` -, where the configuration is kept for a later
installation, and the next `wopisvc install` takes them from there into
the new service's key and removes them. The same happens once on a
computer that had 1.0.1800 to 1.0.1820, which kept them there always: the
upgrade moves them, and nothing has to be set again.

#### What it says

Everything goes to the *Application* event log, source `entropyd` (a
daemon started at a console writes the same lines to the console, with
`entropyd:` before each). From 1.0.1830:

| When | Event |
|---|---|
| start | the two lines above: every value, and whether it is the default, from the registry or from the command line |
| start | `start check: the most common of the 256 values came 8323 times in 100000 samples - that supports a credit of up to 14 quarter bits per sample on this machine; 4 are credited` - what the daemon measured, whether it passes or not |
| start | `serving at \\.\pipe\entropyd` - from here on the service is "running" |
| first request | `first request served: 32 bytes - the client is process 4711`. **A daemon that never writes this line has not been asked by anybody** |
| every hour with requests | `since the start: requests served 1200 (38400 bytes), refused 0, reseeds 1200, health failures 0` |
| each request, with `LogRequests` 1 | `request served: 32 bytes - the client is process 4711`; warnings for a request that is not of the protocol, a client that connected and sent nothing, an answer that could not be written |
| a time server | `NTP server ntp.metas.ch: stratum 1, offset 1845 microseconds; its difference to the other servers' offsets, mixed in as well: -212 microseconds` when it first answers, a warning when it stops |
| a health failure | an error, and `serving` again when the source has passed its test |
| stop | `stopping: requests served ...` with the counts |

Until 1.0.1820 the Event Viewer showed "Incorrect function." for each of
these events: the daemon's source had no message file, and that is
Windows' own text for the events' number, 1. The daemon's line was in the
event all the same, under *Details*.

#### When it does not start

The service is "starting" until the daemon has measured the machine and
opened its pipe, and "running" from then on. A daemon that does not get
there ends its service with **an error number of its own**, which `sc
query entropyd` shows (`SERVICE_EXIT_CODE`), the *System* event log
records, and `install.log` puts into words:

| Service-specific error | What refused | What to do |
|---|---|---|
| 1 | the start check: the machine delivers less entropy per sample than `Credit` claims | the event `start check: ...` says which credit holds on this machine: set `Credit` to that or less - better to half of what the assessment measures (`base\entropyd\README.md`) - and start the service |
| 2 | the jitter source failed its start-up health test at this credit | as 1: the limits of that test follow from the credit |
| 3 | Windows refused a call: the pipe could not be opened | the event names the call and Windows' error number. `CreateNamedPipeW: Windows error 5`: a pipe of that name exists - a second entropyd, one started at a console and still running, or another program |
| 4 | a setting makes no sense | the event names it |

`install.log` then has, for example:

```
random number service entropyd registered (NT AUTHORITY\LocalService, no command line): its settings are the values of HKLM\SYSTEM\CurrentControlSet\Services\entropyd\Parameters, read at every start of the service
WARNING: the random number service entropyd did not start: it measured less entropy on this computer than its setting Credit claims (service-specific error 1)
  the Application event log says more (source entropyd): what the daemon measured, the setting, or the call. The server is installed all the same
```

and for a daemon that serves, `random number service entropyd started:
it serves`. Up to 1.0.1820 the daemon reported "running" before it had
checked anything and had no number for a failure: Windows said "started"
of a daemon that was gone a second later, and the log said nothing more
than that it had not stayed. **A daemon that does not start never stops
the server's installation** - nor the server, which then takes its random
numbers from Windows and says so.

#### Time servers

`NtpServer` names up to four. What an NTP answer is worth to a random
number generator is the part of it nobody outside sees exactly: when the
answer arrives, and what the server's clock differs from this machine's
by at that moment - which moves with the delay of the network, the
scheduling of the host and the drift of a virtual machine's clock. With
more than one server there is more of it: each server's path is another
one, and from 1.0.1830 **what the servers differ from each other by** goes
into the additional input as well, each time one of them answers.

It is mixed in, and **never credited as entropy**: an NTP answer crosses
the network in the clear and without a signature, so whoever sits on the
path can read it and shift it. The daemon's strength rests on the jitter
it measured and health-tested on this machine; what the time servers add
can make its output less predictable, and cannot be used to claim more
than was measured.

The offset an event shows is the real one from 1.0.1830: until then it
was off by up to half a second either way (it was reckoned from the
timestamp in the request, whose low bits are random on purpose, and not
from the time the request was sent).

#### A daemon that is there already is left alone

If the machine has a service `entropyd` that this installation did not
make - installed by hand as the daemon's README says, or by another
product that brings it -, the installation changes nothing about it and
says so: not the service, not its settings, not its event source; the
options given here do not reach it, and an uninstallation does not remove
it. The installation knows its own by `EntropydService` = 1 in the
server's key, which it writes when it has made the service.

**Uninstalling** removes the service this installation made, with the
program, and keeps its settings with the configuration (above).
**Upgrading** keeps the service and its settings.

#### Asking it

`entropyd.exe --get 32` prints 32 random bytes from the running daemon,
as hex - the quickest way to see that it serves. (Up to 1.0.1820 this
printed "the daemon gave no random bytes" on Windows, always, and no
program got an answer either: the daemon closed its pipe as soon as it
had written the answer, and Windows throws away what the other end of a
pipe has not read yet. From 1.0.1830 the daemon waits, a second at the
most, until the client has taken the answer.) Where it gives none, it
says why: `no random bytes from the daemon at \\.\pipe\entropyd: the
connection failed: CreateFileW: Windows error 2` is a daemon that does
not run. A program asks through the pipe (`base\entropyd\README.md`,
"Using it from a program").

#### The server's random numbers

From 1.0.1830 **every random byte the server uses comes from the
daemon** - session ids, the key of the lock ids, the names of the job
directories, the workers' SIDs, the ids of the requests to a host - **and
from Windows' generator whenever the daemon gives none** (`rnd.c`; on
Windows `winrnd.c`). The server works either way; its log says which, at
every start and whenever it changes (`wopiserver.log`, and the
Application event log):

```
random numbers: the entropy daemon (entropyd) is asked at \\.\pipe\entropyd
random numbers come from the entropy daemon (entropyd); the operating system's generator stands in whenever the daemon gives none
```

or, as a warning, at the start or later:

```
the entropy daemon (entropyd) gives no random numbers - its pipe is not there, the service entropyd does not run: CreateFile (Windows error 2) - they come from the operating system's generator until it does; it is asked again in five seconds, then less and less often, at last every minute
```

and when the daemon is back:

```
the entropy daemon (entropyd) gives random numbers again: they come from it (the operating system's generator answered 17 requests in between)
```

One line for an outage, not one for a request. A daemon that gave none is
left alone for five seconds, then ten, twenty, forty and from then on a
minute, so that no request to the server waits for a daemon that is
down; a block of random bytes is never part the daemon's and part
Windows'. And the daemon's own log shows the other side of it: `first
request served: 32 bytes - the client is process ...` with the process id
of `wopisvc.exe` is the server's first request.

**Whose pipe it is.** A pipe's name is all a client has, and any program
can make a pipe of a name nobody holds: while the daemon is down, a
program that took the name would be asked for the random numbers of the
server's session ids and keys. So the server asks a pipe only if
**LocalService** - the account the daemon's service runs under -,
**SYSTEM** or the **administrators** own it: an owner an unprivileged
program cannot give a pipe it makes. Anything else is refused, with the
warning `the pipe of its name was not made by LocalService, SYSTEM or an
administrator: whatever serves it is not the daemon, and is not asked`,
and Windows' generator is used. The server also opens the pipe as an
anonymous client, so that the pipe's server - whoever it is - cannot act
with the service's rights, and gives every read and write two seconds.

The pipe's name is the daemon's setting `Pipe`, which the server reads
when it starts: change it, and start both services again. A daemon
started at a console by an administrator is accepted like the service -
its pipe is the administrators'; one started by an ordinary user is not.

The two services do not depend on each other. If Windows starts the
server before the daemon serves, the server's log has the warning, and
the line that the daemon gives random numbers again a few seconds later.

**How it is tested.** On Windows, by the project's owner on his live
system, Windows Server 2025, with every sprint: the daemon's Windows
side (`plat_win.c`: the pipe, the service control manager, the event
log, the registry, the counters), the server's client of the pipe
(`winrnd.c`) and this part of the installation. The service starts and
serves, the server's log says that its random numbers come from the
daemon, `entropyd --get` returns bytes, and the upgrade from a build of
1.0.1800 to 1.0.1820 moved the settings to the service's key (1.0.1830,
24 December 2026). A start that fails says why
([When it does not start](#when-it-does-not-start)); what had ended the
service at its start under 1.0.1800 to 1.0.1820 is not known. Before a
build goes to that system, its Windows sources are compiled for Windows
(`test/wincheck.sh`; for the daemon's sources the type check of the same
compiler). On Linux: the daemon itself with its settings, its log lines, its
requests and two time servers (`make -C base/entropyd check`); when the
server asks the daemon and when Windows' generator (`unit`, `t_rnd`, with
a played daemon and a clock that is moved); the test server against the
real daemon - started, stopped and started again - with the same protocol
over a socket (`e2e.py`, `entropyd_checks`); and `check_projects.py`
holds the names of the settings in the daemon, the installation, the
wizard and the package's pages to each other, the daemon's protocol to
the server's client of it, and the sources to the one place random bytes
are asked for.

### Network zones

A layout for a SharePoint farm that is also used from the internet, with a
firewall between each pair of zones. The WOPI server stands in a zone of
its own, the internal DMZ, between the reverse proxy and SharePoint, and is
not a member of the domain:

```
Internet           Public DMZ                     Internal DMZ                    Internal presentation zone
              FW1                            FW2                             FW3
               ||                             ||                              ||
               ||   +-------------------+     ||                              ||    +-------------------+
               ||   | Reverse proxy     |--3--||------------------------------||--->| Load balancer     |
               ||   | nginx with        |     ||                              ||    | VIP of            |
               ||   | libmodsecurity    |     ||    +--------------------+    ||    | sharepoint.       |
               ||   |                   |     ||    | Open Office        |--5-||--->| contoso.com       |
+---------+    ||   | terminates TLS,   |     ||    | Online Server      |    ||    +-------------------+
| Browser |--1-||-->| inspects,         |--2--||--->| (WOPI server)      |    ||              | 4
+---------+    ||   | re-encrypts       |     ||    |                    |    ||              |
               ||   |                   |     ||    | Windows Server     |    ||    +-------------------+
               ||   |                   |     ||    | workgroup, not     |    ||    | SharePoint        |
               ||   |                   |     ||    | domain-joined      |<---||-6--| web front ends    |
               ||   |                   |     ||    |                    |    ||    | WFE 1, WFE 2, ... |
               ||   |                   |     ||    |                    |    ||    |                   |
               ||   +-------------------+     ||    +--------------------+    ||    +-------------------+
               ||                             ||                              ||
               ||                             ||                              ||
```

| | From - to | Port | What passes |
|---|---|---|---|
| 1 | browser - reverse proxy (FW1) | TCP 443 | HTTPS for both names, `sharepoint.contoso.com` and `oos.contoso.com`. The proxy ends this TLS connection: libmodsecurity can only inspect requests it can read |
| 2 | reverse proxy - WOPI server (FW2) | TCP 443 | a new TLS connection to the server: `/oo/`, which is all a view, an editor and a notebook need; `/` and `/op/` only if the start page and the Online Viewers are to be reached from outside ([Security](#security): limit `/op/` at the proxy) |
| 3 | reverse proxy - load balancer (FW2, FW3) | TCP 443 | SharePoint for browsers outside |
| 4 | load balancer - web front ends | as the farm has it | SharePoint |
| 5 | WOPI server - load balancer (FW3) | TCP 443 | the WOPI calls the server makes to the host: CheckFileInfo, GetFile, Lock, PutFile, CheckFolderInfo, EnumerateChildren, at `https://sharepoint.contoso.com/_vti_bin/wopi.ashx/...` |
| 6 | web front ends - WOPI server (FW3) | TCP 443 | `https://oos.contoso.com/hosting/discovery`, which `New-SPWOPIBinding` and `Update-SPWOPIProofKey` read ([docs/HOSTS.md](docs/HOSTS.md)) |

Besides these the WOPI server needs only its time source (below), and
nothing has to be opened from it towards the internet. `/hosting/` need
not be published at the proxy: only SharePoint asks for discovery, over
connection 6.

**The reverse proxy** terminates TLS, so that libmodsecurity sees the
requests in clear, and re-encrypts them to the WOPI server. The server's
certificate binding is an SNI binding for the host name of `ExternalUrl`
([above](#installing)): the proxy has to send that name in its TLS
handshake, or HTTP.sys has no certificate to answer with. In nginx, with
what both locations below share in a file of its own
(`/etc/nginx/oos-proxy.conf`):

```
proxy_pass                    https://10.20.30.40;            # the WOPI server in the internal DMZ
proxy_ssl_server_name         on;
proxy_ssl_name                oos.contoso.com;                # SNI: the name the binding is made for
proxy_ssl_verify              on;                             # the server's certificate, checked for that name
proxy_ssl_verify_depth        2;                              # root and one intermediate authority
proxy_ssl_trusted_certificate /etc/nginx/contoso-ca.pem;
proxy_set_header Host            oos.contoso.com;
proxy_set_header X-Forwarded-For $remote_addr;                # see "Who asked - behind a reverse proxy"
```

and in the server block:

```
location /oo/ {                                               # opening a document or notebook, static files
    modsecurity_rules 'SecAuditLogParts ABIJDEFHZ';           # no request bodies in the audit log: tokens (below)
    include /etc/nginx/oos-proxy.conf;
}
location /oo/s/ {                                             # the open documents' sessions
    modsecurity off;                                          # or saving documents fails (below)
    include /etc/nginx/oos-proxy.conf;
}
```

nginx takes the location with the longest prefix that matches, so every
request of an open document goes to the second one.

The server takes no request body larger than 64 KB, so nginx's default
`client_max_body_size` (1 MB) is enough.

**libmodsecurity: off for `/oo/s/`.** With nginx and libmodsecurity as
the reverse proxy, switch ModSecurity off for the location `/oo/s/`
(`modsecurity off;`, as above). With it on there, storing documents
fails. Everything an open document sends goes to `/oo/s/<session>/...`:
the editors' keys and pasted text (`input`, `paste`), their saves
(`save`), the OneNote view's changed paragraphs, outlines and pictures
(`onesave`, `onechange`, `oneup` with pictures in parts): the text of
documents about SQL or about script, which is what the OWASP Core Rule
Set looks for, and the bytes of pictures. A blocked request never
reaches the server, so its log says nothing about it; the OneNote view
says that the answer was not the server's, with its HTTP status ("When a
change is not saved", in
[Editing pages](#editing-pages-the-ribbon-outlines-pictures)). What
comes in on `/oo/s/` is checked by the server itself: a request must
name a session the server holds (a random 256-bit name, given to the
browser that opened the document), bodies are limited to 64 KB, and
documents are read and written only by the sandboxed worker.

Leave ModSecurity on for the rest of `/oo/`. It sees access tokens there:
SharePoint opens the server's frame with a form whose body holds the
user's token for the document (`/oo/view`, `/oo/edit`, `/oo/onenote`).

**libmodsecurity: no request bodies in the audit log - important.** Set
`modsecurity_rules 'SecAuditLogParts ABIJDEFHZ';` for `/oo/` (as above).
Part `C` of the audit log is the request body, and the default,
`ABCFHZ`, has it: every entry ModSecurity writes for a request that
opens a document - every request where `SecAuditEngine` is `On`, every
one a rule flagged where it is `RelevantOnly` - then holds the user's
access token in clear. Whoever can read that log, or the system it is
shipped to, can open and change the user's document as the user until
the token expires (SharePoint's are valid for hours), without a password
and without the server or SharePoint telling it apart from the user.
`ABIJDEFHZ` is every part but `C`: the header (`A`), the request headers
(`B`), the response headers (`F`), the trailer (`H`) and the end (`Z`),
with `D`, `I` and `J`, which libmodsecurity does not fill (`I`, the body
without its files, is not implemented in ModSecurity 3), and `E`, the
response body, only where `SecResponseBodyAccess` is on. The rules still
see the body (`SecRequestBodyAccess`); only the log leaves it out. With
ModSecurity 2 for Apache, leave out `I` as well: there it logs the body
of a form as `C` does. The token is in no header: the server asks for it
in the form's body, never in the address (which part `B` logs), and what
the browser sends afterwards names only its session.

**A WOPI server outside the domain.** WOPI needs no Windows logon:
SharePoint gives the server an access token for each document, and the
server signs every call with its proof keys. What the domain would
otherwise provide has to be set up by hand:

- **Name resolution:** the server resolves `sharepoint.contoso.com` to the
  load balancer (connection 5), and the web front ends resolve
  `oos.contoso.com` to the WOPI server (connection 6), not to the proxy's
  public address - DNS for the internal DMZ, or the `hosts` file.
- **Trust:** the server checks SharePoint's certificate (the load
  balancer's, where that ends TLS). The root of the authority that issued
  it goes into *Local Computer \ Trusted Root
  Certification Authorities* by hand - Group Policy does not reach a
  computer outside the domain. `AllowedHosts` names SharePoint's domain.
- **Time:** every call carries the time it was signed, and SharePoint
  refuses one that is older than 20 minutes by its own clock. A
  computer outside the domain does not take its time from the domain
  controllers; give it an NTP source (`w32tm /config
  /manualpeerlist:<ntp server> /syncfromflags:manual /update`) and let
  UDP 123 through its firewall.
- **File shares:** leave them off here. The Online Viewers can open
  documents on file shares ([Start page and Online
  Viewers](#start-page-and-online-viewers)), but they read them as the
  server's computer account in the domain - a server outside the domain has
  none that a file server knows - and from the internal DMZ that would need
  SMB (TCP 445) through FW3 into the network behind it. List no file server
  in `OnlineViewerHosts`. A domain in that list (`contoso.com`), which
  admits every file server under it as well, does no harm on a server in a
  workgroup: no file server knows its account, so no share opens for it
  unless a file server lets guests or anonymous users read it, and FW3
  blocks SMB in any case. (`AllowedHosts` never leads to a file share at
  all: it admits the web addresses of WOPI hosts.)

A load balancer that ends TLS in front of SharePoint has to give
SharePoint each request under the public URL SharePoint handed out, or
SharePoint cannot check the proof keys ([docs/HOSTS.md](docs/HOSTS.md)).

### The self-signed certificate

Where no certificate is named and none is configured, `install` makes one,
so that the server answers on https at once:

- RSA 4096, signed with SHA-256, valid for two years. The subject is
  `CN=<the computer's full DNS name>`; the subject alternative names are
  that name and the host names of `ExternalUrl` and `InternalUrl`. (A
  computer name that is no valid host name - other letters than ASCII
  ones - is left out; the subject is then the host name of `ExternalUrl`.)
  The certificate identifies a server and nothing else: it says of itself
  that it is no certification authority.
- Its key is a machine key of the Microsoft Software Key Storage Provider
  and cannot be exported. SYSTEM and Administrators have full access to it,
  the service account `NT SERVICE\OpenOfficeOnlineServer` may use it.
- The certificate is in *Local Computer \ Personal* and - so that this
  computer trusts it - in *Local Computer \ Trusted Root Certification
  Authorities*, both with the friendly name *Open Office Online Server
  (self-signed)*.
- It is bound for the server's names like a certificate that was named.

Because it is a trusted root on this computer, what keeps its key from
vouching for other names is the certificate's own constraints (no
authority, no certificate signing, server authentication only).
`tools\Test-SelfSignedRoot.ps1`, run as an administrator on the server,
signs a test certificate for another name with the key, has Windows build
its chain and deletes it again: `PASS` means Windows refuses it, as it
should. Please report what it prints (security review of 2026-12-20,
finding 4; `docs/SECURITY.md`).

**Every other computer that connects has to trust this certificate too:**
the WOPI hosts and the browsers of the users. Setup cannot reach them.
`wopisvc status` prints the thumbprint; with it, export the certificate
(without its key) on the server and import it on the others, or hand it out
by Group Policy (*Computer Configuration > Policies > Windows Settings >
Security Settings > Public Key Policies > Trusted Root Certification
Authorities*):

```powershell
Export-Certificate -Cert Cert:\LocalMachine\My\<thumbprint> -FilePath oos.cer
Import-Certificate -FilePath oos.cer -CertStoreLocation Cert:\LocalMachine\Root   # on the other computer
```

SharePoint has a list of trusted roots of its own:
[docs/HOSTS.md](docs/HOSTS.md).

What setup does with this certificate later:

- `install` run again (a repair, an upgrade) keeps it. When it is gone or
  ends within 30 days, `install` makes a new one - the other computers then
  need the new one. Nothing renews it while the server just runs: `status`
  shows the last day.
- `wopisvc install --cert=<thumbprint>` puts a certificate of yours in its
  place. Once that one is bound, setup removes its own: the certificate,
  the key and the entry among the trusted roots. Setup never replaces or
  removes a certificate it did not make.
- Setup makes no certificate where one is bound already for the port or
  for the server's name - by hand with netsh, or by another program such as
  IIS. That binding stays as it is, and `install.log` says so.

### Upgrading

Install the package of a later build over the installed one. From a
command prompt, or as the installation program of a deployment tool:

```
cmd /c "net stop OpenOfficeOnlineServer & msiexec /i WopiServerSetup.msi /qn /l*v %TEMP%\oos-upgrade.log"
```

The exit code is that of msiexec. A field that is left empty keeps its
setting - in an unattended upgrade that is every option that is not
named on the command line. The configuration, the proof keys, the
certificate and its binding stay as they are (a certificate setup made
itself is replaced when it ends within 30 days, see
[The self-signed certificate](#the-self-signed-certificate)).

- **The package must come from a build with its own version numbers**
  ([Version numbers](#version-numbers)) - a source archive and a pipeline
  build have them, and the package is not built without. Windows
  Installer refuses a rebuilt package that has the numbers of the
  installed one (error 1638), and a deployment tool that detects the
  product by its ProductCode reports it as installed without running it.
  Because every build is a new product to Windows Installer, the detection
  rule in Endpoint Configuration Manager changes with each build: the new
  ProductCode is printed where the numbers are made (`mkarchive.py`,
  `Set-BuildVersion.ps1`), and it is the line `WOPI_PRODUCT_CODE` of
  `src\common\version.h` in the tree that was built, and in `build-info.txt`
  of a pipeline run; or detect by the file version of `wopisvc.exe`, which is the
  version with a `.0` at its end.
- **What happens.** Windows Installer removes the old version first - its
  uninstall action is skipped during an upgrade, so the service, its
  configuration, the certificate and the proof keys stay -, installs the
  three programs, and runs `wopisvc install`, which registers everything
  again, leaves alone what is already there, and starts the service.
- **Five files disappear** from the program folder with the first upgrade
  to this version: `bcrypt.dll`, `ncrypt.dll`, `crypt32.dll`, `winhttp.dll`
  and `httpapi.dll`. The first packages (0.2.390 was installed that way)
  carried these DLLs of Windows as copies from the build machine, and
  Windows looks next to a program before it looks in System32 for most
  DLLs: the copies were what ran. The package no longer contains them,
  Windows Installer removes them together with the old version's entry,
  and the programs no longer look in their own folder for what they
  import (see [Building](#building)). Afterwards the folder holds
  `wopisvc.exe`, `lokworker.exe`, `systime.ico` and the licences
  (`COPYING.txt` and `COPYING.LESSER.txt`; before release 1
  `COPYING.LESSER.txt` and, from 1.0.1800, `COPYING.entropyd.txt`),
  from 1.0.1800 `entropyd.exe` as well, and the
  folder `lang` with the language DLLs
  (`banner.bmp`, which the packages of the retired setup project installed
  as well, goes with the old version). If one of the five is still there, a program of
  the old version was running during the upgrade and kept it open:
  msiexec then ended with 3010, and the file goes when the computer is
  restarted.
- **Why stop the service first.** A running program cannot be replaced. In
  an unattended installation Windows Installer stops the service itself
  (through the Restart Manager); stopping it beforehand does not depend on
  that. If a program was still in use, msiexec ends with 3010: the new
  files are put in place at the next restart, and until then the old build
  runs.
- **The entropy daemon in an upgrade** (from 1.0.1800). `entropyd.exe` is a
  running program too, where this installation made its service
  ([The random number service](#the-random-number-service-entropyd)), and
  the command above does not stop it: Windows Installer does, as it does
  with the server's service, or msiexec ends with 3010 and the daemon of
  the old build runs until the restart. To be independent of that, stop
  it as well - `net stop entropyd` before `msiexec`, in the same command
  line. `wopisvc install` starts the daemon again at its end in either
  case. Do **not** stop a service `entropyd` that is another product's:
  its program is not in this folder, nothing here replaces it, and nothing
  here starts it again.
- **The entropy daemon's settings move** (1.0.1830). They were values of
  the server's key (`EntropydCredit` and four more) that the installation
  made the service's command line of; from 1.0.1830 they are the values
  of the daemon's own key,
  `HKLM\SYSTEM\CurrentControlSet\Services\entropyd\Parameters`, which the
  daemon reads at every start, and its service has no command line. The
  upgrade moves them: nothing has to be set again, and a credit set
  before stays. A script that wrote `EntropydCredit` and ran `wopisvc
  install` to make it take effect writes `Credit` into the new key now
  and starts the service again - or goes on passing
  `--entropyd-credit=` to `wopisvc install`, which does both.
- **The server asks the entropy daemon** (1.0.1830) for its random
  numbers and takes Windows' generator when the daemon gives none
  ([The server's random numbers](#the-servers-random-numbers)). Nothing
  is to be set for it; the first lines of `wopiserver.log` after the
  start say which of the two it is.
- **Check it.** "Installed", as a deployment tool reports it, means that
  its detection rule matched - not that this package ran. The server says
  which build it is: the footer of the start page (version),
  `wopisvc status`, the start message in the *Application* event log and
  in `wopiserver.log`, and the first line of each run in `install.log`
  (version and commit). *Programs and Features* shows one entry, with the
  new version. Should the service ever end with an *Application Error*,
  that entry too names the version of the `wopisvc.exe` that ran.

A package with a lower version than the installed one is refused. To go
back, uninstall first: the configuration and the proof keys stay.

**After an upgrade, read the self-test.** Every start is followed by one
entry in the *Application* event log: `self-test passed: inside the
sandbox LibreOffice converted the test document in ... ms, the test
spreadsheet in ... ms, the test Excel workbook in ... ms and the test
PowerPoint presentation in ... ms`, or an error that says what failed.
Two things can make themselves felt:

- **The sandbox of the worker.** Version 0.2.390 was the first to run on
  a server (Windows Server 2025), and there the worker did not start
  whenever two of the three `Sandbox...` restrictions were on: every
  document failed with `worker exit code 0xc0000142`. From the version
  after it, the worker is started without a console and may use the
  window station and desktop of the service (`docs/SECURITY.md` says why
  these two); at start the log says `the workers' window station and
  desktop are prepared: ...`. If `Sandbox...` values were set to 0 to get
  by, delete them (or set them to 1) and restart the service: with them at
  0 the self-test passes without testing anything of this, and says so
  (`Not tested, because set to 0: ...`).

  The self-test now tries the restrictions one at a time, and two at a
  time where that is still open. Should it fail, the entry reads like this:

  ```
  self-test FAILED: LibreOffice did not convert the test document: <reason>. Tried once more, alone and with the same restrictions: it fails the same way. It does convert it with all Sandbox... values set to 0. One restriction at a time: SandboxRestrictedSids - fails: <reason>; SandboxMitigations - converts; SandboxLowIntegrity - converts. Two at a time: SandboxMitigations + SandboxLowIntegrity - converts. So it runs with SandboxMitigations + SandboxLowIntegrity left on and SandboxRestrictedSids set to 0.
  ```

  Do what its last sentence says, restart the service, and report the
  whole entry - the reasons in it are what a fix is made from.

  From 1.0.1440 the first try of the diagnosis is the one that failed,
  once more: the document alone, with the same restrictions. If it
  converts then, the entry says `Tried once more, alone and with the same
  restrictions, it converted: the failure did not repeat ...` and names no
  restriction - there is nothing to switch off. Before, a failure that did
  not repeat was compared with restrictions that were not its cause: on
  Windows Server 2025 the spreadsheet hung right after the service had
  started (below, "where the calls into LibreOffice are made"), every pair
  of restrictions converted, and the entry named one to switch off, which
  was the first pair's third and no better a choice than the others'.
  Where every pair converts and all three fail twice, the entry says that
  any two can stay on. A failure that does not repeat still fails the
  test: it happened, and the heartbeat says so until the next self-test
  (`wopisvc selftest`) passes.

  From 1.0.1420 on, a self-test that passes with all three restrictions
  on converts the test document once more under two process mitigations
  that no conversion uses yet - dynamic code prohibited (no memory made
  executable at run time) and strict handle checks (an invalid handle
  ends the process) - and adds what happened to the same entry: `Tried as
  well: ... - LibreOffice converted the test document under them too.`,
  or `... does not convert the test document under them: <reason>.` The
  test passes either way; please report that sentence too. It is what
  decides whether they join the others (security review of 2026-12-20,
  finding 3).
- A WOPISrc must have the form of a WOPI file address
  (`.../wopi.../files/<id>`), which SharePoint, Exchange and Skype for
  Business all use. A host with another form is refused with *Bad request*;
  the log line says `rejected WOPISrc`.

Discovery lists two more actions than the first builds did
(`interactivepreview`, `mobileView`). SharePoint reads discovery when the
binding is made: to use them, remove the binding and make it again
([docs/HOSTS.md](docs/HOSTS.md)).

## The farm

Several servers behind a load balancer form a **farm**, as Office Online
Server's servers do (New-OfficeWebAppsFarm, New-OfficeWebAppsMachine). The
farm is an **OpenVMS Cluster** of servers that share nothing - no disks, no
domain, no failover cluster service - with the OpenVMS distributed lock
manager on it. The definitions are VMS's, term for term, and nothing else
(base/vmsrt/src/vrt_farm.h has them in full):

- every server is a **node**; it proves that it belongs with the cluster
  group number and the cluster password, as a VMS node does with
  CLUSTER_AUTHORIZE.DAT;
- the **connection manager** keeps a virtual circuit to every other node
  (TCP, authenticated with the password, every message encrypted with
  ChaCha20-Poly1305), with hello messages: a circuit that carries nothing
  for **TIMVCFAIL** (16 s) is broken; a node that is gone is removed by a
  **state transition** when it has not come back within **RECNXINTERVAL**
  (20 s);
- **VOTES**, **EXPECTED_VOTES** and **QUORUM**. When the farm starts, a
  node estimates QUORUM = (EXPECTED_VOTES + 2) / 2, rounded down. In the
  running farm the connection manager computes it with every state
  transition: QUORUM = (VOTES + 2) / 2, rounded down, VOTES being the
  votes of all members - and, as on VMS, never below what it was: a node
  that is lost lowers no one's quorum; only a node that leaves the farm
  does, as its vote leaves EXPECTED_VOTES (VMS's REMOVE_NODE). In
  `farm.c` (`quorum_of`): (the higher of EXPECTED_VOTES and VOTES, + 2) /
  2, EXPECTED_VOTES being the votes the configuration holds. Without
  quorum a node grants nothing. It logs `%CNXMAN, Quorum lost,
  blocking activity` and waits until quorum is back - `%CNXMAN, Quorum
  regained, resuming activity`. It does not stop, and nobody shoots
  another node: a node that was removed while it was cut off, and then
  hears that the farm went on without it, leaves with **CLUEXIT**, as a
  VMS node does;
- the **lock manager**: the resource directory spread over the members, a
  resource mastered on the node that took its first lock, the lock
  database rebuilt after every transition, the value block of a resource
  that a departed node held in PW or EX marked not valid (SS$_VALNOTVALID).

**Nothing is configured to be special; the farm balances itself.** There is
no master server to name:

- the **coordinator** of a state transition is the node with the lowest id
  among those that reach each other, whichever that is at the time;
- the **votes**: the farm gives them itself, with every join and every
  leave. Every node votes, except - when the farm has an even number of
  servers - the newest; EXPECTED_VOTES is the number of voting nodes, so
  always **odd**. An even number of voting nodes could split into two
  halves of which neither has quorum. **Two servers are not a cluster**:
  the second serves without a vote, and when the first stops, so does the
  farm; a third server gives failover;
- a change of the configuration takes effect only when the nodes that
  accept it have quorum under the old configuration and those that stay
  have quorum under the new one: no two parts of the farm ever have quorum
  at the same time, under either;
- the **lock directory** is spread over the members by a hash of the
  resource name, anew with every transition;
- **lock remastering**: a resource that another node uses much more than
  its master moves there (every 5 seconds a master looks; at least 16
  requests and more than twice its own), so the masters follow the work;
- every node has the **whole configuration**: a server joins through any
  member, leaves through any member, and after a restart finds the others
  by itself.

The load balancer keeps a user's requests on one server (session
stickiness); the farm is what lets the servers work on one document
together (the edit sessions across the farm come with the next step).

### Creating a farm, joining, leaving

With the PowerShell module the package installs (Windows PowerShell 5.1,
signed, `%ProgramFiles%\WindowsPowerShell\Modules\WopiFarm`), as
administrator:

```powershell
# on the first server
$farm = New-WopiFarm
$farm.ClusterGroupNumber
[Net.NetworkCredential]::new('', $farm.ClusterPassword).Password   # keep it

# on every other server - through any server of the farm
Join-WopiFarm -MachineToJoin oos1.example.com -ClusterGroupNumber 1234 -ClusterPassword (Read-Host -AsSecureString)

Get-WopiFarm | Select-Object -ExpandProperty Machines | Format-Table
Remove-WopiFarmMachine                      # this server leaves
Remove-WopiFarmMachine -MachineName OOS3    # a server that is gone for good
```

or with the program itself (what the cmdlets call):

```
wopisvc farm create [--address=HOST] [--port=N]
wopisvc farm join --machine=HOST[:PORT] --group=N [--password=P] [--address=HOST] [--port=N]
wopisvc farm leave [--machine=NAME] [--force]
wopisvc farm show [--machine=NAME]
```

Without `--password` the password is read from the standard input, so that
it is on no command line. `farm leave --force` makes a server forget its
farm when no member can be told (the last servers of a farm that is taken
down; in a farm of two, the server with the vote cannot be removed while it
is down). `uninstall --purge` leaves the farm first.

A node listens on its DNS name, **port 809** - the port of Office Online
Server's farm - unless `--address`/`--port` say otherwise; create and join
add the firewall rule "Open Office Online Server (farm)". Its name in the
farm is its NetBIOS computer name. What makes a server a node is in
`HKLM\SOFTWARE\Systime\Open Office Online Server\Farm` (Node,
Configuration, and the cluster password sealed with DPAPI), readable only
by SYSTEM, the administrators and the service, which keeps the
configuration current. A server that is a node serves only as one: if its
node cannot start, the service does not start (event: farm).

### The log

Every message of the connection manager is in the service's log, as it is:

```
%CNXMAN, Established connection to system OOS2
%CNXMAN, Proposing reconfiguration of the farm
%CNXMAN, Now a farm member -- system OOS3
%CNXMAN, Completing farm state transition, members: OOS1 OOS2 OOS3
%CNXMAN, Lost connection to system OOS2
%CNXMAN, Removed from the farm system OOS2
%CNXMAN, Quorum lost, blocking activity
%CNXMAN, Quorum regained, resuming activity
%CNXMAN, Removed from the farm, CLUEXIT
```

the loss of quorum as a warning (also in the Event Log), CLUEXIT as an
error.

## Configuration

`HKLM\SOFTWARE\Systime\Open Office Online Server` – read at service start:

| Value | Type | Default | |
|---|---|---|---|
| `ExternalUrl` | SZ | – | required; origin only, https. A first `install` that is given none sets `https://<the computer's DNS name>` |
| `InternalUrl` | SZ | ExternalUrl | for the `internal-https` net zone; set with `install --internal-url=`, which also binds the certificate for it |
| `AllowedHosts` | SZ | – | required; `;` `,` or blank separated. A first `install` that is given none sets the computer's DNS domain |
| `OnlineViewerHosts` | SZ | empty (off) | where Online Viewers may open documents from (web and file servers); same syntax |
| `OnlineViewersAllowHttp` | DWORD | 0 | Online Viewers may fetch `http://` addresses |
| `Port` | DWORD | 443 | |
| `MaxFileSizeMB` | DWORD | 100 | larger documents are refused |
| `ConversionTimeoutSec` | DWORD | 120 | wall clock and CPU limit of a conversion |
| `Threads` | DWORD | 16 | request threads. Documents are prepared by at most `Threads` - 2 requests at a time, half of them for the Online Viewers; a request beyond that is asked to come back in five seconds |
| `MaxSessions` | DWORD | 500 | open documents. Online Viewer sessions have a quarter of them; when that share is full, a new one replaces one that is not in use |
| `SessionIdleMinutes` | DWORD | 30 | a session nobody has asked anything of for this long ends. Until 1.0.1780 a session could look "idle for ever" to one request at the very moment another request had used it - the two had read the clock in the other order than they reached the session, and the difference of the two times was taken without asking which was the later: of requests that came together, about one in a hundred was answered "not found" (a font, a picture or a section of a page that did not appear), and the sweep that ends idle sessions once a minute could, rarely, end one in use. Fixed in `session.c` (`expired`): a reading of the clock that is older than the session's last use is no idle time |
| `WorkerMemoryMB` | DWORD | 2048 | job memory limit of a conversion |
| `EditWorkerMemoryMB` | DWORD | 2048 | job memory limit of an edit worker. It holds the document, its undo history and LibreOffice's caches for a whole session; when it reaches the limit the session ends |
| `SandboxRestrictedSids` | DWORD | 1 | worker token with restricting SIDs: the worker reaches its own job directory and what every local user may read - not the log, other jobs, the proof keys or other workers |
| `SandboxLowIntegrity` | DWORD | 1 | worker at low integrity |
| `SandboxMitigations` | DWORD | 1 | process mitigation policies for the worker |
| `EnableEditing` | DWORD | 0 | offer in-browser editing (the `edit` action) for the formats that can be saved: the text formats `.docx`, `.docm` and `.odt`, and the workbooks `.xlsx` and `.ods` ([Workbooks](#workbooks)). Everything else stays view-only: presentations because the editor shows one part of a document (it would be the first slide), the other formats because nothing saves them yet. From 0.53.0 presentations - `.pptx` and `.odp` - are edited as well ([Presentations that are edited](#presentations-that-are-edited)) |
| `EditTimeoutSec` | DWORD | 60 | longest wait for one reply of an edit worker (loading: 3x; saving: a fixed 300 s); a worker that misses it is killed and the edit session ends |
| `WarmWorkers` | DWORD | 3 | [warm workers](#warm-workers): how many LibreOffices are kept started at least, waiting for a document to edit or to show in the reading view (0..64). Written by `install` with its default, as the next one, so that they can be found |
| `WarmWorkersPercent` | DWORD | 10 | ... and how many for every hundred documents open with that LibreOffice, rounded up (0..100); with `WarmWorkers` 0 as well, there are none |
| `EnableBroadcast` | DWORD | 0 | offer PowerPoint `present`/`attend` for Skype for Business: the slides in HTML5 from 0.30.640 ([Presentations](#presentations)) |
| `EnableOneNote` | DWORD | 0 | announce OneNote in discovery, from 0.50: the application `OneNote`, bound to a notebook (`progid="OneNote.Notebook"`) and to `.one` and `.onetoc2`, with the requirements a host looks for (`cobalt,containers`); from 1.0.1560 the notebook also with `editnew`, which SharePoint opens a notebook it has just made with - the editing view, whose page adds the first section (bind again to get it: without it, SharePoint opened a new notebook read-only). A host that reads this - SharePoint, when the binding is made - builds its notebook links for this server (`WopiFrame.aspx?...&IsFolder=1`) instead of opening the notebook's folder. From 0.50 the server answers them with a **read-only** view of the notebook: its sections and section groups from the host's folder (CheckFolderInfo, EnumerateChildren) in the order and the colours of the notebook's index, each section read by a worker when its tab is first chosen, as OneNote Online shows a notebook ([The OneNote view](#the-onenote-view)). The edit action shows the same view and says in the bar that notebooks are not edited - unless `EnableOneNoteEditing` is set; FSSHTTP (cobalt), which OneNote's own clients use, is not answered. Set by `install --onenote=1`; on SharePoint, remove the binding and make it again afterwards ([docs/HOSTS.md](docs/HOSTS.md)) |
| `EnableOneNoteEditing` | DWORD | 0 | from 0.52 (a test until 1.0): the OneNote view's edit action edits a section's pages - the text of paragraphs and titles, outlines, pictures and their places - and saves it into the section on the host each time a paragraph is left - through cobalt where the host offers it (a Put Changes, as OneNote Online saves), else WOPI Lock, GetFile, the worker's section writer, PutFile, Unlock ([Editing a section](#editing-a-section)); and it adds sections to a notebook, a just-made empty one too, through cobalt ([Adding a section](#adding-a-section)). Only with `EnableOneNote` and `EnableEditing`; the view action stays read-only. A notebook worked on this way through cobalt stays one that OneNote for Windows opens and syncs ([Compatibility with OneNote for Windows](#compatibility-with-onenote-for-windows)). Set by `install --onenote-editing=1` |
| `OneNoteWebFonts` | DWORD | 1 | from 1.0.1760, with `EnableOneNote`: the pages of a OneNote view are given the server's fonts - copies the service writes at every start into the closed directory `webfonts` below the data directory, declared in a stylesheet of the view under names of their own, so that a font the reader has is never replaced ([Fonts for the pages of OneNote](#fonts-for-the-pages-of-onenote)). Only fonts whose makers allow embedding are given; no value of this changes that. `0`: no copies are made, no font is answered, and a page shows a font the reader's machine lacks in another one |
| `EntropydCredit`, `EntropydRdseed`, `EntropydReseedEvery`, `EntropydLogRequests`, `EntropydNtpServer`, `EntropydPipe` | DWORD (four), REG_SZ (two) | none | not settings any more, from 1.0.1830: the entropy daemon's settings are the values of its own service key and are read by the daemon at every start ([The random number service](#the-random-number-service-entropyd)). These names are where the installation keeps them while there is no service - `wopisvc uninstall` writes them, and 1.0.1800 to 1.0.1820 did; `wopisvc install` moves them into the service's key and removes them here. Neither service reads them, and a change here does nothing |
| `EntropydService` | DWORD | | written by the installation: 1 when it has made the service `entropyd`, and only then does it change or remove a service of that name |
| `ReadingViewDocuments` | DWORD | 16 | the [reading view](#the-reading-view) of texts, from 0.30.640 of presentations - which is also what a meeting of Skype for Business shows - and from 0.30.650 of workbooks: how many documents may be open in it at once (0..256), each with a LibreOffice of its own for as long as somebody reads it. Beyond that, a document is shown as a PDF. 0 turns the reading view off: every view is a PDF, as up to 0.30.590, and a meeting shows the PDF in a frame, as up to 0.30.630. Written by `install` with its default, so that it can be found |
| `FontsDir` | SZ | `fonts` in DataDir | the directory of font files the service gives every worker ([Fonts](#fonts)). Set by `install --fonts=`, which also adds its files to the fonts of Windows, for all users: `install` runs as SYSTEM and copies every font file it finds there into the Windows font directory, replacing files of the same name. Only administrators may be able to write to this directory |
| `FontAliases` | SZ | – | font names that are drawn with other fonts, `From=To; From2=To2` (e.g. `Helvetica=Arial`): LibreOffice's font replacement table in every worker ([Fonts](#fonts)), and font substitutes of Windows. Set by `install --font-aliases=` |
| `LibreOfficeProgramDir` | SZ | from LibreOffice | `...\LibreOffice\program` |
| `WorkbookLibreOfficeProgramDir` | SZ | – | the `program` directory of a LibreOffice that edits workbooks, where the one above draws none - LibreOffice 25.8 and later on Windows ([Workbooks on Windows](#workbooks-on-windows)); from 0.30.640 it shows presentations too |
| `DataDir` | SZ | `%ProgramData%\Systime\Open Office Online Server` | jobs, logs |
| `LogDirectory` | SZ | `logs` in DataDir | where the log files are written, from 0.50 - on a server that keeps its logs off the system drive. A folder for the logs alone, below a drive or a share and written in full (`D:\Logs\OOS`): `install --log-dir=` makes it, compressed where the volume can compress files, and gives it the access rights of the data directory (SYSTEM, Administrators, the service account) **in place of those it had** - which is why it must not be a folder other programs use, and why the root of a drive or of a share, and a relative path, are refused |
| `LogRetentionDays` | DWORD | 30 | how many days the log of an earlier day is kept (0..3650); 0 keeps them all. Set by `install --log-retention-days=` |
| `ProofKeyCurrent` | SZ | A | managed by `rotate-proof-keys` |
| `StartPageUrls` | SZ | – | managed by `install`: the start-page reservations it made |
| `CertThumbprint` | SZ | – | managed by `install` (`--cert=`): the certificate it binds for the server's names |
| `CertSelfSigned` | SZ | – | managed by `install`: the thumbprint of the certificate it made itself, while that one exists |

`AllowHttp` and `AllowLoopbackHosts` (DWORD, 0) are not in the table: they
exist for the test suite, which has no TLS and runs its WOPI host on the
same machine. While one of them is set, or one of the three `Sandbox...`
values is 0, every start writes a warning to the log and the event log
that names the value and what it gives up.

`LoggingLevel` (DWORD, 1 to 5) is not in the table either: a developer's
switch that `install` does not write. It says how much is logged: 1 errors
only, 2 warnings as well, 3 information as well - which is what the server
does without the value -, 4 debug and 5 trace lines too. What the level
leaves out of the log file is left out of the event log as well: at 1,
warnings are in neither.

Commands (as administrator):

```
wopisvc status               build, service state and configuration check
wopisvc selftest             the running service tests itself; prints the result
wopisvc console              run in the foreground (stop the service first)
wopisvc rotate-proof-keys    new proof key; the service reloads it at once.
                             Afterwards, on SharePoint: Update-SPWOPIProofKey
wopisvc install [...]        what the MSI runs; again after manual changes
                             --internal-url=URL|none
                             --viewer-hosts=LIST|none  --viewer-http=0|1
                             --fonts=DIRECTORY  --font-aliases="From=To; ..."
                             --log-dir=FOLDER  --log-retention-days=N
                             --onenote=0|1  --onenote-editing=0|1
wopisvc uninstall [--purge]
```

Logs: `%ProgramData%\Systime\Open Office Online Server\logs\wopiserver.log` (one line per request,
never a token or a query string) - or `wopiserver.log` in `LogDirectory` -,
warnings and errors also in the *Application* event log, source
`OpenOfficeOnlineServer`. From 0.50 there is a log per day: with the first
line that is written after midnight, local time, the log is closed and
renamed to `YYYYMMDD-wopiserver.log`, after the day it belongs to, and a
new `wopiserver.log` is begun. Logs of days further back than
`LogRetentionDays` are deleted then, and at every start of the service.
The time at the beginning of a line is the local time of the server, with
its offset from UTC: `2026-12-13T02:17:05+01:00` (ISO 8601) - the offset
tells apart the two hours of the same name when summer time ends. Both come
from one reading of the clock, and the day a line is filed under is the
date of its own stamp. Should Windows ever give no sane local time (a date
that does not exist, an offset wider than the 14 hours of the widest time
zone), the line is stamped in UTC with a `Z`, as up to 0.53.1080, the
log is not rotated on it, and no archived log is deleted for its age
while today is not known. An archive is a file whose name begins with the
eight digits of a date that exists; any other file in the log directory
is left alone. An open editor
asks every 1.5 seconds what is new, and for tiles as the document
scrolls: those requests, when they go well, are counted instead of logged,
and the editor leaves one line when it closes -
`editing ended: Report.docx, 12 min: 480 polls, 96 tiles (2140 KB), 57 input, 3 selections`
(a workbook's page also asks for the headers of what it shows when it
scrolls: those requests are counted with the polls).
A request of an editor that fails or takes a second or more has its line
as always.

## Fonts

A document names its fonts, and LibreOffice draws with a font of that
name where the worker has one: a font that comes with LibreOffice, a font
embedded in the document (Word: *Embed fonts in the file*), a font of
Windows, or one of the server's own. Where it has none, it takes another
font and says nothing - the page comes out with other letters, other
line breaks, sometimes another number of pages. The line the log has for
the document says it:

```
[INFO] document ready: docx, 23412 bytes, download 31 ms, conversion 2210 ms; fonts LibreOffice did not find: "Adelboden-Bold", "Frutiger 45 Light" [ref ...]
```

These are the fonts the document asked for while it was loaded and did
not get. Not among them: a font LibreOffice replaced by one it regards as
equivalent (Liberation Sans for Arial, Carlito for Calibri and the like),
a font it found under another spelling of its name, and a font that
`FontAliases` names another one for - the last two are below. A font used
only late in a long text may be missing from the list. A document that
has all its fonts has no such part in its line.

**The server's own fonts: a directory of font files.** The shortest way
to give the server a font, and the one that depends on nothing Windows
does with fonts. Copy the file (`.ttf`, `.otf`, `.ttc`) into

```
%ProgramData%\Systime\Open Office Online Server\fonts
```

(that is `fonts` in the data directory; `FontsDir` names another
directory). Nothing is installed and nothing is restarted: the next
document has the font. The service copies the font files of that directory into the job
directory of every document, and the worker loads them for its own
process alone - the way LibreOffice loads a font a document embeds. At
every start, and with `wopisvc selftest`, the log says what the workers
get:

```
[INFO] fonts: 12 font files from C:\ProgramData\Systime\Open Office Online Server\fonts go to every worker (2311 KB)
```

*Copy* the files there, do not move them: a file moved within a drive
keeps the access rights it had where it was - in a user's profile, say -
and the service may not be allowed to read it. A file that does not
begin like a font is not taken either, nor a link, nor anything in a
subdirectory; the line says how many files that are named like fonts
(`.ttf`, `.otf`, `.ttc`) were left for one of these reasons:

```
[INFO] fonts: 9 font files from ... go to every worker (1802 KB); 3 files there are named like fonts and not taken: not to be read by the service, a link, or no font file. Copy font files into the directory; do not move or link them
```

A worker is given at most 256 files and 64 MB - the line says so when
there are more - and the files are copied once per document: keep to the
fonts the documents ask for. A directory that `FontsDir` names should be
as closed as the data directory is (administrators write, the service
reads).

**The fonts of Windows: the ones installed for all users.** Windows has
two ways to install a font, and they look alike:

| in the menu of a font file | where the font goes | who has it |
|---|---|---|
| *Install for all users* | `C:\Windows\Fonts`, listed under `HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Fonts` | every program on the server |
| *Install* - also: opening the file and pressing *Install*, or dragging it into *Settings > Fonts* | the profile of the signed-in user (`%LOCALAPPDATA%\Microsoft\Windows\Fonts`), listed under the same key in `HKEY_CURRENT_USER` | the programs that user starts |

The second is what Windows 10 since version 1809 and Windows Server since
2019 do unless asked otherwise. A font installed that way is there in
every program its user starts - LibreOffice, started by hand on the
server, shows it - and it is not there for a service, which is another
account in another session. *Settings > Fonts* shows where a font is:
the *font file* of one that is installed for a user lies in that user's
profile.

`wopisvc selftest` looks for it. Run by the administrator who installed
the fonts, it ends with a line like this when there are such fonts:

```
fonts: 7 fonts are installed only for the user who runs this command, and the service does not have them: "Bembo (TrueType)", "OCR-B 10 BT (TrueType)" and others. Windows does that with "Install"; "Install for all users" is the other one. Install them that way, or copy their files - they are in %LOCALAPPDATA%\Microsoft\Windows\Fonts - into C:\ProgramData\Systime\Open Office Online Server\fonts
```

So: the directory above, or *Install for all users* - or
`wopisvc install --fonts=<directory>` as an administrator, which does
both: it installs every font file of that directory for all users and
keeps the directory as `FontsDir`.

**After installing fonts in Windows, tell the service:
`wopisvc selftest`.** Windows loads the fonts that are installed for all
users into a session when the session begins, and the session of the
services begins when Windows starts: a font installed since then is in
the session of whoever installed it and in no other until the next start
of Windows. The service does not wait for that. Before each self-test -
the one at its start, and the one that command asks for, which
interrupts nobody - it has Windows load all of them into its own
session, and says so:

```
[INFO] fonts: 356 font files are installed for all users of this server; the workers can use them
```

(A build before 0.2.450 does not do this: there, restart the server.)
Files the list names and Windows does not load - gone, or not a font - are
counted at the end of that line, the first five by name. The fonts of
the server's own directory need none of this.

**Which fonts a worker has: `logs\fonts.txt`.** "Is the font there?" is
a question with more than one answer on a server, and the only one that
counts is the worker's. At every self-test the worker that converts the
first test document writes its fonts down; the service keeps the lists
as `logs\fonts.txt` in the data directory and says how many there are:

```
[INFO] fonts: LibreOffice has 412 fonts in a worker, and Windows offers the worker 398 font families; their names are in C:\ProgramData\Systime\Open Office Online Server\logs\fonts.txt
```

The file has two lists, a name per line. The first is what LibreOffice
has: the names by which a document gets a font. The second is what
Windows offers the worker's process, asked without LibreOffice. A font
in neither is not there for a worker, whatever a program shows that an
administrator starts. A font in the second and not in the first is one
LibreOffice leaves out - it does not use every kind of font Windows has.

**A font has several names**, and a document may use any of them. Those
of one font file, as an example:

| | | where it is seen |
|---|---|---|
| the family's name | `Adelboden-Bold` | in a Word document, in LibreOffice, in `fonts.txt` |
| the full name | `Adelboden Bold` | in *Settings > Fonts* of Windows |
| the PostScript name | `AdelbodenBold` | in a PDF |

LibreOffice looks a font up without regard to upper and lower case,
blanks and hyphens: a document that asks for any of these three gets the
font (tried with LibreOffice 24.2). A font a document embeds goes by the
name the document has for it, whatever names are in the font.

**A font under another name: `FontAliases`.** Where the document's name
and the server's font really differ - the typeface in the cut of another
foundry, a font that is to stand in for one the server does not have -
an administrator says which font to draw with:

```
wopisvc install --font-aliases="Helvetica=Arial; Univers 55=Arial"
wopisvc start
```

`From=To`, separated by semicolons; the names as `fonts.txt` and the log
line have them, compared the way LibreOffice compares font names. The
service gives the pairs to every worker as LibreOffice's own font
replacement table, and says at each start which it took:

```
[INFO] fonts: 2 font names are drawn with other fonts (FontAliases): "Helvetica" with "Arial", "Univers 55" with "Arial"
```

A pair applies always - also when the server has a font of the first
name, and when the document embeds one - and once: `A=B; B=C` draws A
with B. A font that has such a pair, with a second font that is there,
is not reported as missing. The first 32 pairs count, a name can have 100
bytes. (The same pairs are written to the font substitutes of Windows by
`install`, as before; it is LibreOffice's table that the documents are
drawn by.)

**An embedded font can be among the missing.** LibreOffice opens a
document as one to be edited, and uses an embedded font only if the
font's own licence bits allow that (*editable* or *installable*); Word
also embeds fonts that allow *preview and print* only, and LibreOffice
leaves those aside. The server needs such a font like one that is not
embedded at all.

**What the browser gets** is a PDF, and LibreOffice puts into it the
characters it drew of every font - whether the font was embedded in the
document, installed in Windows or taken from the server's directory, and
whatever the font's licence bits say about embedding (seen with
LibreOffice 24.2). Whether a font's licence allows that for the readers
of this server is to be settled before the font is put on it.

**A font the server does not get.** LibreOffice chooses what to draw with
instead. For fonts of Microsoft Office that a server lacks it takes fonts
of the same widths that come with LibreOffice (Carlito for Calibri,
Caladea for Cambria), so that the lines break where they did. For any
other font, `FontAliases` names the font to take instead.

### Fonts for the pages of OneNote

A document of Word, Excel or PowerPoint is drawn on the server, by
LibreOffice. A OneNote page is drawn by the reader's browser, with the
fonts of the reader's machine - a text in a font that machine lacks is
shown in another one. From 1.0.1760 the server gives the pages of a
OneNote view its own fonts, the way a web page gives its own: a
stylesheet of the view declares each (`@font-face`), and the browser
fetches the ones a page uses and its machine does not have.

**A font the reader has is never replaced (from 1.0.1780).** A rule of
the server declares a font under a name of its own - the family's name
and ` @face` -, and a page names the family first and that name after
it (and after the two, from 1.0.1820, the families the name begins with:
see below):

```
font-family:'Times New Roman','Times New Roman @face','Times New','Times'
```

The browser takes the first it has. On a machine that has Times New
Roman that is the machine's own font, drawn exactly as if this server
gave no fonts at all, and nothing is fetched; on a machine without it,
what the rule says. 1.0.1760 did this differently, and wrongly: it
declared a copy under the family's own name, with the installed font
first in its rule (`local()`). But a rule under the name of an installed
family does not add to that family - it takes its place, and what the
server had declared of the family was then all the browser drew with. A
family of which the server gave one face of four was drawn with that
face throughout; a font of many weights (Bahnschrift, Segoe UI Variable)
had one, and its bold was a thickened regular. Readers who had the fonts
complete saw them drawn wrongly. That cannot happen now: no rule
declares a font under its family's name.

**A font the reader has is found (from 1.0.1810).** Until 1.0.1800 a text
could be in a font that is installed on the reader's machine - OneNote
for Windows draws it, on the same machine - and the page showed it in
Times New Roman. The fonts seen were *Adelboden-Black* and a Linotype
font, neither of them sent by the server. The reason is not in this
server, and it took a rule of this server to get around it:

- OneNote names a font by its family as Windows' older text interface
  (GDI) lists it - the name in OneNote's font box, and the name in the
  file.
- The browsers on Windows do not ask GDI. They ask DirectWrite, and
  DirectWrite sorts the installed fonts into families of its own: it
  takes words of weight and width out of a family's name and files the
  font under what is left. "Gill Sans Ultra Bold", a family to GDI and to
  OneNote, is the weight 900 of "Gill Sans" there; "Franklin Gothic
  Medium" is in "Franklin Gothic". Asked for
  `font-family:'Gill Sans Ultra Bold'`, a browser finds no such family.
  Chromium knows a dozen such endings by itself (a blank and "Light",
  "Semibold", "Black", "Condensed" ...) and nothing else: not a hyphen
  ("Adelboden-Black"), not a foundry's short forms ("Blk", "Cn", "Md").
- What a browser does find an installed font by, whatever family it is
  filed under, is the font's **full name** or its **PostScript name** -
  in the source of a rule: `src:local("...")`.

So the second name of every font, `'... @face'`, is now always declared,
and its rule begins with the installed font:

| The font | Who declares `'Name @face'` | The rule |
|---|---|---|
| the server has it and may give it | the server's stylesheet (`onefonts.css`) | `src:local("full name"),local("PostScript name"),url(f<n>.woff2)` - the reader's own font where the machine has it, the server's copy where not |
| the server has it and may **not** give it (its maker allows no embedding), or cannot (over a limit) | the server's stylesheet | `src:local("full name"),local("PostScript name")` - the font is **named**: a reader who has it installed sees it, and no byte of it leaves the server |
| the server does not have it | the page that uses it | `src:local("Name"),local("Name Regular"),...` - a guess from the one thing the page knows, the name, written each way a font's names are written |

The two names of the first two rows are read from the font's own file
(its name table, entries 4 and 6), so they are exact, for each weight and
style of the family.

The guess of the third row rests on how fonts are named. A font has its
words three times, each written its own way - these are the names in two
font files of the kind that was not found:

| | Family (what OneNote stores) | Full name | PostScript name |
|---|---|---|---|
| a font made with a converter | `Adelboden-Bold` | `Adelboden Bold` | `AdelbodenBold` |
| a foundry's font | `Linotype Univers 420 Condensed` | `Linotype Univers 420 Condensed` | `LinotypeUnivers-420Cn` |

So the page offers the family's name the ways the other two are written
(`webfont.c`, `webfont_spellings`): as it is; with " Regular"; and, for a
name of more than one word, with its words apart by blanks, together
with a hyphen before the second, the third ... word in turn, and
together. For `Adelboden-Black` that is

```
src:local("Adelboden-Black"),local("Adelboden-Black Regular"),local("Adelboden Black"),local("AdelbodenBlack")
```

of which the third and the fourth are the font (1.0.1810 offered the
first two and found nothing; 1.0.1820). The guess declares one font, the
regular one of the family: bold and italic text of such a family is
drawn from it, thickened and slanted by the browser, as Windows itself
draws a family that has no bold of its own. For a family the server has,
bold and italic are the font's own. What no spelling finds is a font
whose other names have other words than its family's - a foundry's short
form in the one and the word in the other ("CnLight", "Light
Condensed"), a number left away.

The page's rule is written by the server, where it puts a section's page
together (`app.c`, `one_place`): the worker, which makes the page from the
file, marks each font the texts name, and the server writes the guess in
the mark's place **only if its own stylesheet has no rule for that
family**. Never both. A browser chooses among the rules of a family by
weight and style first and does not try another rule of the family when
the one it chose finds no font; a guess, which is for the regular weight,
would be chosen before the server's rule for a family whose only font is
of weight 900, find nothing on a machine without the font, and the
server's copy would never be asked for (tried in Chromium).

Until 1.0.1800 the second name was the family's and ` @server`, it stood
for the server's copy alone, and it was written for every font - also for
one the server did not give, where no rule declared it and it named
nothing. Such a font was drawn only if the browser knew it by its
family's name.

**A font nobody has: a font of its family (from 1.0.1820).** After the two
names a page names the families the font's name begins with, the longest
first - for `Linotype Univers 320 CnLight`:
`'Linotype Univers 320','Linotype Univers','Linotype'` (`onehtml.c`,
`font_kin`). A browser takes the first family the machine has. That is
what OneNote for Windows does with a font that is not installed, and the
case that showed it: a text in *Linotype Univers 320 CnLight* on a
machine that has the 420, the 620 and the 720 of Linotype Univers and
not the 320. OneNote draws it with the 420 Condensed, which looks like
the font that was meant; the page drew it in Times New Roman, and no
name could have found a font that is not there. Now the page draws it
with the 420 as well. On Windows the same names also reach the family a
font is filed under that *is* installed and that no spelling found - the
name without its words of weight and width; which font of that family
is drawn with goes by the text's weight then, not by those words.

What this does not do: if neither the font nor a font of its family is on
the reader's machine and the server has no copy to give, the text is
drawn in another font, as before - the remedy is the font in the
server's font directory (a font whose maker allows embedding is then
given to every reader, and any font is named exactly), or the font
installed on the readers' machines. A font of the family is not the
font: it may be another weight or width than the one that was meant.
Last, a family in parts:
where the server has a family's bold and may not give it, and a reader
has only the family's regular font installed, bold text of that family
is drawn in another font on that machine - the browser chooses the rule
of the bold font, finds none, and does not go back to the regular one.

**How it is done is a matter of security, and the three rules below are
there for that reason and for no other.**

1. **No file of the system is ever served.** Not from `C:\Windows\Fonts`,
   not from `System32` or anything below the Windows directory, not from
   LibreOffice's directories, not from `FontsDir`. The service *reads*
   the font files there, once, at its start. What a browser is sent is a
   file the service *wrote*: a WOFF2 file with the tables of one font,
   made from a font file whose every table was found to lie inside it
   (`src/common/webfont.c`). No address of this server leads to a path of
   the system: a request names a font by a number
   (`GET /oo/s/<session>/f<n>.woff2`), and the file read for it is
   `<n>.woff2` in the one directory below - a name the service made, with
   no part of the request and no part of the font's path in it.

2. **The copies are made anew at every start of the service; nothing is
   kept from one run to the next.** At every start the directory of the
   copies is removed with everything in it and made again, and every copy
   is written again from the font files; when the service stops, the
   directory is removed. There is no cache that is found "still good" by
   a name, a size or a date. A cache is a source of errors, and here it
   would be a source of worse: files that lay in a directory while the
   service did not run, served on its word. The price is the time of the
   scan at every start (the service answers meanwhile; the pages get the
   fonts when it is done) and the disk space of the copies while the
   service runs - both are in the log line below.

3. **The directory of the copies is closed to everybody but the server.**
   It is `webfonts` below the data directory
   (`C:\ProgramData\Systime\Open Office Online Server\webfonts`). The
   service does not take a directory that is there: it removes what is
   there - a link in its place is removed, not followed - and creates the
   directory, in one call, with an access control list of its own:

   ```
   D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;OW)
   ```

   SYSTEM, the Administrators and the owner - the service's own account,
   which makes it - and nobody else; protected (`P`), so nothing is
   inherited from the directory above, whatever that lets in; inherited
   by every file inside. A worker - a sandboxed LibreOffice - is not let
   in by it. Where the directory cannot be made new and closed, no font
   is given at all. `icacls` shows the three entries and none marked
   `(I)`:

   ```
   icacls "C:\ProgramData\Systime\Open Office Online Server\webfonts"
   ```

   And the service does not take the directory on trust afterwards. It
   never writes into a file that exists there; for every copy it keeps
   the length and a sum of what it wrote, in its own memory; and when a
   font is asked for, the file is opened only if it is a plain file with
   one name - no link, no second hard link -, read, and sent only if it
   has that length and that sum. A copy that anything has changed is not
   sent, and the log says so:

   ```
   [ERROR] web fonts: a copy is not the file that was written at the start and is not sent: C:\ProgramData\...\webfonts\17.woff2
   ```

The stylesheet and the fonts are answered to the session of a OneNote
view - reading or editing - and to nothing else: their addresses have
the session's secret in them. No browser and no proxy keeps them
(`Cache-Control: no-store`, from 1.0.1790): which copy a number means is
decided anew at every start of the service, and a stylesheet or a font
kept from an earlier start would be another font's. A page fetches a
font once and draws with it as long as it is open; a page opened later
asks again.
A font is answered with `Access-Control-Allow-Origin: *`: browsers fetch
fonts as requests across origins, and the page of a view that reads is a
sandbox without an origin of its own. That opens nothing to anyone who
does not have the session's address. The page may load fonts from this
server and from nowhere else (`font-src 'self'` in its policy).

**Which fonts.** The font files the workers have, in this order: the
server's own directory (`fonts` below the data directory, or `FontsDir`),
the fonts LibreOffice brings along (`share\fonts\truetype` beside its
`program`), and the fonts Windows has installed for all users (the files
the service loads into its session before a self-test). Of a family's
weight and style the first one found is given. The order is also the
order of what readers' machines lack: if a limit leaves fonts out, it
leaves out the ones of Windows, which most readers have.

- **Only fonts whose makers allow embedding, wherever they are from**
  (from 1.0.1790). Every font says what may be done with it (the
  embedding permission, `fsType` of its `OS/2` table). A font that says
  *installable*, *editable* or *preview and print* allows embedding and
  is given. One that says *restricted*, or of which *only bitmaps* may be
  embedded, does not, and stays on the server - also when it lies in the
  server's own directory. No setting changes that. (1.0.1760 also kept
  back the fonts for *preview and print*, which bought fonts often are;
  1.0.1780 gave every font of the own directory whatever its maker
  said. Neither was right.) A font given for *preview and print* is
  counted in the log line and marked in `logs\webfonts.txt`: its maker
  allows it to be shown and printed with, and the page that edits a
  notebook shows a text in it too.
- **A font that is not given is named** (from 1.0.1810; see above): where
  its maker allows no embedding, where a limit left it out, or where its
  copy could not be written, the stylesheet has a rule with the font's
  full name and PostScript name and no copy. Once for a family's weight
  and style, and at most 2048 of them. What such a rule tells is what a
  page in that font says anyway - the family, and that there is a font of
  that weight and style -, and the two names; nothing of the server's
  files or paths.
- A font of symbols (Wingdings) is given like any other (from 1.0.1780):
  a browser draws a text in it as Windows does, each letter as the symbol
  at its place.
- A font that can be drawn in many weights or widths (a variable font) is
  declared with its ranges, so that a bold text is drawn with the font's
  own bold. Not declared: the single weights and widths of such a font
  that Windows lists as families of their own ("Bahnschrift Light
  Condensed") - a text in one of those is drawn by a machine that has
  the font and in another font by one that has not.
- Not given: a font whose family has a name a OneNote page cannot carry
  (other than 1 to 31 letters, digits, spaces, hyphens and underscores),
  a damaged file, a font file longer than 64 MB, and more than 2048 fonts
  or 1024 MB of copies.

The log says at every start what came of it, and where the copies are:

```
[INFO] web fonts: 431 fonts of 361 font files are given to the pages of OneNote views, as copies in C:\ProgramData\Systime\Open Office Online Server\webfonts (402 MB), 12 of them fonts whose makers allow embedding for preview and print only; not given: 9 whose makers allow no embedding (restricted, or bitmaps only), 21 that are damaged, have no outlines or have a name a page cannot carry, 9 that were there already; 9 of the fonts that are not given are named to the browsers, which draw with the font of a reader who has it installed; what became of each font is in C:\ProgramData\Systime\Open Office Online Server\logs\webfonts.txt
```

**`logs\webfonts.txt` answers "why is my font not there?"** It is
written at every start and has a line for every font the service looked
at: the number of its copy or why it has none - and, for a font that is
not given, whether it is *named* -, the family, the weight, and the
file.

```
f0	Systime Sans	400	C:\ProgramData\Systime\Open Office Online Server\fonts\SystimeSans-Regular.otf
f1 (its maker allows embedding for preview and print)	Frutiger LT Std 45 Light	300	C:\ProgramData\...\fonts\FrutigerLTStd-Light.otf
not given: no font the pages can have (damaged, without outlines, or with a family name that is not 1 to 31 letters, digits, spaces, hyphens and underscores)	-	-	C:\ProgramData\...\fonts\Old&New.ttf
not given: this family's weight and style is given from another file	Arial	400	C:\Windows\Fonts\arial.ttf
not given: its maker allows no embedding (restricted, or bitmaps only) - named: a reader who has it installed sees it	Some Font	400	C:\ProgramData\...\fonts\SomeFont.ttf
```

A font installed later is given from the next start of the service on -
there is, on purpose, no way to add one to a running service's copies.

**What a browser does with it.** Nothing, as long as it knows the fonts of
a page by their families' names. Where it does not, it looks for the
font on the reader's machine by the names a rule gives it, and draws
with that; a copy is fetched when a page first shows a text in a font
the machine does not have at all, and the text is shown in another font
until it has come. The font box of the page that edits lists the families the
server gives
([The font box](#editing-pages-the-ribbon-outlines-pictures)). A browser
from before web fonts in this form (Internet Explorer 11) is given none
and shows what its machine has.

**The copies are WOFF2 files that are not compressed.** A WOFF2 file
holds a font's tables in a Brotli stream. The tree has no Brotli
compressor, and none was taken into the service for this: the stream is
written as *stored* blocks, which every reader of WOFF2 reads. A copy is
as large as the font it was made from. The digital signature of a font
file is left out of the copy, which it would not match.

**Turning it off.** `OneNoteWebFonts` = 0 (a DWORD beside the other
settings, written with 1 by the setup) and a restart: no copies are made,
no directory, no stylesheet, no font; the pages show what the reader's
machine has - each page declares its fonts by their names itself, the
guess above, since there is no stylesheet that could know them better -,
and the font box lists of the server's fonts those the browser finds
there. Without `EnableOneNote` nothing of this runs.

**How it is tested.** The reader of font files and the writer of the copies
are tested on fonts made for it and on damaged ones (`make
check-webfont`, the unit tests), and every copy is read back by another
program's reader of WOFF2 (fontTools, with the Brotli library). The whole
path runs in `test/e2e.py` (`webfonts_checks`) on Linux: the copies, the
stylesheet, `logs/webfonts.txt`, the rule of embedding for the fonts of
every source, a font by its number and nothing by anything else, a
changed copy refused, the setting, and in Chromium: a text in a font no machine has drawn with the server's
copy, a text in a font the machine has drawn with the machine's own -
the very pictures a page without the server's stylesheet draws - and its
copy never asked for, the bold of a font of many weights drawn by the
font. For 1.0.1810 (`webfonts_reader_checks`) two Chromiums read the
same pages, one whose machine has two fonts filed under families that
are not the names the pages use - which is what a font looks like to a
browser on Windows when DirectWrite has filed it elsewhere - and one
without them: a font the server has never seen is drawn with the
reader's own through the page's guess, a font the server has and may
not give through the stylesheet's rule (by a full name that is not its
family's, which only the server knows), neither is asked for as a copy,
the browser without the fonts draws as if there were no rule, and a
font the server gives in a weight that is not the regular one has no
guess beside its rule and is drawn with the copy. For 1.0.1820 the
reader's fonts have their names as the two fonts that were not found
have them - the full name with a blank where the family's has a hyphen -
and a third case: a font nobody has, of a family the reader has another
font of, drawn with that one. That DirectWrite files fonts as said,
and that a rule's `local()` finds them there by full name and
PostScript name, is what Chromium's and Mozilla's own sources and bug
reports say, and what Chromium does on Linux as well: a font named by
its full name is not found by `font-family` there either, and is found
by `local()`. For
1.0.1820 the project's owner ran a page of tests in Chromium on the
Windows machine in question: `local("Adelboden Black")` and
`local("AdelbodenBlack")` find the font there, the family "Linotype
Univers" is found and "Linotype Univers 320 CnLight" by no spelling -
the machine does not have that font. The server's pages themselves were
then shown on the Windows farm: with 1.0.1830 the project's owner saw
both test texts drawn right in Edge, Adelboden Black and Linotype
Univers 320 CnLight ([Release 1](#release-1)). For 1.0.1780 a server
was also given every font file of the test machine (183 files, 184
fonts), and each family was drawn in Chromium
four ways - regular, bold, italic, bold italic - with the server's
stylesheet and without it: 296 pictures, none different (with the rules
of 1.0.1760: 40 different, and 121 when a limit had left fonts out). What
runs only on Windows is tested on the owner's Windows farm with every
sprint ([On Windows, with SharePoint](#on-windows-with-sharepoint)):
the list of the installed fonts, the fonts of `C:\Windows\Fonts` (each
has a second name in Windows' component store, which is why they are
read by a rule of their own, `plat_read_font`), and the access control
list of the directory.

## When something does not work

**Which build is it?** Before anything else. `wopisvc status` begins with
`program: Open Office Online Server <version> (<commit>)`, and the footer
of the start page shows the version. A fault that a later build has
repaired is still there if the later build never arrived: a package
without numbers of its own "installs" without replacing anything (see
[Version numbers](#version-numbers)). If the service ended with an
*Application Error*, that entry of the event log identifies the program
that crashed: `version:` is its file version, and `time stamp:` the moment
it was linked - seconds since 1970, written in hexadecimal.

**The self-test.** `wopisvc selftest` (and every service start) answers
two questions on the server itself:

- *Does a conversion work here?* The service converts four built-in
  one-page documents the way it converts a user's: job directory,
  LibreOffice profile, worker in the sandbox. On the first server every
  spreadsheet and every presentation ran into the time limit while the
  test, then a text only, said that LibreOffice converts; so there is a
  document for each kind, and they are chosen to tell apart what can
  fail apart:

  | | what it is | if it is the first that does not convert |
  |---|---|---|
  | the test document | a text (Rich Text), through Writer | LibreOffice does not run here |
  | the test spreadsheet | a sheet in a format Calc reads by itself (SYLK) | Writer runs, Calc does not |
  | the test Excel workbook | an `.xlsx` with what Excel puts into one | Calc runs; it is the import of Office's formats |
  | the test PowerPoint presentation | a `.pptx` with a slide, a layout, a master and a theme | Impress, or its part of that import |

  The test stops at the first document that does not convert and says
  which (`LibreOffice converted the test document in ... ms and the test
  spreadsheet in ... ms, but not the test Excel workbook: ...`). For that
  document it tries again without the sandbox restrictions, then with
  each of them alone, then with two of them where that is still open. It
  reports what every try did, for one that failed why, and which
  restrictions can stay switched on - or that the sandbox is not the
  cause, with the worker's own words (see below).
- *Is the worker cut off from the network?* Windows Firewall on for the
  active network profile, local rules in effect, the rule of this product
  present and for the worker in use. Where Group Policy makes local rules
  ineffective the answer is "could not be verified": the policy then has
  to contain the block itself.

The result is in the event log, in the log, and in
`logs\selftest.txt`. The command needs the service running - only the
service has its account, its integrity level and its sandbox. Before
each test the service takes in the fonts that have been installed for all
users since Windows started, and the test's first worker writes down
which fonts it has ([Fonts](#fonts)); what the command prints begins with
the lines about fonts - how many Windows has for all users, how many
files the server's own directory holds, which names `FontAliases`
replaces, how many fonts a worker ended up with - and ends, where that
is so, with the fonts that are installed only for the user who runs it.

**Is it healthy? - for a monitor or a load balancer.** Two addresses,
both answered without a session and without the host:

| | says `OK` (HTTP 200) | otherwise |
|---|---|---|
| `/hosting/health` | while the service answers | no answer |
| `/hosting/heartbeats.ashx` | while the service answers, is not stopping, and its last self-test did not fail | HTTP 503 and `UNHEALTHY: the self-test failed` or `UNHEALTHY: the service is stopping` |

The first asks whether the service is there, the second whether it also
does its work: LibreOffice converted a text, a spreadsheet, an Excel
workbook and a PowerPoint presentation in its sandbox the last time it
was asked to, which is at every start and with `wopisvc selftest`. Until the first test after a start has finished the
answer is `OK` - nothing is known to be wrong. The body of
`/hosting/heartbeats.ashx` is the two letters and nothing after them (of
`/hosting/health` `OK` and a line feed), as `text/plain`, with
`Cache-Control: no-store`; the path is taken in any spelling of upper and
lower case. The answers of a server that is not healthy do not contain
`OK`, for a monitor that only looks for the letters. A server on which
text documents convert and spreadsheets do not is not healthy by this
measure: choose `/hosting/health` where a probe must not take such a
server out of service.

A probe that is told `OK` leaves no line in the log (a monitor asks every
few seconds); one that is told anything else does.

**Who asked - behind a reverse proxy.** Every request has a line in the
log that begins with the address it came from. Behind a reverse proxy that
is the proxy's address, every time; a proxy says in `X-Forwarded-For` whom
it is working for, and the line then begins with that, followed by `via`
and the address the request came from:

```
INFO  192.0.2.10 GET / 200 0 ms                                   no proxy, or one that does not say
INFO  203.0.113.7 via 192.0.2.10 GET / 200 0 ms                   the proxy at 192.0.2.10, for 203.0.113.7
INFO  203.0.113.7, 198.51.100.2 via 192.0.2.10 GET / 200 0 ms     two proxies on the way
INFO  ? via 192.0.2.10 GET / 200 0 ms                             the header is there, and is not a list of addresses
```

The header may hold one address or several, IPv4 or IPv6, with or without
a port (`203.0.113.7:4711`, `[2001:db8::7]:4711`), in one line or in
several lines of that name, which are read as one list; ports and brackets
are left out, and of more than four addresses the last four are shown
after `...,` - those are the ones the nearest proxies wrote. Anything that is not
an address makes the whole header a `?`: its text goes into the log, so
nothing else is let through.

Only what stands after `via` is known to the server. What stands before it
is what the request says, and is true only if every request has to pass
the proxy and the proxy writes the header itself - in nginx:

```
proxy_set_header X-Forwarded-For $remote_addr;                # the proxy's own word, and nothing else
proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;  # what the request brought along, then the proxy's word
```

With the second form the last address is the proxy's word and the ones
before it are the client's. The server shows the header and decides
nothing by it.

**An error page has a reference.** Every page that reports a failure ends
with *Reference for the administrator* and an id. The log line of that
failure ends with the same `[ref ...]`, and so does the request line. For a
WOPI document it is also the `X-WOPI-CorrelationId` the server sent: in
SharePoint, search the ULS log for it to find the host's side of the same
request.

**A document is shown in other fonts than it was written in.** Its line
in the log names the fonts LibreOffice did not find, `logs\fonts.txt`
lists the fonts a worker has, and [Fonts](#fonts) says how the server
gets one - in short: copy the font file into `fonts` in the data
directory; or install it *for all users*, and then `wopisvc selftest`.

**What the log says about a failed call to the host.**

```
[WARN] CheckFileInfo failed: unexpected status (HTTP 500 from https://sp.contoso.com); host says: ...; answered by SP-WFE-2; SharePoint correlation 0f3e2ba1-... [ref 6f1c...]
[WARN] CheckFileInfo failed: TLS certificate of the remote host not trusted (Windows error 12175) (no answer from https://sp.contoso.com) [ref ...]
```

`host says` is the host's `X-WOPI-ServerError`, `answered by` its
`X-WOPI-MachineName`, `SharePoint correlation` its `SPRequestGuid` (from
0.30.570 on): the id SharePoint files its own log entries under. The
reason behind SharePoint's short words is in its ULS log, found with
`Get-SPLogEvent -StartTime <time> | ? Correlation -eq <id>` or the ULS
Viewer. (The `[ref ...]` is this server's id, sent to the host as
`X-WOPI-CorrelationId`.) The page tells the kinds apart as well: *Document
library unavailable* (no connection, or no trusted certificate),
*Document library error* (the host answered with an error status, or with
something that is not CheckFileInfo), *Access denied* (401, 403).

**`host says: Verifying signature failed`** is SharePoint's answer when it
cannot verify the signature of this server's request. SharePoint keeps the
public key it read when the binding was made; after the server was set up
on another computer (or `rotate-proof-keys` ran twice) that key is no
longer the right one. On a SharePoint server: `Update-SPWOPIProofKey
-ServerName oos.contoso.com`. The log line itself says so, and what was
signed - see
[docs/HOSTS.md](docs/HOSTS.md#verifying-signature-failed) for the case
that the cmdlet does not help.

**What the log says about a failed conversion.**

```
[WARN] conversion failed: worker exit code 14: LibreOffice could not load the document; the worker says: document not loaded: ...; LibreOffice: {"ProductName": "LibreOffice", "ProductVersion": "24.2", ...} after 412 ms [ref ...]
[WARN] conversion failed: worker exit code 0xc0000142: a DLL failed to initialise - often the process may not use the window station or desktop after 31 ms [ref ...]
```

The exit code comes with its meaning - the worker's own codes (10 to 16)
and the Windows codes a process ends with when it cannot start or
crashes - followed by what LibreOffice itself reported. A successful
document leaves one line with its type, size and the time the download and
the conversion took.

**What the log says about a conversion that ran into the time limit.**
The service ends a worker that does not come back within
`ConversionTimeoutSec`. Such a worker cannot say why - so it has written
down, while it ran, each step as it began it, and the line has that:

```
[WARN] conversion timed out: Budget.xlsx after 120219 ms; the worker says: loading the document, begun 2094 ms after its start; before that: library loaded in 94 ms, LibreOffice started in 2000 ms; after 30 s in this step: worker's thread in win32u!NtUserMsgWaitForMultipleObjectsEx+0x14 < USER32+0x2112d < lokworker+0x3c41 < lokworker+0x5a12 < KERNEL32 < ntdll; LibreOffice's main loop in ntdll!NtWaitForSingleObject+0x14 < KERNELBASE!WaitForSingleObjectEx+0x8e < winspool+0x1f2c < mergedlo+0x2e36e21 < sclo+0x1a2b3c < ... < lokworker < USER32 < vclplug_winlo < mergedlo < sal3 < ...; 8 other threads in ntdll < KERNEL32 < ntdll; 1 in win32u < gdiplus < KERNEL32 < ntdll; no window is shown; not shown: SALFRAME "Budget.xlsx - LibreOffice Calc"; after 90 s in this step: both threads where they were; 8 other threads in ntdll < KERNEL32 < ntdll; 1 in win32u < gdiplus < KERNEL32 < ntdll; no window is shown; not shown: SALFRAME "Budget.xlsx - LibreOffice Calc" [ref ...]
```

- *The step*: `loading LibreOffice's library`, `starting LibreOffice`,
  `loading the document` or `writing the PDF`, when it began, and how
  long the steps before it took. A server on which every document needs
  most of the time limit for `starting LibreOffice` has another problem
  than one on which a single document hangs in `writing the PDF`.
- *Where its threads were* (Windows), 30 seconds into that step and once
  more after 90. Two threads with the chain of calls they are in,
  innermost first: `worker's thread` is the one that asked LibreOffice
  for something and waits, `LibreOffice's main loop` the one that does
  it (see below). A place in the chain is
  *module*`!`*function*`+`*offset* where the function can be named with
  certainty from the module itself (the functions it exports, checked
  against where the function begins), and *module*`+`*address*
  otherwise - an address that the symbol files of that LibreOffice or
  Windows resolve. After twenty-two places the rest of the chain is
  given as the modules it passes through. The other threads are counted
  by the modules they pass through. A thread that waits for a printer,
  for another process or for a lock shows it here (`winspool`, `rpcrt4`,
  `combase`, ...). `both threads where they were` at the second look
  means that nothing has moved in a minute.
- *Which windows it has* (Windows): the ones that are shown, with their
  classes and titles - a dialog that waits for an answer on a desktop
  nobody sees is the classic way for a program to hang in a service, and
  its title and texts are in the line (`windows shown: #32770 "..."
  ("..." / "OK")`) - and, after `not shown:`, the ones that have a title
  and are not shown: the frame of the document, and whatever LibreOffice
  has built and was about to show.

All of it is text from the sandboxed worker and treated as such: read
after the worker has ended, cut, with control characters replaced, written
to the log and shown to no user. Send the line when you report a
time-out - it is what a fix is made from. The first such line was: it
showed why no spreadsheet converted on the first Windows server, which
is the next paragraph.

**Where the worker has LibreOffice do its work** (Windows). LibreOfficeKit
starts LibreOffice's main loop in a thread of its own and lets its user
call from any other. On Windows that goes wrong as soon as such a call
touches a window: a window belongs to the thread that made it, which is
the main loop's, and another thread that moves or shows it has to wait
until the owner takes delivery of the request. The owner does that while
it waits for messages - and LibreOffice makes sure that it also does it
while it waits for LibreOffice's one big lock, the SolarMutex, but by a
wait of COM's that takes such deliveries only in a thread that is in a
single-threaded apartment. The main thread of the desktop program is.
The one LibreOfficeKit starts is not. So a calling thread that holds the lock -
it does for as long as a document loads - and then touches a window
waits for the main loop, which waits for the lock. Writer got by. Calc
shows a window while it sets up its view, and Impress does the like:
every spreadsheet and every presentation hung, with these two threads
where the time-out line of 0.2.440 showed them, `SetWindowPos` in one and
`CoWaitForMultipleHandles` over a plain `WaitForMultipleObjectsEx` in the
other.

The worker therefore has LibreOffice's main thread make every call:
loading, exporting, and each request of an edit session. That is the
arrangement of the desktop program, where the main thread opens the
documents - the windows are the caller's own, and nobody waits across
threads for one. It gets a call there by a message to the window
LibreOffice keeps for exactly that purpose (class `SALCOMWND`), in front
of whose procedure it puts one of its own; the call is made when the
main loop comes to the message. If that window cannot be found or
taken, the calls are made as before, and a time-out line says so
(`the calls are made by the worker's thread, because ...`).

The window is searched for among the top-level windows of its class on
the desktop, which every worker's LibreOffice has one of. On Windows
Server 2025, right after the service had started - the self-test's
workers and the warm workers starting LibreOffice side by side on a new
desktop - a worker found none of its own: its spreadsheet hung as the
first server's did, while the same test a few minutes later, and every
edit session, found it. LibreOffice creates the window before
LibreOfficeKit returns, so it was there. A search goes from one window
of the class to the next in the desktop's order, and can miss one while
the windows change under it: one it goes on from that goes away ends it.
Which of that it was is not known yet. From 1.0.1440
the worker searches up to 20 times, 100 ms apart, until it finds its
window (`loop_call.h`, `loop_take`), and a time-out line where none was
found says how the searches went and what the desktop has at that moment
(`searched 20 times when LibreOffice had started; the last search passed
6 windows of the class of other workers; 2 searches were cut short by a
window that went away; now the desktop has 7 windows of the class, one of
them this process's`) - a window there then and not found, or a window
that was not there.

The worker is also linked with the stack LibreOffice links its own
program with (10 MB instead of the linker's 1 MB): LibreOffice's main
thread gets the size the program names, and it is now the thread that
does the work.

Text that comes from outside - file names, what a host says - is written
to the log with control characters replaced by `?`, cut after 8192 bytes:
it cannot add lines of its own.

## Start page and Online Viewers

`https://oos.contoso.com/` shows the start page, **Open Office Online
Server** (also at `/op/generate.aspx`, as with Office Online Server). It
builds links that open a document by its address – a web address or a file
share path – and the code to embed it in an intranet page:

```
https://oos.contoso.com/op/view.aspx?src=%5C%5Cfs01%5Cpublic%5CPlan.docx
<iframe src="https://oos.contoso.com/op/embed.aspx?src=..." width="476px" height="288px" ...>
```

These are the URLs of Office Online Server's Online Viewers, so existing
links keep working. The feature is **off** until the hosts documents may
come from are listed (the start page then says so):

```
wopisvc install --viewer-hosts=intranet.contoso.com,fs01.contoso.com
wopisvc start
```

(Commas, not semicolons: PowerShell ends a command at `;`.
`--viewer-hosts=none` turns the viewers off again; `wopisvc start`
restarts the service.)

- **Web servers:** the document is fetched anonymously over https (http
  only with `--viewer-http=1`), no redirects. It must be readable without
  signing in.
- **File shares** (`\\fs01.contoso.com\public\Plan.docx`): the service
  reads them as the server's computer account (`CONTOSO\OOS01$`); grant that
  account read access on the share. Needs a domain-joined server.
  *Authenticated Users* and *Domain Computers* include that account: every
  file those groups can read on a listed file server can be opened by
  anybody who can reach the start page. List a file server only if that is
  meant.

  File shares are therefore off unless asked for, and limited on purpose:
  only a file server that `OnlineViewerHosts` names is opened, only by a
  plain UNC path (no WebDAV forms such as `\\host@SSL\`, no device paths,
  no administrative share such as `C$`), only a plain file (a link or other
  reparse point is refused, not followed), and nothing is ever written
  there. `src/win/uncread.c` says why each of these matters: the SMB client
  logs on to the named server with the machine's credentials. A domain in
  the list admits every server under it, file servers included: on a
  server in the domain, list the web servers by their full names to allow
  them and no file share. On a server in a workgroup, as in [Network
  zones](#network-zones), a domain in the list is no problem: no file
  server knows its account, so no share opens for it unless a file server
  lets guests or anonymous users read it. A server in the domain that can
  be reached from outside should list no file server at all.
- Pages that embed a document must be on an allowed WOPI host or a viewer
  host (CSP `frame-ancestors`).

Unlike Office Online Server, which opens any address once
`OpenFromUrlEnabled` is set, this server opens only listed hosts – a server
that fetches arbitrary addresses for anonymous visitors can be pointed at
internal systems, and a file share path makes Windows log on to the named
server with the machine's credentials.

The viewer addresses need no sign-in, so anybody who reaches the server can
make it download and convert a document from a listed host. The server
bounds what that costs - viewer sessions have their own share of
`MaxSessions`, viewer documents half of the places for preparing documents
(see `Threads`) - so that users of the document libraries are served
whatever happens there. It does not limit how often one client asks; if
the server is reachable from outside the intranet, limit the request rate
of `/op/` at the reverse proxy in front of it.

The start page at `/` is registered for the server's own host names only
(ExternalUrl, InternalUrl). An IIS site on the same port keeps the root of
all other names; if the root cannot be registered, the start page is still
at `/op/generate.aspx` and the event log says why.

## How a document is shown

1. The host (e.g. SharePoint) opens our frame with a form POST to
   `/oo/view?WOPISrc=…` carrying the user's access token.
2. The server checks WOPISrc against `AllowedHosts` and for the form of a
   WOPI file address (`.../wopi.../files/<id>`), calls **CheckFileInfo**
   on the host (signed with the proof key) and creates a session. The
   browser gets a page with an iframe for `/oo/s/<session>/view.pdf`; the
   session id (256 random bits) is the only thing it holds – the token
   stays on the server.
3. The PDF request fetches the file with **GetFile**, checks that its
   content matches the extension, and has the sandboxed worker convert it
   with LibreOffice. The browser's PDF viewer shows the result. PDFs are
   shown as they are.

Above the document the frame has a bar: the product's logo, the name of
the file, the name the host gives itself, and *Close* where the host
names an address to go back to. It is white, as the head of the start
page is, over a line in the colour of the logo (Pantone 321 C, `#008c95`);
a page that has a message instead of a document has that line and no
bar. The editor and the broadcast frame have the same bar with their
buttons in it. A document that is embedded in another page
(`embed.aspx`, the `embedview` action) has no bar.

The frame page of a view contains no script. Documents whose host forbids
printing, export, download or copying (`DisablePrint`, `DisableExport`,
`RestrictedWebViewOnly`, `ProtectInClient` - rights-managed files, for
instance) are refused, because a browser PDF viewer always offers all of
them. `WebEditingDisabled` opens a document for viewing where the user
could otherwise edit it.

While the server is preparing as many documents as it may at a time, the
frame shows *The server is preparing other documents at the moment* and
asks again by itself after five seconds.

From 0.30.600 on, a text is not shown that way but in the reading view
(next section); the PDF view is what the other formats have, what a text
has where the reading view cannot show it, and what *Print* makes.

## The reading view

A text that is viewed - every format of Word's that the server shows:
`.docx`, `.docm`, `.doc`, `.dotx`, `.dotm`, `.dot`, `.odt` and `.rtf` - is
shown as the editor shows it: the pages on grey, a ribbon above them and a
status bar below, at the width of the window or at 100 %. Nothing in it
can be changed. The ribbon has two tabs: **View** (Copy, Select all,
zoom out, zoom in, 100 %, the width of the page, Print) and **File**
(Print, the product's name and version). The status bar says which page
is in the window (*Page 2 of 7*) and how many words the text has, and has
the zoom. The keys that scroll a page scroll the document (arrows, Page
Up and Down, Home, End, the space bar). No word is underlined as
misspelt: a reader can correct none.

**Copying** (from 0.30.620): text is selected with the mouse - a press and
a drag, a double click for a word, a triple click for a sentence, Shift
and a click to extend - with Shift and the arrows, Home, End, Page Up and
Down (with Ctrl by words and to the ends), or all of it with Ctrl+A or
*Select all*; Ctrl+C or *Copy* puts it on the clipboard as plain text.
Ctrl+C works in every frame; the *Copy* button too where the browser lets
a click copy, and otherwise the bar says to press Ctrl+C. There is no
paste: nothing is changed in a reading view - *Edit in browser* opens the
editor, which pastes.

**Print** - in the bar, in the ribbon, and Ctrl+P - opens the document as
a PDF in a tab of its own; the browser's viewer prints it, or saves it.
The PDF is the one the PDF view shows, made by LibreOffice from the file
in the library. Only Print makes a PDF.

The bar has what the PDF view's bar has: the name of the file, the name
of the library, *Read-only: ...* where an edit was asked for and the
document is not edited here (and why), **Edit in browser** where the user
may edit it ([Editing in the browser](#editing-in-the-browser)), and
*Close*.

How it works: the page's script is the editor's (`web/editor.js`, with
`web/reader.html` below the bar), and the document is shown by a
LibreOffice of the service's (`lokworker`), as for editing - tiles of the
document, painted where the window is. What is different:

- **Nothing reaches LibreOffice but what shows the document and selects
  in it.** The reading view's session has the addresses that load the
  document, its tiles, the poll, where its pages are, the selected text,
  the PDF and close, and one for input that takes what selects and
  nothing else: no character, no click, no command or value that changes
  anything, no paste, no save. Not even the mouse reaches LibreOffice:
  a press on selected text and a move would drag the text elsewhere, a
  click would tick a check box of a form, a drag would shift a picture -
  and the readers of a version share the document. The page tells
  LibreOffice where the selection begins and ends instead
  (LibreOfficeKit's `setTextSelection`), which moves the cursor or an end
  of the selection and does nothing else; a double or triple click is
  the cursor set there and the word or the sentence selected.
- **What is not a page is grey.** LibreOffice paints the pages and leaves
  what lies between and beside them alone. LibreOffice for Windows hands
  that over as black - a text was shown with black bands between its
  pages (0.30.600) - so the worker makes every pixel that is not on a page
  transparent, on either system, and the page draws a thin border around
  the pages instead of LibreOffice's shadow. The editor shows texts the
  same way.
- **All pages, also where LibreOffice lays them out late.** On Windows
  LibreOffice had laid out a page and a half of a longer text when it was
  loaded, and said nothing of the rest to anybody: only those were shown
  (0.30.600). The worker now asks for a text's size at every poll; a size
  that changed is all painted again.
- **No lock and no save.** The document is fetched with GetFile, as for
  the PDF view; nothing is written back, and nobody who edits the
  document meanwhile is kept from it. Whoever reads it sees the version
  they opened.
- **One LibreOffice for the readers of one version.** The readers of the
  same version of the same file (the `Version` CheckFileInfo names) share
  one LibreOffice, each with a view of their own, and whoever opens the
  file after it changed gets one of the new version. Where the host names
  no version, every reader has a LibreOffice of their own. A reader who
  closes the page lets it go; the last one ends it - the log says
  `reading ended: <file>, <minutes> min: ...` with what the page asked
  for - and a page
  that is left open keeps it, as an editor's does, until the session
  expires.
- **At most `ReadingViewDocuments` documents at once** (16; texts and
  presentations together): each is a LibreOffice of some 200 MB. A
  document beyond that is shown as a PDF, and the log says so with its
  name (`reading view not opened, the PDF view is shown: <file>: as many
  documents as ReadingViewDocuments allows are open in the reading view
  already`). In a farm, every server has its own count.
- **The PDF where the text cannot be shown**: when LibreOffice cannot
  open the document - its content is not what its name says, the worker
  fails, the limit is reached - the page turns into the PDF view by
  itself (`/oo/s/<session>/pdfview`), and the log has the reason.

Not in the reading view: a document that is embedded in another page (a
preview: `embed.aspx`, the `embedview` and `interactivepreview` actions),
which stays the PDF; PDFs, which stay the PDF; documents opened by their
address (Online Viewers), which anybody can ask for and which would each
cost a LibreOffice. A document whose host forbids printing or copying is
refused as before. Following links and searching in the reading view are
not there yet.

### Workbooks in the reading view

From 0.30.650 a workbook that is viewed - every format of Excel's the
server shows: `.xlsx`, `.xlsm`, `.xlsb`, `.xls`, `.ods`, `.csv` and the
others of its list - is shown in the reading view as well, as its editor
shows it ([Workbooks](#workbooks)): the grid with the column and row
headers, the cell cursor, the formula bar, the sheets' tabs, the zoom.
Nothing in it can be changed:

- a click goes to a cell, Shift and a click select from the cell the
  selection began at, a drag selects the cells it passes, a header its
  column or row, the corner all cells; the arrow keys, Home, End, Page Up
  and Down move the cell cursor - with Shift they select, with Ctrl they
  go to the end of the data -, Return and Tab move it on;
- the **name box** takes a cell or a range to go to (`B7`, `A1:C4`); the
  **formula bar** shows the content of the cell - the formula, not what
  it comes to - and takes nothing;
- the **tabs** of the sheets that are not hidden: a click shows a sheet,
  as do Ctrl+Page Down and Up; there is no *+*, no renaming, no menu;
- **Copy** (Ctrl+C, and in the ribbon) puts the selected cells on the
  clipboard as text - tabs between the cells, lines between the rows;
  **Select all** (Ctrl+A); **Print** (Ctrl+P, in the bar and the ribbon)
  opens the PDF;
- the status bar has the tabs, the count and the sum of the selected
  numbers, and the zoom.

How: the page is the spreadsheet's (`web/editor.js`) with a part of its
own below the bar (`web/sheetread.html`). The editor clicks the cells it
is given; a reader's page clicks none - LibreOffice moves a selection
that is dragged with the mouse, fills what the corner of the cell cursor
is dragged over, edits a cell that is clicked twice, opens the list of an
AutoFilter. The page finds the cell under the mouse by the headers of the
grid and goes there by its name (`.uno:GoToCell`), a range by the names
of its corners. What the session takes besides: the keys that move the
cell cursor, the two values "where to go" and "which sheet", and the
commands that select all, a column, a row - every other key, click,
value and command is refused (400), and there is no paste and no save.
Each reader has a view of their own - their own cell cursor and sheet -
in the LibreOffice of the version they read, as a text's readers have.
Workbooks count against `ReadingViewDocuments` with texts and
presentations, and are shown by the LibreOffice of
`WorkbookLibreOfficeProgramDir` where that is set; where LibreOffice
draws them black, or cannot open them, the page turns into the PDF view.

### Presentations

From 0.30.640 a presentation that is viewed - every format of
PowerPoint's the server shows: `.pptx`, `.pptm`, `.ppt`, `.ppsx`, `.pps`,
`.potx`, `.odp` and the others of its list - is shown in the reading view
too, a slide at a time, as PowerPoint's reading view shows it:

- the slide in the middle of the window, as large as the window lets it
  be, and the slides as small pictures on the left - a click on one goes
  there;
- the status bar says which slide it is (*Slide 3 of 12*) and has the
  arrows; on with the arrow keys to the right and down, Page Down, the
  space bar, Enter, N and the mouse wheel, back with the arrows to the
  left and up, Page Up, Backspace and P, Home and End to the first and the
  last;
- **Slide show** (F5 from the first slide, Shift+F5 from this one): the
  slide on the whole screen, on black - or over the whole window where the
  browser lets no page take the screen; a click or a key goes on, Esc
  ends it;
- **Print** and Ctrl+P: the PDF, as for a text.

What it does not do yet: animations and transitions (a slide is shown as
it is at its end), the notes, videos and sounds, links. No text is
selected or copied from a slide. *Edit in browser* is offered from 0.53.0
for a `.pptx` and an `.odp` where the library lets the user edit them
([Presentations that are edited](#presentations-that-are-edited)).

How: the page has its own part and script (`web/slides.html`,
`web/slides.js`); LibreOffice paints each slide as the part of the
document it is (LibreOfficeKit's `paintPartTile`), in pieces of at most
512 pixels a side, packed as the editor's tiles are. The readers of a
presentation - of one version of it - share one LibreOffice and **one
view** of it: a slide is painted as what it is, whatever slide the view is
on, and nothing a reader does reaches the view - no input, no selection,
no pages exist for them. That is what makes a meeting with many attendees
possible: LibreOffice has room for 64 views of a document. The page fits
the slide into the window with a pixel of the canvas for each pixel of the
screen, keeps the last few slides painted, and fetches the next slide
once the one shown is complete. What lies beside the slide is
transparent, not black (as between the pages of a text).

**Skype for Business** (`EnableBroadcast`): the presenter's and the
attendees' pages of a meeting (the WOPI actions `present` and `attend`)
are this page as well, from 0.30.640 - the slides painted on a canvas.
Skype for Business Server Subscription Edition shares a presentation as
HTML5 only, in the browser built into its client, which is Internet
Explorer's engine and shows no PDF: up to 0.30.630 a meeting showed the
PDF in a frame there, which that browser leaves empty. So:

- `slides.js` is ECMAScript 5 and uses nothing Internet Explorer 11 lacks
  (no `fetch`, no Promise, `XMLHttpRequest` for the requests, the canvas
  of Internet Explorer 9 and later); `make check` parses it as ECMAScript
  5 (`test/check_es5.py`);
- the page asks for that browser's newest mode (`X-UA-Compatible:
  IE=edge`, in the answer's header and in the page): without it, a page
  in that browser is shown as by Internet Explorer 7, which had no canvas;
- the presenter goes from slide to slide as a reader does, and the page
  tells the server; the attendees' pages ask every second and a half
  which slide is shown and show it - they have nothing to click. The
  attendees' questions are counted in the session's last log line, not
  logged one by one;
- the presenter who opens the page last drives the meeting (up to
  0.30.630: the first one). A presenter whose page is loaded again
  arrives with a new session, and the browser of the Skype for Business
  client does not always say that it left the old one: that one would
  have driven the meeting until it expired. A page that is left leaves
  the meeting at once;
- a presenter whose page is loaded again goes on at the slide shown.

Where no LibreOffice of the service can show the presentation - the
limit of `ReadingViewDocuments` is reached, LibreOffice draws its slides
black (next paragraph), its content is not a presentation - the reading
view turns into the PDF view, and a meeting's page shows the PDF in a
frame, as before, at the presenter's slide (in the browsers that show a
PDF). The same where `ReadingViewDocuments` is 0.

**LibreOffice for Windows:** the first slide of every presentation is
painted once when it is opened and looked at, as a workbook is (see
[Workbooks on Windows](#workbooks-on-windows)): a slide that comes back
black is not shown, the log says `reading view not opened, the PDF view
is shown: LibreOffice draws no slide ...` with the LibreOffice that was
used, and the page shows the PDF. Presentations are shown by the
LibreOffice of `WorkbookLibreOfficeProgramDir` where that is set - the one
that draws workbooks. That holds for every LibreOffice, 25.8 and later
too: what it paints is looked at, not assumed.

For the browser of the Skype for Business client, what is tested is the
language and the interfaces the script uses (ECMAScript 5, and nothing
Internet Explorer 11 lacks: `check_es5.py`), and the page in Chromium.

## Editing in the browser

With `EnableEditing` (the setup's `EDITING=1`) the server lists the `edit`
action for text documents - `.docx`, `.docm` and `.odt` - and, from
0.30.580 on, for workbooks - `.xlsx` and `.ods` -, and the host opens such
a document in the editor instead of the viewer. A workbook is edited with
all its sheets from 0.30.590 on (in 0.30.580, one of one sheet only;
[below](#workbooks)). From 0.53.0 on presentations - `.pptx` and `.odp` -
are edited too, a slide at a time with the slides beside it
([below](#presentations-that-are-edited)). The other formats - `.pptm`,
`.xlsm`, the binary formats of Office 97 to 2003 - are shown, not edited.

**Macro-enabled documents (`.docm`)** are edited and saved as `.docm`.
LibreOffice keeps the document's macro project and writes it back as it
found it (e2e.py checks every stream of it after a save with the real
LibreOffice), and runs none of it: the workers' LibreOffice has macro
execution switched off (lo_profile.c). A signature on the macros is not
kept: after an edit in the browser the macros are unsigned, as after an
edit in any program that cannot sign them - where Word runs signed macros
only, they have to be signed again.

There are two ways into the editor, as with Office Online Server: the
library's own command for it (SharePoint: *Edit in browser*), and - from
0.30.490 on - **Edit in browser** in the bar of a document that was opened
for viewing, which is what a click on a document in SharePoint does. That
button leads to the library's edit page, which the library names in
`HostEditUrl`; it is shown where the edit launch would edit: the format is
one that is edited, the library lets this user write and lock the file,
and it does not forbid editing in the browser (`WebEditingDisabled`). A
library sends `HostEditUrl` once it has read the `edit` action from
discovery - after editing was turned on, SharePoint has to read discovery
again (docs/HOSTS.md).

**Where LibreOffice names no changed area.** LibreOffice says after a
change which areas of the document have to be painted again, and the page
asks for those. On the first Windows server that ran the editor it said
nothing of the kind (the cursor moved, the word count changed, the text
on the page stayed as it was). Since 0.30.530 a change that was applied
and named no area is taken to be the whole document: the page asks again
for all it shows, and gets the pixels of the bands that changed and the
numbers of the others - a few bytes for each tile that stayed the same.
The log says once per document when that happened:

```
[INFO] LibreOffice reported no changed area after a change in Report.docx; from now on every change has the editors paint again all they show (the parts that are the same cost a few bytes)
```

**Where LibreOffice does not say that a save is done.** The editor saves
through LibreOffice's dispatcher, which queues the save behind the keys
typed before it, and waits to be told that it is done. The first Windows
server never told it: a save waited twice 120 seconds and then failed.
Since 0.30.560 a save that is not told in 10 seconds is made again with
LibreOffice's direct save - the one the conversions use - and that worker
saves directly from then on (on Windows the direct save is queued behind
the typed keys as well: both are messages to LibreOffice's main thread).
The log says it once per document:

```
[INFO] LibreOffice did not say in 10 s that a save was done; the editor saved again and saves without asking from now on: Report.docx
```

**Where LibreOffice does not carry out the commands.** On the Windows
server the commands of the ribbon did nothing in a text - Bold, Italic,
Underline, the font, its size - in any browser, while typing worked.
LibreOfficeKit does not send a command to the current view: it
dispatches it to the desktop's *active frame*, and to the desktop itself
where there is none, which takes none of these commands. `setView` makes
the view's frame the active one only when it switches from another view;
for the view that is current already it does nothing, and an editor's
view is current from its creation on - which does not set the active
frame either. On Linux the commands arrived all the same; on Windows
nothing did, and the dispatcher's save above was never answered: both
are what a command that went to the desktop looks like. Since 0.53.1200
the worker switches to the editor's view from another one before each
command - the view the document was loaded with, which no editor has -,
so that `setView` makes its frame the active one. Where LibreOffice still
says it did not carry out a command, the command counts as taken, and the
log says so once per document, with LibreOffice's words:

```
[WARN] LibreOffice did not carry out an editor's command: Report.docx (said once per document); LibreOffice said: Failed to dispatch .uno:Bold
```

A library that asks for editing where one of these does not hold gets the
document read-only, as a view. From 0.30.500 on the bar of that view says
why (*Read-only: the document library does not let you change this
file*), and the log has a line with the reason and the values of
CheckFileInfo it comes from:

```
[WARN] edit asked for, view served: the document library does not offer locks for it (UserCanWrite=1 ReadOnly=0 WebEditingDisabled=0 SupportsLocks=0 SupportsUpdate=1) [ref ...]
```

A library can also make that decision itself: SharePoint opens even its
own edit page as a view where it holds the file or the user for read-only
(a library that requires check-out, a file open in Word on a desk, read
permission only), and this server is then asked for a view. For a view of
a `.docx`, `.docm`, `.odt`, `.xlsx`, `.ods`, `.pptx` or `.odp` without *Edit in browser*, on a server that edits, the
log says why, with the values the library sent - whether it lets the user
write, and whether it named its edit page:

```
[INFO] view without "Edit in browser": the document library named no edit page (no HostEditUrl) (UserCanWrite=1 ReadOnly=0 WebEditingDisabled=0 SupportsLocks=1 SupportsUpdate=1) [ref ...]
```

The document is edited by LibreOffice on the server, which holds it,
paints it and applies what is typed. The page in the browser shows the
painting and sends keys, clicks and commands. Since 0.30 that page has the
interface people know from Office on the web - a bar with the name of
the document, a ribbon with tabs, the document, a status bar - in this
product's colours and with icons of its own:

- **the bar**: the logo, the name of the document, whether everything is
  saved, *Save*, and *Close* where the host names an address to go back
  to;
- **File**: Save, and which program and version this is;
- **Home**: undo and redo; paste, cut and copy; font, size, bold, italic,
  underline, strikethrough, subscript and superscript, the colour of the
  letters and of the highlight, clear formatting; bullets and numbering,
  indent, alignment; the paragraph style. The controls show what holds
  where the cursor is - the font and its size, whether the text is bold,
  which style the paragraph has - and what cannot be done at the moment
  is grey (nothing to undo, nothing selected to copy);
- **View**: zoom in and out, 100 %, the width of the page;
- **the status bar**: the page the cursor is on and how many there are,
  the number of words - of the selection, if there is one -, the zoom.

The document scrolls like any long page. A click places the cursor, a
double click selects a word, a triple click a sentence, a click with
Shift and a drag select a range. The arrow keys, Home, End, Page Up and
Page Down move the cursor; with Shift they select, with Ctrl they move by
words and to the ends of the document (on a Mac: Alt for words, Cmd for
the ends). Ctrl+B, I, U, Z, Y (or Shift+Z), A and S do what they do
everywhere. Ctrl+C, X and V copy, cut and paste **text**, between the
document and anything else on the computer; formatting and pictures do
not travel through the clipboard. The three buttons of the ribbon do the
same where the browser lets a page use the clipboard, and say which keys
to press where it does not - a page inside the frame of a document
library is often not allowed to.

**On a tablet or a phone** the same page arranges itself. The document is
shown as wide as the window (the View tab and the status bar zoom); the
row of commands scrolls sideways, and the button at its end opens it into
as many rows as it needs; buttons and lists are large enough for a
finger. A finger scrolls, a tap places the cursor and brings up the
keyboard, two taps select a word. What a screen keyboard composes - a
word it may still correct, the sounds that become a Chinese character -
goes into the document as it stands and is replaced when it changes.
This is tried in Chromium with the window, the touch screen and the
input method of a phone emulated, and it is **tested on a phone**: by the
project's owner, on 25 December 2026, successfully.

**What travels.** LibreOffice paints the document in squares of 512
pixels, and the page fetches the ones its window shows. A square travels
in bands of 32 rows, packed - a page of text to a twelfth of its size -,
and a band the page already has is not sent again (`src/common/tile.h`).
That is what makes typing cheap: LibreOffice 24.2 reports *the whole
document* as changed after every key in a text document, so the page asks
for all its squares again after every key - and is sent the band or two
of the line that changed, about 5 KB for a letter. (The editor before
0.30 believed the report and fetched every square of the document - its
squares were smaller, a quarter of a megabyte each - for every letter.)

**What the page is told** comes with the answer to its input: the areas
that changed, the size of the document, where the cursor is and what is
selected. The states of the commands - is this bold, which font -
LibreOffice reports from a timer of its own, a third of a second to more
than a second after the input; the page asks for them three times within
a second and a half, and every second and a half after that, which is
also how it learns what others changed. The ribbon therefore follows the
cursor with that delay.

**Who is editing.** From 1.0.1410 on the bar of the editor shows who else
has the document open for editing, as Office Online Server does: a circle
for each of them, with their initials (the first letters of the first and
the last word of the name), in a colour of their own, in the order they
came. Three circles fit in the bar - one on a phone -, and "+n" stands for
the rest. A click on the circles opens the list of everybody, the page's
own user marked "(you)"; Escape or a click elsewhere closes it. Alone with
the document, the bar shows nothing. This works for documents, workbooks
and presentations alike.

- **The names** are the host's: `UserFriendlyName` from the CheckFileInfo
  of each person's own token, as SharePoint fills it in with the display
  name. A host that sends none shows "Guest". A control character in a
  name is shown as "?".
- **Colours** are given by the server in the order people arrive, the
  lowest of ten that nobody has; a colour that comes free is given again,
  and beyond ten people the colours come round again. Everybody sees the
  same person in the same colour.
- **The same person in two tabs** (the same `UserId`) is one circle, and
  both tabs see themselves as "(you)".
- **Who leaves** is gone from the others' bars by their next poll: a page
  that is closed ends its session on its way out. A page that stops
  asking without ending its session - a laptop closed, a network gone -
  is left out after three minutes without a poll, and is back with its
  next poll. A page whose own session has ended shows nobody: who else
  edits is not known to it any more.
- **What travels:** the list comes with the poll the page makes anyway
  (`/events`, every second and a half), and only when it changed: the
  page names the list it has (`pg`), and the server sends a new one when
  somebody came, left or went quiet. Nothing is stored about who edited;
  the list lives as long as the document is open in the server.

**Not built:** other people's cursors and selections (their changes
appear within a second and a half; who they are, the bar shows); tables,
pictures, comments and tracked changes have no controls of their own,
though LibreOffice shows and keeps them; find and replace; printing and
downloading from the editor; a clipboard that carries more than text;
zooming with two fingers.

### Workbooks

From 0.30.580 on `.xlsx` and `.ods` workbooks are edited in a page of
their own, laid out as Excel on the web lays out its own - from 0.30.590
on with all their sheets (0.30.580 edited workbooks of one sheet):

- **the formula bar** under the ribbon: the name box, which shows the cell
  or the range that is selected and takes a cell or a range to go to
  (`B7`, `A1:C4`, Return), and the content of the cell - the formula, not
  what it comes to. What is typed into it goes into the cell with Return
  (and the cursor goes down) or Tab (to the right), or when the bar is
  left otherwise; Escape leaves the cell as it was. A content the bar
  cannot give back as it is - longer than 8 KB, or with a line break in
  it - is shown there and changed in the cell only;
- **the grid**: the column and row headers, the cell cursor as a frame,
  the selected cells. A click selects a cell, a drag or a click with
  Shift a range, a double click or F2 edits the cell; a click on a header
  selects the column or the row, the corner all cells. Typing replaces
  the content of the cell and edits it; Return and Tab end the editing
  and go down and to the right, with Shift up and to the left; the arrow
  keys go from cell to cell, with Ctrl to the end of the data, with Shift
  they select; Delete clears the selected cells, Backspace clears the cell
  and edits it. The grid goes on beyond the cells that have content, as
  far as it is scrolled;
- **Home**: undo and redo; paste, cut and copy; font, size, bold, italic,
  underline, strikethrough, the colour of the cells and of the letters,
  clear formatting; top, middle and bottom, left, centred and right,
  wrap text, merge and centre; general, currency, percentage and date
  formats, more and fewer decimals; rows inserted above, columns to the
  left, rows and columns deleted; AutoSum, sort A to Z and Z to A;
- **the sheets' tabs** in the status bar, of the sheets that are not
  hidden: a click shows a sheet, as do Ctrl+Page Down and Ctrl+Page Up; a
  double click renames it, in the tab (Return; Escape leaves it), with the
  names Excel takes - 1 to 31 characters, none of `[ ] : * ? / \`; *+*
  adds a sheet after the one shown, named as LibreOffice names a new one
  (*Sheet4*); the menu of a tab (the right mouse button, or a long press)
  adds a sheet after it, renames it or deletes it - after a question, and
  never the last sheet shown; Undo brings a deleted sheet back. Each
  editor is on a sheet of their own choosing, and each sheet keeps its
  cell cursor and, in the page, where its window was. Hidden sheets stay
  hidden, and are saved as they were. **A new sheet is made sure of**
  (from 0.30.650): on the first Windows server, with LibreOffice 25.2,
  *+* added none, and nothing said so. The worker now looks whether the
  workbook has one more sheet after the command, for a moment; where it
  has not, it asks again with the name LibreOffice would give the sheet
  (*Sheet4*), and then for one at the end of the workbook - each only
  after the one before came to nothing, so that no sheet is added twice.
  Where none comes, the page says so after a few seconds, and the log
  has `new sheet not added: <file>: LibreOffice added none ... Is the
  structure of the workbook protected?`;
- **the status bar**: besides the tabs, how many rows and columns are
  selected, the average and the sum of the numbers among them, the zoom.

What can be copied is the text of the cells - tabs between the cells,
lines between the rows -, and what is pasted becomes cells the same way:
text copied from Excel or from another sheet in the browser arrives in as
many cells as it came from, numbers as numbers.

**Formulas are typed as Excel takes them**: `=SUM(B2:B9)`,
`=Costs!B2*2`, `='Plan 2027'!A1` - the workers' LibreOffice reads them in
Excel's syntax, and the formula bar shows them so (lo_profile.c). A file
keeps its formulas as it had them.

What is not there yet: moving sheets, showing hidden ones and hiding
others, sheets of more than one editor's choosing at once in one tab bar
(each sees their own), other people's cell cursors, charts and pictures
(LibreOffice shows and keeps them), filters, freezing rows and columns,
changing the width of a column or the height of a row with the mouse,
comments, conditional formatting, find and replace.

**Three things a spreadsheet does differently here.** *Merge and centre*
merges only cells of which no more than the first has content:
LibreOffice would ask what to do with the others and the question cannot
be shown, so the page says so instead. Dragging a selection does not move
the cells, and the corner of the cell cursor does not fill: LibreOffice
does both, as changes of the mouse that this server would not count as
changes and would save only with the next one - a drag starts a new
selection, as in Excel without its handle. And a formula that refers to
another file - `='file:///C:/data/[other.xlsx]Sheet1'!A1`, also through
`INDIRECT` - reads nothing from it (`Err:540`): the workers' LibreOffice
never updates links (lo_profile.c), which keeps an editing user from
reading files of the server into a workbook; `WEBSERVICE` gets nothing
either (no network in the sandbox).

A workbook of more than 256 sheets is not edited, and the log says so,
as information:

```
[INFO] not edited in the browser: Archive.xlsx: The workbook has 300 sheets; editing in the browser is available for workbooks of up to 256 sheets.
```

#### Workbooks on Windows

**LibreOffice 25.8 and later on Windows draw no workbook in the editor.**
Every tile of a spreadsheet comes back black but for its first pixel;
texts are drawn as they should be, and conversions (the PDF view) are not
affected. It is a defect of LibreOffice, reported as
[tdf#174143](https://bugs.documentfoundation.org/show_bug.cgi?id=174143)
for 25.8.7, 26.2.7 and 26.8.1; 25.2.7 draws workbooks. In short: the
device a tile is painted on is sized by a call that LibreOffice's devices
for Windows no longer carry out since 25.8, and a spreadsheet's painting -
unlike a text's - does not size it again by itself.

From 0.30.610 on the worker looks at a small tile of every workbook it
loads, and where LibreOffice drew it that way the workbook is not edited:
its page says that workbooks cannot be shown in the browser editor at the
moment, and the log says why:

```
[WARN] edit open failed: LibreOffice draws no workbook - every tile comes back black, a defect of LibreOffice 25.8 and later on Windows (tdf#174143). The LibreOffice used was the one in C:\Program Files\LibreOffice\program (LibreOfficeProgramDir; WorkbookLibreOfficeProgramDir is not set). ...
```

The line names the LibreOffice that drew black, and whether it came from
`WorkbookLibreOfficeProgramDir`: a newer LibreOffice set there - 26.2,
say - has the defect as well, and the line then says so instead of
reading as if the value were missing.

Until LibreOffice is fixed, a LibreOffice that draws workbooks can edit
them, beside the one that does everything else (`WorkbookLibreOfficeProgramDir`).
It has to be one *before* 25.8 - 25.2.7, the last of them; a newer one,
26.2 included, draws black as well:

1. Download LibreOffice 25.2.7 for Windows x86-64 (the `.msi`) from the
   LibreOffice download archive (`downloadarchive.documentfoundation.org`,
   `libreoffice/old/`).
2. Unpack it without installing it - an administrative installation
   registers nothing and leaves the installed LibreOffice alone:

   ```
   msiexec /a LibreOffice_25.2.7.2_Win_x86-64.msi /qb TARGETDIR="C:\Program Files\LibreOffice 25.2"
   ```

   Under *Program Files* every local user may read it, as the workers'
   sandbox requires.
3. Set the registry value `WorkbookLibreOfficeProgramDir` (SZ) to its
   program directory, `C:\Program Files\LibreOffice 25.2\program`, and
   restart the service. `wopisvc.exe status` shows it.

Only workbooks that are edited or - from 0.30.650 - read use it, and -
from 0.30.640 - presentations in the reading view and in meetings
([Presentations](#presentations)), and - from 0.53.0 - presentations that
are edited; views, conversions, the self-test, texts and their reading view
stay with the installed LibreOffice.
LibreOffice 25.2 receives no security fixes any more - which is why it
does not do more than that: it opens nothing but workbooks a user may
edit and presentations a user may read, from the library, in the
worker's sandbox. Remove the value once a LibreOffice that draws
workbooks is installed.

### Presentations that are edited

From 0.53.0 on `.pptx` and `.odp` presentations are edited - by
LibreOffice Impress on the server, as texts and workbooks are by Writer
and Calc. The page (`web/deck.html`, with `editor.js`) is PowerPoint's
for the web in this product's colours, and from 0.54.0 it has
PowerPoint's ribbon:

- **the slide** in the middle of the window, as large as the window lets
  it be (the zoom of the View tab and of the status bar change that;
  *Fit slide* goes back), and **the slides beside it** as small pictures -
  a hidden slide paler, its number struck through; a click on one goes
  there, and so do the arrows of the status bar, Page Up and Page Down;
  the status bar says which slide it is (*Slide 3 of 12*). A small
  picture is **dragged** above or below another to move its slide there;
- **Home**: undo and redo; paste, cut and copy (of text); *New slide*
  (after this one, in its layout), *Duplicate slide*, *Delete slide* and
  *Layout* (sixteen layouts, as LibreOffice's menu has them); font, size,
  larger and smaller by a step, bold, italic, underline, strikethrough,
  subscript and superscript, the colour of the letters and of the
  highlight, clear formatting; bullets, numbering and the alignment of the
  paragraph;
- **Insert**: *New slide*; *Picture* - a PNG, JPEG, GIF or BMP file of up
  to 16 MB from the file chooser, or **dropped onto the slide** from the
  desktop; *Text box*, put in the middle of the slide with the cursor in
  it; *Shapes* - rectangle, rounded rectangle, oval, triangle, diamond,
  pentagon, hexagon, pie, two arrows, star, smiley face, speech bubble,
  line and arrow; *Table*, its size picked in a grid of 8 by 6, as in
  PowerPoint (up to 20 columns and 50 rows go through the server);
- **Design**: *Slide size* - widescreen (16:9) or standard (4:3), for
  every slide, what is on them scaled with them; *Background*, the colour
  of the slide; *Layout*;
- **Transitions**: the transition to the slide - none, wipe, wheel,
  uncover, bars, checkers, shape, box, wedge, fade, cut, cover, dissolve,
  push, split, diagonal - and its *Effect options* (from the left, from
  the top ...); its duration; *Apply to all*; whether the next slide comes
  on a mouse click or after so many seconds;
- **Animations**: *Add animation* to the selected shape - entrance
  (appear, fly in, fade in, wipe, split, wheel, random bars, zoom, swivel,
  bounce, float), emphasis (spin, grow and shrink, transparency, teeter,
  bold flash, flicker, wave) and exit (disappear, fly out, fade out, wipe,
  split, wheel, zoom, swivel, bounce); the *Animation pane* beside the
  slide lists the slide's animations as LibreOffice names them, and a
  click chooses one; the chosen one's start (on click, with previous,
  after previous), duration and delay; *Move earlier*, *Move later* and
  remove;
- **Slide show**: *From beginning* (F5) and *From current slide*
  (Shift+F5), on the whole screen; Space, Return, the arrows, Page Up and
  Page Down and a click go on and back, Escape ends it; hidden slides are
  passed over. *Hide slide* hides this slide in the slide show, and shows
  it again;
- **View**: *Normal*, *Slide sorter* - all slides side by side, dragged to
  another place there, a double click goes back to the slide -, and
  *Notes page* - the slide's notes page as LibreOffice lays it out, typed
  into as the slide is; the zoom;
- a click into the text of a shape puts the cursor there, and what is
  typed goes there; a click on a shape selects it - the page draws its
  frame and handles -, the mouse drags it elsewhere or by a handle larger
  and smaller, the arrow keys move it, Delete deletes it; F2 edits its
  text, Escape leaves it, Tab goes to the next shape.

Several people edit a presentation at once, each on the slide of their
choice: each editor has a view of their own in LibreOffice, and each view
is on one slide. What others change appears within a second and a half -
on the slide, if it is the one in the window, and in the small picture of
the slide that changed.

**What counts as a change** (what the page shows as *Unsaved changes*,
what the server saves): typing, the commands of the ribbon, Delete,
Backspace, Return, the arrow keys - they move a selected shape, and the
server cannot tell that from moving the cursor in a text -, and a drag
with the mouse - which may have moved a shape, or only selected some text
(`wframe.h`). Going from slide to slide, Page Up and Down, Home and End,
Tab, F2, Escape, a click, the notes page, the animation pane and the
choice of an animation in it change nothing.

**How.** A slide is gone to by its place and its name together, as a
sheet is (`WF_ARG_SLIDE`, wframe.h): with others adding and deleting
slides, a place alone may be another slide's by the time it arrives. A
slide that is moved is named the same way (`WF_ARG_SLIDE_MOVE`), and
moved with LibreOffice's commands that move the view's slide a place at
a time - its own pages move slides with `selectPart` and
`moveSelectedParts`, which ended the process in LibreOffice 24.2. The
answers tell the page the slides - each name, whether it is hidden, and a
count of the changes LibreOffice reported for it - and the slide its view
is on; LibreOffice names the slide of every area it reports as changed
(`LOK_FEATURE_PART_IN_INVALIDATION_CALLBACK`), and a small picture is
painted again when its slide's count has moved. The slide in the window
is painted by the editor's own view, which has the text being typed; the
pictures of the other slides by a view the worker keeps for them, the
last one LibreOffice made: LibreOffice paints a slide no view is on by
moving a view there for the moment of the painting, and the one it takes
is the last one made that is not editing a text. Painted from any other
view, that was an editor's: the shape the editor had selected was
deselected, and the cursor of the one typing was reported hidden (tried
with LibreOffice 24.2; `lokworker.c`, `g_thumb`).

What the ribbon sends is a number and a value of the server's lists - a
shape, a layout, a transition and its variant, an effect, by their place
in those lists (`wframe.h`, `WF_ARG_INSERT` to `WF_ARG_ANIM_PANE`) -,
checked by the service and again by the worker; the command and its
arguments for LibreOffice are made by the server and never taken from the
page. A picture is uploaded in parts and looked at by the service (its
first bytes must be a PNG's, a JPEG's, a GIF's or a BMP's), written into
the edit session's own folder under a name of the service's, and only
that name reaches the worker (`app.c`, `h_edit_picture`); no page can name
a picture. **The notes page** is LibreOffice's notes mode for the editor's
view alone (`setPartMode`): the view's document becomes the notes pages,
of their own size, the other editors keep the slides, and the small
pictures go on showing the slides (`WF_TILE_NOTES`). **Transitions and
animations** are set in LibreOffice's sidebar and nowhere else - no
command of LibreOffice's takes them -, so the worker drives the sidebar of
the editor's view as LibreOffice's own pages do, with events for its
widgets (`sendDialogEvent`), and reads what the sidebar reports
(`LOK_CALLBACK_JSDIALOG`) with the strict JSON reader of the host's
answers (`json.h`, each nested part read as a document of its own). It
reads the length of the list of variants after it chose a transition and
the number of rows of the list of effects after it chose a category: a
gallery that is not the one of LibreOffice 24.2 to 25.8 is then refused
and said in the log, rather than a transition chosen that nobody asked
for. A transition is chosen in LibreOffice's gallery with its keys, each a
choice the panel makes at once: *Undo* after a transition therefore goes
back through the transitions passed on the way to it (at most seven).

A presentation has at least one slide - the last one is not deleted - and
at most 256 in the editor (`WF_PARTS_MAX`): one of more is not edited, and
the page says so (the log too: *The presentation has 300 slides; editing
in the browser is available for presentations of up to 256 slides.*);
*New slide* stops there. A file that is not what its name says - a text
named `.pptx` - is not edited.

Presentations are edited by the LibreOffice of
`WorkbookLibreOfficeProgramDir` where that is set, as they are read
([Workbooks on Windows](#workbooks-on-windows)).

**Not built:** charts and SmartArt, themes and the master slides of the
Design tab, motion paths and the rarer effects of LibreOffice's lists,
sounds, other people's cursors and selections. The slide show of the
editor shows the slides, not their transitions and animations - those are
played by PowerPoint or LibreOffice when the presentation is shown there.
What is saved is LibreOffice's `.pptx` - checked here with LibreOffice
24.2 (`e2e.py`: the slides in their order, what two editors typed, a
hidden slide still hidden; the shapes, the text box, the table and the
picture inserted; the layout, the background and the size of the slides;
a slide moved; the notes typed; the transitions with their durations and
timing; the animations with their start, duration, delay and order), and
**tested against PowerPoint**: by the project's owner, on 25 December
2026, successfully.

The page is four files, written and read as what they are: `web/editor.html`
(what is below the bar), `web/sheet.html` (the same for a workbook),
`web/editor.css` and `web/editor.js` - and `web/reader.html` for the
reading view of a text, `web/deck.html` for a presentation that is edited,
`web/slides.html` and `web/slides.js` for a presentation's reading view.
The server
carries them in its program: `tools/mk_web_assets.py` writes them into
`src/common/web_assets.h`, byte for byte, and has to be run after a
change to one of them - `make check` says so if it was not. The page has
no inline script and no style attributes, and its policy allows neither.

## Warm workers

Most of the time a document takes to open in the editor or in the reading
view went to LibreOffice starting: the worker's process created, its
library loaded, LibreOffice started with a profile of its own - seconds
on a Windows server, before the document is even looked at; how long
there, the log says wherever it quotes a worker's note (`library loaded
in ... ms, LibreOffice started in ... ms`, [above](#when-something-does-not-work)).
From 0.53.0 the service keeps
LibreOffices that have done that already, **warm workers**, and a
document takes one of them:

- a warm worker is the worker a document would have had - the same
  program (`lokworker ... warm`), the same sandbox, a job directory and a
  profile of its own with the fonts of `FontsDir` - started before
  anybody asked. It loads the library, starts LibreOffice and waits;
- a document that opens takes the one that has waited longest. The
  document is fetched into its job directory, the worker is told its
  name (one frame, `WF_OPEN` in `src/common/wframe.h`, with nothing in
  it but a file name in that directory) and loads it at once. From then
  on it is that document's worker and goes with it, as a worker started
  for the document would: a warm worker is never shared, and nothing of
  one document reaches another;
- another is started in its place while the document loads - one for
  each open, which is all an open can hide: the user waits for the
  process to be created and given its profile and its fonts. An open
  that found none starts one too, for the next;
- how many: `WarmWorkers` at least (3), and `WarmWorkersPercent` (10) of
  the documents open with that LibreOffice - rounded up, so with three
  defaults there are three up to thirty documents, four from 31, ten at
  a hundred; never more than 64. Where `WorkbookLibreOfficeProgramDir`
  is set, the workbooks and presentations have warm workers of their
  own, of that LibreOffice. Without editing and without the reading view
  (`EnableEditing` 0, `ReadingViewDocuments` 0) there are none;
- the pool is filled when the service starts and once a minute. That
  minute also ends the workers beyond the number when documents have
  closed (the newest first), those that ended by themselves while they
  waited, and every one that has waited an hour - it has the fonts and
  the profile of the hour it was started in - and starts new ones in
  their place. When the service stops, they end and their job
  directories are deleted.

What it costs: the memory of the LibreOffices that wait, what a
document's LibreOffice takes before it has a document - 90 MB each with
LibreOffice 24.2 on the Linux test machine (measured by `e2e.py`; on
Windows not measured yet), three by default; `WarmWorkers` 0 and
`WarmWorkersPercent` 0 give it back and every document starts its own LibreOffice again, as up
to 0.52. A warm worker that could not be started is said in the log once
(*a warm worker could not be started, documents start their own: ...*),
and documents open as before, with workers of their own.

The test (`e2e.py`, `warm_checks`, with the LibreOffice of the test
machine, which starts there in 0.1 to 0.17 s): from the editor's load
request to the loaded document 0.18 to 0.21 s with a warm worker, 0.32 to
0.46 s without. On Windows the difference is what LibreOffice's start
takes there - not measured here. The size of the pool is `app_warm_size`
(unit test).

## Languages

Every text a browser is shown - the pages with a message, the bar over a
document, the start page and the Online Viewers, the ribbon and the
messages of the editor, the reading views, the page of a presentation in
a meeting - is in the language the browser asks for first among those
the server has. The browser says which it wants in every request
(`Accept-Language`, its order of languages and their weights); the server
takes the first it has, by the rules of RFC 4647: `de-AT` is German
(`de-DE`) because there is no Austrian German, `pt` is Brazilian
Portuguese, `zh-Hant` and `zh-HK` are Traditional Chinese, `es-419` and
the Spanish of Latin America are `es-MX`. A browser that asks for none of
them gets English (United States). Each response says that it depends on
the language (`Vary: Accept-Language`), so that no proxy hands one
person's language to the next.

The languages are those of the language packs of Windows Server 2025 -
43, English included:

```
ar-SA bg-BG ca-ES cs-CZ da-DK de-DE el-GR en-GB en-US es-ES es-MX et-EE eu-ES fi-FI fr-CA
fr-FR gl-ES he-IL hr-HR hu-HU id-ID it-IT ja-JP ko-KR lt-LT lv-LV nb-NO nl-NL pl-PL pt-BR
pt-PT ro-RO ru-RU sk-SK sl-SI sr-Latn-RS sv-SE th-TH tr-TR uk-UA vi-VN zh-CN zh-TW
```

Arabic and Hebrew pages are written right to left (`dir="rtl"`).

**Where the texts are.** English is built into `wopisvc.exe`: it is what
every other language falls back to, for a text it lacks, and what the
service shows when no language DLL is there at all. Every other language
is a DLL of its own, installed next to the program:

```
C:\Program Files\Systime\Open Office Online Server\lang\de-DE\wopiui.dll
C:\Program Files\Systime\Open Office Online Server\lang\fr-FR\wopiui.dll
...
```

A language DLL has no code - a string table and a version, nothing else
(`projects\wopiui.vcxproj`). The service reads each one once, when it
starts, as data: Windows maps the file for its resources and runs
nothing of it (`LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE`,
`LOAD_LIBRARY_AS_IMAGE_RESOURCE`). Its log says which languages it has:

```
[INFO] languages: en-US ar-SA bg-BG ca-ES cs-CZ da-DK de-DE el-GR en-GB es-ES ...
```

String 0 of every DLL is the fingerprint of the catalog it was made from
(a hash of the keys in their order). A DLL made from another catalog -
left from an older version, or copied from another build - has its
texts under other numbers; the service refuses it, says so in the same
line (`refused (not of this catalog, or damaged): fr-FR`), and shows
English for that language rather than the wrong texts. A text with a
control character or a number beyond the catalog is left out and
counted (`texts left out: fr-FR:1`). A language whose DLL is removed from
`lang\` is no longer offered after the next start of the service.

**The catalogs.** The texts are written in `lang\<tag>.lang`, one file per
language, UTF-8, one text per line:

```
# the bar over a document
bar.readonly = Read-only: {1}
bar.edit = Edit in browser
```

`lang\en-US.lang` is the source: it has every text, and its comments say
where each is used. Every other catalog has the same keys, the same
comments, in the same order. `{1}` ... `{9}` are filled in by the
program (a number, a name, a link); a key that ends in `.html` holds
markup of its own (`<code>`, `<b>`, a link), which a translation keeps.
`tools\mk_lang.py` makes from the catalogs:

```
src\common\uitext_gen.h        the number of every text (UI_...), the languages, the English texts
lang\rc\<tag>.rc               the string table of each language DLL
projects\languages.props       the languages that are built
installer\wix\Languages.wxs     the language DLLs in the package
```

and checks on every run what makes a catalog usable: only keys of the
English one, each once; the placeholders and the markup of the English
text; no control characters; every text the program names is in the
catalog, and every text of the catalog is named somewhere (`make check`
runs it with `--check`). A catalog that lacks a text is allowed - that
text is English in that language, and the script says how many each
language lacks.

The texts of the editor's page are in the catalog too. The parts of the
page in `web\` carry `{{key}}` where a text goes (`title="{{ed.bold}}"`),
filled in by the server in the page's language; the texts its scripts
show - the status, the messages, the menus they make - travel in the page
as data (`<script type="application/json" id="ui-texts">`, which is not
run and which the page's policy therefore allows) and are read by the
script (`T('js.saved')`). Status texts that come from LibreOffice itself
- the page and word counts of the editor's status bar, the sum of the
selected cells - are in LibreOffice's language, English.

**Translations.** The 42 catalogs besides English were translated by
machine, with the terms of Microsoft Office in each language where there
is one (the ribbon's commands, the names of keys), and **have not yet
been reviewed by native speakers**. A correction is a change of the text
after the key - nothing else: the key, the placeholders and the markup
stay. Then:

```
python3 -I tools\mk_lang.py          the header, the string tables, the lists
```

and build the solution. A new language is a new catalog in `lang\` - a
copy of `en-US.lang`, translated - whose tag is one of the table in
`tools\mk_lang.py`; the script adds it to the build and to the package.
A new text is a new line in `lang\en-US.lang`; the other catalogs show it
in English until they have it.

What is **not** translated: the log, the Windows Event Log, the
messages of `wopisvc.exe` on the command line and the self-test's
report (those are for the administrator, and searched for); the
discovery XML (it is for the WOPI hosts); and the setup package and the
wizard, which are English.

## Security

The short version (details: [docs/SECURITY.md](docs/SECURITY.md)):

- TLS and HTTP parsing by **HTTP.sys** (the kernel HTTP server IIS uses);
  outgoing calls by **WinHTTP**: TLS 1.2+, certificates checked, no
  redirects, no automatic Windows logon, no cookies.
- **Host allow-list** for WOPISrc, CloseUrl and HostEditUrl, and on an allowed host only
  the address of a WOPI file; a strict URL parser that refuses numeric
  host tricks (`2130706433`, `0x7f.1`); every resolved and connected
  address is checked (no loopback, link-local, metadata - also not inside
  an IPv6 address that carries an IPv4 one).
- **Proof keys** in CNG: non-exportable machine keys, usable only by the
  service, rotatable without downtime.
- **Sandbox** per conversion: job object (one process, memory and CPU
  limits, UI isolation), a token with restricting SIDs at low integrity
  (the worker reaches its own job directory and what every local user may
  read, and can write only to the former; it has no console, and on the
  window station and desktop no more than the right to have windows of
  its own), mitigation policies, a firewall
  rule blocking all outbound traffic of the worker - checked at every
  start -, and LibreOffice profile settings that disable macros, link
  updates and formula recalculation.
- **Content check** before LibreOffice: ZIP/OLE2/RTF signature must match
  the extension (an HTML file named `.docx` never reaches LibreOffice's HTML
  import).
- No script in the pages that show a document and no inline script in any
  page; strict CSP with `frame-ancestors` limited to the allowed hosts,
  `nosniff`, no referrer, `no-store`.
- **No browser keeps an answer of this server** (`Cache-Control:
  no-store` on every response, also on one whose handler says nothing
  about it: `common_headers` in `app.c`). A kept answer is a source of
  errors - the same address gives something else after the document has
  changed, or after the service has started again. Two answers say
  otherwise, because they cannot be wrong: a static file of the build -
  a script, a stylesheet, a picture - asked for under the address of
  this build (`/oo/static/<version>/`: that address never gives anything
  else, so it is `immutable`; under any other address, and for
  `/favicon.ico`, it is `no-cache`, asked about every time), and the
  discovery document (`no-cache`). The test run looks at the
  `Cache-Control` of every answer it gets from a server and fails on any
  other.
- **An editor's page** can send keys, clicks, commands from a fixed list,
  a value for one of five things (font, size, two colours, paragraph
  style) and plain text - never a command or an argument of its own
  wording. Service and worker each check all of it. **A reading view's
  page** can send none of it: its session has no address for input.
- Service with only `SeChangeNotifyPrivilege`, data directory readable only
  by SYSTEM, Administrators and the service; job directories are removed
  when the session ends (checked every minute), at shutdown and at start.
- **Random numbers** - session ids, the key of the lock ids, the names of
  job directories, the workers' SIDs - come from the entropy daemon the
  package installs (timing jitter, health-tested as NIST SP 800-90B asks,
  a Hash_DRBG), and from Windows' generator whenever the daemon gives
  none; the log says which. The server asks only a pipe that
  LocalService, SYSTEM or the administrators made, as an anonymous
  client: a program that put a pipe of the daemon's name there gets no
  request and no rights
  ([The server's random numbers](#the-servers-random-numbers)).
- **No file of the system is served.** The fonts the pages of OneNote get
  are copies the service writes itself, at every start, into a directory
  of its own that is closed to everybody else; a request names a copy by
  a number, never by a path
  ([Fonts for the pages of OneNote](#fonts-for-the-pages-of-onenote)).

## Testing

Every update is tested on Windows with SharePoint before it is published
to the GitHub repository
([systimellc/Open-Office-Online-Server](https://github.com/systimellc/Open-Office-Online-Server)):
[On Windows, with SharePoint](#on-windows-with-sharepoint). The tests of
the source tree below run with every change.

On Linux (the portable core with the real LibreOffice and a mock WOPI host):

```
cd test
make check
```

- `unit`: 550 checks – descriptors and their validity checks (rule 15: what
  is valid, a class D string whose length is not its block's, and in a
  child process the report and the end of a process that is handed an
  invalid descriptor; four reports of program errors whose output never
  returns, each ended after ten seconds with `%DSC-F-NOREPORT`;
  `utf8_to_utf16_dx` given a text that is, or lies in, its result), the
  STR$ semantics the code relies on
  (positions, case-blind comparison, class D results) and MOVC5 copies, the
  64-bit descriptors (views, parts, search and comparison, their zone
  memory and what `LIB$FREE_VM_64` refuses, the growing buffer; a 32-bit
  descriptor with the 64-bit marks in its padding is read as 32-bit),
  encodings, JSON, URL
  parsing, host and IP policy (also the IPv6 forms that carry an IPv4
  address, and that an address in a host list allows that address and no
  name that ends in it), the form of a WOPISrc path, which paths setup
  takes as `LogDirectory` (a folder below a drive or a share: no root, no
  relative path, no `..`, no device path), the command line setup writes
  for the entropy daemon's service (each option as the daemon reads it;
  none from a credit, an interval, a server's name or a pipe's name the
  daemon would not take, or that could be read as another option), proof data, Online Viewer addresses (UNC
  syntax: device paths, `..`, streams, device names, admin shares, WebDAV
  forms) and links, the version header (its two forms of the number agree),
  the initialiser of the HTTP request structure, the session table (the
  viewers' share, which session is replaced, both clocks, the first-use
  deadline), and what every log line rests on: text from outside made
  harmless and cut without splitting a character, exit codes in words,
  references, and what of an `X-Forwarded-For` header is an address list
  and what is not; of `FontAliases`, which entries are pairs of names
  that LibreOffice is given (text, a hundred bytes at most, the first
  thirty-two), and which file names are those of font files; of the web
  fonts (`webfont.c`), with a font file the test makes byte by byte and a
  reader of its own for the stored Brotli stream: which names a page can
  carry, the sum of a copy, what is read of a font, the WOFF2 file read
  back - the tables in order, `loca` after `glyf` wherever it stood, no
  signature, every byte but the one bit a copy sets -, what is no
  font or no copy (cut short, tables over one another, a table named
  twice), and the ranges of a font of many weights and widths (rounded
  outwards; none for an axis of one value, of a value below zero or
  over 1000, or beyond the table's end). For the
  editor of 0.30: which keys may carry Shift and Ctrl, which input can
  change a document, the commands of the ribbon and the values a font, a
  size, a colour and a style may have - and how each is written for
  LibreOffice -, pasted text, text from the worker as part of a JSON
  answer, and the bands and the packed form of a tile, which a second
  implementation unpacks again; of 1.0.1470, the initials and the colour
  the OneNote view gives a paragraph's author (`oneauthor.h`); of
  1.0.1830, where the server's random bytes come from (`rnd.c`, with a
  played entropy daemon and a clock that is moved): the daemon's while it
  gives them, in requests of 4096 bytes at the most; the operating
  system's generator for the whole block when the daemon gives a part and
  not the rest; a daemon that gave none left alone for five seconds, then
  ten, twenty, forty and a minute, asked by one request and not by each,
  and used again when it is back - and the lists of time servers the
  installation takes for it (one to four, no empty name, no blank). Its
  last check is that no block is left in any zone.
- `check_stamp.py`: 70 checks – that every build gets version numbers of
  its own, without Windows: the edits of `tools/Set-BuildVersion.ps1` are
  read from the script and applied to a copy of `version.h` (with LF and
  with CRLF line endings; each pattern must match once and change its line
  only: version, resource version, commit, ProductCode), the stamped header
  is compiled, and the package is checked for what an upgrade relies on
  (the UpgradeCode, removal of previous versions before the new files are
  installed, the uninstall action skipped during an upgrade, no setting
  with a value of the package's own that an upgrade would write back). The
  guard (`tools/Test-BuildStamp.ps1`) must be called by the WiX project,
  and its two patterns must tell a developer tree from a stamped one;
  `-PreBuild` must keep the numbers the pipeline stamped.
  `tools/mkarchive.py` is run on the last commit: the archive is "git
  archive" plus the lines the commit's own table stamps, carries the build
  number the rule gives and a ProductCode of its own, and comes out the
  same a second time. The PowerShell scripts
  in `tools\` and the inline scripts of `azure-pipelines.yml` run on the
  build machine; this check reads them as text for two mistakes
  that would otherwise only show there: brackets or quotes
  that do not balance, and a variable that is read but never assigned. The
  pipeline file is also checked for variables nobody defines and for tasks
  or demands that depend on the Visual Studio versions the server knows.
  Code signing is checked the same way, as text: a build of the solution
  calls `base\tools\Sign-WopiFiles.ps1` three times and no more - the WiX
  project for what the package packs (before it packs it, the files named
  in a list) and for the package (before it hands it to the wizard), the
  wizard's project for the wizard -, no C project signs its own program,
  the base library's sheet signs where `Base.sln` builds, and the pipeline
  checks before it publishes. The script names the certificate by its
  whole SHA-256 hash, finds it and checks the signer by it, gives all the
  files of a call to one `signtool` process, and has no path that signs
  without SHA-256 and a timestamp. What the script does with `signtool` is
  run as well, with a stand-in for it, where PowerShell 7 is installed
  (`base/test/sign_test.py`, 26 checks; `make check-sign` in `base/test`).
- The checks of the coding standards are the base library's, used by the
  server and the mail client alike (`base/test`, `base/tools`); where they
  look and the server's exceptions, each with its reason, are the server's
  `standards.json` (`base/tools/standards.py` says what the file holds).
  The base library's own sources are checked by its own run
  (`base/standards.json`, `cd base/test && make check`), the server's run
  reads them where it needs them - the base's control block types, its
  functions' side effects - and writes nothing there.
- `check_dsc.py`: how strings and data are passed. It reads the sources
  of `src/` and fails where the pointer and the length of one descriptor
  (32-bit or 64-bit) are passed side by side to anything but the system or
  the string routines, where a string constant is a C array instead of a
  `$DESCRIPTOR`, where a function takes a C string or a `char *` to write
  to, and where a function
  takes an address with a length after it - unless the function is listed
  in `standards.json` with the reason (the doors where memory arrives
  from LibreOffice or the system). What the compiler
  cannot check - both forms are valid C - a source check holds in place
  ([Strings and memory](#strings-and-memory)). It also holds the control
  blocks in place ([Coding standards](#coding-standards), rule 19): a
  local one is made before its first other use, a structure that holds a
  descriptor has a head, and the number of the types is the one the
  README names.
- `check_oscalls.py` (in `wincheck.sh`): the calls into the operating
  system ([Calls into the operating system](#calls-into-the-operating-system)).
  Every function outside the tree that the Windows objects refer to - and
  every one the worker looks up by name, read from its source - is in
  `test/os_calls.txt` with the objects that call it; a call that is not
  listed fails, and so does a line nothing calls any more - and so do the
  numbers the README gives of the list, where they are not the list's.
- `check_jumps.py`: the jumps ([Coding standards](#coding-standards),
  rule 17). It reads the sources of `src/` and fails where a
  `goto` leads to a label above it - the jump back that a second try used
  to be - and where a label is left that no `goto` of its function leads
  to. In the sources that have been brought to the whole rule ("strict" in
  `standards.json`) it also fails on a `continue`, on a `break` that leaves a loop,
  and when the number of `return`s that leave a function early is not the
  number that has been looked at - and where the README does not name
  exactly those sources. `--list <source>` prints every early
  return, loop break and continue of a source.
- `fnheader.py --check`: every function of `src/` and the setup wizard
  carries its header ([Coding standards](#coding-standards),
  rule 3), the parameters, directions and side effects in it still match
  the code, and every descriptor a product function reads is checked at
  its head (rule 15) - with the strict check unless NULL is a value the
  function is in fact given, and never with the optional one where the
  function reads the parameter without asking - and no call of the server
  hands NULL to a base function whose check is strict. After a change,
  `python3 -I base/tools/fnheader.py --config standards.json --write`
  brings them up to date and keeps the hand-written description and
  history.
- `check_projects.py`: 74 checks – the Visual Studio projects against the
  sources. The projects name their sources one by one, the Makefile takes
  `src/common/*.c`; a file added here and not added to a project passes
  every test and then fails to link on Windows. Each project must compile
  its part of the tree, every file it names must exist with that spelling,
  and the references between projects and solution must name each other by
  the right GUIDs. `BuildVersion` must compile nothing, run the stamp
  before it builds, never be skipped as up to date, and every other
  project must depend on it; the package must be built after the
  programs, the wizard after the package. The language DLLs are built by
  `wopiui.vcxproj` from one string table and nothing else (no source, no
  entry point, no library), once for each language of `languages.props`,
  through `languages.vcxproj`, after `BuildVersion` and before the
  package. The entropy daemon's project is in the solution, builds to
  where the server's programs are built, and the package is built after
  it. The package installs the three programs, the two licences and the
  icon, and a language DLL in `lang\<tag>\` for each language, and nothing
  else - no DLL of Windows -, and the pictures and the licence of its pages are files that exist;
  the list of the files the WiX project signs is what the package packs
  of programs, DLLs and PowerShell files - the three programs, the two
  files of the module, a DLL for each language -, no file more and none
  less;
  the two licences are the texts their names say, the licence page is the
  programs' and names both files, and every file of the tree that names a
  licence names the one of its place ([Licence](#licence));
  `common.props` sets the linker and its `/DEPENDENTLOADFLAG` in one place,
  under one condition, and the worker is linked with the stack of
  LibreOffice's own program. The package's settings pages
  (`Options.wxs`): a field for every setting in the wizard's order, a
  checkbox for each on/off one, under each the wizard's help text word for
  word, the rule for lists on each page with a list, plain texts that fit
  the page, Next writing each box into its setting as 1 or 0, the pages
  linked from the licence to the ready page and back, and each box
  starting as the command line, the registry or `setup.c`'s default has
  it. The settings of an installation are followed through every file
  that names them - wizard field, property and page field of the package,
  option of `wopisvc install`, registry value, README's table: the
  package's command line has exactly the options `setup.c` reads and
  exactly the properties the wizard passes; no property may be one of the
  placeholders of Visual Studio's dialog templates
  ([why](#why-the-settings-reach-the-install)); a checkbox of the wizard
  must start as the default `wopisvc install` writes. And every project,
  WiX source and manifest must be well-formed XML to a strict parser, the
  WiX project must name its output directory, the wizard is built as
  `OpenOfficeOnlineServer.exe`, asks for administrator rights itself and
  its manifest states the level in one place. The numbers of a build must
  reach the package: the WiX project reads version and ProductCode from
  `version.h` with two patterns that are applied to the file here, and the
  wizard's resource script includes `version.h`.
- `e2e.py`: 1054 checks (and those of a desktop section with `ONE_SAMPLE`) – discovery
  (proof keys verified as CSP blob and modulus; the four view actions, the
  icon, `requires` on `edit` only; with `EnableOneNote`, the app OneNote
  bound to the notebook's progid, to `.one` and - through its parent - to
  `.onetoc2`, and without it no such app), the OneNote view ([The OneNote
  view](#the-onenote-view)),
  viewing Word/Excel/PDF through LibreOffice, every request to the
  host carrying a valid proof signature (verified independently), hostile
  documents (HTML as `.docx`, random bytes, broken ZIP, linked external
  image – LibreOffice must fetch nothing), 18 refusal cases, concurrency;
  the languages ([Languages](#languages): the start page in each of the
  43, right to left where the language is, the choice by the weights of
  `Accept-Language` and the fallbacks, `Vary`, a message page and the
  editor in German - its bar, its ribbon and the texts of its script);
  the start page (links, embed code, escaping, viewers off, the version in
  the footer), static files under the address of the build and how they
  may be cached, a warning at every start for each switch that weakens the
  server and none without one; **tracing**: what a WOPI call carries
  (`Authorization`, client version, correlation id), a host that fails
  with its own reason and server name - the page's reference is the
  correlation id the host received and the reference of the one log line -,
  an access token that is not a Bearer token (a CR LF, a space, a byte
  beyond ASCII, `%`, `=` before its end) refused before the host is asked,
  and one of every character a Bearer token may have taken as it is, a
  notebook section whose Url carries a token with CR LF not asked for,
  a host that does not accept the signature (the line says what was signed,
  without the token, and what to run on SharePoint; the page says nothing
  of it), the three kinds of failure page, a failed conversion with the
  exit code in words and LibreOffice's own text, a document that names
  fonts the server does not have (it is shown, and its log line names
  them - also when what the worker wrote about them is far too long, has
  line breaks or is not text); **the server's own fonts**, with a font
  the test makes for itself, so that no machine has it: the font files
  of the directory reach a worker's profile as copies - not the text
  beside them, the link, the file in a subdirectory, the web page saved
  as `.OTF`, of which the log says that it was not taken -, the profile a
  worker is given has `FontAliases` as LibreOffice's replacement table
  and is still the XML file it was with `<`, `&` and a quotation mark in
  a name, and its macro settings with it (read back from a stand-in
  worker); then with the real LibreOffice: the self-test writes
  `logs/fonts.txt` and the font is in it, a document gets the font by its
  family's name, its full name and its PostScript name and none of the
  three is reported as missing, a name with an alias is drawn with the
  other font and not reported, an alias of an alias and a font nobody has
  are reported once each and without the alternative a Word file names,
  a font embedded in a document is used under the document's name for it,
  one embedded for preview and print only is not and is reported, an
  alias goes before an embedded font of that name, 260 files are 256 for
  a worker and the log says so, and a directory that is not there is no
  fonts and no error; **the OneNote page's font box** on that server:
  `GET onefonts` answers the names of `logs/fonts.txt` that a run can
  carry (a server with fonts named for it: 31 letters and a digit yes, 32
  letters and an ampersand no; a server without a self-test: none), a
  view that does not edit is answered 404, and in Chromium the box has
  OneNote's fonts and the server's that Chromium can draw - every one the
  machine has under that name, not the test's own font -, a font with a
  digit in its name chosen for a text is sent, saved into the section and
  shown by the box when the page is read again; **web fonts**
  (`webfonts_checks`), with fonts made for it - in the server's own
  directory, as the system's installed fonts (one of them under two
  names, as Windows keeps its own) and beside a LibreOffice: the log
  line with its counts, the copies in `webfonts` below the data
  directory and nowhere else - each a WOFF2 file another reader reads,
  none the bytes of a font file, the directory closed, what an earlier
  run left there gone -, the stylesheet with a rule for each font given
  and none for a restricted one, one for preview and print, one of
  symbols, one with a name no page can carry or one cut short, a font
  by its number with its headers, 404 for sixteen addresses that are no
  font's number in a OneNote session (other numbers, other names, paths
  with `..` in them plain and encoded, another session, a session of a
  Word document), a copy with one bit changed, another file in its
  place, a copy with a second name and a link where it was all refused
  and logged, the families in the font box's answer, the link and
  `font-src 'self'` in the pages of both kinds of view, the page's own
  font named with that font as a rule declares it after it, a font that
  may not be given named in the stylesheet by its two names and without
  a copy; 2400 requests for a view's
  stylesheet, 32 at a time, each answered (until 1.0.1780 one request in
  a hundred of those that came together was answered "not found": see
  `SessionIdleMinutes`); in Chromium the
  font box lists the fonts given and none that are kept, a text set in
  the font no machine has names the font and the copy and is drawn with
  the server's copy (fetched only then; a line of its letters is as wide
  as that font makes it), the bold of a font of many weights is the
  font's own, a font the machine has is drawn with the machine's own -
  the pictures a page without the server's stylesheet draws - and its
  copy not fetched, and the sandboxed page of a view that
  reads gets the font too; with a second Chromium whose machine has
  fonts filed under other families than the pages name them by
  (`webfonts_reader_checks`), a font the server does not have and one it
  may not give are drawn with the reader's own, by the page's rule and
  by the stylesheet's, and no copy is asked for; after the server has
  stopped the directory
  is gone; and a server with `OneNoteWebFonts` 0 makes no copies,
  links nothing and answers no font, and its pages declare their fonts
  themselves; a conversion that runs
  into the time limit (the log line has what the worker wrote down about
  itself, on one line; the page has none of it), a file name with line
  breaks that stays on its log line, and a request that came through a
  reverse proxy
  (`X-Forwarded-For`: one address, a chain, a long chain, two lines of
  the header, something that is not an address); a flood of 600 viewer requests that leaves a WOPI
  user served; the **self-test** at start (passing - a text, a
  spreadsheet, an Excel workbook and a PowerPoint presentation through
  the real LibreOffice - and saying which restrictions it did not test
  because they are switched off; without LibreOffice: the cause named,
  the sandbox ruled out, nothing left behind; workers that do not come
  back for the spreadsheet, for the workbook, for the presentation:
  which document, which ones before it, where the worker was, each try
  ended at its time limit, and the report whole behind a long text from
  the worker;
  `/hosting/heartbeats.ashx` after a test that passed and after one that
  failed, and what a probe leaves in the log; and with
  sandbox restrictions LibreOffice "does not run under",
  which the test platform stands in for - one, two, all three, two and
  three that only fail together, with three, two and one of them
  configured: every try in the report, each failure with its own reason,
  and what can stay on); a WOPISrc that is not a WOPI file address (other pages, dot
  segments, hidden slashes: the host is not asked); documents the host
  restricts (`RestrictedWebViewOnly`, `ProtectInClient`,
  `WebEditingDisabled`); and the **gate** on a server with four threads:
  with three documents on their way the health probe and discovery are
  answered at once, a fourth document and a second viewer document are
  asked to come back and are delivered when they do; Online Viewers
  from a web server (anonymous GET) and a file share, their refusals and
  error messages; Chromium: embedding allowed for the allowed host and
  blocked for another origin, the bar above the document (white over a
  line in Pantone 321 C, the logo loaded and 34 pixels high - asked of
  the browser, not read from the style sheet), the copy buttons, the embed code in an
  allowed and a foreign page, and the editor page itself against the mock
  worker, which writes down the input it is passed (the script runs and
  shows the document; the ribbon shows the font, the size and the style
  at the cursor and nothing is unsaved; a click gives the keyboard to the
  document and changes nothing; a typed key arrives and the page says
  "Unsaved changes"; Save, clicked while input is still on its way, saves
  all of it; after a key the page asks for its tiles again and is sent
  one band, after a command that changes no pixel none; 54 keys typed
  without a pause arrive in order; Ctrl+B, I, Z, A and Shift+Z are
  commands and Ctrl+S saves, with no letter typed for any of them; Shift
  and Ctrl travel with the keys that move the cursor, and Shift+Tab
  leaves the document; a composed letter arrives as a key and an emoji as
  text; a composition is typed as it grows and taken back for what it
  becomes; Ctrl+C, V and X take, paste and remove text; font, size,
  style, colours and alignment are chosen in the ribbon; a double click,
  a click with Shift and a drag arrive as what they are; the tabs and the
  zoom; a page whose session is gone says so; the same page in the window
  of a phone - as wide as the window, a tap for a click, the commands
  opened into rows; and with LibreOffice behind it - the ribbon says what
  LibreOffice says, typing is painted in bands, the saved document has
  the text; and a workbook - the headers are drawn, a click selects a
  cell, typing goes into it, the formula bar and the name box, a header
  selects its column, the grid goes on as it is scrolled, the save has
  it, and the sheets' tabs - one added, gone to, renamed, deleted after
  the question, the ribbon left as it was); **workbooks** with the real LibreOffice: the page of a
  spreadsheet, the cell cursor and the formula bar, the headers at two
  zooms and their bounds, typing, Return, the formula bar and the name
  box, cells pasted as text, the ribbon's commands and values (and the
  states LibreOffice reports for them), merging, rows inserted and
  deleted, AutoSum, a text's commands and keys refused, a formula that
  refers to a file of the server - directly and through `INDIRECT` -
  reading nothing of it, the saved `.xlsx` with formulas and values,
  walking through the cells leaving the workbook unchanged, a workbook of
  257 sheets and a text named `.xlsx` refused, a text refusing a
  spreadsheet's commands, and a LibreOffice that names no changed area;
  **sheets**: the page told them and the hidden one, a sheet gone to by
  place and name, a stale name and a hidden sheet not gone to, Ctrl+Page
  Up over the hidden one, a sheet added, renamed (and names Excel would
  not take refused), deleted and brought back with Undo, two editors on
  two sheets with a formula of one reading the other, the saved workbook
  with its sheets in order and the hidden one hidden, going from sheet to
  sheet leaving it unchanged, the last sheet shown not deleted;
  **the reading view** with the real LibreOffice: a text that is viewed
  gets the editor's page without anything that edits, its bar Print,
  Close and - where the user may edit - Edit in browser, the reason where
  an edit was asked for; it is loaded without a lock or any other write to
  the host, its pages are where LibreOffice lays them out, its tiles have
  the text, the poll works and input, paste, the selection, the lists, a
  sheet's area and save do not exist; Print is the PDF with the text, the
  PDF view is there for the page to turn into; two readers of one version
  share a LibreOffice and a reader of a new version has one of its own,
  as has every reader where the host names no version; the last reader
  to leave ends it and the log says so; an `.rtf` is read, a fourth text
  beyond `ReadingViewDocuments` is refused with a line in the log and
  shown as a PDF, a workbook named `.docx` is not read, an embedded view
  and a workbook's view stay PDFs, a document that may not be printed is
  refused; and in Chromium the document painted, "Page 1 of 3", End and
  Home going to the last page and back, a click and typing sending
  nothing, Ctrl+P and both Print buttons opening the PDF in a tab of its
  own, and a text that cannot be read turning into the PDF view; from
  0.30.620 its selecting and copying: from a point to a point, a word, a
  sentence, with Shift and a key, all of it, each copied, the document
  unchanged, and typing, the mouse, a command that changes, a value, a key
  without Shift and Backspace refused - also one of them among lines that
  select - and in Chromium a drag copied with Ctrl+C, Select all copied
  with the button, and nothing sent but lines that select; and with a
  LibreOffice as on Windows (`lokworker-deaf`, which now also has laid
  out half of a text when it is loaded and hands over what is not a page
  as black): the whole size at the first poll and transparency between
  and beside the pages;
  **workbooks LibreOffice draws black** (`lokworker-blank` paints them as
  LibreOffice 25.8 and later on Windows do): not edited, the page told
  why, the host lock given back, the log naming the defect and the remedy,
  a text on the same server edited all the same; and
  `WorkbookLibreOfficeProgramDir`: a workbook's worker started with that
  LibreOffice, a text's with the usual one;
  and the **write protocol** (`twrite` against
  the mock host): CheckFileInfo write flags, the lock lifecycle
  (Lock/RefreshLock/UnlockAndRelock/Unlock/GetLock) with 409 conflicts
  carrying the current lock, and PutFile storing the uploaded bytes under
  the held lock; and **in-browser editing** end to end against a
  LibreOffice-free mock worker (`test/mockworker.c`): discovery advertises
  `edit`, the host opens the editor frame, the session takes the host lock
  and loads the document, a tile comes back as raw RGBA, an edit is posted,
  Save writes the document back with PutFile under the lock, and Close
  releases it; **the editor's protocol** of 0.30 against the same mock
  worker, whose answers are fixed so that each can be compared with what
  it must be (the page is served as the files in `web/` are; input is
  answered with the document's size, the cursor, the selection and the
  states of the commands, the poll brings them to a page that does not
  have them and to no other; Shift and Ctrl with the keys that move the
  cursor and with no other, a click with Shift and with no other
  modifier; clicks, cursor keys and "select all" leave a document as
  saved as it was and a typed character does not; a font, a size, two
  colours and a style are set and come back as the state, and
  twenty-three values that are none are refused; pasted text arrives in
  one piece, and text with control characters, broken UTF-8 or more than
  65535 bytes does not; the lists of fonts and styles, whatever is in a
  name; a tile in 16 bands whose unpacked pixels are the tile's, no
  pixels when it is asked for again, one band after a typed character;
  a document that grows; the new addresses answer to their session and
  their method only); **co-authoring** (two editors on one document: separate
  sessions and LibreOffice views, a single shared host lock, one editor's
  change advancing the generation the other polls, Save under the shared
  lock, the lock released only when the last editor leaves; who is
  editing: each page given the names from the host, a colour each and its
  own entry marked, and again only when the list changed, the same user in
  two tabs listed once, a third editor gone from the list once the page is
  closed; in Chromium the circles in the bar, the list behind them, one
  circle and "+3" beside Save and Close on a phone); **two
  servers of a farm** (the second is refused by the host's lock while the
  first has the document open, and opens it once the first has given the
  lock back);
  the **id of the host lock** (the keyed hash of the document's address,
  computed again by the test from the server's key; no request to the
  host carries the session id; a server that is killed with a document
  open leaves its lock, another server is told the document is taken, and
  the server that comes back opens it at once under the lock it left);
  **keeping the host lock** (a document nobody types into has its lock
  renewed; a lock the host dropped is taken again when the file is
  unchanged; when the file changed meanwhile, or another application
  holds the lock, the session ends for every editor, nothing is saved
  over the other change and the other lock is left alone); **saving
  unasked** (a change is saved by the server a set time after it was
  made, with the token of the editor whose page polled, and not again
  while nothing changes; what the last editor of a document leaves
  behind is saved before the lock is given back, and a document that was
  only looked at is not saved); **one document does not hold up another**
  (while a document takes three seconds to open, another's poll and tile
  take milliseconds, and a second editor of the slow one waits and joins
  with one download between them; an open that meets the document's last
  session still closing is told to ask again; with a hung worker and
  twelve tile requests for its document, discovery and another document
  answer at once, nine of the twelve are asked to come back and three end
  with the worker);
  and the **Skype for Business broadcast** (discovery advertises
  `present`/`attend` for PowerPoint only; the presenter and an attendee get
  their roles in the frame, `slides.js` as it is in `web/`, the broadcast
  CSP allows the PDF iframe, the presenter advances the slide and the
  attendee's polled state follows, while an attendee cannot drive the show;
  a presenter who arrives later drives it from the slide it is at, and a
  page that is left has left the show); **workbooks in the reading view**
  with the real LibreOffice (0.30.650: the spreadsheet's page without a
  field to type into, Save or *+*; a cell and a range gone to by name and
  copied, the keys that move the cell cursor, a column selected; every key,
  click, value and command that changes something refused, and nothing
  unsaved or written to the host; a tab and Ctrl+Page Up over a hidden
  sheet; a second reader with a view of his own; in Chromium a click, Shift
  and a click, a drag and a header select, Ctrl+C copies, typing, Delete,
  F2 and a double click change nothing, the page sends only what selects,
  a tab shows a sheet and no tab is renamed), **a new sheet** that
  LibreOffice does not add the first way (the Windows-like test worker)
  asked for once more and coming, and the log line where none comes at
  all; **presentations** with the real
  LibreOffice (0.30.640: the reading view of slides and the meeting's pages
  with `slides.js` and `X-UA-Compatible`, three slides each painted as its
  part on its own colour, in packed bands, transparent beside the slide, a
  slide beyond the last refused; readers, presenter and attendee sharing
  one LibreOffice and one view, which a reader who leaves does not close;
  no input, pages, selection or save for them; in Chromium the slide fitted
  into the window, the small pictures, the keys, the buttons, Home, the
  slide show on black with a click going on and Esc ending it, Ctrl+P, the
  attendee following the presenter on and back with nothing to click, a
  presenter's page loaded again going on at the slide shown, and the PDF
  view or the PDF in the meeting's frame where a file named .pptx is no
  presentation; a presentation LibreOffice draws black is the PDF and the
  log says why, presentations use `WorkbookLibreOfficeProgramDir`, and a
  server without the reading view tells the meeting's page to show the
  PDF); and the editing flow against the
  **real** LibreOffice worker (a rendered tile as straight RGBA, typed text
  inside the PutFile body, a save arriving between a key's press and its
  release, two real views co-authoring one save, locks released, an
  allowlisted UNO command accepted by real LibreOffice, every key of
  the editor's key table sent to LibreOffice and judged by where the cursor
  went or what was deleted, and what the page of 0.30 is told and can ask
  for: the cursor, the document's size and the states of the commands of
  a document that was only opened - which is not unsaved -, the cursor
  with the answer to the input that moved it, a selection made with Shift
  and its text, bold, font, size, colour, highlight and paragraph style
  applied and reported back, the lists of LibreOffice's fonts and the
  document's styles, pasted text with an emoji in the document and in the
  file that is saved, Ctrl moving by a word, a tile of text in bands -
  27 KB of a megabyte, 145 bytes when asked for again, one band of 6 KB
  after a typed letter -, and a page break that makes the document
  longer; and once more with `lokworker-deaf`, a build of the worker for
  the tests that hears nothing LibreOffice says to the view the document
  was loaded with, and from no view which areas changed - what the first
  Windows server showed: typed text was in the document and on no page,
  and saves failed. Typing must be answered as a change, the tile must
  show it - also on the page in Chromium -, and a save must hold it);
  and **crash
  recovery** with the mock worker's failure modes: a worker that exits while
  two people edit (both told "ended" with the time of the last save, the host
  lock released at once, a reopen starting a fresh worker, the old editors
  leaving without touching the new session's lock), a worker that hangs (the
  request ends at the deadline, the process is killed and reaped, another
  document stays responsive meanwhile), a worker that dies while nobody types
  (noticed by the events poll, or by the next keystroke - which must end the
  session, not the server), the input allowlist (macro and script
  URLs, other commands, command arguments, Ctrl with a key that does not
  move the cursor and Ctrl+click are refused), several events in one request (applied in the order of its
  lines, and none of them if one is refused) and the bounds of what is
  passed on to LibreOffice (a tile
  beyond 1024 pixels, beyond a zoom of 1 % to 800 % or beyond any page; a
  mouse event that is no click or move with the left button; a number
  that is no character - one request just beyond each bound, and the tile
  request that used to end the real worker); a worker that puts a link to
  another file where its saved document belongs (nothing is uploaded);
  and a **long session** with the real worker under the limits
  production puts on a worker (the test platform sets them like the job
  object does: memory for every worker, processor time for a conversion):
  three times the edit worker's memory limit in tiles goes through one
  worker, which must hold no more afterwards than before, and typing goes
  on until that worker has used more processor time than a conversion is
  allowed - it must still answer, and the document must save. At the end
  every server of the run - forty - is stopped the way the service is
  stopped and examined: it must exit by itself with status 0, with no
  report of a sanitizer or of the runtime's heap check in its log, with
  nothing left in its zones, and with no command LibreOffice did not carry
  out in its log but the mock worker's one. (The one a test kills on
  purpose cannot stop in order; its log is examined like the others.)
  From 1.0.1830 the run starts the entropy daemon itself (the Linux build
  of `base/entropyd`, which `make check` builds first) and a test server
  that asks it: the server's log must say where the daemon is asked and
  that the random numbers come from it; the daemon's log must have the
  server's requests, by its process id, when a document is opened - and
  when sixteen are opened on eight threads -; with the daemon stopped
  documents must open as before, with one warning in the server's log
  and not one for each request; and five seconds after
  the daemon is started again the server must ask it, take its bytes and
  say so ([The server's random numbers](#the-servers-random-numbers)).
- `check-syms`: nothing of the C library in the product code and the base
  library's modules but the system calls `base/test/check_calls.py` and
  `test/calls-linux.txt` allow with their reasons, at -O2 and
  -O0, with gcc and clang (`wincheck.sh` does the same for the Windows
  objects).
- `check-webfont`: the reader of font files and the writer of the WOFF2
  copies the pages of OneNote are given (`src/common/webfont.c`;
  [Fonts for the pages of OneNote](#fonts-for-the-pages-of-onenote)).
  `test/webfont_check.py` makes 29 sample font files that each say one
  thing the module has to tell apart - what a maker allows (installable,
  editable, preview and print, restricted, two and three of the bits at
  once, bitmaps only), weight and the three ways a font says italic, a
  character map of symbols alone, outlines as CFF, a collection of three,
  a digital signature, names for the Macintosh only or Japanese for
  Windows, names no page can carry, tables missing, a file cut short -,
  has the harness (`test/webfont_test.c`) say what the module reads of
  each and write its fonts as WOFF2 files, and reads every one back with
  fontTools, which decodes the stream with the Brotli library (the Python
  modules `fonttools` and `brotli` are needed): the same tables, byte for
  byte. Then 15000 rounds of the module on damaged copies of five of the
  samples, under the sanitizers: a damaged font file is refused or read,
  and the process does not stop. `make check-webfont
  WEBFONT_DIRS=/usr/share/fonts` checks the font files of a machine the
  same way (376 fonts of 308 files where this was written, TrueType, CFF
  and collections of East Asian fonts among them).
- `check-pe`: 10540 checks – the one part of the worker's Windows-only
  watch thread that reads a file format, and so the one part that can be
  run without Windows: the names of the functions a thread is in, taken
  from a loaded module's export directory (`src/worker/pe_names.h`).
  clang compiles `test/pe_names_dll.c` for Windows and `lld-link` makes a
  DLL of it - 1307 exports, among them one without a name, a forwarder
  and leaves without unwind data, and between the exported functions
  ones that are not exported; `pe_names_test` lays the file out as the
  loader does and compares every answer with what `llvm-readobj` reads
  from the same file. Then it damages the directory - counts and
  addresses that point anywhere - and asks again: the code reads the
  memory of a process that a document may have taken over. Skipped, with
  a line that says so, where clang, `lld-link` or `llvm-readobj` is
  missing.
- `check-loop`: 109 checks, twice – how the worker has LibreOffice's main
  thread make its calls on Windows (`src/worker/loop_call.h`): the path of
  every conversion there.
  `test/loop_call_test.c` runs it against a stand-in for what it uses of
  Windows - windows that belong to threads, a queue of posted messages
  and a loop that hands them to the window's procedure, messages sent
  from thread to thread, events. Which window is taken, among those of
  other workers; each thing that can keep the worker from taking it, and
  the reason it then gives; that a call is made once, by the loop's
  thread, and its result comes back - 20000 times in a row, and among
  messages that other threads post and send to the same window, every
  one of which has to reach LibreOffice's procedure unchanged; a call
  from inside a call; the loop run from inside a call, as LibreOffice
  runs it while a document loads; what is sent to the asking thread
  while it waits; a wait that wakes for nothing and one that fails; a
  window that is gone. Built with AddressSanitizer and
  UndefinedBehaviorSanitizer, and a second time with ThreadSanitizer:
  the code shares memory between two threads without a lock, ordered by
  the message and the event, and that is what ThreadSanitizer judges
  (that second run is skipped, and says so, where the compiler has no
  ThreadSanitizer). Each of 31 faults put into the code on purpose - the
  event set before the call is made, the old procedure stored after the
  replacement, sent messages not taken while waiting, and so on - makes
  it fail. What it cannot show is that Windows does what the stand-in
  does.
- `tools/mk_selftest_docs.py --check`: the Excel workbook and the
  PowerPoint presentation of the self-test are in the source as bytes
  (`src/common/selftest_docs.h`); they are the bytes that script makes
  from the XML it contains.

**What watches memory in these runs.** The test server, the unit tests and
the WOPI client driver are built with AddressSanitizer and
UndefinedBehaviorSanitizer (the worker is not: it loads LibreOffice into
its process). Those two see the stack, global data and malloc memory - and
the product has no malloc memory. Its strings and buffers come from the
zones of vmsrt, which are mapped pages that AddressSanitizer does not
watch and LeakSanitizer does not count. So the tests use what the runtime
has itself:

- every test program runs with `VRT_VM_CHECK=full,abort`: the runtime
  verifies all blocks of a zone at every allocation and release and ends
  the process at the first block whose end was written over. Without it
  such a write is only reported as a status of the release, which hardly a
  caller looks at - a one-byte overrun planted in the session table for
  this purpose passed every test before, and stops the first one now;
- leaks are found by counting: the unit tests, the client driver and
  every server must end with no block in any zone. For that the test
  server shuts down like the service on SIGTERM instead of being killed.
  LeakSanitizer does the same for the malloc memory of the test harness;
- a fault report or a program error in a server's log fails the run with
  its first line (`%DSC-F-ACCVIO, ...`, `%STR-F-ILLSTRCLA, ...` - from
  0.53.0; before, such a server showed only as an exit status, SIGILL,
  among the servers that did not stop with 0).

Not found by either: a read past the end of a zone block, and the use of
one after its release.

`make check-tsan` builds everything a second time with ThreadSanitizer and
runs the unit and end-to-end tests on that build (about two minutes).
`make check-warm` runs the end-to-end tests with [warm
workers](#warm-workers) in every server, as a service has them by default
(`WOPI_WARM=3`, `WOPI_WARM_PCT=10`); the ordinary run has none but in its
own section (`warm_checks`), so that the other sections see the workers
they start and no others. The tests count the workers of documents either
way (`e2e.py`, `serving_workers`). `make check-all` runs these, the
ordinary check and the fuzz targets. A data race ends the server with a status of its
own and leaves a report in its log, and the suite fails on either. All
builds have their uninitialised local variables filled
with a pattern where the compiler can do that
(`-ftrivial-auto-var-init=pattern`): a structure handed on half-filled then
fails a test instead of working because the stack happened to hold zeros.

`test/wincheck.sh <mingw-w64-headers>` type-checks all Windows code
against the mingw-w64 headers and repeats the symbol check on Windows
(COFF) objects – the closest one gets to the Windows build without Windows.
With the same objects it puts each program together the way its project
would have the linker do it (own sources, and from the referenced
libraries what a symbol asks for): a symbol left over that another source
of the tree defines is a source missing from a project, named with the
file it is in. And it holds the release objects against `test/os_calls.txt`
(`check_oscalls.py`): what they call outside the tree is what the list
says, no more and no less ([Calls into the operating
system](#calls-into-the-operating-system)).

### On Windows, with SharePoint

Every update is tested on Windows before the GitHub repository is updated
with it: the build runs on **Windows Server 2025** (Desktop Experience)
with **SharePoint Server Subscription Edition** and **SharePoint Server
2019** as its hosts, each of them in a **single-server** and in a
**multi-server** deployment - four deployments in all. An update that has
not passed all four is not published. The tests above cannot stand in
for this: they run the portable core on Linux against a mock host, and
`wincheck.sh` compiles the Windows code without running it.

**All tests on Windows are done, with every sprint, by the project's
owner** - the designer named in the header of every function - **on a
live system with SharePoint on premises and with the OneNote app for
Windows.** What the tests of this tree cannot show, because they run on
Linux, is tested there: the package installed, the services started,
the documents of the farm's libraries shown and edited, and for OneNote
the same notebooks opened in the OneNote app for Windows after this
server has changed them - a page added, moved, indented or taken out, a
version deleted, a text set in another font is looked at there, in the
program the notebooks belong to. A build that does not pass is not
published. What such a run showed is under [Release 1](#release-1).

### The OneNote view

With `EnableOneNote` set, discovery offers the app OneNote (see the
configuration table) and `/oo/onenote` answers its actions. A host opens a
notebook there with the address of a folder (`.../wopi.ashx/folders/<id>`
on SharePoint) or one section with the address of a `.one` file. For a
notebook the server asks the host for the folder's name (CheckFolderInfo)
and its files (EnumerateChildren): each `.one` among them is a section,
and the `.onetoc2` is the folder's **index** - the order of its sections
and section groups, their colours, and the groups' names. A section group
is a folder of the notebook's folder; MS-WOPI gives two ways to list one,
and which of them SharePoint uses is not written down, so both are taken:
a listing may name a folder (an entry whose `Url` is a WOPI folder's), and
a folder may be listed by its path from the notebook's folder
(EnumerateChildren of the notebook with `X-WOPI-RelativeTarget`, the path
in UTF-7 as MS-WOPI asks). The log line of each view says which way the
host took.

An index keeps the names of groups deleted long ago, and OneNote Online
shows none of them - so a group only the index names is shown only if the
host has it. A host that lists folders lists them all: there such a name
is not asked for at all. From a host that lists no folders it is asked
for by its path, and left out if the answer is 404, an empty listing (a
group OneNote made has its own index at least) or the notebook's own
listing (what a host may answer for a path it does not have). If every
path is answered with the notebook's own listing, the host ignores the
header, and the log says that instead.

The index is read by a worker too (`lokworker` with a `.onetoc2`,
`src/one/onetoc.c`). OneNote writes it as a revision store; SharePoint
keeps it as an empty desktop index of 1216 bytes followed by the index in
the server packaging, which is what is read then. An index carries entries
of sections and groups that were deleted: an entry counts only if the
index's root names it. An index that cannot be read costs the folder its
order and its colours, not its sections.

A section is fetched (GetFile, at most `MaxFileSizeMB`) into the job
directory and read by a **worker** when its tab is first chosen - or,
within bounds, ahead of that for the colour of its tab ([Read ahead, for
the colours of the tabs](#read-ahead-for-the-colours-of-the-tabs)) - and
not when the notebook is opened: a notebook can hold hundreds of megabytes
of sections. `lokworker` sees the `.one` and, without loading LibreOffice,
reads the section with `src/one` and writes its pages as HTML
(`src/one/onehtml.c`); the result is kept for the session, so a section is
read once however often it is shown. A file from outside is taken apart in
the sandbox, not in the service. A notebook holds at most 512 sections and
groups, groups 8 deep; what lies beyond is left out, and the log says how
much.

A section comes in one of two forms, and both are read. One that OneNote
saved into a folder is the revision store ([MS-ONESTORE] 2.1-2.6). One that
SharePoint keeps - and hands out as it keeps it - is in the **server
packaging** ([MS-ONESTORE] 2.7, 2.8): the same objects, carried as the data
elements of the File Synchronization via SOAP over HTTP protocol
([MS-FSSHTTPB]: storage index, cell and revision manifests, object groups).
SharePoint gives no way to download a section in that form by hand, so
`src/one/onepkg.c` was written from those two specifications, without a
file from SharePoint to try it on; `test/one_pack.py` writes the packaging
from a desktop section by the same specification, and the two forms of a
section must render to the same HTML (`make check-one`). A picture is read
in each form the package may give it: its Object Data BLOB whole or cut
into Data Element Fragments, the bare file or its FileDataStoreObject,
named by the BLOB reference or only by the BLOB declaration, with or
without FileDataObject_GUID. What SharePoint 2019 writes was
checked against sections copied out of its library by WebDAV: a BLOB's
bytes carry their length in front of them, a page's version history is
kept in object-space cells of other contexts (only the default context's
cell of a space is read, as the desktop form's default context is), and a
page made in a browser has its text as `TextExtendedAscii` (read as
Windows-1252) rather than `RichEditTextUnicode`. In the desktop form, the
objects OneNote declares read-only (a paragraph's style, the pen of a
stroke of ink: `ReadOnlyObjectDeclaration2RefCountFND`) are read as well.

**Through cobalt, as OneNote Online reads a section.** OneNote Online does
not take a section by GetFile: it asks the host through MS-FSSHTTP
("cobalt") - MS-WOPI's ExecuteCellStorageRequest, a POST to the file with
`X-WOPI-Override: COBALT` whose body is MS-FSSHTTP's `Body` element: XML
(`RequestVersion`, `RequestCollection`) in which a `Cell` sub-request
carries the binary request of [MS-FSSHTTPB] as base64 text. Its `Url`, the
file's name in the XML, is the WOPISrc as a full address (scheme, host and
path, without the query string that carries the access token): the address
the request itself goes to, under the name by which the host is published
and which passed `AllowedHosts`. No other name of the host is ever used -
an internal server name is not reachable from this server through a zone
firewall - and a `Url` of the path alone made SharePoint's own logging fail
(a `UriFormatException` on every request). The host's
answer is the `Body` element of a response, holding the binary answer as
base64 too - or that XML in a SOAP envelope, or as MIME with the binary in
a part of its own that an `xop:Include` names, or that MIME as a whole
message, its own headers first: SharePoint Server 2019 answers so, a
`Content-Type: multipart/related` that names the boundary before the parts,
though its HTTP answer's Content-Type says `text/html`. The worker reads all
four (`src/one/fsshttp.c`), and an error code in the XML (a sub-response's
`ErrorCode`, a SOAP fault) goes to the log. An answer the worker cannot read
is logged with its size, its first 24 bytes and the HTTP answer's
Content-Type and Content-Encoding, so that its form is named by the log
line alone; every WOPI call asks for an answer without a content coding
(`Accept-Encoding: identity`), as this server decodes none. The view does the
same where the host offers it: CheckFileInfo of the first section shown
says so (`SupportsCobalt`), and the log says once, for each notebook, which
way its sections are read. A section is then asked for by a Query Changes
of the whole storage - its bytes are a constant (`src/common/wopi.c`),
shaped and checked byte for byte after the example request in
[MS-FSSHTTP] 4.3.1 - and SharePoint's answer carries the same data
elements as the packaging, which the worker reads with the same code
(`one_pkg_read_cobalt`, `src/one/onepkg.c`); the log line of a section shown
says `read: cobalt (MS-FSSHTTPB)`. A section the answer does not give whole
is read by GetFile instead and the log says why: an answer that is partial
(the host would have to be asked again with what it sent, a second round
not made yet), that reports an error, or that holds no data elements. A
host that does not answer the request, or answers it with another status
than 200, is not asked through cobalt again for that notebook. An edit is
saved through cobalt too ([Editing a section](#editing-a-section)).
A section is created through it too ([Adding a section](#adding-a-section)).
Like the reader of the packaging, the reader of the
answer and the writer of the Put Changes were written from the
specifications without SharePoint to try them on: the test host answers
with what `test/one_pack.py` makes (`cobalt_answer`) and applies a Put
Changes as the specification describes it (`cobalt_apply`: the expected
storage index compared, the changed mappings merged), reading the request's
XML as strictly as it is written and answering in each of the three forms
(`fsshttp_request`, `fsshttp_answer`); and the readers are fuzz targets of
their own (`fuzz_cobalt` for the binary, `fuzz_fsshttp` for the XML around
it). The first version of this sent and expected the bare binary, as if the
host handed the body to a binary interface; MS-WOPI says otherwise.

The service puts the notebook together the way OneNote Online - Office
Online Server's OneNote - shows one, measured against screenshots of it
showing the same notebooks: a column of section tabs, each with a bar at
its start; beside it the page list, the page shown white; and one page at
a time on a white canvas. The notebook's name is in the frame's bar, not
repeated in the view.

- The tabs: a folder's sections in the order of its index (those it does
  not name after them, by name), then its section groups by name, the
  recycle bin (`OneNote_RecycleBin`) not shown. A group is a row with a
  triangle that opens and closes it (`<details>`, no script); what is in
  it is indented, each level as OneNote Online indents it. The groups of
  the section shown are open, the others closed.
- The colours: a section's colour is the one its file gives (its section
  metadata), or the index's before the section is read. The tab of a
  section that is not read yet and has no colour from the index is grey
  until the section has been read ahead, which a page asks for as soon as
  it is shown ([Read ahead, for the colours of the
  tabs](#read-ahead-for-the-colours-of-the-tabs)). OneNote Online
  does not draw the stored colour itself: from it come the bar, a tint for
  the chosen tab and the page list, and a paler one for the column. For
  the four colours measured on its screenshots the view uses OneNote
  Online's very values (yellow `#FFD869`: bar `#F2A82F`, tint `#FFE8BF`,
  column `#FFFBF1`; green-grey `#91BAAE`: `#4AB9D2`, `#C5E3EA`,
  `#E9F6F8`; and the bars of two purples); any other colour is derived the
  same way (more saturated for the bar; the tints 35 % and 10 % of the bar
  over white). A section of no known colour has a grey bar.
- The pages: those the section lists - the page series of its current
  state, in their order. SharePoint's file of a section keeps the spaces
  of pages deleted or moved, which OneNote does not list and the view
  does not show. A subpage's link is indented, 20 pixels a level.
- A name longer than its tab or link is cut at the column's edge, as
  OneNote Online cuts it, without an ellipsis. Tabs and links are in
  Segoe UI 10 pt, as there.
- Where the view edits, OneNote Online's band is over the tabs and the
  page list, at its place and size - "+ Section" over the tabs, the search
  box and "+ Page" over the page list, in the browser's language -, and
  the rows below stand where they stand in OneNote Online, the first 90 px
  under the band's top. The read-only view has no band (from 1.0.1590;
  before, it was there in grey): it adds nothing, and searching needs
  script, which its policy does not allow (the browser's own search,
  Ctrl+F, finds text there).

A page is laid out as OneNote lays it out: every element where the file
puts it ([MS-ONE] gives offsets and sizes in half-inch increments, 48 CSS
pixels each). The title block - the title in Calibri Light 20 pt over a
grey line at least 250 pixels long, the date and time in grey 10 pt below
it - stands at the page's margin (`PageMarginOriginX/Y`); the outlines
stand at their offsets from the page's corner, as wide as in OneNote, with
the text in Calibri 11 pt and an empty paragraph as an empty line; the
ink lies over them. On the notebook it was measured with, the picture,
the ink, the date and the time land on the very pixels OneNote Online
draws them at, and the title within one. The canvas is a CSS grid of one
cell that every element stands in, moved to its place by its margins: the
cell grows to hold them all, so the page scrolls to its last element. A
text that comes out taller in the browser than in OneNote (another font)
can run into the element below it, as it would on OneNote's page.

Ink is drawn. [MS-ONE] does not describe it; what the reader takes from
it (`src/one/onemodel.h`, `one_stroke`) was read from the real sections
and checked against OneNote Online's drawing of the same page: an ink
container lists strokes, a stroke has a path and refers to its pen - the
colour, the tip's size and shape, the transparency (a highlighter is a
rectangle at half transparency), and the path's dimensions as Ink
Serialized Format describes them. The path is a run of variable-length
numbers - a count, then all x and then all y, each the difference from the
one before - in HIMETRIC (0.01 mm), on the page from its corner. Each
container is an inline SVG in those coordinates, which the browser
scales; a stroke whose path does not decode is left out, and the page
says that it has ink not shown.

The view runs no script. Each section is a document of its own: the
frame shows `view.html`, which is the first section's, and a tab leads to
`s<n>.html` beside it - the tabs of the whole notebook, that section's
tab marked, and its pages. Within a section the page shown is the one the
address names: each link of the page list puts the page's place
(`#s<section>-<page>`) into the address, the page so named is the CSS
`:target`, and `:has()` marks its link; with no page named the first page
is shown, and the back button goes back a page or a section. A document
is put together when it is asked for, so the tabs show the colours of
every section read so far, and it asks for those of the others ([Read
ahead, for the colours of the
tabs](#read-ahead-for-the-colours-of-the-tabs)). A section that could not
be read keeps its tab, which leads to a page saying so; a number no
section has is not found (404). Each document is served so:

- every piece of markup is the server's own; text from the section is
  escaped, pictures are `data:` URIs of PNG or JPEG only, and a drawing of
  ink is numbers and constants;
- it is served under `default-src 'none'; img-src data:; style-src
  'unsafe-inline' 'self'; sandbox allow-popups
  allow-popups-to-escape-sandbox`: no script, no form, no origin, nothing
  loaded but stylesheets of this server - the drawings of the note tags
  (`onetags.css`, from 1.0.1620) and, while there is something to ask for,
  the colours of its tabs -, and only a link of a page opening in a page of its own, an ordinary page (from
  1.0.1570; before, a click on a link did nothing). Should a worker ever
  be made to write something else, the
  policy still holds (the edit action's pages, which run the server's own
  script: [Editing a section](#editing-a-section));
- a page's elements are written in the order of their vertical offset -
  the order a reader and a screen reader take them in - and placed by the
  style, the ink last.

Each section is fetched with the token EnumerateChildren gave for it, and
only from the notebook's own host: a section address on another host is
skipped and logged (`OneNote: section skipped`), because a token is never
sent to a host that did not issue it.

##### Read ahead, for the colours of the tabs

A section's colour is in the section. So the tab of a section that had
not been read was grey, and got its colour only when it was chosen. A
page whose notebook has such sections now asks for their colours as soon
as it is shown: a stylesheet of its own, `s<n>.css` beside `s<n>.html`.
To answer it the server reads those sections ahead - as it reads a
section whose tab is chosen, and keeping what it read, so that such a tab
opens at once when it is chosen later - and the answer is a rule for the
tab of every section whose colour is then known (`onenote_tints`). The
page does not wait for it: the link stands at the end of the page, where
a browser shows the page first and gives the tabs their colours when the
stylesheet has come (tried in Chromium, in the sandbox of the view's
policy). Where the view edits, the page only says that there is something
to ask for (`data-ahead` on its body) and its script adds the link: a
stylesheet the parser finds holds a deferred script back until it has
come - there the script ran two seconds late, with the page not to be
edited meanwhile.

A section is read whole for its colour, and a notebook can hold hundreds
of megabytes of sections - the reason a section is read only when it is
chosen. Reading ahead keeps to that reason; it has bounds, and gives way:

- **64 MB a session**, by the sizes the host states (CheckFileInfo, asked
  before a section is fetched). A section that does not fit into what is
  left of them is not read ahead; nor is one larger than the server reads
  at all (`MaxFileSizeMB`), one the host states no size for, one whose
  address cannot be used, and one that could not be read. Such
  a section keeps its grey tab until the tab is chosen - then it is read
  as before - and is not tried ahead again in that session.
- **Ten seconds a request**: no section is begun after that. The next
  page asks again.
- **What is seen first**: the sections whose tabs the asking page shows -
  the notebook's own, and those of the groups that hold the page's
  section - before those in groups the page shows closed.
- **Not what is known**: a section the index gives a colour has its
  colour, and is not read ahead.
- **The user first.** A session's work - one fetch, conversion or section
  read at a time - is taken in line (`sess_work`). The platform's mutex
  keeps no order: Windows documents of its SRW locks, which the service's
  mutex is, that it guarantees no order among the threads that ask; and on
  Linux, where the tests run, a thread that gave the work back and asked
  for it again at once had it again, and one that waited had it after all
  200 turns of the other. In line it has it after the turn under way
  (`test/unit.c` has both threads, and fails without the line). So a
  request that reads ahead, one section a turn, lets a request of the user
  in between two sections. And when a tab is chosen, the reading ahead
  ends with the section it is at: the page it read for is gone, and the
  new page asks again.
- **A slow request**, like the reading of a section that is chosen: it
  needs a place at the gate. Without one the answer is 503, and the tabs
  keep their grey on that page.

What could not be read ahead is no warning in the log: nobody asked to
see the section. It is one when its tab is chosen and the section is read
again. A host that did not answer for a moment so costs no section its
page.

Not built: asking for the colour alone. [MS-FSSHTTPB] has a Query Changes
scoped to one cell (2.2.2.1.3, Cell ID), which could ask for less than
the whole section; what SharePoint answers to it is not known here.

The log says per view `OneNote view ready: <n> sections, <g> section
groups`, then what was left out (`, left out: <count>`) and how the host
gave the groups: `; groups as folders of the listing`, `; groups listed
by their path (X-WOPI-RelativeTarget)`, `; the groups the index names
could not be listed: the host answered X-WOPI-RelativeTarget with the
notebook's own listing` (a host that does not know the header - only the
groups its listings name are shown then), and `; groups the index names
that the host does not have: <count> (...)` (groups deleted, which the
index still names), with what the host answered for them: `not among the
folders it lists`, `not found`, `an empty listing`, `the notebook's own
listing` or `failed`, each with its count. An index or a group that could
not be read has a line of
its own (`OneNote: index not read`, `OneNote: section group skipped`,
`EnumerateChildren failed`). Per section that failed the log says why
(`GetFile failed`, `OneNote: section not
shown: <name>: worker exit code 17: the OneNote section could not be read
...; the worker says: ...` with what the reader found - for the server
packaging the reasons begin with `packaging:`, and a password-protected
section is named as one). A section that was shown has a line too when it
came in the server packaging or a picture of it is missing: `OneNote:
section shown: <name>; the worker says: OneNote: read: ...` - how many data
elements, fragments, object spaces, objects and file data objects the
package held, how many of these had their bytes, how many pictures
were shown, were of a kind not shown (with their first bytes) or had no
bytes, and how many strokes of ink there were and how many of them could
not be drawn. Reading ahead has lines of its own: per request `OneNote:
sections read ahead for the colours of their tabs: <notebook>: <n> read,
<n> left for when their tabs are chosen, <n> not begun` - with the reason
where some were not begun: `another page was asked for, which asks
again`, `the time of a request is over, the next page asks again` or `the
service is stopping` -, per section left `OneNote: section not read
ahead, read when its tab is chosen: <name>: <why>` (its size and what was
left of the 64 MB, or that it is `more than this server reads
(MaxFileSizeMB)`; `the host did not say how large it is
(CheckFileInfo)`; why its address cannot be used; or why it could not be
read, in the words of a section not shown), and `OneNote: section read
ahead: <name>; the worker says: ...` where a section shown would have its
line.

`e2e.py` checks the view against its mock host: the folder calls, the
tokens of the sections, the section on another host, the policy of the
page, a notebook none of whose sections is readable, the edit action's
note, that a folder is asked for only by the OneNote action, and a
section in the server packaging (`one_pack.py --sample`, made in the
test): its pages in the section's order - the second a subpage, and a
page no page series names (a deleted one) left out -, each as its current
revision has it, with its picture, one-byte text, and no page of its
version history; its colour;
the title block at the page's own margin and at OneNote's, an outline at
its offset, and ink - a line and a dot with one pen, a highlighter, and a
stroke whose path is cut short and is left out, the page saying so - as
the exact SVG it must be; and a damaged one, whose reason is in the log.
In Chromium it checks the navigation: the first page to begin with, the
one a link names, the back button, and which tab and link are marked, in
OneNote Online's colours; and where the title, the outline and the ink
stand on the canvas, to the pixel. A notebook with section groups
(`onenote_group_checks`, the indexes made by `one_pack.toc_file` in
SharePoint's form) is checked for the order of OneNote Online - the
sections by their index, one the index does not name after them, then
the groups by name, the recycle bin hidden -, for both ways of listing a
group (a folder in the listing, and a path in `X-WOPI-RelativeTarget`,
with a name UTF-7 has to encode), for a group the index names and the
host does not have, for a host that ignores the header, for the log line
of each, and for loading on demand: the view fetches the indexes and the
section it shows, and no other. In Chromium a group opens by its row,
shows what is in it indented as OneNote Online indents it, and a section
in it is a document of its own. Reading ahead (`onenote_ahead_checks`,
sections of the sample in four of OneNote's colours): the page of a
notebook has only its own tab coloured and asks for the others; the
stylesheet's rules, and that each section was asked for its size and
fetched once, in the order of the tabs; a section read ahead shown
without the host being asked again; a page with nothing to ask for; the
bounds - a section that does not fit into the 64 MB, one larger than the
server reads, one without a size, one the host refuses, one on another
host and one that cannot be read are left, logged with the reason and not
as a warning, not tried again, and read when their tabs are chosen; a
notebook of more sections than a request has strings for, were those of
each read not given back; a section the index gives a colour
not read ahead, and shown in its file's colour once it is read; the tabs
the asking page shows read before those of a closed group; no section
begun after ten seconds (sections the mock host takes 2.6 seconds each
to hand out), the rest read when the next page asks; and a tab chosen
meanwhile read after the section under way, the reading ahead ending
there. In Chromium, in both views: the page is there - and, where the
view edits, can be edited - before the stylesheet has come, the other
tabs grey, and every tab has its colour when it has. With
`ONE_SAMPLE` pointing at a section OneNote wrote (as for `make
check-one`) it also checks the pages of that section: the title as the
heading at the page's margin, the picture inline, the ink drawn, the list
of sections. `onenote_edit_checks` edits a section in the server
packaging through the edit action: the marked runs, the policy and the
script of the page, a save of two runs (the host's calls in their order,
Lock to Unlock, and the section the host then holds read back with the
new texts), a save in the one-byte form, a text the writer refuses, a run
changed meanwhile (`conflict`, the section left as it was), a section
somebody else has locked, a user who may not change it, requests that are
not right (400), and that the view action has no save; in Chromium, a
paragraph typed into, left, and saved on the host.

#### Editing a section

With `EnableOneNoteEditing` (and `EnableOneNote` and `EnableEditing`) the
edit action shows the same view, and the text of a section's paragraphs
and titles can be changed in it. Until 1.0 the bar said that this was a
test version; it no longer does. In a section read through cobalt, outlines, pictures and the ribbon
are edited as in OneNote Online ([Editing pages: the ribbon, outlines,
pictures](#editing-pages-the-ribbon-outlines-pictures)); what follows here
is the editing of single runs - titles, and the paragraphs of outlines the
page cannot rebuild (ink or an attached file in them) or of a section not
read through cobalt: a paragraph is one run of text there, so Enter does
not begin a new one (Shift+Enter is a line break in it, as in OneNote),
nothing is formatted, and nothing is added to a page, moved or deleted. A
section can be added to the notebook ([Adding a section](#adding-a-section)),
a page to a section ([Adding a page](#adding-a-page)). The view action, and
an embedded view, stay read-only.

What can be edited is what the section writer can save
([The OneNote library](#the-onenote-library)): a run of rich text whose
text the section holds, in Unicode or in OneNote's one-byte form - whose
new text must then be written in Windows-1252, or the run is not saved. The
page marks each such run with its identity (`data-k="<object space>.<n>"`
on its `<p>` or on its title's `<h3>`; `onehtml.c`, `key_attr`), and its
script (`web/onenote.js`) makes it editable. A paragraph that was changed
is saved when it is left: the script sends the section, and for each run
its page, its identity, the text it had when it was shown or last saved,
and its new text (`POST /oo/s/<session>/onesave`, at most 32 runs a
request, one request at a time). The state of the last save stands at the
top of the page; a run that was not saved keeps a red frame, and leaving
the page with a change not saved makes the browser ask.

The server (`app.c`, `h_onenote_save`) first asks the host about the
section (CheckFileInfo; the user must be allowed to change it:
`UserCanWrite`, not `ReadOnly`), and then saves it one of two ways.

**Through cobalt, as OneNote Online saves**, where the host offers it
(`SupportsCobalt`; `onesave_cobalt`): the section is read through cobalt
as the view reads it; the worker makes the changes and writes, instead of
a section, the **Put Changes** request of [MS-FSSHTTPB] that hands the
host only what the save adds - per edited page an object group, a
revision manifest and a cell manifest, and a storage index holding only
the mappings that change, in the shape of the specification's own example
request (4.3). With it goes the storage index that was read, as the
**expected storage index**: the host compares it with its own and refuses
the change - coherency failure, Cell Error 12 - where the section changed
after it was read, whether a OneNote user syncing it or another server's
save changed it. Then the section is read again and the edits are redone
on what it now is (three tries, then `conflict`); a change built on an old
state never replaces a newer one. The example request sends no expected
index, which would let a save's mappings replace revisions made meanwhile;
this server always sends one. No WOPI lock is taken (the request carries
none) and no whole section is put. The host's answer is read by the
worker too (`run_oneput`), and its outcome is logged.

**Otherwise as a host expects an editor to change a file**
(`onesave_locked`; the user must also be allowed `SupportsUpdate` and
`SupportsLocks`): Lock, GetFile, the worker, PutFile under the lock,
Unlock. The section is locked only while it is saved; a section somebody
else has locked is not saved.

Either way the worker (`lokworker.c`, `run_onesave`) checks first that
every run is on its page and still reads the text the page had - so a
change made elsewhere meanwhile is never overwritten - and only then
makes the changes, in the section's own form: a revision appended to the
revision store, a new revision in the server packaging, or that revision's
parts in a Put Changes, as OneNote and SharePoint write them. The random
bytes of the new GUIDs come from the service (`plat_random`), not from the
worker's sandbox, fresh for each try. A section that was saved is read
from the host again the next time it is shown. The page is told
`{"ok":true}`, or why not: `conflict` (a run changed elsewhere, or gone,
or the section kept changing - open the section again), `refused` (the
writer cannot save that text there yet), `locked`, `denied`, `failed`. The
log has a line for each save, `OneNote: section saved: <name>: <n>
run(s), <bytes> bytes by PutFile` or `... by a Put Changes through
cobalt`, or `OneNote: section not saved: <name>: <why>` with the host's
answer or the worker's - for a change the host refused, its error and
code.

An edit page runs the server's own script and asks the server for
nothing but the save: `default-src 'none'; img-src data:; style-src
'unsafe-inline' 'self'; script-src 'self'; connect-src 'self'` - no inline
script (the page's texts are data in it, `<script
type="application/json">`, which is never run), no `eval`, nothing from
another origin. It is not sandboxed, because the script must reach its own
origin; the section's HTML is still written by the worker from the
section, with the same escaping as the view's. While its notebook has
sections to read ahead, the page also asks for the stylesheet with the
colours of its tabs ([Read
ahead, for the colours of the
tabs](#read-ahead-for-the-colours-of-the-tabs)).

Through cobalt - SharePoint's way - the section stays one that OneNote for
Windows opens and syncs ([Compatibility with OneNote for
Windows](#compatibility-with-onenote-for-windows)). The other way, for a host
without cobalt (the whole file replaced with WOPI's PutFile), has not been
checked with OneNote for Windows yet: try it on a copy of a notebook first.

#### Adding a section

In the edit action of a notebook (a folder to the host), the band's
**+ Section** is a button, as in OneNote Online: it opens a box above the
tabs with a name no tab has yet ("New Section 1", the next number that is
free, in the page's language); Enter adds the section, Escape or leaving
the box does not. The name is checked by the page and again by the server
before anything is asked of the host: at most 120 bytes of UTF-8, none of
`" * : < > ? / \ | # %`, no blank or point at either end, no tilde first;
a name a section of the notebook already has is refused there too. Added,
the page shows the new section; why not stands where a save's outcome
does.

How it is added (`POST /oo/s/<session>/onenew`; `app.c`, `h_onenote_new`)
is how OneNote Online adds one: a new file, `<name>.one`, made in the
notebook's folder through cobalt - MS-WOPI's
ExecuteCellStorageRelativeRequest, a POST to the folder with
`X-WOPI-Override: COBALT` and the file's name as `X-WOPI-RelativeTarget`
(in UTF-7, as WOPI writes a name in that header). Its body is MS-FSSHTTP's
XML around a Put Changes that carries the whole new file, written by the
worker (`lokworker.c`, `run_onenew`; `onepkg.c`, `one_pkg_new_section`)
from what the service hands it: random bytes, the time, a colour, the
name. What the file holds is what [MS-ONESTORE] 2.7 and [MS-ONE] ask of a
section: the header cell (2.7.2: the file's identity, no table of contents
named, the code version 0x2A of a `.one`, the CRC of its name) and a root
object space with the section node (an identity, when it was made) and
its metadata (its colour, schema revisions 0x28), and no page - [MS-ONE]
2.2.48: a section has no page series by default. The request names no
expected storage index and sets the flag that lets the host apply it only
where nothing exists yet, so a file of that name - one somebody else made
meanwhile - is never overwritten: the host answers with a coherency
failure, and the page is told the name exists. The host's answer is read
by the worker as a save's is. Made, the folder is listed again for the new
file's address, and the section is one of the notebook's, read through
cobalt when its page is first shown. The log has a line for each:
`OneNote: section created: <name>.one: <n> bytes through cobalt
(ExecuteCellStorageRelativeRequest)`, or `OneNote: section not created:
<name>.one: <why>` with the host's error code where it gave one.

A notebook the document library has just made is an empty folder: OneNote
Online adds its first section before it shows anything. The edit action
opens such a notebook all the same - its page has the band with the
button, no tab, and a note that it has no section yet - and the first
section added is its first tab. The view action still says that the
notebook has nothing to show; the log line `OneNote: notebook without
sections` says which of the two it was.

`make check-one-new` applies the request as a host does and checks what
the host then holds, part by part, against both specifications, and that
a second create of the same file is a coherency failure; the end-to-end
test adds sections through the test host's folder (`folder_post` in
`test/e2e.py`), in Chromium too. That SharePoint takes it is tested on
the owner's farm, as every sprint is
([On Windows, with SharePoint](#on-windows-with-sharepoint)); on a farm of
your own, try it on a copy of a notebook first, or on a new one.

#### Adding a page

In the edit action, where a section is shown, the page column's
**+ Page** is a button, as in OneNote Online: it opens a box with the
title of a new page in the page's language ("Untitled Page"), Enter adds
the page at the end of the section, Escape or leaving the box does not.
The title is checked by the page and again by the server: at most 255
characters (UTF-16 code units), no control character; it may be empty.
Added, the section is read again from the host and the new page is
shown; why not stands where a save's outcome does. The new page's title is
a run like any other: it can be changed and saved at once.

How it is added (`POST /oo/s/<session>/onepage`; `app.c`,
`h_onenote_page`) is how OneNote Online adds one: through cobalt only - a
host that does not offer it for the section (`SupportsCobalt`) is told
so, as is one that does not let the user change it (`UserCanWrite`,
`ReadOnly`). The section is read by a Query Changes, the worker writes a
Put Changes on it (`lokworker.c`, `run_onepage`; `onepkg.c`,
`one_pkg_new_page`), and it goes to the section's file with the answer's
storage index as the expected one - as a save does: a section that
changed meanwhile is refused by the host (coherency failure), read again,
and the page made anew, up to three times. What the request adds is what
[MS-ONE] asks of a page and how OneNote lays one out (a section read from
SharePoint, whose second page OneNote Online made, is the model): a new
page object space (2.1.10) whose revision declares the page manifest and
the page's metadata as its roots - the manifest names the page node
(2.2.47), the page node its title node, the title node its outline,
paragraph and text, in the title style of the model (Calibri Light, 20
points) - and, in a new revision of the section's root object space, the
section node again with one more page series at the end of its list
(2.2.48: a page series is a page with its subpages, and OneNote gives
each page its own), the new page series naming the page's object space
and its metadata, and that metadata as the section lists it, with the
title as `CachedTitleString`. The section node's other properties and
references are kept as they were. The log says `OneNote: page added:
<section>: <title> (<n> bytes by a Put Changes through cobalt)`, or
`OneNote: page not added: <section>: <why>`.

`make check-one-page` applies the request to a section with pages and to
one just made (no page series yet) as a host does, checks the root
space's new revision and the page's cell, and reads the section back: one
page more, the new one last with its title, every page before it as it
was. The same was checked locally with two real sections from SharePoint
(not part of the repository). The end-to-end test adds pages through the
test host, with SharePoint's answer form, after a coherency failure, and
in Chromium. That SharePoint and OneNote take the new page is tested on
the owner's farm, as every sprint is
([On Windows, with SharePoint](#on-windows-with-sharepoint)); on a farm of
your own, try it on a copy of a notebook first.

#### The page list's menu

From 1.0.1680 a right click on a page of the page column - or the menu
key, or Shift+F10, with the focus on it - opens a menu, as Microsoft's
Office Online Server has one there. It holds what this server can do with
a page. What it cannot do is not in the menu, not even greyed:

| Office Online Server    | here |
|-------------------------|------|
| Copy, Paste             | not there as entries of their own: **Move/Copy…** copies a page, into its own section too |
| Delete...               | **Delete…**, for every page that can go without another page's level changing (below; a subpage and a page with subpages from 1.0.1730) |
| Move/copy               | **Move/Copy…**, for a page its section names by an identity (from 1.0.1700; "A page moved or copied", below) |
| New Page                | **New Page**: what the page column's **+ Page** does |
| Increase, Decrease Indent | **Increase Indent**, **Decrease Indent**, each for a page whose level may change that way (from 1.0.1720; "Subpages", below) |
| Show Versions           | **Show Versions**, for a page that has versions (from 1.0.1690; "A page's versions", below) |
| Copy Link to this Page  | not there: a page's address here belongs to a session, which ends |

On the column's empty part the menu has New Page alone. The first entry
has the focus; the arrow keys, Home and End move it, Escape and Tab close
the menu and give the page its focus back, a click elsewhere closes it.

**Delete…** asks first - the page's title, what deleting means here,
**Delete** and **Cancel**, with Cancel in focus - and then takes the page
out of the section (a change of its own, `unpage <page>`: `lokworker.c`,
`run_onechange`). The page's own object space stays in the file and
nothing lists it any more, which is how a section looks after OneNote
deleted a page of it - the files SharePoint keeps are full of such
spaces, and the reader passes them over (`onemodel.c`, `section_pages`).
What is different from OneNote: the page does **not** go to the
notebook's recycle bin, and this server cannot bring it back. The
question says so. What was changed and is not saved yet is sent first; if
any of it cannot be saved, the page stays and that is said. Gone, the
section is read again with the page before it shown; the log says
`OneNote: page changed: <section>: a page taken out of the section`.

What is written depends on the page series that names the page - a page
series is a page with its subpages ([MS-ONE] 2.2.48):

| the page | what is written |
|----------|-----------------|
| is alone in its series | the series goes from the section node's list (the writer's `one_pkg_remove`, on the section node instead of a page) |
| is a subpage (from 1.0.1730) | its series is declared anew without the page's object space and without every copy of the page's metadata the series lists; the section node is declared again with the list it had (`onepkg.c`, `one_pkg_page_out`) |
| has subpages (from 1.0.1730) | the subpages keep their levels and so become the subpages of the page before it: the series before is declared anew with them and with the copies of both series but the page's, and the section node lists the page's series no more. The question says that the subpages stay |

No other page's level is changed by a Delete - a level stands in a page's
own object space, and a request that changed several pages would be one
of many cells. So what is left must be a list a reader expects by itself
(every series beginning at level 1, no page more than one level below
the page before it, as in all 458 series seen), and these pages have no
Delete in their menu:

- **a subpage whose own subpage would be left two levels below the page
  before it** - a subpage of the second level, under a page, with one of
  the third after it. Delete that one first, or decrease its indent;
- **the section's first page, where it has subpages**: no page is before
  them to be subpages of. Decrease the indent of its first subpage,
  which then takes the others, and the page is alone in its series;
- **a section's only page.** A section whose node lists no series is read
  as a file that does not list its pages (`onemodel.c`, `one_doc_open`),
  and every page object in it - the deleted ones too - would show again;
- **a page of a section whose section node itself references an object
  space** - 2 of the 110 sections seen. This writer does not write such
  a node anew (`onepkg.c`, `w_set_children`). Before 1.0.1720 Delete was
  in the menu there, and the writer refused it; **Move** was offered
  too, and left the page in both sections. (**New Page** is refused in
  such a section for the same reason, and says so.);
- **a page that shares its series in a section whose series have no GUID
  and no copies of their pages' metadata** - none of the sections from
  SharePoint ("Subpages", below).

The view marks the pages that can go (`onehtml.c`: `data-x` on the page's
link; `onemodel.c`, `one_doc_page_may_leave`), and the writer decides
anew from the section as the host has it then: what does not fit is
refused, and the log says why. Of the 865 pages the 112 section files
seen list, 774 can be taken out: 336 are alone in their series, 383 are
subpages, 55 have subpages. Of the other 91, 54 are their section's only
page, 14 are in files that do not say what lists them, 10 are subpages
whose own subpage would be left two levels below the page before it, 9
are a section's first page with subpages, and 4 are in the two sections
whose node references an object space.

`make check-one-change` takes the page a request added out of the sample
again, applies the request as a host does and reads the section back: one
page fewer, every other page as it was, no cell gone, the section node
the only object written. It takes pages out of series they share - a
page with subpages, subpages one after the other down to a section of
one page, a subpage whose series lists two copies of its metadata -,
applies each request and reads the section back (`one_pageout_check.py`:
one cell changed, the root space's; the section node and one series the
only objects written; the pages that are left in their order, each as it
was and with the level it had; every series beginning at level 1, no
page two levels below the one before it; no series listing the page's
space or a copy of its metadata any more, every other copy listed
still), and asks for what the writer refuses. The end-to-end test asks
the server for it - a page of its own series, a subpage, a page with a
subpage, a page that shares a series without GUIDs, the only page, a
page that is gone - and uses the menu in Chromium, with the mouse and
with the keys. Locally, the writer was asked for every page of the real
section files at hand that shares its series - 457 pages of 110
sections: 438 requests made, 19 refused (the 10 subpages and the 9 first
pages above), the view's mark saying the same for each; with the address
and undefined-behaviour sanitizers on for all but the 19 largest
sections. 65 of the requests - 14 for a page with subpages, 51 for a
subpage, 3 of them with several copies of its metadata; four pages of
each of the largest sections - were applied as a host applies them and
the section read back: the other pages in their order, each as it was
and with the level it had, no copy of another page lost (the files are
not part of the repository). That SharePoint and OneNote for Windows
take the section afterwards is tested on the owner's farm, as every
sprint is ([On Windows, with SharePoint](#on-windows-with-sharepoint));
on a farm of your own, try it on a copy of a notebook first.

#### A page's versions

A section keeps earlier states of its pages, and Microsoft's Office
Online Server lists them under their page. From 1.0.1690 the page list's
menu has **Show Versions** for a page that has versions: they are listed
under the page, the newest first, each with the day it was made - in the
page's language and the browser's time zone - and who made it. A version
that is chosen is shown in the place of the page, read-only, under a bar
that says which it is: "Version 1 (read-only)", the oldest being 1 as
Office Online Server counts them. **Hide Versions** - in the menu and on
the bar - lists them no more and shows the page again.

Where they are. An object space has a cell for each context it has
revisions in ([MS-ONESTORE] 2.7.3), and what is shown is the default
context's. A page's space has two more kinds ([MS-ONE] 2.1.8):

- the history's context, `{7111497F-1B6B-4209-9491-C98B04CF4C5A}`: its
  root is a `jcidVersionHistoryContent` whose children are the versions,
  newest first, each a `jcidVersionProxy` with the time the version was
  made (`0x18001D77`, a FILETIME: the day Office Online Server lists it
  under), who made it (`AuthorMostRecent`, an author object of that
  context) and the context its page is in;
- a context for each version, holding a whole page - with the identities
  of the page it is a version of.

How they are read. The package reader hands the cells of other contexts
to a reader that asks for them (`onepkg.h`, `one_pkg_sink.context`), and
the model asks for the history's alone when it reads a section: its
objects go to tables of their own, not into the object table, which is
keyed by identity - a history's root has the same identity on every
page, a version's objects those of the page (`onemodel.c`, "A page's
version history"). So the section's page lists the versions (`onehtml.c`:
after the page's link, hidden, each with its time and who made it) and
does not hold them: a version is as large as its page, and the 106
sections seen keep 2151 of them, for 660 of their 857 pages. One is read
when it is chosen: `GET /oo/s/<session>/onever?s=<section>&p=<page>&n=<place>&v=<version>`
reads the section from the host again, as a section's page is read, and
the worker opens that one cell as a document of its own and writes its
article (`lokworker.c`, `run_oneversion`; `one_doc_open_version`). The
nodes of such a document carry no identity, so the article names no
object: nothing the editing page could send would change it - or, worse,
the page that has the same identities. The server does not keep a
version; the answer is 404 where the page or the version is gone
meanwhile, 502 where the section could not be read, and the log says
`OneNote: version shown: <section>, version <n>`.

**Delete…** on the bar (from 1.0.1710), as Office Online Server has it
in the bar's menu, takes the version off the page's history. It asks
first - which version, that it cannot be brought back here, **Delete**
and **Cancel**, with Cancel in focus - and then sends a change of its
own, `unversion <page> <context>`: the version is named by the context
its page is in, which its entry in the page list carries (`data-c`), not
by its number - a number changes when a version before it goes, and a
request that came late would delete another. What is written
(`onepkg.c`, `one_pkg_remove_version`; the worker's `chg_version`): a new
revision of the history's cell - the page's object space in the
history's context - that declares the history's root again, its list
without the version's proxy. Nothing else: the page, in the default
context's cell, is not touched, and the proxy and the version's own cell
stay in the file, listed by nothing. That is how the sections SharePoint
keeps look where a version went: of the 2498 versions' cells in the
files at hand, 313 are listed by no history any more, and each of their
proxies is still declared in an earlier revision. A history left without
a version has a root without the list - not with a list of none: 232 of
the 906 histories seen are so, and none has an empty list -, which the
writer does for this node alone (`wsplit.bare`). For it the writer
learned to revise a cell of a context that is named (`ch_begin_in`,
`wspace.has_ctx`); every other change is made in the default context's,
as before. Deleted, the section is read again with the page shown, and
the versions that are left are numbered anew; one that someone else
deleted meanwhile is answered `conflict`. The log says `OneNote: page
changed: <section>: a version of a page taken off the page's history`.

What is not there:

- **Restore** of a version, and copying from a version to the page,
  which Office Online Server offers on the bar: a restored page would be
  the version's objects written as the page's new state, with a version
  of what it was before - not built. Not offered, not even greyed;
- versions in the reading view, which runs no script, and of a section
  in the revision store form (a file OneNote for Windows wrote, not one
  from SharePoint), whose versions this reader does not follow.

`make check-one-change` reads the sample with a history (`one_pack.py
--sample --history`: two versions of page one, with the page's own
identities) - the list, each version, the page itself unchanged by them,
a version that is not there, parameters that are not the service's -,
then takes the older version off the history and then the last
(`one_unversion_check.py`: one cell changed, the history's; the root the
only object written; the pages as they were; the versions left still
read; the last one's root without a list); and the end-to-end test asks
the server for versions, through cobalt and by GetFile, deletes them -
also one that is gone already - and uses them in Chromium, Delete with
its question included. Locally, in the 110 real section files at hand,
the newest and the oldest version of 170 pages were taken off their
histories with the sanitizers on (251 requests), each applied as a host
applies it and read back: one version fewer for that page, every page as
it was. Compared with Office Online Server on a real section from
SharePoint (not part of the repository): the same two entries, days and
names, and the same page under "Version 1". Where a host's answer to a
cobalt Query Changes does not carry the versions' cells as the file
itself does, a page lists none. That SharePoint and OneNote for Windows
take a history a version was taken off here is tested on the owner's
farm, as every sprint is
([On Windows, with SharePoint](#on-windows-with-sharepoint)); on a farm of
your own, try it on a copy of a notebook first.

#### A page moved or copied

Office Online Server's menu on a page has **Move/copy**: a box with the
notebooks' sections and **Move**, **Copy**, **Cancel**. From 1.0.1700 the
page list's menu here has **Move/Copy…** for every page its section names
by an identity. Its box says which page it is for and lists the
notebook's sections under their groups, as the tabs column lists them -
the page's own section is chosen to begin with -, and has **Move**,
**Copy** and **Cancel**. A click or the arrow keys, Home and End choose a
section; Escape is Cancel. The page goes to the end of the section
chosen, as a page of its own. Two things are different from Office
Online Server: the box lists the sections of the notebook that is open,
not those of other notebooks, and the page is added at the section's end,
not at a place among its pages.

What a copy is. Another section is another file of the host, so nothing
of a page can be handed over by a reference: the page is written anew
into the section it goes to, in one Put Changes request that is made as
a new page's is - a new page space, and in the section's root space the
section node again with one more page series (`onepkg.c`,
`one_pkg_copy_page`, "a page copied into a section"). In the new space:

- **taken over**: the page node and every object it reaches through its
  references - title, outlines, paragraphs, text styles, who wrote what,
  tables, pictures, embedded files, ink. Each is declared with its JCID
  and its property set, byte for byte: a property set names what it
  references by place only, so the same bytes serve under other
  identities. Nothing in them is interpreted, so what this server does
  not know of a page - a property OneNote added later - goes with it;
- **new**: the identities. Every object gets the request's GUID and a
  number, and the references are written anew with them. This server's
  reader keys a section's objects by identity alone, so a copy with its
  page's identities, in its page's own section, would not be shown - and
  a library holds section files that are copies of each other;
- **new**: the page manifest and the page's metadata, as a new page has
  them, with the title the page list shows for the page, at the level of
  a page (a subpage's copy is a page), and with a GUID for the notebook
  of its own - or, for a page that is moved, the one it had;
- **new names for its files**: a file data object - a picture's file, an
  embedded file's - gets a `FileDataObject_GUID` of its own, and its
  bytes go as an Object Data BLOB named by that GUID, where OneNote for
  Windows looks for them. All of a page's files are named from one random
  GUID, its first field counted up: a page of hundreds of pictures needs
  no more random bytes than a page of one;
- **left behind**: the page's versions, which are its own history - the
  box says so for a page that has any, as a page that is moved leaves
  them in its section, where nothing lists them any more; what the
  page's earlier revisions declared and the page no longer reaches; and
  the page's place among its section's subpages.

The section a page is taken from can be large and the page small, so the
package reader lets its caller pass over object spaces (`onepkg.h`,
`one_pkg_sink.space` answers `ONE_CTX_SKIP`): of a section of 96 pages
and 23 MB one page's space is read, in a tenth of a second where reading
all of it took six. The objects of that space are found by their
identity through an index, as the model finds them: a page from
SharePoint can hold more than ten thousand.

How it is asked for. `POST /oo/s/<session>/onecopy` with `s`, the section
the page is in, `p`, the page's identity as the view writes it, `t`, the
section it goes to, and `m`, 1 for a move (`app.c`, `h_onenote_copy`).
Nothing of the page comes from the browser: its content and its title
are what the host holds. The host is asked whether this user may change
`t` through cobalt (and, for a move, `s` - before anything is copied);
the page's section is read once, through cobalt where the host offers it
and by GetFile else, and handed to the worker beside the profile; then,
as for a new page, each try reads `t`, has the worker make the request
on it (`lokworker.c`, `run_onecopy`) and sends it, and a coherency
failure is another try. The answer is `{"ok":true}` or
`{"ok":false,"why":...}`: `conflict` (the page was taken away meanwhile,
or `t` kept changing), `unsupported` (no cobalt for the section),
`denied`, `failed`. The log says `OneNote: page copied: <section> ->
<section> (<n> bytes by a Put Changes through cobalt)`, or `OneNote: page
not copied:` and why.

A **move** is that request and, once it is answered, the request that
takes the page out of its section - the one **Delete…** sends (`unpage`).
They are two changes of two files, and no host makes them one. So:

- **Move** is in the box only for a page that has **Delete…** in its
  menu (above). A page with subpages that is moved leaves them where
  they are, as subpages of the page before it - the box says so; one
  that cannot be deleted can be copied, not moved;
- should the second request fail after the first was made, the page is
  in both sections. The editing page says so, and which section the copy
  is in; nothing is undone behind the user's back;
- what was changed on the page and is not saved yet is sent first, as
  before a page is deleted: the server copies what the host holds. If any
  of it cannot be saved, nothing is moved or copied, and that is said;
- a page that is changed here while it is being copied - anything sent,
  underway or waiting since the copy was asked for - is not taken out of
  its section: the copy may not have the change. That is said too, and
  the page is in both sections.

What is not copied, and is refused with a line in the log: a page whose
request would be larger than `MaxFileSizeMB` (its pictures and files go
with it), a page of more than 262144 objects, and a page one of whose
objects references another object space - no page of the sections seen
does. A section in the revision store form (a file OneNote for Windows
wrote, not one from SharePoint) names its pages by no identity, so its
pages have no **Move/Copy…**.

`make check-one-change` copies pages of the sample at the writer's level
- into a section just made and into the page's own, a page with a
picture and its web version, a page with ink, a page with versions, a
page named by a GUID with that GUID and with a new one -, applies each
request as a host does and reads the section back (`one_copy_check.py`:
one cell more, the copy reading exactly as its page, every other page as
it was, no identity of either section used again, a BLOB of its own for
each file), has the worker do the same as the service asks for it
(`one_copy_worker_check.py`), and copies pages out of and into sections
with bytes changed at random (`one_copy_mutate_test`, with the
sanitizers on). The end-to-end test asks the server - a
page to another section whose pages have the same identities, within its
section, from a section the host gives by GetFile only, a move, a
section that changed meanwhile, and what is refused - and uses the box
in Chromium - where a page that is changed while it is being moved must
stay in its section. Locally, every page of the real section files at
hand was copied into the sample, with the address and
undefined-behaviour sanitizers on, the request applied as a host applies
it and the copy read back: of the 865 pages the 112 files list, 863 are
named by an identity, and each of them reads exactly as its page does -
the one with the most files has 126, the largest request is 18.8 MB (the
files are not part of the repository). That
SharePoint and OneNote for Windows take a section a page was copied
into is tested on the owner's farm, as every sprint is
([On Windows, with SharePoint](#on-windows-with-sharepoint)); on a farm of
your own, try it on a copy of a notebook first - also to see what your
OneNote makes of a page that a failed move has left in two sections
under one GUID.

#### Subpages

OneNote indents a page under the page before it, two levels deep at
most, and Microsoft's Office Online Server has **Increase Indent** and
**Decrease Indent** in the page list's menu for it. From 1.0.1720 this
menu has them too. Increase Indent makes a page a subpage of the page
before it, and a subpage a subpage of the subpage before it; Decrease
Indent takes a page back a level. Only that page's level changes: the
pages after it keep theirs, and the page stays where it is in the list.
An entry is in the menu only where the list afterwards is one a reader
expects - no page more than one level below the page before it:

- Increase Indent: not for the section's first page; for a subpage only
  below another subpage, and not at the third level;
- Decrease Indent: for a subpage of the third level always; for one of
  the second - which becomes a page of its own, with the subpages after
  it as its subpages - unless the page after it is at the third level.

What a subpage is in the file, as the sections SharePoint keeps have it
(110 seen, 458 page series their section nodes list, 851 pages in them):

- a page series is a page with its subpages ([MS-ONE] 2.2.48). Every
  series a section lists begins with a page of level 1, and the pages
  after it in the series have the levels 2 and 3;
- a page's level is the `PageLevel` of its metadata - which is kept in
  the page's own object space and again, as a copy, in the section's
  root space, where the page's series lists it
  (`MetaDataObjectsAboveGraphSpace`). The copy of a page is found by the
  page's `NotebookManagementEntityGuid`, not by its place: 71 of the 851
  pages have more than one copy in their series - OneNote lists a new
  one and leaves the earlier one listed, before it or after it -, and 9
  series list a copy of a page they name no more. Every copy a series
  lists of one of its pages says that page's level.

So the level is written wherever the section keeps it, in **one** Put
Changes - the page's own metadata in a new revision of the page's space,
and in a new revision of the section's root space every copy of it that
the page's series lists; a host applies all of it or nothing
(`onepkg.c`, `one_pkg_page_level`; a change of its own, `level <page>
in` or `out`: `lokworker.c`, `run_onechange`). Whichever of the copies a
reader takes, it reads the page's level. A copy is the page's by that
GUID, so the writer makes sure of it first: where another page of the
series has the same GUID - which no section seen has - nothing is
changed. And where a page crosses between the levels 1 and 2, its series
change with it:

| change | what is written |
|--------|-----------------|
| 2 to 3, 3 to 2 | the page's own metadata and the copies of it, each as it was with the new level - nothing else |
| 1 to 2 | the page headed a series: the series before it is declared anew with the pages and the copies of both, in their order; the section node lists the page's old series no more |
| 2 to 1 | the page's series is declared anew with the pages before the page; a new series - a new identity, a new `NotebookManagementEntityGuid` - holds the page and the pages after it, and the section node lists it right after the old one. Every copy of a page that goes, goes with it; a copy of no such page stays where it is |

A series is declared again under its own identity with what a series
has - the object spaces it names, its GUID, the time it was made, the
copies -, which is the whole of it in all 458 series seen but for a
`LastModifiedTime` some have, which becomes the time of the change. (The
time it was made stays: 55 of the 64 series of several pages are older
than a copy of one of their pages, so listing a page more does not make
a series anew. A new series is made at the time of the change.) A series the
section lists no more stays in the file, as a deleted page's does. The
log says `OneNote: page changed: <section>: a page made a level deeper
(a subpage of the page before it)` or `... a subpage made a level less
deep`.

The view marks the pages whose level may change (`onehtml.c`: `data-i`,
`data-d` on the page's link; `onemodel.c`, `one_doc_page_may_level`),
and the writer decides anew from the section as the host has it then -
someone may have changed it meanwhile: what does not fit is refused, and
the log says why. Not offered, not even greyed:

- in a section whose page series do not have a GUID and the copies -
  none of the sections from SharePoint, but a file other software wrote
  may be one (the test's plain sample is);
- a change between the levels 1 and 2 in a section whose section node
  itself references an object space (2 of the 110 sections seen): this
  writer does not write such a node anew - as for **Delete…**, above;
- anything in the reading view, which runs no script, and in a section
  in the revision store form.

Of the 865 pages the 112 section files seen list, 604 have Increase
Indent in their menu and 372 Decrease Indent.

What this does **not** do: it does not move the subpages of a page along
with it - each page is indented by itself -, and it does not collapse or
expand subpages in the list.

`make check-one-change` makes pages subpages and pages again at the
writer's level - in a section of five pages this server's own writer
made, ten changes one after the other, and in the sample as a section
SharePoint keeps (`one_pack.py --sample --kept`: a series with a GUID
and copies, two copies of one page's metadata, a copy of a page the
series names no more), six -, applies each request as a host does and
reads the section back (`one_level_check.py`: two cells changed, the
root space's and the page's; the metadata objects, the section node and
the series the only objects written; the pages in their order and each
as it was; the levels asked for and no other page's changed; every
series beginning at level 1; every copy of a page in the page's own
series, saying its level; no copy lost; and the worker's page list with
the new levels and marks). It asks for what the writer refuses - the
section's first page, a page two levels below the one before it, a
section without the copies, two pages of a series under one GUID -, and
changes levels in sections with bytes changed at random
(`one_level_mutate_test`, with the sanitizers on). The end-to-end test
asks the server - a page a subpage, the next one a subpage and then a
subpage's subpage, each back, what is refused - and uses the two menu
entries in Chromium. Locally, the pages of the real section files at
hand were asked both ways with the address and undefined-behaviour
sanitizers on - 362 pages of 110 sections, four pages of each of the
largest: 268 requests were made, 24 of them for a page with several
copies of its metadata, each applied as a host applies it and the
section read back - the levels as asked, the pages in their order and
each as it was, every copy saying its page's level, none lost; the other
456 asks were refused with their reason, and for each of the 724 the
view's mark says what the writer did (the files are not part of the
repository). That
SharePoint and OneNote for Windows show the page at its new level, and
take the section afterwards, is tested on the owner's farm, as every
sprint is ([On Windows, with SharePoint](#on-windows-with-sharepoint));
on a farm of your own, try it on a copy of a notebook first.

#### Editing pages: the ribbon, outlines, pictures

In the edit action, where a section is read through cobalt, a ribbon
stands above the page as in OneNote Online (`web/onenote.js`; its look in
`app.c`, `onenote_document`): a tab row 30 px high - **File**, **Home**,
**Insert**, **Draw**, **View** and **Print** - and a body of 93 px, folded
up by the arrow at the row's end. **Home** has OneNote Online's groups: **Undo** (Undo, Redo),
**Clipboard** (Paste, Cut, Copy - their keys in the tooltips - and Format
Painter; see **The clipboard** below), **Basic Text** (font and size, Bullets, Numbering,
Clear All Formatting, Bold, Italic, Underline, Strikethrough, Subscript,
Superscript, Text Highlight Color, Font Color, Decrease and Increase
Indent, Paragraph Alignment), **Styles** (Normal, Heading 1 to 4, and Heading 5 and 6, Page
Title, Citation, Quote and Code under More Styles), **Tags** (Tag, from
1.0.1620: **Note tags** below) and **Spelling** (the browser's spelling
check on and off). **Insert** has OneNote's groups side
by side: **Tables** (Table, from 1.0.1500: **Tables** below),
**Images** (Pictures adds a picture) and **Links** (Link, from 1.0.1610:
**Hyperlinks** below); **Draw** draws, erases and moves ink
as OneNote for Windows does (**Ink (the Draw tab)** below); **View** hides
the authors' marks; **Print** prints the page; **File** has **Save** and
**Print**. What this server cannot do has no button, not a grey one (from
1.0.1590) - the Immersive Reader and "Tell me what you want to do" are
services of Microsoft's, which a server of one's own has not. The
buttons' drawings are the page's own (`web/onenote.js`, `ICONS`: no
picture file, no font of symbols) and, from 1.0.1740, drawn as today's
Office draws its icons: outlines 1.5 px wide with round ends and rounded
corners in a 20 px box, a second colour - the ribbon's purple - for the
part that says what the button does, a light tint of it for a drawing's
body, and a small chevron in place of a filled triangle where a button
opens a menu. A button that cannot be used now (Delete, Arrange and
Rotate on the Draw tab while nothing is chosen) is drawn in one grey. Tab and
Shift+Tab move a paragraph a level in and out, as in OneNote.

**The font box.** OneNote Online offers eleven fonts - Calibri, Calibri
Light, Arial, Cambria, Consolas, Courier New, Georgia, Segoe UI, Tahoma,
Times New Roman and Verdana - and until 1.0.1740 so did this page. From
1.0.1750 the box offers the server's fonts besides, as the editors of
text, spreadsheets and presentations do, and from 1.0.1760 the server
gives the page those fonts, so that the box no longer depends on what the
reader's machine has installed
([Fonts for the pages of OneNote](#fonts-for-the-pages-of-onenote)): the
families it gives are listed as they are, and what follows is how the box
lists a font the server does not give (`OneNoteWebFonts` 0, a font whose
maker allows no embedding, a browser from before web fonts). A font chosen in the box is set as the page writes
every font: the family, and after it the family as a rule declares it. The page asks the server once
(`GET /oo/s/<session>/onefonts`; `app.c`, `h_onenote_fonts`), which
answers the families it gives the pages (`web`) and the fonts a worker
has (`fonts` - the first list of `logs\fonts.txt`, as the self-test at
the service's start found it) - and the box lists them
with OneNote's own, in the order of the alphabet (`web/onenote.js`,
`fontsAsk`). Two things are not as in the other editors, and both come
from how a OneNote page is shown and saved:

- **The browser draws the text, not LibreOffice.** A font that only the
  server has would be shown in another font on the user's screen, and
  choosing it would change nothing that is seen. So of the server's fonts
  the box lists those the user's browser can draw: the page measures a
  test text in each (Latin letters, and letters of other scripts) and
  takes the font where the text is not as wide as in the browser's own
  fallback. The box has what the server's worker and the user's machine
  have in common. The fonts LibreOffice brings along and does not install
  in Windows (DejaVu, Liberation, David CLM, ...) are in the other
  editors' lists and here only on a workstation that has them installed;
  a font of symbols without any of the test's letters is not found
  either. OneNote's eleven are listed always, as before. The section
  names the font chosen, and OneNote for Windows shows the text in it
  where that machine has the font.
- **A run carries its font by name, and not every name.** Through this
  server a font's name is 1 to 31 letters, digits, spaces, hyphens and
  underscores: that is what the page sends, the worker takes and the view
  writes into a page (where no other character is let into a style). A
  font named otherwise - with a dot or an ampersand, or in another
  script - is not answered, since the next save would drop it.

The list is the one of the service's start: a font installed later is in
the box after the next start of the service (`wopisvc selftest` renews
`fonts.txt`, not this list, which is written once so that requests read
it without a lock). Where there is no list - the self-test has not come
to its first document yet, or its worker did not answer - the box has
OneNote's eleven fonts in OneNote's order. A view that does not edit has
no font box and is answered 404.

**The clipboard.** Ctrl+V, Ctrl+C and Ctrl+X always work: the page takes a
paste as text, an outline's lines as its paragraphs. The ribbon's **Paste**
can read the clipboard only where the browser lets the page do so: after
the user's yes, and - the page being in the host's frame, of another
origin - only if the host's page gives its frame `clipboard-read`
(`allow="clipboard-read *; clipboard-write *"` on the iframe that its form
posts to; `'src'` does not match a frame that has no `src`), as Office
Online's hosts must. This server's own frame needs nothing: the browser
gives it on to a frame of the same origin. Where the browser does not
(in the SharePoint frames tried so far), Paste says for a moment in the tab row to use
Ctrl+V - a word, not a fault - and Cut and Copy, where the browser refuses
them, Ctrl+X and Ctrl+C. Office Online's own Paste button says the same in
that case. The end-to-end tests paste with the button in a host's frame
that gives the clipboard, and see the word in one that does not.

**Saving.** Every change is saved by itself, as in OneNote Online: a run
when it is left, an outline 1.5 seconds after the typing stops and when it
is left, a new outline when it is left, a move when it is let go. **Save**
- the button at the start of the tab row, **File, Save**, or Ctrl+S -
sends at once what is not saved yet, the cursor staying where it is (a new
outline is left, since the page is read again after it), and sends again
what did not save before; with nothing to send it says that every change
is saved. How the last save went - "Saving…", "Saved", or why not - is
said in the tab row, before the arrow that folds the ribbon (before 1.0
the ribbon covered it); a long reason is cut short there and whole in its
tooltip.

The page knows what it holds and the section does not (from 1.0.1590, all
of it: `web/onenote.js`, `unsaved`): what waits or is under way, an
outline, a paragraph or ink whose change was refused, a new outline not
sent yet. While there is any of it, the browser asks before the page is
left, Save sends it again, and the page is not read again by itself. A new
outline the server refused can be written in again and is sent again when
it is left or by Save; ink that was moved or erased goes again with the
containers it takes away, so that it is on the page once. Changes go one
at a time: one made while another is under way waits for it. (Before, a
refused outline was not asked about, a refused new one was never sent
again, and Save said that everything was saved.) When another page is
shown, the cursor is taken out of the one left, so that the ribbon writes
on the page that is seen.

**When a change is not saved**, the tab row says why, as far as the page
can tell (from 1.0): this server's reason (the page changed meanwhile, the
user may not change the section, the host has no cobalt for it, ...); that
the server refused the request as not of the editing page's form; that it
no longer has the editing session - it ended, after `SessionIdleMinutes`
without a request or when the access token expired, or another server of
the farm has it (the load balancer must keep a user's requests on one
server); that the answer was not this server's at all, with its HTTP
status - a proxy or a firewall between the browser and the server; that
the server could not be reached; or that the page's script failed. Every
refusal is in the server's log, `OneNote: request refused: <what>: <why>`
(before 1.0 a refused request left no trace there); changes for an editing
session the server does not have - which anyone could send - are counted
and said once a minute, `OneNote: changes refused in the last minute, as
their editing session is not this server's: <n> (...)`. A change that
reaches the worker is logged as before, `OneNote: page changed` or `page
not changed`, `section saved` or `not saved`. So a page that saves nothing
and a log that says nothing means that the requests do not reach this
server: the tab row then says what answered instead. The usual cause is
a reverse proxy with ModSecurity on for `/oo/s/`: switch it off there
([Network zones](#network-zones)).

**Outlines.** The view marks each outline it can rebuild with its identity
(`data-o`; `onehtml.c`, `outline_simple`: nothing in it but paragraphs of
text, pictures and tables, their styles, formats, tags and list items) and
each page
with its page node's (`data-g`). Such an outline is edited as a whole:
paragraphs begin with Enter, runs take the look the ribbon gives them,
paragraphs take styles, bullets, numbers and levels. A change is sent 1.5
seconds after the typing stops, and when the outline is left
(`POST /oo/s/<session>/onechange?s=<section>`; `app.c`,
`h_onenote_change`): the outline's paragraphs in order, each with its
level, style and list, and either its text with its runs - each run's look
as the browser draws it, measured against its paragraph: bold, italic,
underline, strike, super- and subscript, size, font, colour, highlight -
or, for a paragraph that is as it was shown, and for a picture in the
outline, the identity of its content, which keeps it as it is (its text,
its runs, whatever else it holds). A changed paragraph that had an
identity names it too (`para <level> <style> <list> was <identity>`), so
that the writer knows which paragraph it was ("Who wrote a paragraph",
below). The answer gives each paragraph's identity after the change
(`{"ok":true,"t":...,"keys":[...]}`, in the order the paragraphs were sent;
each checked to have the view's form, `app.c`, `onechange_answer`), and the
page takes them as its paragraphs' own without being read again: the
next change keeps them and names them again. `"t"` (from 1.0.1640) is
when the change was made, in seconds since 1970 - the time the section now
has for what the change wrote, which the page shows beside the paragraphs
and sends again as a note tag's times. An outline whose text is
all deleted is taken off the page.

**The order of paragraphs below another.** OneNote keeps a paragraph's
text and the paragraphs indented below it in two lists of the same object,
and names the list of those below it first (all 5279 such objects of the
sections seen do). Up to 1.0.1620 the reader took them in that order: the
view showed the paragraphs below another **above** it, and an outline
changed in the editing page was written back in the order it was shown -
the paragraphs below one then belonged to the paragraph before it, in
OneNote too. That was possible for OneNote's own outlines from 1.0.1430 on
(before, the page did not rewrite them). In the sections seen 378 of the
968 outlines have such paragraphs. From 1.0.1630 a paragraph comes before
those below it, as in OneNote (`onemodel.c`, `build_node`). An outline
that was changed meanwhile keeps the order it was written in; it can be put
right in OneNote by moving the paragraphs, or from a page version or a
copy of the section. A paragraph may also stand several levels below the one before it
(`OutlineElementChildLevel`); up to 1.0.1620 it was brought up when its
outline changed, now its level stays.

**New outlines.** A click on an empty place of the page opens a new
outline there, saved when it is left; text dropped on the page becomes an
outline where it was dropped, a paragraph a line. It is placed in
half-inch increments from the page's corner and grows to 12 of them (6
inches) before its text wraps. The page is then read again: the new
outline's identities are the section's.

**Pictures.** From 1.0.1510 a picture is put on the page as OneNote
inserts one: as a paragraph of an outline. Chosen with **Insert,
Pictures** while the caret is in an outline the page can rewrite, it
goes after the caret's paragraph, at its level (in a table's cell, in the
cell), and the outline is sent with it (its line `picture <level> <w>
<h> <nat_w> <nat_h> <ext> <bytes>` among the paragraphs); dropped on the
page, or chosen with the caret in no outline, it is the one paragraph of
a new outline where it was dropped (or below what the page has), as wide
as the picture. Either way its element says who put it there, and the
view marks it as it marks a paragraph. Before, a picture stood on the page
itself, where OneNote keeps no author - as for a page's background, the
only pictures OneNote puts there (24 of the 2407 pictures of the sections
seen; the others are in outlines). Such pictures, of older pages, are
still shown, moved by dragging them and taken away with Delete (**Choosing
and deleting** below). A
picture is shown at most 600 px wide. Its file is uploaded first in parts of 60 000
bytes (`POST /oo/s/<session>/oneup?s=<section>&n=<i>`; `h_onenote_upload`:
each part a file of the job directory, at most 64 MB in all), and for a
picture of more than 1024 pixels a web version of at most 1024 after it,
which [MS-ONE] 2.2.24 asks for; the change names the file's size, and the
server splits the upload there and checks each part by its first bytes -
a PNG or a JPEG, the file's matching its name - for a picture in an
outline's change at the size its `picture` line names.

**Hyperlinks.** A link is shown as OneNote shows one, in the read-only
view and in the editing view alike (from 1.0.1570). OneNote writes a link
in one of two forms:

- *A text that leads elsewhere* (1427 of the 46141 texts in the sections
  seen): a run of hidden text - the link's field code, U+FDDF and
  `HYPERLINK "<address>"` ([MS-ONE] Hidden, Hyperlink,
  HyperlinkProtected) - and then the runs of the text it shows (Hyperlink,
  HyperlinkProtected). 1.0.1560 and before showed the field code as text.
- *An address typed as text* (1165 of them), which OneNote makes a link of
  by itself: the address alone, no field code, its runs Hyperlink without
  HyperlinkProtected.

The view hides the field code and makes the text after it one link, and
an address typed as text one too, blue and underlined (unless its text has
a colour of its own); the field code itself stays in the page (`data-f`;
`data-u` marks an address), so the editing page writes each back in its
form when the paragraph changes. A click opens the link in a page of its
own, as OneNote opens one, which learns neither where it was opened from
nor the view's address (`noopener`, `noreferrer`) - only an address of a
kind a browser may open from the page: `http`, `https`, `mailto` and
`ftp`, and `www.` typed without its `http://`. Any other - `javascript:`,
`data:`, `file:`, a share's name, a link into a notebook (`onenote:`) - is
shown, kept and never opened; the address of a link with a field code is
its tooltip. In the editing view the cursor goes into a link's text with
the arrow keys, as in OneNote, and what is typed there is the link's text.
The writer takes hidden text only as a link's field code with link text
after it, and link text only after its field code; an outline with a text
that is neither (one in the sections seen) stays as OneNote wrote it.

1.0.1570 and 1.0.1580 knew the first form only and took an address typed
as text for a text the page could not write back: 359 of the 1081 outlines
of the sections seen were then edited paragraph by paragraph instead of as
a whole. And a paragraph edited by itself (in an outline the page cannot
rebuild) was refused where it holds a link, as the page left the field
code out of the text it sent. From 1.0.1590 the page sends it, and the
paragraph's formatting runs follow a text changed that way (`onemodel.c`,
`runs_moved`; [MS-ONE] 2.2.76): bold stays on the bold word and a field
code stays hidden when something is typed before it. A change that would
need a run less or one more - a link taken away, text put before a link
the paragraph begins with - is refused there.

From 1.0.1610 **Insert, Link** (Ctrl+K) makes, changes and removes a link:
a small dialog under the ribbon asks for the text the link shows and its
address. The text chosen becomes the link and keeps its looks; with
nothing chosen and no text given the address is the text; text chosen
across paragraphs becomes a link in each of them. With the caret in a link
- by the arrow keys or the right mouse button, as a click opens it - the
dialog has its text and address, and **Remove Link**, which leaves the
text. An address without a scheme gets `http://`, a mail address
`mailto:`; `http`, `https`, `ftp`, `mailto`, `file`, `onenote` and a
share's name are taken - OneNote leads to all of them, the browser opens
the first four -, any other scheme (`javascript:`) is refused in the
dialog. A quotation mark, which would end the address in the field code,
is written `%22`. The link goes to the section in the first of the two
forms, with its paragraph; the browser's own commands make it, so Undo
takes it back.

**Alignment.** From 1.0.1610 a paragraph that OneNote shows centred or at
the right edge of its outline is shown so (before, every paragraph stood
at the left), and so is a picture in its paragraph; **Paragraph
Alignment** on Home (Align Left, Center, Align Right) sets it for the
paragraphs chosen. The file keeps it on the text object
(`ParagraphAlignment`, 0 left, 1 centre, 2 right, with
`LayoutAlignmentInParent` and `LayoutAlignmentSelf` 1, 2, 3 beside it, as
OneNote writes the three) and on a picture's (`LayoutAlignmentInParent`
alone counts there). In a change it is a line of its own after the
paragraph's: `align <1|2>`. Before 1.0.1610 a centred paragraph whose text
was changed in the editing page became a left one in OneNote too, as the
page did not know of its alignment. Of the texts of the sections seen 301
are centred and 243 at the right.

**The room around a paragraph, and an outline's width.** From 1.0.1670 the
view shows the room OneNote keeps around a paragraph's lines. The file has
three lengths on the text object, floats in half-inches:
`ParagraphSpaceBefore`, `ParagraphSpaceAfter` and
`ParagraphLineSpacingExact`. They are shown as the paragraph's margins and
the height of its lines; before, every paragraph stood directly under the
one before it, and a page pasted from the web - whose paragraphs have a
line of room each - was one block of text. Between two paragraphs that
follow each other is the larger of the two lengths, not their sum: that is
how Microsoft's Office Online Server shows such a page, which the view was
compared with. The line's height is the least a line has (the dialog of
OneNote for Windows calls it "Line spacing at least"): letters that need
more take it, which is why every run of such a paragraph stands in a
`<span>`.

The editing page has no command that sets the three, and keeps them: the
view says them bit for bit (`data-sp`, each the 32 bits of its float as a
decimal number, `-` for one the file does not give), and a change gives
them back in a line of its own after the paragraph's, `space <before>
<after> <line>`. So a paragraph whose text was changed in the browser
keeps in the section the room it had - before 1.0.1670 the change wrote
the paragraph without it, as the page did not know of it - and the
paragraph Enter makes takes the room of the one it was made in. What is no length (a negative number, more than
100 half-inches) is not shown, and refused in a change. Of the 99,331
texts in the 106 sections seen 3,468 have such room, none more than one
half-inch.

An outline is as wide as the file says (`LayoutMaxWidth`) and wider where
a picture or a table in it is. Microsoft's Office Online Server shows it
so: on the page this was found on, the file gives the outline 421 pixels,
its widest picture has 650, and the text runs to the picture's edge. Until
1.0.1660 the view broke the text at the file's width and let the pictures
stand out of the outline, with the mark of who wrote it - at the outline's
right edge - across them. How OneNote for Windows lays such a page out was
not compared.

**Note tags.** From 1.0.1620 the view shows OneNote's note tags - the
check boxes, stars and other marks beside a paragraph, a picture, a table
or the page's title - and **Tag** on Home puts them on the paragraphs
chosen: OneNote's 29 built-in ones, the others the page has, and **Remove
Tag**. As in OneNote a tag chosen again takes itself off, and a check box
is ticked first; a click on a box ticks it or takes the tick away; Ctrl+1
is To Do; Enter goes on with an open box, while any other tag stays with
its text. A paragraph has at most nine ([MS-ONE] NoteTagStates).

- *In the file* a tag is a set of four values on the text, picture or
  table: its definition, when it was put there, when it was done, and
  whether it is (`NoteTagStates`; a tag that is no check box says it was
  done when it was put there). The definition is an object the paragraphs
  of a page share (`jcidNoteTagSharedDefinitionContainer`): its label, its
  drawing's number (`NoteTagShape`), its number among the user's tags
  and the colour it marks a text with. The writer takes the page's own
  definition of the same label, drawing and colour and adds one only where
  the page has none (`onepkg.c`, `who_tag`, `w_tag_object`).
- *In a change* the definitions are lines before the paragraphs, `tagdef
  <identity>` or `tagdef new <shape> <type> <colour|-> <label>`, and each
  tag a line after its paragraph's: `tag <n> <done> <created>
  <completed>`, the times as the file has them, 0 for now. A paragraph's
  tags always go with it, whatever they are, custom ones too. The labels
  of new tags are in the language of the page, as OneNote's are in its own.
- *The drawings* are this project's own (`tools/mk_onetags.py`), after the
  words [MS-ONE] 2.3.86 has for each of the 143 numbers: a file does not
  hold a picture, only the number, and OneNote draws its own. Which number
  OneNote gives each built-in tag is not published; To Do, Project A and
  Project B are as real sections have them, the others chosen after their
  names. They are the background of their paragraph, before its text
  (`web/onetags.css`), so nothing of them is among the text the page reads
  back. A tag that marks its text with a colour (Remember for later,
  Definition) colours the paragraph over the outline's width; OneNote
  colours the text alone.
- *Not written anew* is what has more than these four values - a task of
  Outlook's with its due date: such a tag is shown, and its outline is
  changed paragraph by paragraph (`onemodel.h`, `tags_odd`).

Three faults of 1.0.1620 and 1.0.1630, found in review and gone with
1.0.1640: a paragraph of the longest text a change may send (8000
characters) in 64 runs with nine tags did not fit the room a new object's
values have - the worker stopped with a fault report and the change was
not made (that room is now added up by the compiler from the limits,
`onepkg.c`, `NSET_DATA`); a tag put on in the editing page was "put there"
anew, with a later time, each time its paragraph changed before the page
was read again (the answer to a change now says its time); and a tag of a
page's title was drawn over the title's whole width, not beside it.

Before 1.0.1620 the view did not show tags, and an outline whose text held
a definition was edited paragraph by paragraph. In an outline whose
paragraphs only used a definition that another outline's text held, a
tagged paragraph **lost its tag when its text was changed** in the editing
page: the page did not know of it (29 of the 513 tagged paragraphs of the
sections seen, in four outlines, could have). The paragraphs not changed
kept theirs. That
OneNote for Windows shows the tags written here as its own is tested
on the owner's farm, as every sprint is
([On Windows, with SharePoint](#on-windows-with-sharepoint)); on a farm of
your own, try it on a copy of a notebook first.

Link, Paragraph Alignment and Tag work where the page rewrites an outline
as a whole; in one that also holds an attached file, whose paragraphs are
changed one by one, and with the caret in no text, they say so in the tab
row and do nothing.

**Search this page.** From 1.0.1530 the box above the page list searches
the page shown, as OneNote's search on the page does: **Ctrl+F** puts the
cursor in it, and what is typed is looked for in the page's title,
outlines and tables as it stands, as one: "Line 7" finds "Line 7", not
every "Line" and every "7" (1.0.1530 looked for each word by itself, and
marked a page full of places no one asked for). Case does not matter, a
word is found inside a longer one too, a space matches any space of the
text (a no-break space as well), and quotes around the text are left
out. Every place found is marked,
the first one is brought into view, and the box says which of how many
("2 of 7", or "No results"); **Enter**, **F3** or the magnifier goes to the
next, **Shift+Enter** or **Shift+F3** to the one before, **Escape** empties
the box. The marks lie over the text in a layer of their own and are
never put into it - an outline's text is what goes to the server when it
changes -, and they are made again when the page changes under them
(text typed, an outline moved or taken away, another page shown, the
window resized). OneNote Online's pin and the arrow of its scopes are
left out: this search has one scope, the page. The box lays out its
field, the count and the magnifier in a row, so its hint "Search this
page" stands whole while nothing is counted (1.0.1530 kept room for the
count and cut it).

**Choosing and deleting.** From 1.0.1520 an element is chosen as in
OneNote with *Type* (the Draw tab's, or no tool of it): a click on a
picture chooses it - one in an outline as one on the page -, a click on
the bar above an outline (a click, not a drag) the whole outline. What is
chosen is framed, and the cursor leaves the text, so that the keys are
for it: **Delete** or **Backspace** takes it away, as does the Draw tab's
*Delete*; **Escape**, a click elsewhere on the page or a tool of the Draw
tab lets go of it. An outline, or a picture on the page, goes as a
removal (`remove`), hidden at once and shown again if the server did not
take it away; a picture in an outline goes as a change of the outline
without it - its paragraphs on either side stay apart (the browser's own
Delete may join them), a table's cell it was alone in keeps an empty
paragraph, and an outline left with nothing goes as a whole. A table is
taken away as OneNote takes one away: its cells selected whole (from its
first character to its last, or a selection reaching past it) and
**Delete** or **Backspace** - the browser would only empty the cells -,
with whatever else is selected around it deleted as text. Ink is chosen
with *Lasso Select*, which has its own Delete (**Ink (the Draw tab)** below).

**Tables.** From 1.0.1500 the view shows OneNote's tables - before, their
cells' paragraphs were shown one below the other: each column as wide as
the section says at least (OneNote widens a column for what its cells
hold), the borders where the table shows them (dashed while the page is
edited where it does not), a cell's shading, each cell's paragraphs as an
outline's - styles, runs, lists and levels -, who wrote them not shown in
the cell. A table is drawn with the measures OneNote for Windows draws it
with (from 1.0.1770; they were taken from the app, pixel by pixel, on a
table of five columns of 1.031 half-inches): the width the file has for a
column is the width of what its cells hold, and a cell has a frame around
that - the grid line, 4 px left of the text and 1.5 px right of it, 2 px
above and 3.5 px below -, so the grid lines of a column are 6.5 px
further apart than the file's width says (1.031 half-inches: 56 px from
line to line, not 49) and a row of one line of Calibri 11 pt is 24.5 px
high; the table hangs a grid line and a margin left of the text of its
outline, so that the text in its first column begins where the outline's
text begins. Before 1.0.1770 the columns were drawn at the file's width
and the rows without the frame, and a table was a seventh smaller than in
OneNote - ink that was drawn over or beside it then lay somewhere else on
the table. A column carries the file's own width beside the drawn one
(`data-w`), so that a table that is written again has the widths the file
had, to the thousandth of a half-inch, and a column the reader's typing
widened the drawn width less the frame. An outline with tables is one the
page can rewrite, as long as its tables do not hold tables. **Insert, Table** opens a grid of eight
columns and six rows - "3 × 2 Table" over the squares the pointer is on
- and puts a table of that many columns and rows of empty cells after
the paragraph the caret is in, at its level; with the caret in no
outline, in a new outline below what the page shows, where its title
begins. Its columns are as wide as OneNote makes a new table's, 1.031
half-inches, and widen with what is typed. Tab goes to the next cell,
from the last one to a new row as in OneNote; Shift+Tab to the cell
before; Enter makes a new paragraph in the cell; the ribbon's styles,
lists and indents work on a cell's paragraphs.

A table goes to the section with its outline's change (`table <level>
<rows> <cols> <borders> <width> ...`, then `cell` before each cell's
paragraphs and runs, which are those of an outline, and `endtable`;
`lokworker.c`, `run_onechange`; `onepkg.h`, `one_para`). A table whose
cells did not change since the page showed it is kept by its identity,
cells and all, as a picture is; one that changed is written anew, each
column as wide as it is shown, its cells' paragraphs kept, changed or new
as an outline's are (who wrote them first stays). As OneNote for Windows
writes one (`onepkg.c`, "tables", from the 1646 tables of the sections
seen): the paragraph's element holds a table node - its rows and columns,
whether its borders show, the columns' widths, none locked -, the table
its rows, a row its cells, a cell the elements of its paragraphs and the
layout properties of an outline. Limits: at most 32 rows and 16 columns,
and what one request numbers - 248 new objects, a new cell being three
(the cell, its paragraph's element and text): a table of eight by six in
an outline of a few paragraphs fits; no table in a table; no merged
cells (OneNote has none either); a column's width is not locked by this
server, and the shading of a cell written anew is not kept.

**Moving.** As in OneNote Online, a bar appears above an outline while
the pointer is over it or the cursor is in it; dragged, it moves the
outline. A picture on the page is moved by dragging the picture itself (a
click without a drag still chooses it). The element follows the pointer,
never above or left of the page's corner, and where it is let go is sent
in half-inches from that corner, as a new outline's place is, after any
change of an outline's text not yet sent (`move <page> <element> <x>
<y>`; `lokworker.c`, `run_onechange`, which takes only an outline or a
picture of that page's own; `onepkg.c`, `one_pkg_move`). The page is not
read again: nothing gets a new identity. If the move is not made, the
element goes back to where it was.

**Ink (the Draw tab).** From 1.0.1480 the Draw tab draws as OneNote for
Windows does. *Tools*: Type (the page takes text again; Escape does the
same), Lasso Select, Panning Hand, the eraser - Small, Medium and Large
cut out of a stroke what they pass over, the Stroke Eraser takes a
stroke it touches away whole -, the favourite pens in two rows (pens in
black, red, blue, green and grey, 0.35 and 1 mm; highlighters) with the
built-in pens in the menu below them, and Color & Thickness (a pen or a
highlighter, its thickness in mm, its colour). *Shapes*: line, arrow,
double arrow, rectangle, ellipse, parallelogram, triangle, diamond and
three kinds of axes, drawn with the pen chosen by dragging from one
corner to the other; in their menu Lock Drawing Mode (the shape stays
chosen; without it the tool before it comes back) and Snap to Grid (an
eighth of an inch). Lasso Select chooses the strokes, and from 1.0.1490
the outlines and pictures, that a line drawn around them holds (an
outline or a picture by its middle); dragging the box around them moves
them all. *Edit* (from 1.0.1490): Insert Space - a line dragged down
from where it was pressed puts that much space in, moving everything
wholly below it down; dragged up it takes space away, moving everything
up no further than the line; dragged sideways, the same to the right -,
Delete (what is chosen taken away; the Delete key too), Arrange (Bring
Forward, Bring to Front, Send Backward, Send to Back) and Rotate (Rotate
Right 90°, Rotate Left 90°, Flip Horizontal, Flip Vertical: the strokes
chosen turned about the middle of their box, kept on the page). While a
tool is chosen the page lies under a pad that takes the pointer (mouse,
pen or finger: Pointer Events) from the outlines below it.

*Convert* (Ink to Text, Ink to Math) is not on the ribbon. OneNote for
Windows does not recognise handwriting itself: it hands the ink to the
handwriting recognition of Windows on the user's computer (it needs the
handwriting feature of the language installed), and OneNote for the web
has no Ink to Text at all; Ink to Math is the Math Assistant, a service
of Microsoft 365. A server of one's own has neither, and a button that
could only ever be greyed is left out.

**What lies on what.** What lies on a page lies in the order of the
page's children, each on top of those before it: ink drawn later lies on
text written earlier. Arrange changes that order for what is chosen
(`arrange <page> <front|forward|backward|back>`, then `child <element>`
a line each; `lokworker.c`, `run_onechange`, which takes only outlines,
pictures and ink containers of that page's own; `onepkg.h`,
`one_pkg_arrange`): one request, the page node declared again with its
children in their new order, nothing new. Bring to Front puts what is
chosen after all the others, Send to Back before them; Bring Forward
moves each past the next one that is not chosen, Send Backward before the
one before it - what is chosen keeping its order among itself. The title
is not among the children (the page holds it apart) and lies under all.
The view writes the boxes in the order of their place on the page (the
order a reader and a screen reader take them in), then the ink; where
the page's order differs from that, every element says where it lies
(`z-index`; `onehtml.c`, `page_stacked`) - also where an outline or a
picture was moved above one that comes before it among the children. A
page in its usual order is written as before. Arrange goes in the queue
of ink changes, after those that put the strokes it names on the page.

A highlighter is drawn as OneNote for Windows draws one, its colour
multiplied with the page under it (it keeps the raster operation MaskPen,
9, in its pen): opaque on white, text and pictures shining through,
yellow over blue green. The view does so for every such stroke, read-only
or not, where the browser can (`mix-blend-mode`); elsewhere, and for a
highlighter of OneNote Online (which keeps no raster operation), as half
transparent.

Each change of ink is sent as the containers it takes away and the
strokes it puts on the page (`ink <page>`, then `drop <container>`, `pen
<rrggbb> <width> <height> <tip> <transparency> <rop>` and `stroke <pen>
<x> <y> ...`, a line each; `lokworker.c`, `run_onechange`; `onepkg.h`,
`one_pkg_ink`): a stroke drawn is put on; a stroke erased whole has its
container taken away; a stroke cut by an eraser, or moved by dragging the
box around what Lasso Select chose, has its container taken away and
what is left of it put on again with its pen - as does every other
stroke of a container that holds several (OneNote Online's). The view
marks each drawing on the page with its container and where its points
are (`data-o`, `data-b`) and each stroke with its pen (`data-i`), from
which the page reads the strokes back. Strokes drawn one after another go
together 0.7 seconds after the last, after any outline or move not yet
sent, in requests of at most 40 strokes and 60 000 bytes; the answer names
each new stroke's container (`keys`), which the page takes as the
stroke's own, so that it can be erased or moved again without the page
being read again. A stroke that could not be saved is drawn dashed, and
Save sends it again. The worker takes away only ink containers that are
the page's own (an outline named there is a conflict). An outline or a
picture that Lasso Select chose is moved and taken away as its bar and
Delete do (`move`, `remove`, after the outlines' changes and before ink);
one taken away is hidden at once, and shown again if the server did not
take it away. Rotate and Insert Space change strokes as a move does (the
container away, the stroke on again where it now is; a quarter turn
turns a highlighter's flat tip with it).

As OneNote for Windows writes them (the objects of sections it wrote,
`onepkg.c`, "ink on a page"): a container a stroke, on the page at its
corner and at the scale 1, holding an ink data object that lists the one
stroke; the stroke with its path - its points in HIMETRIC from the
page's corner - and a reference to its pen; the pen with its colour, the
size of its tip, the tip (a highlighter's a flat rectangle, 5 by 0.7 mm),
its transparency, its raster operation and the path's two dimensions,
shared by the strokes of a request that use it. OneNote keeps no author
and no time on ink, and neither does this. Limits: a stroke of at most
2000 points (a longer one is drawn as several, each beginning where the
one before ended), 48 strokes and 16 pens a request, points at most 1000
half-inches from the page's corner; pen pressure is not recorded; ink
inside an outline is shown but not changed; a stroke of a container of
several whose path the view cannot draw is lost when another stroke of
that container is erased or moved; there is no Undo for ink yet (erase
the stroke instead).

**How a change is made** is how a new page is: through cobalt only (a
host without it for the section is told so, as is one that does not let
the user change it), the section read by a Query Changes, the worker
writing a Put Changes on it (`lokworker.c`, `run_onechange`, which reads
the change as the page sent it, in its sandbox; `onepkg.c`, "changes to a
page"), the request sent with the answer's storage index as the expected
one - a section that changed meanwhile is read again and the change made
anew, up to three times. Each request is one new revision of the page's
object space with one node declared again, its children changed and
everything else as it was: the page node with a new outline or picture at
the end of its children, or without the one taken away, or with the ink
containers named taken away and the new ones at the end; an outline with
its new paragraphs; an outline or a picture with its new offsets from the
page's corner (the two properties added where the element had none); the
page node with its children in a new order (Arrange). A paragraph's element is always new (so that the tree
of levels can be built anew), its text new where it changed. The new
objects are what [MS-ONE] asks and what sections OneNote wrote have: the
eleven paragraph styles with the font, size, colour and next style OneNote
writes for each in every section seen; a format object for each look a
run has; a bullet ("•", Calibri) or a number ("1.", decimal) list item;
for a picture the image node with its place, its shown and its own size,
and a file data object for its file and its web version, the bytes in an
Object Data BLOB. Before it writes a rewritten outline the worker finds
the page, the outline and every paragraph to be kept in the section as it
is now: where one of them was taken away meanwhile, nothing is sent and
the page says that someone changed it (`conflict`).

**Who wrote a paragraph.** OneNote shows beside each paragraph who wrote
it - the name, or its initials - and "Unknown" where the paragraph does
not say. It keeps that on the paragraph's element: who wrote it first and
who changed it last (`AuthorOriginal`, `AuthorMostRecent`: references to
an author object holding the name, one such object per person on a page),
with the times it was made and last changed. From 1.0.1430 every
paragraph written here says it too (`onepkg.c`, "Who wrote a paragraph";
before, every paragraph this server wrote - and every paragraph of an
outline it rewrote, the kept ones too - was "Unknown" in OneNote):

- a paragraph kept as it was keeps its element's authors and times;
- a changed paragraph keeps who wrote it first and when, and gets the user
  as who changed it last, now - the paragraph it was is the one its
  identity named (`was`); both halves of a paragraph split in two (Enter
  in it) are taken as that paragraph;
- a new paragraph, and the title of a new page, get the user as both;
- the user is the author object of the page that has the user's name,
  where the page has one, else a new one.

The name is the `UserFriendlyName` of the section's CheckFileInfo, which
the server reads before each change; where that has none, the one the
view was opened with (a notebook's CheckFolderInfo need not have one).
Where neither has a name, nothing is said of the user, as before. The
worker gets the name on the line after the change's first (`onechange 2`,
`onepage 2`), control characters replaced and cut at 128 bytes; the
writer takes up to 255 characters.

**The authors in the view.** From 1.0.1470 the view shows them as OneNote
does, whether it edits or not: beside each paragraph of an outline, outside
it, a thin bar in the colour of who changed the paragraph last - the
consecutive paragraphs of one person make one bar - with the initials at
the top of the group (the first character of the name's first and of its
last word, "Martin Brülisauer" MB, "Brülisauer, Martin" BM), and "Unknown"
in the page's language for paragraphs that name nobody. Over a paragraph
the bar shows the whole name; in the editing view also when it was
changed, in the browser's clock and language. The file keeps only the
name (the author object holds the name alone), so the initials and the
colour are the view's: the colour one of eight, chosen by the name, so a
person has the same one on every page and every day - it need not be the
one OneNote shows for that person. The
paragraph reads `AuthorMostRecent` (else `AuthorOriginal`) and
`LastModifiedTime` of its element (`onemodel.c`); the marks are
attributes of the paragraph that the style sheet draws (`onehtml.c`,
`para_open`), not text of the page, so the editing page reads and sends
the paragraph as before. From 1.0.1510 a picture in an outline and a
table are marked the same way, by their paragraph's element - who put
them there or changed them last: a picture as a paragraph of its own
around the picture (`<p class="pic">`: a picture has no room for the
mark), a table on the table itself; the paragraphs in a table's cells are
not marked, where the mark would lie over the next cell. After a change the editing page marks the
paragraphs it wrote as the user's at once - the answer names the user,
the initials and the colour (`"who"`, computed in one place for the view
and the answer: `oneauthor.h`) - and makes the groups anew, without
reading the page again. *View, Hide Authors* takes the marks away and
keeps them away on the next page in the same browser (where the browser
lets the page keep it); pressed again it brings them back.

The log says
`OneNote: page changed: <section>: <what> (<n> bytes by a Put Changes
through cobalt)` - an outline added, an outline changed, a picture added,
an outline or a picture taken away, an outline or a picture moved, ink
drawn, erased or moved, elements arranged - or `OneNote: page not changed:
<section>: <why>`.

The view shows what the model reads of a paragraph's look in every
section, whether it edits or not: its runs as spans with their look, its
style's font, size and colour, its list's marker (a bullet as the file
gives it, a number counting on while the items of a number list follow
each other) and its level, a step of 36 px in.

Limits of this version: an outline of more than 200 paragraphs, or a
change of more than 248 new objects (a new paragraph takes two: its
element and its text, and the user's author object one where the page has
none) or 65 535 bytes, is not saved; a paragraph's alignment is not kept
for a paragraph whose element is new; a number list's restart is not
written; a title or paragraph text saved where it is (`onesave`) and a
picture put on the page say nothing of who did it (a picture on the page
has no element to say it on), and no revision names its author (OneNote
shows the paragraphs' authors, not the revisions').

`make check-one-change` makes every kind of request on the sample
section - a new outline with every style, look, list and level, that
outline rewritten with its first paragraph kept, a picture with a web
version of 120 000 bytes (past a stream object's short header) - in an
outline of its own, written and marked as the user's - and one put in an
outline after its first paragraph, the picture taken away, the
picture's outline and then an outline moved, ink, Arrange,
an outline with a table and that outline rewritten with the table kept,
links of both forms, the text of a paragraph with a link changed by
itself, its formatting runs following it, and a picture OneNote for
Windows does not find repaired -
applies each as a host does, checks that only the
page's cell changed (a new revision on the old one) and reads the page
back with the server's own view; and who the request says wrote each
paragraph (`one_pack.py`, `request_objects`): the new outline "Test
Author"'s, the rewrite by "Second Editor" an hour later keeping "Test
Author" and the old time on the kept paragraph and as first author of the
changed one, the sample's own paragraph, which has no author, given none
as its first; and the view's marks: one group "Test Author", TA, then on
the rewrite TA on the kept paragraph and a group "Second Editor", SE, at
its top only, with the times of the changes; and ink on the second page:
the sample's container of four strokes taken away and three strokes put
on - a pen's line, a highlighter's stroke, a dot with the line's pen -,
each in a container of its own, checked object by object against what
OneNote for Windows writes (the pens' and strokes' properties in its
order, the paths decoding to the points) and in the view (each drawing
with its container, place and pen, the highlighter's marked as one of
OneNote for Windows), then the dot moved 2 cm (its container away, the
stroke on again), then the page's ink sent to the back (the page node
alone declared again; in the view every drawing under the outline, each
element saying where it lies, the title under all); and a new outline
with a table of two rows of three cells between two paragraphs, a cell
with a bullet a level deeper and an empty one, checked object by object
against what OneNote for Windows writes (the table's, rows' and cells'
properties in its order) and in the view (columns, cells, levels, who
wrote each paragraph), the refusals (a table of no row, a column too
narrow, a cell left empty, a table in a cell, a cell's paragraph after
the table), then the outline rewritten with its table kept by its
identity. `check-one-page` and `check-one-outline` check a new page's
title and a new outline's paragraphs the same way, the latter also on a
page that already has the user's author object (none made again). The end-to-end test makes the changes
through the test host - a conflict, a mislabeled picture, parts out of
order, a host without cobalt and a user who may not write among them -
and in Chromium: a word made bold with the ribbon, a paragraph made a
Heading 2 with bullets, text saved at once with Ctrl+S (the tab row saying
so, visible; the paragraph sent with `was`, given its new identity by the
answer and named by it in the next change), who the test host's section
says wrote a new page's title and an outline's paragraphs, the view
marking them "Test User", TU, in the colour the answer gives, and the
sample's own "Unknown", the changed paragraph marked at once after Ctrl+S,
*Hide Authors* kept for the next page and undone, Save with nothing to save, a new outline by a click, text dropped, a picture
inserted, the Insert tab's groups side by side, Insert, Table after a
paragraph (the grid saying "3 × 2 Table", Tab from cell to cell, Ctrl+S
sending the table cell by cell, the table shown when the page is read
again) and in a new outline, an outline moved by its bar, a picture put
in an outline after the caret's paragraph and marked as the user's, that
picture chosen by a click (Escape letting go of it) and taken away with
Delete (the paragraphs on either side kept apart), the table's cells
selected whole and Delete taking the table away, the new outline
chosen by a click on its bar and taken away with Delete, Search this page
(Ctrl+F, the text found as one - with or without quotes, spaces around
and in it, two words only where they stand together -, Enter and
Shift+Enter, text added under the marks found, nothing found, Escape, the
box's hint not cut, the outline's paragraphs without an element more), a
hyperlink as OneNote writes one (shown as a link with its field code
hidden, opened at a click in a page of its own, written back as it was
when its paragraph changes; hidden text that is no link refused), a link
made of chosen text with a bold word in it, changed with Ctrl+K, removed,
made over two paragraphs, made of an address alone, taken back with Undo
and refused for `javascript:`, a paragraph centred and one at the right,
read back from the section and kept when their text changes, a To Do put
beside a paragraph (whose text stays where it was), ticked by a click on
its box and kept when the text changes, Ctrl+1 for two paragraphs at once,
Enter after a box and after a star, a tag that colours its text, Remove
Tag; and the Draw tab: its groups, a stroke drawn with a favourite pen (one stroke
with its pen, its container taken from the answer), a highlighter drawn
multiplied with the page, the stroke eraser, the medium eraser cutting a
line in two, one stroke of the sample's container of several erased (the
other two put on again by themselves), a stroke chosen with Lasso Select
and moved by its box, a rectangle, Insert Space moving it down, Rotate
Right 90° turning it, the page's outline chosen with Lasso Select, sent
to the back with Arrange (lying under every drawing) and taken away with
Delete, Type, and the page read again showing what was left. Directly
through the server also: a stroke put on and taken away, an outline
named as ink (a conflict), a stroke without a point (refused); the
sample's drawing sent to the back, brought to the front, sent backward
and brought forward (the view saying where each element lies where the
order is not its own), and Arrange refused for what is not a child of
the page, a way that is none and a child named twice; a new outline with
a table (the answer naming the table and its cells' texts), that outline
rewritten with the table kept, a table not ended and a cell outside a
table refused. That SharePoint and OneNote take the changes is tested on
the owner's farm, as every sprint is
([On Windows, with SharePoint](#on-windows-with-sharepoint)); on a farm of
your own, try them on a copy of a notebook first.

#### Compatibility with OneNote for Windows

Working on a notebook here keeps it a notebook that OneNote for Windows
opens, syncs and goes on working with - as working on it in OneNote Online
does. That follows from how each change is written (below), and it has
been checked on SharePoint with OneNote for Windows open on the same
notebook (1.0): the sections added here, and the outlines written and
changed here, are there in OneNote, and what OneNote writes is shown here
when the page is read again.

- **As OneNote's clients send a change.** Every change goes to the host as
  an MS-FSSHTTP (cobalt) Put Changes on the section's cell, made on the
  section as the host has it at that moment, and the host applies it only
  if the section is still what the request says it expects (the storage
  index it names): a change somebody made in between - in OneNote for
  Windows, say - is a coherency failure, and the server reads the section
  again and makes its change anew, in up to three tries in all. The file is never
  replaced, and OneNote syncs the change as it syncs another client's.
- **Only what changes is written.** A change is a new revision of the
  page's object space, built on its current revision, with the objects it
  adds or declares anew; every other object, page, revision and identity
  of the section stays as it was, byte for byte. OneNote's links to pages
  and paragraphs, its page versions and what it knows of the section's sync
  state are kept.
- **What this server does not edit is not touched.** An outline is offered
  for editing only when the editor can write all of it again - its
  paragraphs, their texts, styles, alignment, lists, note tags, tables and
  pictures (`onehtml.c`, `outline_simple`); an outline that holds anything
  else - ink, an embedded file, a task of Outlook's - stays as OneNote
  wrote it, and so does everything
  on a page outside the outline that is changed. A move changes nothing of
  an outline or a picture but its offsets on the page.
- **New things as the formats describe them.** A new page is an object
  space as [MS-ONE] describes a page, in the section's page series; a new
  section is a new `.one` file as [MS-ONESTORE] 2.7 and [MS-ONE] describe
  one, made through cobalt where no file of its name exists
  ([Adding a page](#adding-a-page), [Adding a section](#adding-a-section)).
- **Who wrote what is said as OneNote says it.** Every paragraph written
  here names who wrote it first and who changed it last, with the times,
  on its element, as OneNote's own paragraphs do (from 1.0.1430; above,
  "Who wrote a paragraph"): OneNote for Windows shows the user's name
  beside what was written here, and keeps the names of the paragraphs that
  were kept or changed. Paragraphs written here before 1.0.1430 stay
  "Unknown" until they are changed again, and then show the user as who
  changed them last.
- **A picture's file where OneNote looks for it.** A picture inserted
  here carries its file (and its web version) as OneNote's do: a file
  data object whose GUID names the BLOB that holds the bytes (that GUID,
  numbered 1) and whose extension ends with a null - as every one of the
  3543 file data objects of the sections seen is written. From 1.0.1220
  to 1.0.1540 the BLOBs were numbered under the request's own GUID and the
  extension had no null: this server's view, which follows the object's
  declaration to its BLOB, showed those pictures, but OneNote for Windows
  shows them as an empty box with a red cross. From 1.0.1600 such a
  picture can be repaired: the editing page finds it (the view marks it,
  `data-r`) and says so in a bar over the page, whose **Repair** has its
  files written anew from the bytes the section holds (`repair <page>
  <picture>`; `onepkg.c`, `one_pkg_refile`) - new file data objects in the
  place of the old ones, the picture's node declared again with the
  property set it had: its place, its size, its time and who put it there
  stay. It is not done by itself when a page is opened, as looking at a
  notebook should not change it.
- **The notebook's index is read, not written.** The `.onetoc2` holds the
  order and the colours of the tabs; this server reads it and leaves it as
  it is. A section added here has no entry in it: OneNote for Windows shows
  the section all the same, as it shows any section it finds in the
  notebook's folder, and orders it itself. Where the index does not place a
  section, this server shows it after the sections the index places, by the
  name its tab shows - `neu` before `neu 2`, as OneNote orders them (before
  1.0.1400 the names were compared with `.one` at their end, and the space
  of `neu 2.one` came before the point of `neu.one`). Where the index
  places a section, both follow the index.
- **A host without cobalt** gets a run's text saved by WOPI's Lock,
  GetFile, PutFile and Unlock, the whole section written anew by the
  worker's writer ([Editing a section](#editing-a-section)). SharePoint
  has cobalt, and cobalt is the way that is tested with OneNote for
  Windows.

### The OneNote library

The tests of the desktop form are not part of `make check`: they need a
section file that OneNote wrote, and such a file is somebody's notebook,
not something the repository can carry. Those of the server packaging run
on a sample the test makes itself, and are (see below).

```
make -C test check-one ONE_SAMPLE=/path/to/section.one
```

| test | what it shows |
|---|---|
| `one_crc_test` | every transaction CRC in the file is reproduced by `one_crc32` - the running CRC over the log, earlier sentinels included |
| `one_rev_test` | the rules the writer has to keep hold in the file as OneNote wrote it: every list has the node count its last log entry says (chunk terminators not counted), fragments carry their list's id and consecutive sequence numbers, every `ObjectInfoDependencyOverrides` carries the CRC of its group's reference counts, a revision's dependency is an earlier manifest of the same list |
| `one_edit_test` | on the sample section (page title "Death Valley"): a longer title and a move are saved; the result passes the same rules, reopens with the edits and an otherwise identical page tree, changed no byte an earlier transaction wrote, and contains no kind of node header the source file does not; then a second revision on top of the first, and 100 more saves, through new fragments of the revision manifest lists and of the transaction log; last a title of 200 000 bytes of UTF-8 (past what a 32-bit descriptor holds - a run's text and the edit API are 64-bit): with a line feed at byte 150 001 it is refused, without it saved and read back byte for byte |
| `one_mutate_test` | a copy with bytes changed in its structures is opened, edited and saved, a thousand times: no crash, no sanitizer report |
| `one_copy_mutate_test` | a page is copied (`one_pkg_copy_page`) with bytes changed in the section it is in or in the cobalt answer of the section it goes to, in turn, 3000 times for each of three pairs: refused or copied, no crash, no sanitizer report |
| `one_level_mutate_test` | a page is made a level deeper or less deep (`one_pkg_page_level`) or taken out of the series it shares (`one_pkg_page_out`), in turn, with bytes changed in the section's cobalt answer, 3000 times for each of three sections - one with a subpage at the third level, one whose series lists two copies of a page's metadata -: refused or made, no crash, no sanitizer report |
| server packaging | the sample re-written by `one_pack.py --shuffle --extras --split` (data elements in random order, a hash, object metadata and a fragment to pass over, every object space a revision chain) renders to the same HTML as the sample itself, and so does it with its pictures in the other forms (`--fragment --wrap --blobref-null --no-guid`) - in `one_html` and in the view the worker makes (`lokworker`, `src/one/onehtml.c`: the canvas and the ink with its pens, which a desktop section declares read-only); `one_mutate_test` then damages and cuts the packaged copy a thousand times, editing and saving it too; and `one_pkg_edit_test` saves the packaged sample with a new title (`--copies 3`: the run and the two cached titles) and `one_pkg_check.py` checks its shape (below) |

What this establishes is that the writer keeps every rule of the format
that could be checked against real files, and that its own reader reads
the result. Whether OneNote accepts a result is for OneNote to say:
`one_edit_test section.one out.one` writes the first saved image to a
file for that purpose - open it in OneNote, on a copy of the notebook,
before trusting this writer with a notebook. (With SharePoint it is not
this writer that saves: every change there goes through cobalt, below,
the way that is tested with OneNote for Windows with every sprint.) Two
paths have no real file to compare with at all, because no
sample has them: a transaction log of more than one fragment, and a
revision that depends on another (the format defines it, the samples
contain none).

#### Saving a section in SharePoint's form

A section read from the server packaging is saved in that form
(`one_pkg_append`, `src/one/onepkg.c`), the way SharePoint keeps a page's
changes - as a section copied out of a SharePoint 2019 library shows it:
for each edited page a new revision built on the page's current revision,
holding one object group with only the objects that changed (each as its
JCID and its property set, the property set at its exact length, not padded
as the desktop form pads it), declaring no root objects (the first revision
of the chain has them), and a new cell manifest that makes it current; a
new storage index, the old one's mappings but for the edited cells and
with a mapping for each new revision; Packaging Start names it. Every
other data element is copied byte for byte, in its order; the old storage
index and the cell manifests nothing names any more are left out, and so
are the zero bytes a file from SharePoint may have after Packaging End. The
new parts are numbered under one random GUID of the save (as OneNote numbers
its own), their serial numbers under a second one, so that they cannot clash
with a number the server has handed out. What can be edited is the text of an
existing paragraph or title, position and size; a title's cached copies in
the page's and the section's metadata follow it. Text is written in the form
the run keeps it in: `RichEditTextUnicode` as UTF-16, `TextExtendedAscii` -
the one-byte text OneNote writes for most runs of a Western notebook (nine
in ten in a notebook from SharePoint 2019) - as Windows-1252, the code page
the view reads it in. A character Windows-1252 does not have is refused in
a one-byte run, since the run would have to become a Unicode one; that, and
adding or removing paragraphs, is the next step.

Unlike the desktop tests this runs in `make check` (`check-one-pkg`), on
`one_pack.py`'s own sample: `one_pkg_edit_test` edits a title, a
paragraph and a run of one-byte text (with characters beyond ASCII), saves,
reopens and compares the whole page tree; saves 25 more
times, each on the one before; saves two pages at once; and calls the
writer with what it must refuse (an object that is not where the reader
found it, an object named twice, a page the package has no cell for, no
random bytes, a package cut short). `one_pkg_check.py` reads the source
and the saved file on its own and checks what the reader does not need:
every data element of the source kept byte for byte, the storage index the
same but for the edited cells, each new revision built on its cell's
current revision, no serial number given twice, every header and number in
its shortest form. The fuzz target `onepkg` saves an edit of what it
reads, and requires the result to open with the edit in it. Run on the
sections of a notebook copied out of SharePoint 2019 (not in the
repository) both pass for every section that has a run of Unicode text.
SharePoint Server took such saves of two sections (PutFile answered with
success, in a test of 0.53 on a copy of a notebook); not established yet:
that OneNote opens every such file - try it on a copy of a notebook first. `test/one_set_text` makes such a copy: `--list`
prints the runs that can be edited, and `one_set_text in.one out.one OLD NEW
...` gives the run that reads OLD the text NEW and saves, in either form.
The OneNote view saves with it where `EnableOneNoteEditing` is set
([Editing a section](#editing-a-section)); otherwise nothing in
the server saves a notebook.

### Fuzzing

`make fuzz` runs ten fuzz targets (`test/fuzz/`), 20 seconds each;
`make fuzz FUZZ_SECONDS=600 FUZZ_TARGETS=json` runs one for longer. They
cover what takes bytes from outside: the URL parser and the host
allow-list, the JSON reader of CheckFileInfo, the text encodings and the
parameter lookup, the address check of the Online Viewers, the path and
address rules, and the readers of the worker's frames - and, for the
editor of 0.30, what its page may send (the values of commands: for every
value that is accepted the arguments written for LibreOffice must be a
JSON document; keys and clicks against the rule in other words; pasted
text), text from the worker inside a JSON answer (a document made around
it must be one, whatever the text), and the pixels of a tile (packed and
unpacked by a second implementation they are what they were, band by
band). And the texts of the pages: the `Accept-Language` header every
browser writes (whatever it says, a language of the table is chosen; one
of weight 1 put first wins; ranges of weight 0 change nothing), a text's
argument and the texts of a script (nothing in them can end the text, the
attribute or the script element they are put in), and the parts of a
page that are filled in. And a OneNote section in the server packaging, as
SharePoint hands it out (`onepkg`: every property set and picture the
reader hands on lies inside the file, no reference is null, a refusal has
a reason, and the page tree built from what it read is finite, its
pictures are views of the file, a stroke of ink has no more points
than its path has bytes, each inside the stroke's box, and an edit of the
first paragraph is saved or refused with a reason - and what is saved opens
again with the edit in it), from `one_pack.py`'s own sample, which has ink.
And the same section read through cobalt: the binary answer of
[MS-FSSHTTPB] (`cobalt`: the same checks, a save of it is a Put Changes
request or a refusal with a reason, and the answer to a Put Changes has
one of its four outcomes), and the XML of MS-FSSHTTP around it (`fsshttp`:
an answer in any of its three forms either gives a binary no longer than
itself, or is refused with a reason - and only a refusal of the host's
comes with an error code, letters and digits only, for the log).

Most of this code cannot crash on bad input; what it can do is say yes
where it must say no. So each target states what has to hold for every
input, and an input that breaks a statement counts like a crash: what a
function promises in its header, a round trip (a URL written out and
parsed again, a viewer link taken apart again), or the answer of a second
implementation written for the purpose (a JSON reader from RFC 8259, the
WOPISrc path rule from its wording, UTF-8 from the table of the Unicode
standard) or already there (the C library's parser of IP addresses, for
what an `X-Forwarded-For` header may show in the log). After every input all zones are verified and their blocks
counted, which is how an overrun or a leak in the product's own memory
shows (see above: the sanitizers do not watch it).

The targets have libFuzzer's entry point and build with it
(`make fuzz FUZZER=libfuzzer`; clang with its run-time libraries, on
Ubuntu the package `libclang-rt-18-dev`). By default they run under
`test/fuzz/driver.c`, a small coverage-guided driver for any GCC or clang
- less clever than libFuzzer, and there. `FUZZ_CORPUS=<directory>` keeps
what a run found somewhere else than in the build directory, so that the
next run goes on from it; the nightly pipeline
(`azure-pipelines-nightly.yml`) runs every target under libFuzzer for half
an hour a night that way. The first libFuzzer run, for 1.0.1420: four
minutes per target, from 86,000 runs (`onepkg`) to 6.4 million
(`policy`), corpora of 450 to 2,000 inputs - nothing found. `text` now
also holds the access token rule against a plain reading of RFC 6750, and
what it takes to the rule for a header value (no CR, no LF). Writing the targets and their first runs found four things,
all fixed in this version: a host name ending in an allowed IP address
passed the allow-list; `log_clean` let bytes through that are not UTF-8
(a lone 0x9B is a control sequence to an 8-bit terminal); a frame string
longer than 65,535 bytes was returned as an empty string instead of
refused; and XML escaping took time with the square of the length. Since
then: nothing in 300 seconds per target.

## Release 1

**Release 1 is the first release of version 1.0.** Its release candidate
- build 1.0.1840, RC0 - was published on 24 December 2026 as a public
beta. The release's programs show their number alone, without the label
a candidate carries ([Version numbers](#version-numbers)).

**All tests on Windows are done.** The project's owner tests every
sprint on a live system - Windows Server 2025 with SharePoint on
premises - before its build is published
([On Windows, with SharePoint](#on-windows-with-sharepoint)). What he
reported of 1.0.1830 on 24 December 2026:

| | |
|---|---|
| SharePoint Server Subscription Edition | passes: viewing, editing, co-authoring, OneNote |
| SharePoint Server 2019 | passes: the same |
| A farm of several of these servers ([The farm](#the-farm)) | run on Windows |
| The random number service ([entropyd](#the-random-number-service-entropyd)) | the service starts and serves; the server's log names the daemon as the source of its random numbers; `entropyd --get` returns bytes |
| Upgrade over a build of 1.0.1800 to 1.0.1820 | the daemon's settings were moved to the service's key |
| OneNote fonts in Edge ([Fonts for the pages of OneNote](#fonts-for-the-pages-of-onenote)) | both test texts drawn right: Adelboden Black, and Linotype Univers 320 CnLight |

"All tests on Windows ran successfully" is the owner's summary of that
run. On 25 December 2026 he reported two more tests as passed: the
editor's page on a phone, and what the editor saves of a presentation
against PowerPoint ([Editing in the browser](#editing-in-the-browser)).
From 1.0.1830 a start of the entropyd service that fails says why
([When it does not start](#when-it-does-not-start)); what had ended it
at its start under 1.0.1800 to 1.0.1820 on the same server is not
known. The tests of this tree pass on Linux (entropy daemon 94, unit
550, end-to-end 1054 checks; [Testing](#testing)).

**What has changed since the release candidate.** In the code, five
things:

- **Three mistakes only the program itself can make end the process
  now** (coding standard 20). They went unnoticed where they were made;
  a review of the base library's sources pointed at them.
  `utf8_to_utf16_dx` given a text that is the string to be made, or lies
  in its memory: the string's old block goes back to the zone before the
  text is read a second time. A layout of a cryptographic context whose
  arrays do not fit a block: the size is computed in 64 bits and each
  array held against what is left of the limit, because a matrix of
  2^35 bytes is 0 bytes where `size_t` has 32 bits. And a sample of more
  than eight bits given to the noise source's health tests, which used
  to be cut to its low byte in silence. The tests of the tree run
  without any of the three being found.
- **Every report of a program error has ten seconds.** An invalid
  descriptor, an invalid control block, a failed check of the code
  itself and a program error VMSRT found write their report to the
  output the program has set - the service's log, a worker's note for
  the service. An output that waited for something the faulting thread
  held kept the process running, in a state its code cannot be in. Now
  `%DSC-F-NOREPORT` goes to the standard error stream after ten seconds
  and the process is ended as the report would have ended it: by a
  thread that waits on Windows, by an alarm elsewhere. (The report of a
  segmentation fault has had such a limit before.) Each of the four
  reports has its test in `unit`, and each test was seen to hang with
  the limit taken out again.
- **VMSRT takes nothing from the C runtime but the system's
  interfaces** (its core 1.0.1910, the farm's sources 1.0.1920). What
  VMSRT says and writes - the report of a program error, the message
  about a damaged block, the listing of a zone, the farm's
  configuration, its listing and its messages - was formatted by
  `snprintf` and written by `fprintf`, and `VRT_VM_CHECK` was read with
  `getenv`: text routines of the library VMSRT exists to replace, with
  a stream, its lock and its buffer between VMSRT and the system. VMSRT
  puts its lines together itself now and hands them to `WriteFile`
  (`write` on Linux), and asks `GetEnvironmentVariableA` for its
  setting. `LIB$SHOW_VM_ZONE` returns the status of an action routine
  that refuses a line, which it dropped. The farm's configuration - the
  text the nodes send each other - and its listing are, byte for byte,
  what `snprintf` wrote: the farm's test compares them with it. On
  Linux every object of VMSRT is held to a list of what it may call
  (`base\vmsrt\calls.txt`, `calls-cluster.txt`); on Windows
  `test\os_calls.txt` lost its section "C runtime" - `fprintf`,
  `snprintf`, `vsnprintf`, `fflush`, `getenv` - and gained one
  function. The core's part is VMSRT 0.5.1 of the nginx NTLM module, a
  VMSRT for Linux alone, with the Windows side written for this tree
  and run against the emulation of the Win32 calls; the farm's part
  that VMSRT does not have, and it is written here
  (`base\vmsrt\README.md`, "What VMSRT takes from the C library").
- **VMSRT examines every entry of a zone's lists before it uses it**
  (1.0.1930). A free block keeps the links of the free list in its
  header, and a block parked for reuse the link of its list: the first
  words a write past the end of the block in front reaches. The
  allocator followed them as they stood. Taking such a block out of its
  list stored a pointer of the writer's choosing at an address of the
  writer's choosing, and a size written over was believed. Now an entry
  is examined before anything of it is used: its place - an address in
  the zone, a size that ends in its area, neighbours that name it back
  - and a keyed sum of its own, which nobody who can only write can
  make. A block is examined with its neighbours before it is taken from
  a list, so that nothing has to be put back, and a block that is freed
  is merged only with what passed, the header that ends its area
  included. Damage is answered with `LIB$_BADTAGVAL`, and the lists
  stay as they were. The examination of the free list's nodes is that
  of VMSRT 0.5.0 of the nginx NTLM module; the keyed sums, the parked
  blocks, the examination before a block is taken and the end of an
  area are written here. 34 checks of the core's test damage entries
  in each of these ways, on Linux and against the emulation of the
  Win32 calls (`base\vmsrt\README.md`, "The free list and the
  lookaside lists", has the cases a program can see and what the tests
  were held against).
- **An array descriptor has 1 to 255 dimensions, as on OpenVMS**
  (1.0.1940). The number of dimensions is a byte of the descriptor, and
  neither the OpenVMS calling standard nor its `<descrip.h>` names a
  smaller limit. VMSRT had one of its own, 31 - one fewer than OpenVMS
  BASIC allows an array - while its message and its documentation said
  "1 to 255": a descriptor of 32 dimensions ended the process as a
  program error. The limit is what the texts said, and the core's test
  makes, walks, copies and frees arrays of 32 and of 255 dimensions
  (`base\vmsrt\README.md`, "Arrays"). Since 1.0.1960 the limit has
  VMSRT's name, `VRT$K_MAX_DIMCT` in `vrt$routines.h`, with the routines
  that size by it. It was `DSC$K_MAX_DIMCT` in `descrip.h` - the form
  OpenVMS gives the constants of its descriptors, for a constant
  OpenVMS does not have.

And around the code:

- **The licence** is the GNU General Public License 3; VMSRT alone
  stays under the Lesser one ([Licence](#licence)).
- **The version can carry the name of a release** beside its number - a
  candidate's `-rc1` ([Version numbers](#version-numbers)). The release
  itself has none.
- **The documentation** has the results above and the commands that
  connect SharePoint ([Connecting SharePoint](#connecting-sharepoint)),
  and says of the tests on Windows what they are: done, with every
  sprint.
- **Function headers that said "changes buf"** of a function that only
  stores into a variable of its own no longer say so (1.0.1910). The
  tool that derives the side effects (`base\tools\fnheader.py`) read
  the name behind a `typedef struct { ... }` as a variable of the file,
  and so every local of the name of such a type as one: seven sources
  had the line. No code is changed by it.
- **A build signs in three calls, not in 49** (1.0.1950). With the key
  of the code-signing certificate on a USB token, Windows asks for the
  token's PIN in every `signtool` process that uses the key, and every
  program, every language DLL and each file of the module was signed
  by a process of its own - 49 PIN prompts for one build of release 1.
  Now the WiX project signs everything the package packs in one call,
  then the package, and the wizard's project the wizard: three prompts,
  where the key's PIN may be kept at all
  ([Code signing](#code-signing)). What the script does with
  `signtool` - one run for the files of a call, a further run for what
  a run left, none after a key that could not be used - is run with a
  stand-in for it (`base/test/sign_test.py`, 26 checks). The programs
  are those of 1.0.1940.
- **The documentation counts the code and has a short security model**
  (1.0.1970). [Lines of code](#lines-of-code) says how much code the
  project is, part by part, and how it was counted.
  `docs/SECURITY.md` has 480 lines where it had 1222: every measure
  with its reason, the residual risks and the limitations are kept; the
  history of each measure, version by version, is in the repository's
  history of that file.

**Feedback wanted.** Three things only other farms can show:

- **Documents that go wrong** - shown, edited or saved otherwise than
  Office shows them: the edge cases of real libraries (large workbooks,
  embedded fonts, macros, the old binary formats, notebooks with a long
  history).
- **Farms of several servers** ([The farm](#the-farm): `New-WopiFarm`,
  `Join-WopiFarm`): three servers and more, and servers that leave and
  come back.
- **SharePoint in other versions and topologies**, and at other patch
  levels. 2019 and the Subscription Edition are the hosts of the owner's
  tests, with every sprint; 2016 takes the same commands
  ([docs/HOSTS.md](docs/HOSTS.md)).

**What a report needs** - as an issue in the GitHub repository, which
is where security reports go as well; they are public, as every report
is:

- the server's version (the footer of the start page, or `wopisvc
  status`), and the versions of Windows, of LibreOffice and of the host;
- what was done, what was expected, and what happened instead;
- the lines of `wopiserver.log` from that minute. Read them before you
  post them: they name documents and the addresses of clients, and may
  name hosts of your network;
- for a document that goes wrong: the document, if it can be given
  away, or one made for the purpose that shows the same.

## Status

**1.0.** From 1.0.0 on the version begins with 1: the server of 0.54 -
tested on SharePoint Server Subscription Edition and SharePoint Server
2019, single-server and multi-server - with the presentation ribbon and
the checks of 0.54's last commits is 1.0. The third number stays the
number of the build (`1.0.<build>`, see [Version numbers](#version-numbers)),
and every 1.0 build is higher than every 0.54 one, so Windows Installer
takes it as an upgrade.

Done in this step:

- service, installer, discovery, proof keys, CheckFileInfo/GetFile,
  sessions, viewing through LibreOffice in a sandbox;
- the start page and the Online Viewers (`/op/view.aspx`, `/op/embed.aspx`)
  for documents on web servers and file shares;
- **the WOPI write protocol** (editing, stage 1): the `CheckFileInfo` write
  flags (`UserCanWrite`, `ReadOnly`, `SupportsUpdate`, `SupportsLocks`,
  `SupportsGetLock`) and the proof-signed `X-WOPI-Override` calls
  `Lock`, `Unlock`, `RefreshLock`, `UnlockAndRelock`, `GetLock` and
  `PutFile` (the HTTP client now also POSTs, streaming the upload body
  from the job file and capturing the `X-WOPI-Lock` response header);
- **in-browser editing** (editing, stages 2-5), off by default
  (`EnableEditing`): a long-lived LibreOfficeKit worker
  (`lokworker ... edit`) that holds one document open and serves a framed
  RPC (`wframe`) - load, paint tile, key, mouse, commands with and without
  a value, text in and out, the lists of fonts and styles, "what is new"
  (changed areas, the document's size, cursor, selection, the states of
  the commands), save; the edit session
  in the service that starts the sandboxed worker (`editworker.c`, the same
  job object and low-integrity token as the converter), takes and refreshes
  the host lock, proxies tiles and input to the worker, and `PutFile`s on
  save; the editor's page in the browser (`web/`; since 0.30 with a
  ribbon, a scrolling view and the cursor - see
  [Editing in the browser](#editing-in-the-browser)); and the `edit` action
  in discovery.
- **co-authoring**: several people editing one document at once. One shared
  edit document per WOPISrc owns a single worker and a single host lock;
  each session attaches with its own LibreOfficeKit view (input routed per
  view), and a change by one editor advances a generation the others poll
  (`/events`) and repaint. The lock is taken with the first editor's token
  and released only when the last one leaves; each PutFile uses the acting
  user's token. An editor's own change repaints the areas LibreOffice
  reports as changed; somebody else's change repaints what the page
  shows, ~1.5 s later. Everybody sees a cursor and a selection of their
  own; those of the others are not drawn yet. Since 1.0.1410 the bar shows
  who else is editing - a circle for each, in a colour of their own, and
  the list behind them ([Who is editing](#editing-in-the-browser)): the
  edit document keeps a table of its views with the user's name, id and
  colour, and hands it to each page with its poll when it changed. The
  document is a view that scrolls, of any length, and follows its size as
  pages come and go.
- **what is typed gets to the host without a click on Save.** A changed
  document is saved by the server a minute after its first unsaved change,
  and every minute while there are more, by the poll of whoever has it
  open and with that editor's token. What the last editor leaves behind
  is saved before the document is closed - a tab that is closed says so
  on its way out. The page shows "Unsaved changes" and "All changes
  saved", has the browser ask before it is left with unsaved changes, and
  says so when its session is gone instead of letting its user type on.
  Typing goes through a text field nobody sees, so that what a keyboard
  layout, a dead key or an input method produces arrives as text - a
  character a key event cannot carry, such as an emoji, as pasted text;
  it reaches the document in the order it was typed, a save
  included; Ctrl+B, I, U, Z, Y and S do what one expects and type no
  letter. "Unsaved" is what input that can change a document makes it -
  a character, a deletion, a command - and no longer what LibreOffice
  repaints: it repaints when it has laid out a page or underlined a word
  it cannot spell, and a document that was only opened was written back
  to its library.
  The host lock is renewed every ten minutes for as long as the document
  is open, and its loss ends the session with the reason. Still lost: at
  most the last minute when the service is stopped or the worker fails,
  and what could not be saved when the host no longer has the document
  for this server - offering that as a download is not built yet.

- **the reading view** (0.30.600): a Word document that is viewed is
  shown as the editor shows it, read-only, by a LibreOffice the readers of
  one version share; Print makes the PDF; at most `ReadingViewDocuments`
  at once, the PDF view beyond that and wherever the text cannot be shown
  ([The reading view](#the-reading-view)); from 0.30.620 its text is
  selected and copied. Links and searching in it are not built yet.

- **presentations are edited** (0.53.0): `.pptx` and `.odp`, a slide at a
  time with the slides beside it, by several people at once, each on a
  slide of their own; typing into shapes, moving them, new, duplicated
  and deleted slides. From 0.54.0 with PowerPoint's ribbon: pictures (by
  dropping them too), text boxes, shapes and tables; layouts, the size and
  the background of the slides; slides dragged to another place and
  hidden; transitions and animations; the slide sorter, the notes page and
  a slide show from the editor ([Presentations that are edited](#presentations-that-are-edited)).

- **OneNote pages are edited** (0.54.0): in a section read through cobalt,
  a ribbon as OneNote Online's above the page, outlines edited as a whole -
  new paragraphs, the look of runs, styles, bullets, numbers, levels -, new
  outlines by a click on an empty place or by dropping text, pictures by
  dropping or inserting them, outlines and pictures taken away; every change
  a Put Changes on the section, as OneNote Online makes it. The view shows
  the look of paragraphs in every section
  ([Editing pages: the ribbon, outlines, pictures](#editing-pages-the-ribbon-outlines-pictures)).
  That SharePoint and OneNote take every change is tested with every
  sprint on a live SharePoint farm and with the OneNote app for Windows
  ([On Windows, with SharePoint](#on-windows-with-sharepoint)); on a farm
  of your own, try it on a copy of a notebook first.

- **warm workers** (0.53.0): LibreOffices started before a document needs
  them, at least `WarmWorkers` (3) and `WarmWorkersPercent` (10) of the
  open documents; a document takes one and opens without waiting for
  LibreOffice to start, and another is started in its place
  ([Warm workers](#warm-workers)). The setup's pages and `install` have
  no option for the two values yet: `install` writes them with their
  defaults, and they are changed in the registry.

- **worker failures** are bounded and recovered. Every reply of an edit
  worker is awaited with a deadline (`EditTimeoutSec`, 60 s by default; a
  load may take three times that, a save a fixed 300 s, longer than the
  worker's own bound on a save). A worker that misses it, or exits (a
  crash), is killed and reaped at once, and its document is retired: the host
  lock is released immediately, every editor of it gets a
  banner saying editing has stopped and how long ago it was last saved
  (later changes are lost - they lived only in that LibreOffice), and
  opening the document again starts a fresh worker. A worker that dies while
  nobody is typing is noticed by the editors' 1.5 s poll. The table of open
  documents is not locked during worker calls, process teardown or the
  opening of a document (which runs under that document's own lock: a
  second editor who arrives meanwhile waits there and joins), so one
  document neither ends nor holds up another. Requests of open editors
  wait for their document's worker on a request thread each; only so many
  may do that at a time - for one document half of the threads that are
  not kept free, four at least, and in all as many as leave two free -
  and one beyond that is answered 503 at once. The page asks for four
  tiles at a time and asks again when told to come back.

- **builds that can replace each other**: every pipeline build gets
  version numbers of its own (file versions, product version, product
  code), the server says which build it is, and an upgrade keeps the
  configuration, including a port that is not 443. Every start warns while
  a switch that weakens the server is set.

- **failures can be traced and the server tests itself**: every error page
  has a reference that is also the log line's and, for WOPI documents, the
  correlation id the host received; a failed call logs the host's own
  reason, a failed conversion the exit code in words and what LibreOffice
  reported; a successful one its timings. The service converts a built-in
  document at every start and on `wopisvc selftest`, says if it fails
  which sandbox restrictions are in the way and why each, and checks that
  the worker's network block is in effect.

- **availability**: Online Viewer sessions have a share of the session
  table and are replaced instead of filling it; documents are prepared by
  a limited number of requests at a time, the rest is asked to come back,
  so that discovery, the health probe and pages stay answered; small
  responses no longer wait for the client; a request thread survives
  receive errors; a stop ends running work and waits for the threads
  before anything is freed; durations are measured on a clock that is
  never set.

- **the sandbox separates jobs**: the worker's token has restricting SIDs
  with one SID per worker (`SandboxRestrictedSids`), so that it reaches
  its own job directory and what every local user may read - not the log,
  other jobs, the proof keys, other workers or the service process. The
  log directory has a no-read-up label, and the network block is verified
  at every start. `docs/SECURITY.md` now says what a compromised worker
  can still do (file shares as the computer account, name lookups).

- **stricter input and protocol details**: a WOPISrc must be the address
  of a WOPI file; IPv6 addresses that carry an IPv4 address are judged by
  it; log lines cannot be forged by file names; `Authorization: Bearer`,
  `X-WOPI-ClientVersion` and `X-WOPI-CorrelationId` on every call;
  `RestrictedWebViewOnly`, `ProtectInClient` and `WebEditingDisabled` are
  honoured; discovery lists `interactivepreview`, `mobileView`, the icon
  and `requires` on `edit`; the worker checks that LibreOfficeKit has the
  functions it calls; `install --internal-url` binds the certificate for
  the internal name as well.

- **what an editor may send** is restricted to what the editor page itself
  sends: argument-free UNO commands on an exact allowlist (the nineteen
  of the ribbon: bold, italic, underline, strikethrough, sub- and
  superscript, the four alignments, bullets, numbering, the two indents,
  clear formatting, a page break, select all, undo, redo); a value for
  one of five things - font, size, colour, highlight, paragraph style -
  from which the *worker* builds the command and its arguments; key
  codes, with Shift and Ctrl only on the eight keys that move the cursor;
  mouse events, with Shift only; and plain text to paste.
  LibreOfficeKit dispatches any URL it is given -
  `macro:` and `vnd.sun.star.script:` URLs run code, and `.uno:` commands
  take arguments in the URL - so without the allowlist an editing user could,
  for example, insert a file the worker can read into the document and save
  it to the host. The service checks this before forwarding, and the worker
  checks it again; the worker also refuses input for a view it does not know
  (a closed editor's late keystrokes cannot land in another editor's view).

  **Verified against real LibreOffice (24.2, Linux):** the edit worker drives
  LibreOfficeKit for real, through the whole stack (HTTP, session, host lock,
  worker, PutFile): load, tile rendering (premultiplied BGRA from LibreOffice
  converted to straight RGBA for the canvas), typing, two-view co-authoring,
  and save; and for 0.30 each view's cursor, selection and command states,
  every command and value of the ribbon (each watched for opening a
  dialog, which nobody could answer in a worker - `.uno:Color` with an
  argument of another name opens the colour picker), text in and out, and
  the page itself in Chromium at the sizes of a desk, a tablet and a
  phone. A real-world test document with seven embedded fonts loads,
  renders, edits and saves. Saving is race-free: LibreOfficeKit processes keys
  on its own thread and Writer buffers typed text, so a save goes through a
  queued `.uno:SaveAs` and, after fresh input, a two-step barrier - measured:
  0 of 1000 worst-case type-then-save rounds lost a keystroke (before the fix,
  about 1 in 20). The original file is never written. `test/e2e.py` runs these
  checks on every `make check`.

  **On Windows:** `editworker.c` runs under the job-object /
  low-integrity sandbox with LibreOffice's Windows DLLs, and editing is
  tested there with every sprint, on the owner's live system: viewing,
  editing and co-authoring pass with SharePoint Server Subscription
  Edition and 2019 ([Release 1](#release-1)). The page does not depend
  on whether the LibreOffice of a Windows server reports the whole
  document as changed after every key, as 24.2 does on Linux: it works
  either way.

  **Embedded fonts on save:** LibreOffice re-embeds the fonts it actually
  rendered with, and only where the font licence permits editing. A font
  embedded for "preview & print" only (OS/2 fsType 4, e.g. Bembo) is
  substituted while editing and is not re-embedded; fonts a document uses but
  never embedded need to be installed on the server (`FontsDir`) to render
  correctly; LibreOffice may add its own substitutes (Liberation) to the
  embedded set.

- **the farm** (see "The farm"): servers that share nothing form an
  OpenVMS Cluster with its distributed lock manager - create, join, leave
  (PowerShell module WopiFarm, `wopisvc farm`), quorum, state transitions,
  CLUEXIT, lock remastering, votes the farm gives itself. Tested with
  several nodes in one process on loopback ports (vmsrt `make test`):
  forming, locks and value blocks across nodes, blocking ASTs, a crash,
  the quorum hang, a partition and CLUEXIT, remastering, join and leave;
  the Windows build is checked by wincheck. Edit sessions across the farm
  (one document's LibreOffice on the node holding its lock) are the next
  step.

- **the farm edit lock of a shared folder is gone** (0.53.0): up to 0.52
  a farm could set `ClusterLockDir` to a shared folder (a Cluster Shared
  Volume or an SMB share), where a lock file per document let only one
  server edit it. The farm shares nothing, so the setting, its field in
  the setup and the lock went; `install` deletes a value an earlier
  version wrote. Between the servers of a farm the host's lock decides,
  as it always did: a second server's WOPI Lock is refused, and its page
  says the document is being edited in the browser elsewhere.

- **Skype for Business broadcast** (step 4), off by default
  (`EnableBroadcast`): PowerPoint `present`/`attend`. A show is one broadcast
  per WOPISrc; the presenter who opened it last drives the current slide
  (up to 0.30.630 the first one) and everyone else follows. The presenter
  goes from slide to slide and the page sends `POST .../slide?n=K`;
  attendees poll `GET .../state` (slide, generation, whether they are the
  presenter) every ~1.5 s. Only the presenter's session may set the slide
  (the id is compared in constant time); a page that is left leaves the
  show. From 0.30.640 the slides are painted by LibreOffice onto a canvas
  of the page (HTML5, for the browser of the Skype for Business client -
  [Presentations](#presentations)); where that cannot be, the page shows
  the PDF in a frame at `view.pdf#page=N`, as before. The broadcast frame
  has its own CSP (`frame-src 'self'` for that frame, which the editor
  frame does not need).

  **Tested:** the action names, the `present`/`attend` endpoints, the
  role and slide-sync protocol, and the CSP, end to end between a
  presenter and an attendee session. Skype for Business Server
  Subscription Edition is a current on-premises product, so this is a
  supported target, not a legacy one. Verify a meeting in your own
  topology before `EnableBroadcast` is switched on for its users
  ([docs/HOSTS.md](docs/HOSTS.md)).

Not yet:

- nothing from the original four-step roadmap remains; further work is
  per-user cursor and selection overlays for co-authoring, incremental
  (sub-page) tile repaint, and a Windows Failover Cluster / `$ENQ` backend
  behind the existing `plat_clock_*` seam.
- **OneNote.** The server shows notebooks read-only (`EnableOneNote`,
  [The OneNote view](#the-onenote-view)); its edit action edits pages as
  OneNote Online does - outlines, pictures, the ribbon, an outline or a
  picture moved (`EnableOneNoteEditing`). It does not answer FSSHTTP (cobalt). The view is built on the library
  `src/one`, written from Microsoft's Open
  Specifications ([MS-ONESTORE], [MS-ONE]) with no third-party code: a
  reader for the revision store (`onestore`), the page tree on top of it
  (`onemodel`: pages, outlines, text, pictures), the notebook's table of
  contents (`onetoc`), and - new - a writer (`onerev`) that saves an edit
  the way OneNote does, as a revision appended to the section in one
  transaction. Editable so far: the text of a run, to any length, and the
  position and size of an object that has them; a title edit also updates
  the page's two cached titles. Not yet: adding or removing objects,
  adding a property an object lacks, shortening a paragraph into its
  formatting runs. See [The OneNote library](#the-onenote-library) for
  how this writer is checked. With SharePoint every change goes through
  cobalt instead, the way that is tested with OneNote for Windows with
  every sprint
  ([Compatibility with OneNote for Windows](#compatibility-with-onenote-for-windows)).

Verified: every update on Windows Server 2025 with SharePoint Server
Subscription Edition and SharePoint Server 2019, each in a single-server
and in a multi-server deployment, before it is published to the GitHub repository ([On Windows,
with SharePoint](#on-windows-with-sharepoint)); everything in `src/common`
and `src/worker` on Linux as well (tests above), and the start page in
Chromium; the Windows code is also compiled against independent headers
(`test/wincheck.sh`).

**The first reports from Windows** - one installation, Windows Server
2025, up to version 0.2.450, as its administrator reported it, before
every update was tested with SharePoint as above: the solution builds in Visual
Studio 2022, and the build signs the programs and the package; the package
installs through Endpoint Configuration Manager; the service starts and
answers through HTTP.sys with its certificate (start page, discovery,
static files); the Online Viewer fetches a document and shows a PDF; the
self-test runs at start and diagnoses; the firewall check finds the
worker's network block in effect. With 0.2.390 a conversion worked with
the three `Sandbox...` restrictions off, and with any two of them on the
worker did not start (`docs/SECURITY.md`). With 0.2.430 - the first
version linked by `link.exe` and packaged without Windows' DLLs - the log
has the line about the workers' window station and desktop, a text
converts with all three restrictions on, a SharePoint farm accepts the
server's signature once it has read the server's keys again
([docs/HOSTS.md](docs/HOSTS.md#verifying-signature-failed)), a `.docx`
opened from a OneDrive library is shown with the fonts embedded in it, and
the request lines name the client behind the reverse proxy. With 0.2.440
the worker's second thread did what it was written for on its first run:
a time-out line with the worker's steps, the stacks of its threads with
names, and its windows - and the self-test, then of three documents,
said which kind was the first to fail. With 0.2.450 an Excel workbook is
shown: the hand-over of the worker's calls to LibreOffice's main thread,
written without a Windows to run it on, works there. And the log line of
a document names the fonts it did not get.

**What the lines of that server were for.** Up to 0.2.440 no
spreadsheet and no presentation converted there, while text documents
did. The time-out lines of 0.2.440 showed why
([When something does not work](#when-something-does-not-work)): the
worker's thread, which holds LibreOffice's lock while a document loads,
waited for LibreOffice's main thread to act on a window, and that thread
waited for the lock in a way that does not let it. Since 0.2.450
LibreOffice's main thread makes the calls. (An earlier remedy, with which
0.2.440 woke that thread ten times a second, was for a cause that was
guessed and is gone again.) For presentations nothing has been reported
since; the self-test converts one at every start.

On the same server, documents came out in other fonts than the ones
installed there for them, while LibreOffice started by hand showed them
right. The log line of 0.2.450 named the fonts, and the font settings of
Windows then showed font files of that collection in the profile of the
administrator: installed for one user, which is what Windows does unless
asked otherwise, where they had been taken to be installed for everybody
([Fonts](#fonts)). 0.2.460 was built so that this is found without a
second look: the server has a directory of fonts of its own that needs nothing
of Windows, the self-test writes down which fonts a worker has, and
`wopisvc selftest` names the fonts that only its user has.

What those builds added on the Windows side - the fonts a worker loads
for its own process, the worker token with its restricting SIDs and what
goes with it (the ACE on the job directory, the DACLs of the worker's
process and token, the DACL of the service process), the labels on the
desktop and on the log directory, the stop sequence and the early
shutdown notice, the send rate in HTTP.sys, the certificate binding for
the internal name - is written so that a failure is reported and does
not take the service down. The exception is the token: if LibreOffice
does not run under it, documents fail until the `Sandbox...` values the
self-test names are set to 0. The three `Sandbox...` switches exist for
that case, and the self-test at start says which restriction it is, and
why. Since those weeks every sprint has been built, installed and tested
on Windows ([On Windows, with SharePoint](#on-windows-with-sharepoint)).

The installer of 0.50. The wizard and the package of the
Visual Studio setup project were built and run on Windows Server 2025 in
build 0.50.1 - the run in which a quiet installation was given every
setting as `1` and stopped ([why](#why-the-settings-reach-the-install)).
That project has been retired since; the WiX package is the one package.
Its source was at first not well-formed XML and its project named no
output directory, which the first build attempts did not get past. Both
were repaired; `Product.wxs` and `Options.wxs` (the settings pages) pass
`check_projects.py` and validate against the schema of WiX v3 (`wix.xsd` -
by hand, the schema is not part of this tree), and the project's steps
were read against WiX's own `wix.targets`. The package has been built and
installed with every update since. The text of the wizard's `/?` is also
built and read on Linux from the wizard's own code, and the wizard is
type-checked against the Windows headers (`wincheck.sh`).

The scripts of the build run on Windows: the pipeline
(`azure-pipelines.yml` and what it runs), `Set-BuildVersion.ps1`,
`Test-BuildStamp.ps1`, `Test-SetupPackage.ps1`, and code signing
(`Sign-WopiFiles.ps1`, the calls of the WiX project and of the wizard).
On Linux `check_stamp.py` applies the
patterns of `Set-BuildVersion.ps1` and of `Test-BuildStamp.ps1` with
Python and sees that the signing calls are in place, three of them; and
`base/test/sign_test.py` runs `Sign-WopiFiles.ps1` under PowerShell 7
with a stand-in for `signtool`. An upgrade over an
installed build goes as [Upgrading](#upgrading) describes it: on the
owner's server 1.0.1830 went over a build of 1.0.1800 to 1.0.1820 and
moved the daemon's settings ([Release 1](#release-1)). That description
follows the Windows Installer documentation and the way WiX's
`MajorUpgrade` sequences an upgrade (the old version removed first);
`Test-SetupPackage.ps1` prints the two values it depends on, and an
upgrade run with `/l*v` can be checked as described there.
