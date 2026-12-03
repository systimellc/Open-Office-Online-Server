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

# Writes src/win/wopimsg.bin: the binary message table (MESSAGE_RESOURCE_DATA)
# for message ids 1..3, each with the Unicode text "%1\r\n", exactly the
# layout the Message Compiler (mc -u) produces for src/win/wopimsg.mc.
#
#   DWORD NumberOfBlocks
#   MESSAGE_RESOURCE_BLOCK { DWORD LowId, HighId, OffsetToEntries } [n]
#   MESSAGE_RESOURCE_ENTRY { WORD Length, Flags; text } per id,
#   Length including the 4-byte header, padded to a multiple of 4,
#   Flags 1 = MESSAGE_RESOURCE_UNICODE
import os, struct, sys

def table(texts, low=1):
    entries = b""
    for t in texts:
        raw = t.encode("utf-16-le") + b"\0\0"
        length = (4 + len(raw) + 3) & ~3
        entries += struct.pack("<HH", length, 1) + raw + b"\0" * (length - 4 - len(raw))
    header = struct.pack("<I", 1) + struct.pack("<III", low, low + len(texts) - 1, 4 + 12)
    return header + entries

out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "win", "wopimsg.bin")
data = table(["%1\r\n"] * 3)
with open(out, "wb") as f:
    f.write(data)
print("wrote", os.path.normpath(out), len(data), "bytes")
