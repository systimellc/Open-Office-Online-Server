; Copyright (C) Bruli, 2026
;
; This program is free software: you can redistribute it and/or modify it
; under the terms of the GNU General Public License as published by the Free
; Software Foundation, version 3.
;
; This program is distributed in the hope that it will be useful, but
; WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
; or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
; for more details.
;
; You should have received a copy of the GNU General Public License along
; with this program.  If not, see <https://www.gnu.org/licenses/>.
;
; SPDX-License-Identifier: GPL-3.0-only

; wopimsg.mc - Event Log messages of wopisvc.exe
;
; Every event carries its complete text as the only insertion string, so
; one message per severity is enough: "%1". wopimsg.bin (the compiled
; message table, referenced by wopisvc.rc) is generated from this file by
; tools/mkmsgbin.py; "mc -u wopimsg.mc" produces the same table.

MessageIdTypedef=DWORD
LanguageNames=(English=0x409:MSG00409)

MessageId=1
SymbolicName=MSG_INFO
Language=English
%1
.

MessageId=2
SymbolicName=MSG_WARNING
Language=English
%1
.

MessageId=3
SymbolicName=MSG_ERROR
Language=English
%1
.
