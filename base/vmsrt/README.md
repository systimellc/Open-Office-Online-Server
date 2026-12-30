# VMSRT – an OpenVMS run-time for Linux and Windows (stage 1: core, 0.4.0)

Copyright (C) Bruli, 2026. Licensed under the GNU Lesser General Public License, version 2.1 or (at your option) any later version; see `COPYING.LESSER`.

A C library that reproduces OpenVMS system services and RTL routines on
Linux and Windows, as the foundation for the Syspack port, for the OpenVMS
BASIC compiler `vbasic` and for the WOPI server. Stage 1 contains the core
everything else builds on. On Windows, the core (zones, descriptors, STR$,
MOVC) is available now; see [Windows](#windows).

| Area | Routines |
|---|---|
| Copy and fill | `LIB$MOVC3`, `LIB$MOVC5` |
| Named zones | `LIB$CREATE_VM_ZONE`, `LIB$DELETE_VM_ZONE`, `LIB$RESET_VM_ZONE`, `LIB$VERIFY_VM_ZONE`, `LIB$FIND_VM_ZONE`, `LIB$SHOW_VM_ZONE`, `LIB$GET_VM`, `LIB$FREE_VM`, `LIB$GET_VM_64`, `LIB$FREE_VM_64`, `LIB$GET_VM_PAGE`, `LIB$FREE_VM_PAGE`, `VRT$VM_CHECK`, `VRT$ZONE_CHECK_NX`, `VRT$ZONE_STATS` |
| Descriptors | `descrip.h` (S, D, VS, Z, SD, P, A, NCA, DSC64), `VRT$ARRAY_INIT/ELEM/BOUNDS/COUNT/ITERATE/SECTION/COPY/ALLOC/FREE` |
| STR$ | `ANALYZE_SDESC`, `GET1_DX`, `FREE1_DX`, `COPY_DX`, `COPY_R`, `APPEND`, `PREFIX`, `CONCAT`, `LEFT`, `RIGHT`, `POS_EXTR`, `LEN_EXTR`, `POSITION`, `FIND_FIRST_IN_SET`, `FIND_FIRST_NOT_IN_SET`, `UPCASE`, `TRIM`, `COMPARE`, `COMPARE_EQL`, `CASE_BLIND_COMPARE`, `DUPL_CHAR`, `REPLACE`, `ELEMENT`, `TRANSLATE`, `MATCH_WILD` |
| ASTs, event flags | `SYS$DCLAST`, `SYS$SETAST`, `SYS$SETEF`, `SYS$CLREF`, `SYS$READEF`, `SYS$WAITFR`, `SYS$WFLOR`, `SYS$WFLAND`, `SYS$HIBER`, `SYS$WAKE` (own process) |
| Lock manager | `SYS$ENQ`, `SYS$ENQW` (11 arguments each), `SYS$DEQ` on libdlm |
| Mode changes | `SYS$CMKRNL`, `SYS$CMEXEC`, the `_64` variants, `SYS$SETPRV`, `VRT$GET_MODE`, `VRT$ARG_COUNT`, `VRT$LAST_FAULT`, `VRT$GET_PRIVS` |

## Naming

All public names follow `FAC$NAME`: a three-letter facility plus `$` is
reserved (`SYS$`, `LIB$`, `STR$`, `DSC$`, `LCK$`, `SS$_`, `PSL$`, `PRV$` …).
Extensions without an OpenVMS counterpart are called `VRT$`, internal
routines `VRT$$`.

Every routine exists twice as a real linker symbol: in lower case
(`sys$enq`, as usual in VMS C) and in upper case (`SYS$ENQ`) as an alias, so
the BASIC compiler can call either form. C code also gets upper-case macros.
The library currently has 79 public routines, that is 158 such symbols.

## LIB$MOVC3, LIB$MOVC5 and LIB$MOVC5_64

```c
unsigned int lib$movc3(const unsigned short *length, const void *source, void *destination);
unsigned int lib$movc5(const unsigned short *source_length, const void *source,
                       const char *fill, const unsigned short *destination_length,
                       void *destination);
unsigned int lib$movc5_64(const struct dsc64$descriptor *source, const char *fill,
                          const struct dsc64$descriptor *destination);
```

The RTL forms of the VAX instructions: all arguments by reference, lengths
are unsigned words (0 to 65535). `LIB$MOVC5` copies
min(source length, destination length) bytes and fills the rest of the
destination with the fill byte; a source length of 0 is a pure fill.
Overlapping source and destination are allowed in both directions: the
result is as if the whole source had been read before the first byte is
written, as the VAX architecture defines it. Missing arguments return
`LIB$_WRONUMARG`; a NULL address with a non-zero length returns
`SS$_ACCVIO` instead of faulting.

`LIB$MOVC5_64` is `LIB$MOVC5` for data a word cannot count. Source and
destination are **64-bit descriptors** (DSC64$, class S, Z or SD), so their
lengths are quadwords and travel with their addresses - no address with a
length beside it, which a caller could take from another buffer. The same
overlap rule, the same fill (a fill byte of 0 zeroes the rest of the
destination), a source of length 0 the same pure fill - in one call for
every length. A descriptor without the 64-bit marks (MBO 1, MBMO -1), or
of another class, is refused (`LIB$_INVSTRDES`): a 32-bit descriptor
passed by mistake is not read as a 64-bit one. OpenVMS has no routine of
that name:
it is an extension, named after the routine it extends in the pattern of
`LIB$GET_VM_64`, and the one exception to the `VRT$` rule above. MOVC5 has
not been a machine instruction since the VAX - later systems run it as a
routine, and so does VMSRT - so the wider length costs nothing. Before
anything is written it also refuses a range that runs past the end of the
address space (`SS$_ACCVIO`; a length from a damaged descriptor would
otherwise wrap around to address 0) and, in a 32-bit build, a destination
longer than the address space (`LIB$_INVARG`).

### How the bytes are moved

One routine does the work for all three: `LIB$MOVC5_64`. `LIB$MOVC3` and
`LIB$MOVC5` make 64-bit descriptors of their addresses and lengths and call
it, as the internal helpers do; it checks the arguments and hands the move
and the fill to one internal routine, `move_fill` (`src/movc.c`). That
routine is C. It decides which way a move runs - the highest byte first
when the destination begins inside the source, the lowest byte first
otherwise - and moves, then fills.

For long blocks it uses the two instructions the x86-64 processor has for
exactly this work: `REP MOVSB` moves a block of bytes, `REP STOSB` stores
one byte into every byte of a block, and the processor runs both many
bytes at a time and sees to alignment itself. They are the only assembler
in the library: one instruction each, written inline (`block_move`,
`block_fill`), with no label and no jump, and with everything the compiler
has to be told about them explained where they stand. Inline rather than a
module for a macro assembler: the compiler then writes each platform's
entry and exit code around them - on Windows it saves `RSI` and `RDI`,
which the instructions change and which belong to the caller there - and
the same two lines serve Linux and Windows, GCC, clang and clang-cl.

A loop in C takes what the block instructions are slow at: fewer than 32
bytes (`MOVC_SHORT`), a source and a destination less than a cache line
apart (`MOVC_NEAR`, 64 bytes), and the move that has to begin with the
highest byte. `movc.c` records the measurements behind each limit next to
it. A build without the two instructions uses the loops for everything: a
processor other than x86-64, a compiler without GNU inline assembler
(`cl.exe`), a build with AddressSanitizer, ThreadSanitizer or
MemorySanitizer (they have to see every access to memory), and
`-DVRT_MOVC_PORTABLE`. `vrt$$movc_asm` tells the tests which of the two
they run, and `make test` runs the core test both ways.

What it does to the time of a call, in time-stamp ticks on the one
processor it was measured on (a Xeon with enhanced `REP MOVSB`/`STOSB`,
fast short `REP MOV` and fast short `REP STOSB`); "before" is 0.53.0:

| one call                     | GCC before | GCC now | clang before | clang now |
|------------------------------|-----------:|--------:|-------------:|----------:|
| `LIB$MOVC3`, 8 bytes         |          6 |      14 |            4 |         6 |
| 16 bytes                     |         15 |      23 |            4 |         7 |
| 32 bytes                     |         25 |      15 |            4 |        11 |
| 128 bytes                    |         76 |      15 |            6 |        11 |
| 256 bytes                    |        130 |      29 |           10 |        24 |
| 1024 bytes                   |        436 |      46 |           37 |        41 |
| 4096 bytes                   |       1635 |      74 |          169 |        72 |
| 65535 bytes                  |      29388 |    2900 |         4020 |      2892 |
| `LIB$MOVC5_64`, 1 MiB        |     522450 |   66201 |        72352 |     53816 |
| fill, 16 bytes               |         11 |      14 |            6 |         8 |
| fill, 32 bytes               |         20 |      14 |            6 |        10 |
| fill, 256 bytes              |         87 |      26 |           12 |        22 |
| fill, 4096 bytes             |       1218 |      55 |          162 |        51 |
| fill, 1 MiB                  |     319497 |   38679 |        38111 |     38510 |
| `LIB$MOVC5`, 20 bytes into 80 |         37 |      27 |           15 |        15 |
| lengths 1 to 40, changing    |         35 |      37 |           32 |        35 |
| lengths 1 to 200, changing   |         67 |      30 |           44 |        24 |
| up by 1 byte, 4096 bytes     |       1909 |    1827 |          161 |       166 |
| down by 1 byte, 4096 bytes   |       1634 |    1996 |          157 |       163 |

Three things show. With GCC, whose loops go a byte at a time, a block of
32 bytes or more that lies apart from its source is moved or filled 1.4 to
22 times as fast. clang at -O2 had already turned
the byte loops into moves of 16 bytes (SSE): with a length that is the
same in every call that is hard to beat below a kilobyte, and the block
instruction pays from there on; with lengths that change from call to
call, as those of strings do, the many branches of such code cost more
than the block instruction takes to start. And a short call takes 3 to 8
ticks longer than before: `LIB$MOVC3` and `LIB$MOVC5` now make two
descriptors for `LIB$MOVC5_64`, which checks them. Moves within a cache
line of their source, and those that begin with the highest byte, are
moved by the same loops as before.

**Every copy in VMSRT goes through `LIB$MOVC5` or `LIB$MOVC5_64`.** The library does not call
the C library's memory or string functions (`memcpy`, `memmove`, `memset`,
`memcmp`, `memchr`, `strlen`, `strcmp`, `strcpy`, `strstr`, …), and it
allocates only from its own zones (no `malloc`/`free`). Internally,
`vrt$$move` and `vrt$$fill` describe their memory with 64-bit descriptors
and make one `LIB$MOVC5_64` call each, for every length. Up to now they cut lengths beyond a word into `LIB$MOVC5` calls of
at most 65535 bytes, and with overlapping ranges the order of those pieces
decided whether the result was right; that rule now lives in one place,
`move_fill` in `movc.c`. Comparisons and searches are plain byte loops
there.
`movc.c` is compiled with `-fno-builtin` (and, with GCC,
`-fno-tree-loop-distribute-patterns`). Without it, both GCC and clang
recognise the fill loop and compile it into a call to `memset`. `make
check-syms` (Linux) and the `check-syms` CTest test (Windows) inspect the
objects with `nm` and fail on any reference to those functions.

### What VMSRT takes from the C library

VMSRT takes the operating system's interfaces from it and nothing else:
no routine that formats, parses, searches, copies or allocates. That
holds for every source - the core (`movc.c`, `ots.c`, `vm_zone.c`,
`fatal.c`, `descrip.c`, `str.c`: what every program links) and the
cluster's sources (`ast.c`, `enq.c`, `cmode.c`, `farm*.c`).

- **What the core says, it puts together itself.** The report of a program
  error, the message about a damaged block under `VRT_VM_CHECK=abort` and
  the lines of `LIB$SHOW_VM_ZONE` are built byte by byte in a line of
  fixed size (`vrt$$line` in `fatal.c`: text, a number in decimal or
  hexadecimal) and handed to the system as they stand: `write` on Linux,
  `WriteFile` to the standard handle on Windows. There is no `printf`
  between VMSRT and the system - no stream of the C library, whose lock
  the thread that is being reported on may hold, and no buffer of its
  heap. A process without that stream (a Windows service) writes nothing.
  An address is written as `0x` and upper-case hexadecimal digits on both
  systems.
- **The environment is read without `getenv`.** `VRT_VM_CHECK` and
  `VRT_ZONE_NAMING` are looked up in `environ`, entry by entry (Linux),
  or asked of `GetEnvironmentVariableA` (Windows) - `vrt$$env_value` in
  `vm_zone.c`. A value of 64 bytes or more is no setting of VMSRT's and
  is treated like none.
- **The kernel's table of mappings** (`/proc/self/maps`, for
  `VRT$ZONE_CHECK_NX` on Linux) is read with `open`, `read`, `lseek` and
  `close` and taken apart by VMSRT's own routines.
- **The cluster's sources use the same routines.** The name of a
  resource (`enq.c`), the text of the farm's configuration, its listing
  and its messages (`farm.c`, `farm_lock.c`) are put together in lines
  of VMSRT's own. Each is, byte for byte, what `snprintf` made of it -
  the processes of a lock space and the nodes of a farm know a resource
  by its name and send each other the configuration: the hash, the
  group and the domain in a resource's name stay lower-case hexadecimal
  (`vrt$$line_hex_lower`), the columns of the listing stay as wide as
  they were (`vrt$$line_pad`). The tests compare each with the C
  library's `snprintf` and the formats the sources had.
- **A number in the environment is digits and nothing else.**
  `VRT_ASTLM` and `VRT_SYNCSTS_USEC` are read by `vrt$$env_number`: one
  to 23 decimal digits, at most the largest value the setting has;
  anything else leaves the setting as it was. `strtoul` and `strtol`,
  which read them before, also took a blank or a sign in front, and
  made 5 of `-18446744073709551611`.
- **A `VRT_LOCKSPACE` that is too long is an error.** A name of more
  than 64 bytes is no lock space's: `$ENQ` answers `SS$_NOSUCHDEV`, as
  it did when the DLM was handed the name. It is never replaced by
  VMSRT's own lock space.
- **The check is a list of what is allowed.** `calls.txt` has every name
  the core takes from outside itself on Linux, each with its reason,
  `calls-cluster.txt` what the cluster's sources take beyond it -
  threads, signals, the lock manager, sockets - and `toolchain.txt` what
  the compiler adds; `make check-syms` fails for any other name in any
  object, and for a name of the cluster's list in the core. On Windows
  the server's `test/os_calls.txt` is that list, for every object of the
  Windows programs: it has no function of the C runtime's text routines
  left.
- **`LIB$SHOW_VM_ZONE` returns the action routine's failure status**, and
  gives it no further line after the first one it refuses. (The status
  was dropped; the routine always returned `SS$_NORMAL`.)

The core's part of this is VMSRT 0.5.1 of the nginx NTLM module, which is
VMSRT for Linux alone, brought into this tree (the server's 1.0.1910)
with the Windows side added. Before it the core called `snprintf`,
`vsnprintf`, `fprintf`, `getenv`, and `fopen`, `fgets`, `sscanf`,
`rewind`, `fclose` for the table of mappings - and `check-syms`, which
looked for eighteen forbidden names (`memcpy`, `strlen`, `malloc` and
their kin), saw none of them. The cluster's sources, which that VMSRT
does not have, followed with the server's 1.0.1920: they called
`snprintf` (the name of a resource, the configuration's text, the
listing, a message), `fprintf` and `fflush` (a message to the standard
error stream) and `getenv` with `strtoul` and `strtol` (their settings).

Two names on the cluster's list are services the C library answers from
files and servers, not single system calls: `getgrnam` (the group
`vms_<privilege>` whose members hold a privilege, `cmode.c`) and
`getaddrinfo` (the address of a farm's node, `farm_net.c`). There is no
system call in their place.

Class S, Z and SD destinations of STR$ are filled in a single `LIB$MOVC5`
call: copy, truncate or pad with blanks is exactly its definition.

## Named zones

Every zone consists of areas mapped with `mmap` and
`PROT_READ|PROT_WRITE` (Linux) or `VirtualAlloc` with `PAGE_READWRITE`
(Windows), never with execute permission: every page carries the NX bit.
A test jumps into zone memory and gets `SIGSEGV`, as it should.

- **Kernel name:** the zone name shows in `/proc/<pid>/maps`, as
  `[anon:VMS:<zone>]` (Linux ≥ 5.17 with `CONFIG_ANON_VMA_NAME`) or, where
  that is not available, as `/memfd:VMS:<zone>` through a private memfd
  mapping. Where the kernel knows `MFD_NOEXEC_SEAL`, the memfd is also sealed
  against execution. The kernel does not allow `$` in the name; it becomes
  `_` there. `VRT_ZONE_NAMING=memfd|none` forces one method.
- **Guard page:** every mapping VMSRT makes - a zone's areas, its control
  block, the pages of `LIB$GET_VM_PAGE` - is followed by a page that allows
  no access: `PROT_NONE` on Linux, reserved and never committed on Windows
  (not `PAGE_GUARD`, which turns into an ordinary page after its first
  exception). No access rather than read-only: a read running past the end
  is the same fault as a write. The first byte past the end faults in the
  MMU - `SIGSEGV`, an access violation - and nothing in VMSRT catches it:
  it is a fault in the program, and the process ends as with any other
  (its own fault report if it has one, else a core dump).
  `VRT$ZONE_CHECK_NX` asks the kernel (`/proc/self/maps`) or the memory
  manager (`VirtualQuery`) whether each guard is still there, and the core
  test runs a write and a read into a guard in a child process, which must
  end by `SIGSEGV` / `STATUS_ACCESS_VIOLATION` at exactly the guard's
  first byte. The one exception: a zone with its own `get_page` routine
  gets its memory from that routine, without a guard page and with the
  routine's protection.
- **Algorithms:** `LIB$K_VM_FIRST_FIT` (boundary tags, immediate
  coalescing), `QUICK_FIT`, `FREQ_SIZES` and `FIXED` (lookaside lists on
  top).
- **Flags:** `GET_FILL0/1`, `FREE_FILL0/1`, `NO_EXTEND`, page limit,
  user-supplied `get_page`/`free_page`.
- **Sizes:** in pagelets (512 bytes), as on OpenVMS.
- **No `malloc`:** zone control blocks and all internal structures (AST
  queue, lock table, dynamic strings) also live in named zones of their own
  (`VRT$AST_ZONE`, `VRT$LOCK_ZONE`, `STR$STRING_ZONE`, `DEFAULT_ZONE`).

### Header and trailer of every allocation

```
 Block:   | header 32 bytes | user data (requested bytes) | trailer 16 bytes | rest |
 Header:  block size+flags | zone id | magic | requested size | checksum
 Trailer: two canary words, directly behind the last requested byte
```

With an alignment above 32 bytes the header grows to the alignment.
Checksum and canaries are keyed with the block address and a random secret
per zone (`getrandom`, non-blocking; without entropy, address and time are
used). A copied or guessed header therefore fails the check.

Header and trailer are checked in every memory routine once the block is
allocated:

- **`LIB$FREE_VM`:** the block itself and its neighbours. A damaged block is
  *not* freed (`LIB$_BADTAGVAL`); a size that does not match is refused with
  `LIB$_BADBLOSIZ`.
- **`LIB$GET_VM`:** the neighbours of the block it hands out, before it
  takes the block from its list.
- **`LIB$VERIFY_VM_ZONE`:** every block (`LIB$_BADTAGVAL` or `LIB$_BADZONE`).
  Every entry of the free list and of the lookaside lists is examined
  before anything is read through it, and the length of the lists is
  bounded: a damaged entry gives `LIB$_BADZONE`, not a crash and not an
  endless loop.
- **`LIB$SHOW_VM_ZONE`:** lists damaged blocks, and of the free list the
  entries up to the first that does not pass.
- **`VRT$VM_CHECK`:** checks a single block on request.
- **STR$ routines:** check every dynamic string (CLASS_D) before reading,
  changing or freeing it; a damaged one ends the process with a report
  (`LIB$_BADTAGVAL`, see [Program errors](#program-errors)).
- **Environment variable `VRT_VM_CHECK`:** `full` checks the whole zone on
  every `LIB$GET_VM`/`LIB$FREE_VM`; `abort` ends the process at the first
  damage with `%VRT-F-BADTAGVAL` (for development).

An overrun by a single byte is detected (there is a test for it).

### The free list and the lookaside lists

```
 Free block:   | size+flags | zone id | magic | next | previous | ... | keyed sum | size |
 Parked block: | size+flags | zone id | magic | link | keyed sum | the caller's bytes, as left |
```

A block that is not allocated has no checksum in its header. Where an
allocated block keeps its requested size and the checksum, a free block
keeps the two links of the free list, and a block parked for reuse the
link of its lookaside list. These words are the first a write past the
end of the block in front reaches, and an allocator that follows them as
they stand does the writer's work: a block taken out of a doubly linked
list stores each of its two links through the other - a pointer of the
writer's choosing at an address of the writer's choosing -, and a size
that is believed hands out a block that reaches into its neighbours.

So every entry of a list is examined before anything of it is used
(`fnode_ok`, `la_ok` and `neighbours_ok` in `vm_zone.c`):

- **Its place.** The address is aligned and lies in an area of the zone
  - asked first, so that nothing is read through a link that points
  elsewhere -, the size ends inside that area, and the two nodes a free
  block names are free blocks that name it in return.
- **Its keyed sum.** A free block ends with a sum of its address and its
  size; a parked block has one of its address, its size and its link
  where an allocated block has its checksum. Both hold the zone's key.
  The place alone can be imitated: a larger size, with the same number
  where the footer of such a block would lie, takes no knowledge of any
  address. The sum cannot be made by someone who can only write. Like
  the checksum it is no cipher - who can read a sum and knows the
  address of its block can work the key out.
- **Before the block is taken.** `LIB$GET_VM` examines the entry, and the
  blocks at its two ends, where they lie. Nothing is taken that would
  have to be put back: put back, a block was merged with the very
  neighbour that had not passed.
- **Before a block is merged.** `LIB$FREE_VM` examines the free blocks
  in front of and behind the block it gives back, and the header that
  ends the area - which the last block's overflow reaches like any
  other.

An entry that does not pass is damage: `LIB$_BADTAGVAL` from
`LIB$GET_VM`, `LIB$FREE_VM` and `VRT$VM_CHECK`, `LIB$_BADZONE` from
`LIB$VERIFY_VM_ZONE`. Nothing is read from or written to where its links
point, and the lists stay as they were.

The examination of the free list's nodes is VMSRT 0.5.0 of the nginx
NTLM module, brought into this tree with the server's 1.0.1930. The
keyed sums, the examination of a parked block in one place, of a block
before it is taken and of the end of an area were added here with it.
What a program can see of it:

| Case | Was | Is |
|---|---|---|
| `LIB$GET_VM` comes to a free block whose links or size were written over | followed the links, believed the size | `LIB$_BADTAGVAL` |
| `LIB$GET_VM`: the free block that fits lies in front of a damaged block | handed out if it was split; otherwise taken and given back through the routine that merges, which merged it with a neighbour that said "free" | `LIB$_BADTAGVAL`, the list untouched |
| `LIB$GET_VM`: the link or the size of the parked block was written over | the block was handed out; a damaged link failed the call after it | `LIB$_BADTAGVAL` at once |
| `LIB$FREE_VM`, `VRT$VM_CHECK`: the free block behind, or the header that ends the area, was written over | merged with it | `LIB$_BADTAGVAL` |
| A free list that is damaged | `LIB$_INSVIRMEM` could be the answer | `LIB$_BADTAGVAL` |

## Program errors

A descriptor that is not what a routine takes - a class or a data type it
does not read, a length without a pointer, a dynamic string whose block is
damaged or is not STR$'s, a varying string longer than its maximum - and a
required argument that is missing are errors of the **program**, not of the
data it works on. No status would make the result right, and going on would
act on memory nobody can vouch for. So VMSRT does not answer them with a
status: it writes a report and **ends the process** where the error is
found, so that the call stack and a dump show the code to be fixed. (On
OpenVMS these conditions are signalled; with no handler the image ends with
a traceback.)

Where: every STR$ routine, `LIB$MOVC5_64` (a descriptor that is no 64-bit
string descriptor; a missing argument is still `LIB$_WRONUMARG`, as LIB$
returns it on OpenVMS) and the `VRT$ARRAY_*` routines (no descriptor, a
class that is no array class, a number of dimensions outside 1 to 255, a
descriptor `VRT$ARRAY_FREE` did not allocate). An address `LIB$MOVC3` or
`LIB$MOVC5` is given is an argument and still answered with a status, and
so is everything about the data.

The report (`vrt$$fatal`, `fatal.c` - a source of its own, which needs no
other source of VMSRT, so that a program that links only `movc.c` for
`LIB$MOVC5_64` has it too):

```
%STR-F-ILLSTRCLA, illegal string class - STR$COPY_DX: the class is no string class
-VRT-I-FIELDS, length 3, dtype 14, class 99, pointer 0x56498A06DE40
-VRT-I-FRAME, #0 0x5628942C7BE7 libvmsrt.so+0x58BE7 (str$copy_dx+0x47)
...
```

The first line is in the form of an OpenVMS message: condition, text,
routine, what is wrong. Then the descriptor's fields and the call stack
(Linux: module, offset and the symbol where there is one; Windows says the
stack is in the crash dump). It goes to the standard error stream, and the
process ends with `abort` (Linux: a core dump where enabled) or
`RaiseFailFastException` (Windows: Windows Error Reporting, a crash dump
where one is configured). A program with a report of its own - a service
that writes a log - sets it with `VRT$SET_FATAL_HANDLER`; the handler gets
the first line, the descriptor and its form, and must not return (if it
does, VMSRT ends the process all the same). The WOPI server sets its own,
so these reports go into its log with its stack dump.

`VRT$STR_CHECK` answers whether STR$ can read a string, as a status and
without ending the process - for a program that checks its descriptors
itself and reports a bad one in its own way.

## Descriptors

Field names, class and type codes follow the OpenVMS Calling Standard. On
64-bit Linux, `dsc$a_pointer` and `dsc$a_a0` are native 64-bit pointers. The
compiler pads 4 bytes after `dsc$b_class`, so `$DESCRIPTOR` and positional
initialisation `{len, dtype, class, ptr}` work as usual.

**Arrays** (`DSC$DESCRIPTOR_A_TYPE(n)`, `DSC$K_A_SIZE(n)`):

- **CLASS_A** with multipliers, row or column major (`dsc$v_fl_column`).
- **CLASS_NCA** with byte strides.
- **`VRT$ARRAY_SECTION`:** makes an NCA view of an A or NCA array with any
  step (negative too). The view keeps the source's subscripts; column 3 of
  a row-major array, for example, is an NCA with stride 20.
- **`VRT$ARRAY_COPY`:** copies element by element in subscript order between
  any shapes with the same number of elements. The result is that of an
  array assignment: when source and destination overlap (for example
  `A(2:10) = A(1:9)`), the source goes through a temporary block of the
  default zone.
- **`VRT$ARRAY_ALLOC`:** allocates descriptor and data together in a zone.
- **Dimensions:** 1 to 255, as on OpenVMS. `DSC$B_DIMCT` is a byte, and
  neither the calling standard ("number of dimensions, n") nor OpenVMS's
  `<descrip.h>` names a smaller limit; a language may - BASIC allows an
  array 32. `VRT$K_MAX_DIMCT` (`vrt$routines.h`) is VMSRT's name for the
  255, for the arrays its routines size by it. Up to the server's
  1.0.1950 the name was `DSC$K_MAX_DIMCT`, in `descrip.h`: the form
  OpenVMS gives the constants of its descriptors, for one OpenVMS does
  not have. `descrip.c` does not compile where a header still defines
  the old name. The limit read 31 up to the server's 1.0.1930,
  one fewer than BASIC allows: a descriptor of 32 dimensions and more,
  which the format allows, ended the process here as a program error, and
  `VRT$ARRAY_INIT` refused to make one. A descriptor of no dimensions is
  still a program error, and `VRT$ARRAY_INIT` answers `SS$_BADPARAM` for
  0 and for more than 255.

## STR$

Supports S, Z, SD, D and VS (destination) and A, one-dimensional with
elements of one byte (source); the data type is text (`DSC$K_DTYPE_T`, for
a varying string also `DSC$K_DTYPE_VT`). Dynamic strings live in
`STR$STRING_ZONE`. `STR$UPCASE` and
`STR$CASE_BLIND_COMPARE` follow the DEC Multinational Character Set, as the
manual specifies for `STR$UPCASE`; umlauts and accented letters sit where
they are in ISO Latin-1. Unlike Latin-1, 0xF7 (MCS: œ) becomes 0xD7, and
0xF0/0xFE (reserved in MCS) stay unchanged.

If VMSRT finds a damaged neighbouring block while it allocates a string,
STR$ reports that finding (for example `LIB$_BADTAGVAL`) and not
`STR$_INSVIRMEM`, so a lack of memory and damage stay distinguishable.

What the routines do follows the *OpenVMS RTL String Manipulation (STR$)
Manual*: what they copy, what they answer for strings of no length, and the
alternate success they return when a position lies outside the string
(`STR$_ILLSTRPOS`), when a range is none or a length too long
(`STR$_ILLSTRSPE`) and when a length is negative (`STR$_NEGSTRLEN`). The
tests say which statements of the manual they check ("manual:"); the
examples the manual prints are among them.

**A descriptor that is no string STR$ reads or writes ends the process**,
in every routine, and so does a required argument that is missing: they are
errors of the program, not of its data (see [Program errors](#program-errors)).
That is: a class that is no string class (`STR$_ILLSTRCLA`), a data type
that is not text (`LIB$_INVSTRDES`), a length without a pointer or a string
past the end of the address space (`SS$_ACCVIO`), a dynamic string whose
block is damaged or is not STR$'s or whose length is not its block's
(`LIB$_BADTAGVAL`, `LIB$_BADBLOADR`, `LIB$_BADBLOSIZ`), a varying string
whose current length is above its maximum when it is read (`LIB$_INVSTRDES`
- the manual: it must not exceed it), an array that is not one-dimensional
with one-byte elements (`LIB$_INVSTRDES`), no descriptor (`SS$_ACCVIO`), a
missing required argument (`STR$_WRONUMARG`). On OpenVMS these conditions
are signalled. The class NCA, and an array as a destination, are string
classes of OpenVMS that VMSRT does not have yet; they end the process as
well, with a report that says so (`SS$_UNSUPPORTED`). `VRT$STR_CHECK` gives
the same answer as a status, without ending the process.

Differences from OpenVMS:
- **The errors of the data are returned, not signalled, because VMSRT has
  no condition handling yet.** OpenVMS also signals no memory
  (`STR$_INSVIRMEM`) and a string that is too long (`STR$_STRTOOLON`); here
  they are returned. Successes and warnings are returned as on OpenVMS.
  Test a status by its low bit (`$VMS_STATUS_SUCCESS`), not by its value.
- `STR$ANALYZE_SDESC` and `STR$ANALYZE_SDESC_64` return a condition value
  (always `SS$_NORMAL`: a descriptor they do not read ends the process). On
  OpenVMS their function value is the length. `STR$ANALYZE_SDESC_64` reads
  64-bit descriptors only.
- A dynamic string is checked before it is read (see above); OpenVMS reads
  it as it is.
- No NCA arrays, no arrays as destinations (see above). `STR$APPEND` and
  `STR$PREFIX` write to every class that can be written; on OpenVMS the
  destination must be dynamic or varying.
- `STR$CONCAT` expects a list terminated by `NULL`, because C has no argument
  count, and has no limit of 254 strings.
- Not there: the arithmetic on decimal strings (`STR$ADD`, `STR$MUL`,
  `STR$DIVIDE`, `STR$RECIP`, `STR$ROUND`), `STR$COMPARE_MULTI`,
  `STR$FIND_FIRST_SUBSTRING`, the other `_64` routines and the JSB entry
  points.

What the manual leaves open. VMSRT decides these as follows; they are the
places to hold against an OpenVMS system:
- An end position that is less than the start position: `STR$POS_EXTR` and
  `STR$LEFT` copy the null string. The manual has the status for it
  (`STR$_ILLSTRSPE`) and says that default values were used, not which.
- Two alternate successes apply at once: `STR$_NEGSTRLEN` comes before
  `STR$_ILLSTRSPE`, and that before `STR$_ILLSTRPOS`.
- A start position behind the string (the null string is copied) has no
  status of its own. `STR$POS_EXTR` returns `STR$_ILLSTRPOS` for the end
  position that is then behind the string as well, `STR$LEN_EXTR`
  `STR$_ILLSTRSPE` for a length above 0, `STR$RIGHT` `SS$_NORMAL`.
- `STR$LEFT` is done as `STR$POS_EXTR` with the start position 1: an end
  position below 1 returns `STR$_ILLSTRSPE`. The manual explains that status
  for `STR$LEFT` in other words than for `STR$POS_EXTR`.
- `STR$REPLACE` returns `STR$_ILLSTRSPE` for an end position that is less
  than the start position, and for nothing else; the manual names a second
  reason, a substring too long for the string, without a case for it. With
  a start position behind the string, the replacement follows the whole
  string.
- `STR$FIND_FIRST_NOT_IN_SET` with a string and a set of no characters
  answers 0.
- `STR$POSITION` takes a start position below 1 as 1; with one behind the
  string, a substring that has characters is not found (0).

## ASTs and event flags

**ASTs** follow the OpenVMS rules for the four access modes (kernel 0,
executive 1, supervisor 2, user 3). An AST of mode m is delivered only if
- ASTs of mode m are enabled (`SYS$SETAST` in mode m),
- no other AST of mode m is running (one after the other per mode, FIFO),
- no AST of a more privileged mode is running, and
- no thread is working in a more privileged mode (`SYS$CMKRNL`/`SYS$CMEXEC`).

So a user-mode AST waits while the mainline is in executive or kernel mode;
an executive-mode AST is delivered in executive mode too, and a kernel-mode
AST runs even while a user-mode AST is active. There is one delivery thread
per mode; the AST routine runs in the mode of its AST (`VRT$GET_MODE`).

- `SYS$SETAST` acts on the caller's mode (as on OpenVMS) and returns
  `SS$_WASSET`/`SS$_WASCLR`. `SYS$SETAST(0)` waits until a running AST of
  that mode has finished.
- **AST control blocks and ASTLM:** every AST takes an ACB, which counts
  against the AST limit (default 1024; `VRT_ASTLM` or `VRT$SET_ASTLM`; 0 = no
  limit). `SYS$DCLAST` returns `SS$_EXQUOTA` when the limit is reached and
  `SS$_INSFMEM` without memory – no AST is lost silently. A delivered AST no
  longer counts. `SYS$ENQ` allocates the ACBs for the completion and
  blocking AST when it is called and reports `SS$_EXQUOTA` there; the later
  delivery cannot fail any more. An invalid value in `VRT_ASTLM` is ignored
  (it does not become 0 = no limit); 0 as "no limit" is a VMSRT extension.
  A value is one to 23 decimal digits and nothing else - no blank, no
  sign.
- An AST that is queued while its own routine runs (a new blocking AST
  during the blocking-AST routine) is delivered once more afterwards; queued
  twice before delivery, it stays one AST.

**Event flags:** local clusters 0 and 1 (flags 0–63); `EFN$C_ENF` (128)
means "no flag".

Difference: the interrupted code is not stopped; it keeps running in
parallel with the AST. Critical sections are protected as on OpenVMS, with
`SYS$SETAST(0)`.

## $ENQ / $ENQW / $DEQ on the Linux DLM

Every VMS lock becomes a DLM lock, requested with the 11-argument call
`dlm_ls_lock()`. The lock modes NL to EX are identical in both lock managers.

| OpenVMS | Linux DLM |
|---|---|
| `LCK$M_VALBLK`, `CONVERT`, `NOQUEUE`, `QUECVT`, `NODLCKWT`, `NODLCKBLK`, `EXPEDITE` | the corresponding `DLM_LKF_*` |
| `LCK$M_SYNCSTS` | `SS$_SYNCH` when the grant arrives within `VRT_SYNCSTS_USEC` (default 2000 µs); then no AST and no event flag |
| `LCK$M_SYSTEM` | a name space of its own; requires SYSLCK |
| `parid` | name qualified with a hash of the parent's name; the parent must be granted |
| `rsdm_id` | a name space of its own per resource domain |
| `LCK$M_XVALBLK` | `SS$_UNSUPPORTED` (the DLM's user-space LVB has only 32 bytes) |
| `$DEQ` `DEQALL`, `CANCEL`, `INVVALBLK`, value block | `DEQALL` (children first), `DLM_LKF_CANCEL`, `DLM_LKF_IVVALBLK`, `DLM_LKF_VALBLK` |

More OpenVMS semantics:

- **Name space:** resource names are separated per Linux gid, like the UIC
  group, and also by the resource's access mode: a user-mode and an
  executive-mode resource of the same name are different resources.
- **Two access modes, as on OpenVMS:**
  - The *resource's* mode is the less privileged of `acmode` and the
    caller's mode; a sub-lock takes its parent's. According to the manual,
    `acmode` only affects the resource name; it "does not affect the access
    mode associated with the lock or its blocking and completion ASTs".
  - The *lock* belongs to the mode of the caller of `$ENQ`. From a less
    privileged mode it can be neither converted nor dequeued nor used as a
    parent (`SS$_IVLOCKID`). `$DEQ` with `LCK$M_DEQALL` dequeues only locks
    of the given mode (maximized with the caller's) and of less privileged
    modes.
  - Completion and blocking ASTs run in the mode of the caller of the
    request in question (new lock or conversion).
  - Example: executive-mode code with `acmode = PSL$C_USER` uses the
    user-mode resource, but the lock belongs to executive mode, and its ASTs
    run there.
- **Blocking AST:** a blocking AST that has not been delivered yet is not
  queued a second time; when the lock is dequeued, it is dropped. A lock that
  is converting gets no blocking AST (manual); the Linux DLM sends one
  anyway, and VMSRT holds it back and delivers it once the conversion has
  completed – after the completion AST. Dropping it would be unsafe: after a
  failed conversion the DLM does not repeat it, and the waiter would hang.
- **LKSB:** the lock id is in the LKSB as soon as the DLM has accepted the
  request, and always before the first AST – also when the grant arrives
  before `dlm_ls_lock()` returns, so the AST routine can `$DEQ` the lock at
  once. The status is in the LKSB only on completion. The 16-byte value
  block is read on grant and written on conversion or `$DEQ` from PW/EX
  (which also clears an invalid mark). `SS$_VALNOTVALID` reports an invalid
  value block; `LCK$M_INVVALBLK` takes effect only from PW/EX.
- **`NOQUEUE`:** on failure, returns `SS$_NOTQUEUED` directly as the status.
- **`$DEQ` of a waiting request:** the AST reports `SS$_ABORT`, also when
  another thread waits for the request in `$ENQW`. A `CANCEL` reports
  `SS$_CANCEL`; `CANCEL` on a lock that is already granted gives
  `SS$_CANCELGRANT`. If the DLM grants the request while `$DEQ` is
  cancelling it, `$DEQ` waits for that grant and then dequeues the lock.
- **Parent with sub-locks:** `$DEQ` returns `SS$_SUBLOCKS`.

**Operation:**
- Lockspace: `VMSRT` by default, changed with `VRT_LOCKSPACE` or
  `VRT$SET_LOCKSPACE`. A `VRT_LOCKSPACE` of more than 64 bytes is no lock
  space: `SS$_NOSUCHDEV`.
- The lockspace must exist (`dlm_controld`/corosync running). Root or
  `CAP_SYS_ADMIN` creates it the first time; other processes only open it.
- Link against `libdlm` (`-ldlm`).

## The farm: $ENQ / $DEQ on vmsrt's own lock manager

`libvmsrt_farm.a` (`make`) is the library with `$ENQ/$DEQ` on a lock manager
of its own instead of libdlm: the **OpenVMS distributed lock manager on an
OpenVMS Cluster of servers that share nothing** (`src/vrt_farm.h` has the
definitions, term for term VMS's; `VRT_FARM_DLM` makes `enq.c` call it
through `src/vrt_dlm.h`, which has libdlm's interface). Built for servers
that are workgroup machines - no shared disk, no failover cluster service.
Without `VRT$FARM_START` the process is a node of its own (one vote,
EXPECTED_VOTES 1) and its locks are its own, as on a VMS system that is not
in a cluster.

| Piece | Source |
|---|---|
| SHA-256, HMAC, HKDF, ChaCha20-Poly1305 (RFC 8439) - for the circuits | `farm_crypto.c` |
| the virtual circuits: TCP, the handshake with the cluster group number and password, every message encrypted, the thread with the timers | `farm_net.c` |
| the connection manager: configuration, VOTES / EXPECTED_VOTES / QUORUM, state transitions with a coordinator, TIMVCFAIL and RECNXINTERVAL, the quorum hang, CLUEXIT, join and leave | `farm.c` |
| the lock manager: directory, masters, queues, value blocks, blocking ASTs, the rebuild after every transition, remastering | `farm_lock.c` |

The routines (`vrt$routines.h`):

| Routine | |
|---|---|
| `VRT$FARM_CREATE` | a farm of this node alone: its configuration and a new cluster password |
| `VRT$FARM_JOIN` | adds this node to the farm of any member; returns the configuration |
| `VRT$FARM_LEAVE` | removes a node (this one, or one gone for good) through any member |
| `VRT$FARM_START` | starts this process as its node; a save routine keeps the configuration, a message routine gets every `%CNXMAN, ...` console message |
| `VRT$FARM_STOP` | leaves the circuits; the others remove the node after RECNXINTERVAL |
| `VRT$FARM_SHOW`, `VRT$FARM_QUERY` | the farm as this node, or another process's node, sees it (SHOW CLUSTER) |
| `VRT$FARM_WATCH` | an AST at every change of this node's state |
| `VRT$FARM_STATE` | this node's state as a number, `VRT$K_FARM_FORMING`, `_TRANSITION`, `_REBUILD`, `_MEMBER`, `_QUORUM_LOST` or `_STOPPED` - what `VRT$FARM_SHOW` names in its first line; 0 for a process that was not started as a node, and asking does not make it one |

Nothing is configured to be special: the coordinator of a transition is the
lowest node of those that reach each other, the farm gives the votes itself
(every node but the newest when their number is even - the number of voting
nodes is odd), the directory is spread over the members, and a resource
moves to the node that uses it (remastering). A configuration change takes
effect only when the nodes that accept it have quorum under the old
configuration and those that stay have quorum under the new one.

`make test` runs `test/farm_test` - several nodes in one process on loopback
ports: the crypto against the published test vectors, forming, locks and
value blocks across nodes, blocking ASTs, remastering, a crash and
VALNOTVALID, the quorum hang, a partition and CLUEXIT, join and leave with
the votes balanced, wrong passwords, and the state a program is told of
its own node (`VRT$FARM_STATE`) from alone without quorum to member, to
quorum lost, to member again and to stopped - and `test/vrt_test_farm`,
the whole `$ENQ/$DEQ` test of `vrt_test.c` on the farm's lock manager.

A program that acts on the node's state asks `VRT$FARM_STATE` and does
not go by the console messages: a node that said `Quorum lost, blocking
activity` says `Quorum regained, resuming activity` only when the votes
come back while it waits. When the farm forms anew around it - the
others were restarted - it leaves the state by a state transition, and
its last message is `Completing farm state transition`.

## $CMKRNL / $CMEXEC

Linux has no VMS access modes. VMSRT reproduces their observable rules:

- **Mode per thread:** every thread has a current mode, `PSL$C_USER` at
  first.
- **Privileges:** from user or supervisor mode, changing to kernel mode
  requires CMKRNL, and to executive mode CMEXEC (or CMKRNL). Code that
  already runs in executive or kernel mode needs neither – as on OpenVMS,
  where executive-mode code may call `$CMKRNL` without CMKRNL. The new mode
  is the more privileged of the current and the target mode.
- **In an inner mode:**
  - user-mode ASTs are held back;
  - `SIGINT`, `SIGQUIT`, `SIGTSTP`, `SIGHUP`, `SIGTERM`, `SIGALRM` and
    `SIGUSR1/2` are blocked;
  - ASTs of less privileged modes are held back (see ASTs);
  - hardware exceptions come back as the condition values OpenVMS signals
    for them, instead of ending the process: `SS$_ACCVIO`, `SS$_ALIGN`,
    `SS$_INTDIV`, `SS$_INTOVF`, `SS$_FLTDIV`, `SS$_FLTOVF`, `SS$_FLTUND`,
    `SS$_FLTINV`, `SS$_FLTINE`, `SS$_SUBRNG`, `SS$_HPARITH`, `SS$_OPCDEC`,
    `SS$_RADRMOD` (`VRT$LAST_FAULT` returns signal and address).
- **Argument list:** 64-bit elements, the first element is the count (up to
  32). This corresponds to `SYS$CMKRNL_64`. `VRT$ARG_COUNT` replaces
  `va_count`.
- **Where privileges come from:**
  - `euid 0` has every privilege.
  - Otherwise each Linux group `vms_<privilege>` grants one privilege, for
    example `vms_cmkrnl`, `vms_cmexec`, `vms_syslck`.
  - `SYS$SETPRV` follows the rules of the manual: `enbflg`/`prmflg` other than
    0 and 1 give `SS$_IVSTSFLG`. Temporarily (`prmflg` 0), authorised
    privileges can be enabled, any privilege from executive or kernel mode,
    and any privilege while SETPRV is enabled (the counterpart of an image
    installed with SETPRV). Permanently (`prmflg` 1), only authorised ones or
    any from executive/kernel mode – SETPRV alone is not enough for that.
    SETPRV among the authorised privileges authorises all. Not every
    requested privilege enabled: `SS$_NOTALLPRIV` (a success status).
    `VRT$GET_PRIVS(0/1/2)` returns the current, authorised and permanent
    privileges.

This reproduces the semantics; it is **not a protection boundary**: inner
modes run in the same address space with the same Linux rights.

## Windows

The core – zones, descriptors, STR$, `LIB$MOVC3/5` – runs on Windows
(x64). The same source files are used; the differences are confined to a
few places:

| Linux | Windows | Where |
|---|---|---|
| `mmap(PROT_READ\|PROT_WRITE)` + `PROT_NONE` guard | `VirtualAlloc(MEM_RESERVE, PAGE_NOACCESS)` for area + guard, then `MEM_COMMIT, PAGE_READWRITE` for the area only | `vm_zone.c` |
| `munmap` | `VirtualFree(base, 0, MEM_RELEASE)` (whole reservation, guard included) | `vm_zone.c` |
| zone name in `/proc/<pid>/maps` | no names for private memory on Windows; `LIB$SHOW_VM_ZONE` still shows them | `vm_zone.c` |
| `VRT$ZONE_CHECK_NX` reads `/proc/self/maps`: areas and control block `rw-p`, ending where a `---p` guard begins | `VirtualQuery`: areas and control block committed exactly `PAGE_READWRITE`, guard reserved and uncommitted *in the same reservation* | `vm_zone.c` |
| `getrandom` (zone keys) | `BCryptGenRandom` with the system-preferred RNG | `vm_zone.c` |
| a program error: the call stack in the report (`_Unwind_Backtrace`, `dladdr`), then `abort` | the stack in the crash dump; `RaiseFailFastException` | `fatal.c` |
| `pthread_mutex_t`, `pthread_once`, `__thread` | `SRWLOCK` (exclusive), `InitOnceExecuteOnce`, `__declspec(thread)` | `vrt_plat.h` |
| upper-case aliases with `__attribute__((alias))` | the same with clang-cl (COFF supports it); `/alternatename` with cl.exe | `vrt_int.h` |

DEP is always on for 64-bit Windows processes, and `PAGE_READWRITE` never
includes execute permission, so zone memory is NX there too.

The farm (connection manager, circuits, lock manager) runs on Windows too:
Winsock (`ws2_32`) and BCrypt instead of POSIX sockets and `getrandom`,
`CONDITION_VARIABLE` and SRW locks instead of pthreads (`src/vrt_sys.h`). A
user-mode lock manager, as everything of vmsrt on Windows: Windows has two
rings, no executive mode, and a lock manager in a driver would buy nothing
the farm needs.

Not yet on Windows: ASTs and event flags, `$ENQ/$DEQ` and `$CMKRNL/$CMEXEC`
(`ast.c`, `enq.c`, `cmode.c`). The farm is used there through its own
routines (`VRT$FARM_*`) and its libdlm-like interface (`vrt_dlm.h`);
`VRT$FARM_WATCH` calls its routine on the farm's dispatch thread.

Build (supported compiler: clang-cl, e.g. Visual Studio with the
"C++ Clang tools for Windows" component):

```
cmake -S . -B build -G "Visual Studio 17 2022" -T ClangCL
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

This produces `vmsrt_core.lib` (link with `bcrypt.lib`, which CMake adds)
and `vmsrt_farm.lib` (with `ws2_32.lib`), and runs `vrt_core_test` and
`check-syms`.

## Build and test

```
make            # libvmsrt.a, libvmsrt.so, libvmsrt_core.a (needs libdlm-dev / dlm-devel)
                # and libvmsrt_farm.a ($ENQ on the farm's lock manager, no libdlm)
make core       # only libvmsrt_core.a: zones, descriptors, STR$ – without libdlm
make test       # all tests below
make check-syms # no object calls anything outside VMSRT but what the
                # lists name: calls.txt (the core), calls-cluster.txt
```

`make test` runs:

| Test | What it checks |
|---|---|
| `test/vrt_test` (plain and ASan/UBSan) | the whole Linux library against a DLM mock: 234 checks. Among them: each STR$ routine that returns a value, given a descriptor that is no string, and a dynamic string overrun by one byte, each in a child process that must end by `abort`; and what the core says itself (36 checks): the line routines, every line of `LIB$SHOW_VM_ZONE` against the C library's `snprintf` with the formats VMSRT used before, the action routine's status, the line on the standard output, `VRT_VM_CHECK` and `VRT_ZONE_NAMING` read from the environment - in children started with an environment of their own -, the message of `VRT_VM_CHECK=abort`, and `VRT$ZONE_CHECK_NX` with a table of mappings longer than three of its reads; the names of resources as the lock manager is handed them, against `snprintf` with the formats `enq.c` had (7 checks); `VRT_ASTLM` as a number - a blank, a sign and too many digits refused (11); `VRT_LOCKSPACE`, with a name too long for a lock space (5) |
| `test/vrt_test_farm` (ASan/UBSan) | 222 of those checks with the farm's lock manager in place of the mock: all but the twelve on the names of resources and of the lock space, which the mock records |
| `test/farm_test` (ASan/UBSan) | the farm with several nodes in one process (about a minute); the process's own node, started with `VRT$FARM_START`, and what `VRT$FARM_STATE` says of it at every step (8 checks); and the farm's text against `snprintf` with the formats `farm.c` had (7 checks): the configuration a node saves, the listing - an id of two digits, a name that fills its column, an address wider than its column -, a message of the connection manager, and the message of a node without a message routine on the standard error stream |
| `test/vrt_core_test` (ASan/UBSan) | the portable core test, the same file CTest runs on Windows: MOVC (88 209 overlap cases against a reference; every way `move_fill` can go - each distance from 72 bytes below the source to 72 above with each length up to 80, blocks up to 70 000 bytes at the distances that decide, all 256 fill bytes, all 256 alignments; moves and fills that end at the last byte in front of a guard page), moves beyond 65535 bytes, zones, STR$, six threads, and the guard pages (a write and a read past a zone's area, a write past `LIB$GET_VM_PAGE` pages, a `LIB$MOVC5_64` fill and a move that run past a zone's area, each in a child process that must end by the fault). With the sanitizers `movc.c` is its C loops alone; STR$ with a varying string (class VS) at an odd address, whose length word is read and written as two bytes; what the STR$ routines and the byte routines answer, case by case, held against the OpenVMS manual and its examples - the sign of a comparison, the place of an empty substring, strings of no length, positions outside the string and the alternate success for each, a pattern with something left over; and the program errors: 27 kinds of bad descriptor and missing argument, each in a child process that must end by `abort` with the report that names it, and a handler of the program that gets the report; and what the core says itself, the part every platform runs (30 checks): the line routines, the lines of `LIB$SHOW_VM_ZONE`, the action routine's status, `VRT_VM_CHECK` set, empty, of 63 bytes and of 64, and the message of `VRT_VM_CHECK=abort` in a child; the routines the cluster's sources use - lower-case hexadecimal digits and a column against `snprintf`, a line as a string in a buffer - and a value and a number from the environment (20 checks); and the lists of a zone, damaged the way an overflow of the block in front damages them (34 checks): the links of a free block written over - to memory outside the zone, to blocks of the zone that do not name it, to an address that is not mapped -, its size with the footer to match, a free block built whole in a caller's bytes, the footer of the block in front, the header that ends an area, an exact fit in front of damage, and a parked block's link, size and zone; after each the damaged words are put back and the zone must verify as before. With one part of the examination taken out again, seventeen times, the test fails sixteen times - by its checks, once by the fault at `-O0` the verifier's walk was changed for, once by the sanitizer at an address no block can have; the seventeenth - the footer's size held against the area - changes nothing a caller can see, because the examination behind it refuses the same blocks, and stays because C does not define an address formed outside the area; and array descriptors of 32 dimensions - what OpenVMS BASIC allows an array - and of 255, all the descriptor's byte holds (14 checks): the limit under VMSRT's name, `VRT$K_MAX_DIMCT`; made, counted, an element by its subscripts, every element visited in order, copied into an array stored by columns, a section with a step, descriptor and data from a zone; 256 dimensions and none refused |
| `test/vrt_core_test_lib`, `test/vrt_core_test_O0` | the same test without a sanitizer, so that long blocks go through `REP MOVSB` and `REP STOSB` as they do in the library: linked with `libvmsrt_core.a` as it is built, and with everything compiled unoptimised |
| `test/vrt_core_test_winsim` | the same test with the **Windows code paths**, compiled with `-D_WIN32` against `test/winsim/`, a strict emulation of the Win32 calls the core uses. Here the Windows side of what the core says itself is run: a line to the standard error stream and to the standard output by `WriteFile`, with CR LF; nothing written to a number that is no stream, nor in a process without standard streams; a stream that takes four bytes at a time; and `GetEnvironmentVariableA` with a value that fits and one that does not |
| `check-syms` | `nm -u` of the objects: every name from outside VMSRT is on a list with its reason - `calls.txt` for the core's objects, `calls.txt` and `calls-cluster.txt` for all of them, `toolchain.txt` for what the compiler adds |

The sanitizer builds are compiled with `-fno-sanitize-recover=undefined`:
what the undefined-behaviour sanitizer finds ends the test with a failure,
as an address error does. Without it a finding is one line among a
thousand and the test passes - a word read through a pointer to an odd
address gives the right result on x86-64, and nothing failed.

The emulation in `test/winsim/` exists because the Windows branches would
otherwise only be compiled, never executed, on Linux. It follows the
documented rules of each call and counts every violation – for example
`VirtualFree(MEM_RELEASE)` with anything but a reservation's base address
and a size of 0 fails as it does on Windows, and a second acquisition of an
SRW lock by its owner aborts instead of deadlocking. Two deliberate
mistakes in `vm_zone.c` (releasing with the mapping length; committing the
guard page) both make the emulated test fail. It is not a replacement for
running `ctest` on Windows.

**`libvmsrt_core.a`** contains zones, descriptors and STR$, but neither the
lock manager nor threads. It is meant for processes that already use
`libdlm_lt` themselves (dlmbt, the nginx module): `libvmsrt.so` links the
thread-capable `libdlm`, and the two must not end up in the same process.

The Makefile always appends `-fPIC -pthread` (`override`), even when
`CFLAGS` is given on the command line, for example with the hardening flags
of `dpkg-buildflags`: the archive ends up in shared objects (the nginx
module), and `__thread` variables without `-fPIC` could not be linked there.

Users of VMSRT (each with its own README):

| Project | What VMSRT does there |
|---|---|
| `vmsbasic` | strings as class D/S descriptors, arrays with class A descriptors, all memory in zones, `STR$…`/`LIB$…` called directly by their VMS names |
| `dlmbt` | context, page cache and outputs in zones; pages are checked after every change |
| `dlmbt/nginx` | per-request peer data in a worker zone, checked at pool cleanup; linked privately into the module (`--exclude-libs`) |

`test/dlm_mock.c` reproduces the Linux DLM's semantics in-process: queues,
compatibility matrix, FIFO, conversions first, NOQUEUE, CANCEL, LVB and
blocking ASTs. A test hook (`dlm_mock_lock_delay_ms`) makes `dlm_ls_lock()`
return later, so that the grant arrives first – the race the real libdlm can
produce. The 158 checks cover every area above, including the NX proof,
header/trailer detection, damaged list links and the access-mode rules.

## Changes in 0.4.0

- Windows port of the core (see [Windows](#windows)); `CMakeLists.txt`.
- `LIB$MOVC3`, `LIB$MOVC5`; all copies, fills, comparisons and searches of
  the library go through `movc.c`, none through the C library.
- Fix: `STR$RIGHT` returned `STR$_ILLSTRPOS` for every call, because the
  implicit end position was passed as 0x7FFFFFFF instead of the source
  length. Now only a start position below 1 yields that status.

## STR$ brought in line with the manual (after 0.4.0)

The STR$ routines were held against the *OpenVMS RTL String Manipulation
(STR$) Manual*. Where they answered differently they were changed, and
program errors end the process now. A program written against the earlier
answers has to know these:

| Routine and case | Was | Is |
|---|---|---|
| Every STR$ routine: a descriptor that is no string it reads or writes, a missing required argument | a status (`STR$_ILLSTRCLA`, `LIB$_BADBLOADR`, `SS$_ACCVIO`, `STR$_WRONUMARG` ...) | the process ends with a report (see [Program errors](#program-errors)) |
| `STR$COMPARE`, `STR$CASE_BLIND_COMPARE`: such a string | 0, "equal" | the process ends |
| `STR$COMPARE_EQL`: such a string | 1 | the process ends |
| `STR$POSITION`, `STR$FIND_FIRST_IN_SET`, `STR$FIND_FIRST_NOT_IN_SET`: such a string | 0 | the process ends |
| A data type other than text; an array that is not one-dimensional with one-byte elements | read | the process ends |
| A varying string read whose current length is above its maximum | read as its maximum | the process ends |
| A class S string with a length and no pointer; a varying string without its length word | read as the empty string | the process ends |
| `LIB$MOVC5_64`: a descriptor that is no 64-bit string descriptor, a length without a pointer, a range past the end of the address space | `LIB$_INVSTRDES`, `SS$_ACCVIO` | the process ends; a source longer than the address space is no longer cut |
| `VRT$ARRAY_*`: no descriptor, no array class, a descriptor of no dimensions; `VRT$ARRAY_FREE` of an array it did not allocate | `SS$_ACCVIO`, `SS$_BADPARAM`, `LIB$_BADBLOADR` | the process ends |
| `STR$_NORMAL` | 1 (the value of `SS$_NORMAL`) | `0x00248001`, facility 36 |
| `STR$POSITION`: a substring of no length | the start position, however large | the smaller of the start position and the length + 1 |
| `STR$FIND_FIRST_NOT_IN_SET`: a set of no characters | 1 | 0 |
| `STR$FIND_FIRST_NOT_IN_SET`: a string of no characters | 0 | 1 |
| `STR$POS_EXTR`, `STR$LEFT`: an end position less than the start position | no status of its own | `STR$_ILLSTRSPE` |
| `STR$LEN_EXTR`: a length that reaches behind the string | `STR$_ILLSTRPOS` | `STR$_ILLSTRSPE` |
| `STR$LEN_EXTR`: a start position below 1 | what lies in the string of start to start + length - 1 | length characters from position 1 |
| `STR$REPLACE`: an end position less than the start position | the replacement put in at the start position, nothing taken out, no status of its own | the part of the source between the two positions is there twice, `STR$_ILLSTRSPE` |
| `STR$TRIM`: resultant-length | the trimmed length - also when the string was cut, and when nothing was stored | the destination's size when the string was cut; not written when nothing was stored |

Not changed and still different from OpenVMS: see "Differences from
OpenVMS" and "What the manual leaves open" under [STR$](#str).

## Next stages

1. **Catalogue** of all SYS$, LIB$, SMG$ and RMS$ entries with their Linux
   mapping and order.
2. **SMG$** complete, output for the VT320.
3. **RMS** on PostgreSQL, record layouts from the CIF. This needs the CIF's
   schema.
4. **SYS$ and LIB$** in waves: time and date, `$FAO`, `$GETMSG`, signals and
   condition handling, logical names, timers, `$QIO` for terminal and
   mailbox, processes, item-list services (`$GETJPI`, `$GETSYI`, `$GETDVI`)
   and so on.
