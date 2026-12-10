#!/usr/bin/env python3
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

# Checks the block instructions in the Windows objects of vmsrt's movc.c.
#
# movc.c moves long blocks with REP MOVSB and fills them with REP STOSB
# (inline assembler, block_move and block_fill). The two instructions
# change RSI and RDI. On Windows these registers belong to the caller of a
# function: it may keep a value in them across a call, and gets a wrong
# value back from a function that does not restore them - somewhere else,
# later, and only on Windows. The compiler saves and restores a register
# that an assembler statement names as changed; movc.c names them. A
# statement that named one as read only would still compile, and pass
# every test on Linux, where both registers are free for any function.
#
# So it is looked up in the objects that wincheck.sh compiles for Windows:
#
#   1. each object has both instructions - the Windows build moves long
#      blocks the way the comments say, and has not fallen back to C loops;
#   2. every function with a REP MOVS pushes RSI and RDI and pops them,
#      every function with a REP STOS pushes and pops RDI. (Looking for the
#      push and the pop of the register is what the compiler does to save
#      it; a function that kept it some other way would be reported, and
#      looked at.)
#
#   check_block_regs.py --objdump llvm-objdump movc.o [movc.o ...]

import re
import subprocess
import sys


def functions(objdump, obj):
    """the disassembly of obj, one (name, [instruction, ...]) per function"""
    text = subprocess.run([objdump, '-d', '--no-show-raw-insn', obj], capture_output=True, text=True, check=True).stdout
    out = []
    for part in re.split(r'\n(?=[0-9a-f]+ <[^>]+>:\n)', text):
        head = re.match(r'[0-9a-f]+ <([^>]+)>:', part)
        if head:
            # an instruction line is "  address:<tab>mnemonic<tab>operands"
            lines = part.split('\n')[1:]
            out.append((head.group(1), [line.split('\t', 1)[1].strip() for line in lines if '\t' in line]))
    return out


def saved(ins, reg):
    """is reg pushed and popped in these instructions"""
    return any(re.match(r'push\w*\s+%' + reg + r'\b', i) for i in ins) and \
        any(re.match(r'pop\w*\s+%' + reg + r'\b', i) for i in ins)


def main(argv):
    if len(argv) < 4 or argv[1] != '--objdump':
        print('usage: check_block_regs.py --objdump <objdump> <object> [<object> ...]')
        return 2
    objdump, bad = argv[2], 0
    for obj in argv[3:]:
        moves = fills = 0
        for name, ins in functions(objdump, obj):
            has_move = any(re.match(r'rep\s+movs', i) for i in ins)
            has_fill = any(re.match(r'rep\s+stos', i) for i in ins)
            moves += has_move
            fills += has_fill
            need = (['rsi', 'rdi'] if has_move else []) + (['rdi'] if has_fill and not has_move else [])
            lost = [r.upper() for r in need if not saved(ins, r)]
            if lost:
                print('check_block_regs: %s: %s: %s changed, not saved and restored' % (obj, name, ' and '.join(lost)))
                bad = 1
        if not moves or not fills:
            print('check_block_regs: %s: no %s - the block instructions are not in this object' %
                  (obj, ' and no '.join(n for n, c in (('REP MOVSB', moves), ('REP STOSB', fills)) if not c)))
            bad = 1
    if not bad:
        print('check_block_regs: REP MOVSB and REP STOSB in %d Windows object(s); '
              'RSI and RDI saved wherever they are changed' % len(argv[3:]))
    return bad


if __name__ == '__main__':
    sys.exit(main(sys.argv))
