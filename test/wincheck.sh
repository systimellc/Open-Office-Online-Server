#!/bin/sh
# Copyright (C) Bruli, 2026
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License as published by the Free Software Foundation; either
# version 2.1 of the License, or (at your option) any later version.
#
# This library is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with this library; if not, see
# <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# wincheck.sh - checks the Windows code on Linux, without Windows:
#
#   1. type check: every Windows-target source compiled with clang for
#      x86_64-windows against the mingw-w64 headers (API names, structure
#      members, argument types), -Wall -Wextra;
#   2. symbol check: the same sources compiled with -fno-builtin to COFF
#      objects at -O2 (release) and -O0 (debug: unoptimised code copies
#      large structures and fills aggregates with memcpy/memset calls);
#      none may call a function of the C runtime but those the base
#      library's check_calls.py allows and calls-windows.txt adds, each with
#      its reason - every function the C runtime's headers
#      declare counts (dsc.h, "Memory"); Windows API functions are not
#      looked at;
#   2b. the block instructions of vmsrt's movc.c (REP MOVSB, REP STOSB): they
#      are in the Windows objects, and every function that has one saves
#      RSI and RDI, which on Windows belong to its caller
#      (check_block_regs.py);
#   2c. the calls into the operating system: every function outside the tree
#      that the release objects (-O2) refer to is in os_calls.txt, with the
#      objects that call it, and nothing is in the list that is not called
#      (check_oscalls.py; README, "Calls into the operating system");
#   3. link check: with those objects, each program is put together the way
#      its Visual Studio project would do it - its own sources, and from
#      the libraries it references what a symbol asks for
#      (check_projects.py). A source file that exists and is in no project
#      shows here as a symbol nobody supplies, as it would at link time on
#      Windows.
#
# It does not replace building with Visual Studio (the Windows SDK headers
# differ in details) and runs nothing.
#
#   sh wincheck.sh <mingw-w64-headers directory>
#   e.g.  git clone --depth 1 --filter=blob:none --sparse https://github.com/mirror/mingw-w64
#         (cd mingw-w64 && git sparse-checkout set mingw-w64-headers)
#         sh wincheck.sh mingw-w64/mingw-w64-headers
set -e
M=${1:?usage: wincheck.sh <mingw-w64-headers dir>}
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$HERE/..
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/inc/sdks" "$T/obj"
# _mingw.h is generated from a template by mingw's configure
sed 's/@MINGW_HAS_SECURE_API@/#define MINGW_HAS_SECURE_API 1/; s/@DEFAULT_WIN32_WINNT@/0xa00/; s/@DEFAULT_MSVCRT_VERSION@/0xE00/' \
    "$M/crt/_mingw.h.in" > "$T/inc/_mingw.h"
sed 's/@MINGW_HAS_DDK@/#define MINGW_HAS_DDK_H 1/' "$M/crt/sdks/_mingw_ddk.h.in" > "$T/inc/sdks/_mingw_ddk.h"
# -fms-extensions: clang-cl, which the projects build with, always has
# Microsoft's extensions to C switched on, and lokworker.c uses one of them
# (__try/__except around its stack walk); for this target they are off
# unless asked for.
CF="--target=x86_64-w64-windows-gnu -std=c11 -fms-extensions -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00 -DUNICODE -D_UNICODE
    -isystem $T/inc -isystem $M/crt -isystem $M/include
    -I$ROOT/base/vmsrt/include -I$ROOT/base/vmsrt/src -I$ROOT/src/common -I$ROOT/base/src/common -I$ROOT/base/src/crypto -I$ROOT/src/worker
    -I$ROOT/src/one"
# src/one: the OneNote library, which the worker links (its OneNote view)
ONE="$ROOT/src/one/onestore.c $ROOT/src/one/onepkg.c $ROOT/src/one/fsshttp.c $ROOT/src/one/onemodel.c $ROOT/src/one/onerev.c $ROOT/src/one/onehtml.c $ROOT/src/one/onetoc.c"
# the base library's modules (base/src/common), which the server shares
# with the mail client, are compiled with the server's: the programs link
# them
BASEC="$ROOT/base/src/common/*.c"
# ... and its cryptography, which is in the same static library
# (base/projects/base.vcxproj): compiled so that the link check sees the
# library whole; the server calls none of it yet
CRYPTO="$ROOT/base/src/crypto/*.c"
V=$ROOT/base/vmsrt/src
SRC="$ROOT/src/win/*.c $ROOT/src/worker/lokworker.c $ROOT/src/common/*.c $BASEC $CRYPTO $ONE
     $V/movc.c $V/vm_zone.c $V/fatal.c $V/str.c $V/descrip.c $V/farm.c $V/farm_lock.c $V/farm_net.c $V/farm_crypto.c"
fail=0
for f in $SRC; do
    extra=""
    # mingw's http.h lacks the SNI declarations of the Windows SDK
    case $f in */setup.c) extra="-include windows.h -include $HERE/winshim/sni_shim.h";; esac
    if ! clang $CF $extra -fsyntax-only -Wall -Wextra -Wno-unused-parameter "$f"; then fail=1; fi
    for o in O2 O0; do
        mkdir -p "$T/obj/$o"
        clang $CF $extra -c -$o -fno-builtin -o "$T/obj/$o/$(basename "$f" .c).o" "$f"
    done
done
# The wizard (installer/wrapper) is a program of its own: it may use the C
# runtime and the Win32 UI, and none of the tree links with it - so it is
# type-checked only, with the warnings of the others.
if ! clang $CF -fsyntax-only -Wall -Wextra -Wno-unused-parameter "$ROOT/installer/wrapper/wopisetup.c"; then fail=1; fi
# ... and compiled once, outside the objects of the tree, for what it needs
# of VMSRT: check_projects.py holds that against the sources its project
# names (the wizard links nothing else of the tree)
mkdir -p "$T/wizard"
clang $CF -c -O2 -fno-builtin -o "$T/wizard/wopisetup.o" "$ROOT/installer/wrapper/wopisetup.c" || fail=1
# vmsrt's portable core test runs on Windows (its CMakeLists.txt, ctest),
# and has code that only Windows compiles: its guard page test starts
# itself again with CreateProcess and watches the access violation with a
# vectored handler. Type-checked here, as the wizard is.
if ! clang $CF -fsyntax-only -Wall -Wextra -Wno-unused-parameter "$ROOT/base/vmsrt/test/vrt_core_test.c"; then fail=1; fi
[ $fail = 0 ] && echo "wincheck: type check clean ($(ls "$T"/obj/O2 | wc -l) sources, the wizard and vmsrt's core test)"
# no raw access to memory in the Windows code brought to the rule (README,
# coding standard 21): check_buffers.py with the flags of the type check
python3 -I "$HERE/check_buffers.py" --windows "$CF" | sed 's/^check_buffers: /wincheck: /' || fail=1
NM=$(command -v llvm-nm || echo nm)
# The C runtime's functions: every function the headers of mingw-w64's C
# runtime declare (crt/*.h - stdio.h, stdlib.h, string.h, wchar.h ...),
# read from clang's own view of them. The Windows API is declared
# elsewhere (include/), so nothing of it is in the list.
for h in "$M"/crt/*.h; do
    case $(basename "$h") in intrin.h|dvec.h|fvec.h|ivec.h|pthread*|_cygwin.h|swprintf.inl) continue;; esac
    echo "#include <$(basename "$h")>"
done > "$T/crt_all.c"
# (a declaration's line is "FunctionDecl 0x... <range> place [used ...]
# name 'type'", where place is col:N, line:N:N or file:N:N)
clang $CF -fsyntax-only -Xclang -ast-dump "$T/crt_all.c" 2>/dev/null |
    python3 -I -c '
import re, sys
p = re.compile(r"FunctionDecl 0x[0-9a-f]+ (?:prev 0x[0-9a-f]+ )?(?:parent 0x[0-9a-f]+ )?<.*?> \S+ "
               r"(?:(?:used|implicit|referenced|invalid) )*([A-Za-z_][A-Za-z0-9_]*) \x27")
print("\n".join(sorted({m.group(1) for m in map(p.search, sys.stdin) if m})))' > "$T/crt.names"
# the product's objects: vmsrt's (the core and the farm) are compiled
# above for the link check, and are the library itself, with rules of its
# own
PRODUCT=""
for f in $ROOT/src/win/*.c $ROOT/src/worker/lokworker.c $ROOT/src/common/*.c $BASEC $ONE; do PRODUCT="$PRODUCT $(basename "$f" .c).o"; done
badobj=0
for o in O2 O0; do
    if ! python3 -I "$ROOT/base/test/check_calls.py" --platform windows --names "$T/crt.names" --nm "$NM" \
            --extra "$HERE/calls-windows.txt" \
            $(for x in $PRODUCT; do echo "$T/obj/$o/$x"; done) > "$T/calls_$o.txt"; then
        cat "$T/calls_$o.txt"; badobj=1
    fi
done
[ $badobj = 0 ] || exit 1
OBJDUMP=$(command -v llvm-objdump || echo objdump)
python3 -I "$HERE/check_block_regs.py" --objdump "$OBJDUMP" "$T/obj/O2/movc.o" "$T/obj/O0/movc.o" > "$T/regs.txt" ||
    { cat "$T/regs.txt"; exit 1; }
sed 's/^check_block_regs: /wincheck: /' "$T/regs.txt"
sed 's/^check_calls: /wincheck: /' "$T/calls_O2.txt"
echo "wincheck: no C library memory/string functions in the Windows objects (-O2, -O0)"
# The release objects against the list of what may be called outside the
# tree. The functions the worker looks up by name leave no symbol; they are
# read from its source.
python3 -I "$HERE/check_oscalls.py" --nm "$NM" --by-name "$ROOT/src/worker/lokworker.c" --readme "$ROOT/README.md" \
    --list "$HERE/os_calls.txt" "$T"/obj/O2/*.o > "$T/oscalls.txt" || { cat "$T/oscalls.txt"; exit 1; }
sed 's/^check_oscalls: /wincheck: /' "$T/oscalls.txt"
python3 -I "$HERE/check_projects.py" --objects "$T/obj/O2" --wizard-object "$T/wizard/wopisetup.o" --nm "$NM" \
    > "$T/projects.txt" || { cat "$T/projects.txt"; exit 1; }
grep -e ' links: ' -e ' takes nothing of ' "$T/projects.txt" | sed 's/^  ok   /wincheck: /'
exit $fail
