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

# cmake -DNM=<llvm-nm or nm> -DLIB=<static library> -P check_syms.cmake
#
# Fails if the library refers to a C library memory or string function:
# every copy in VMSRT goes through LIB$MOVC5 or LIB$MOVC5_64, every allocation through a
# zone. A name counts when it ends a line of "nm -u" output and is preceded
# by a blank or an underscore, which also covers 32-bit COFF names
# (_memcpy) and DLL imports (__imp_memcpy).

if(NOT NM OR NOT LIB)
    message(FATAL_ERROR "usage: cmake -DNM=<nm> -DLIB=<library> -P check_syms.cmake")
endif()

execute_process(COMMAND "${NM}" -u "${LIB}"
                OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "${NM} -u ${LIB} failed (${rc}): ${err}")
endif()

set(forbidden "memcpy|memmove|memset|memcmp|memchr|strcpy|strncpy|strcat|strcmp|strncmp|strlen|strstr|strchr|strdup|malloc|calloc|realloc|free")
string(REPLACE "\r" "" out "${out}")
string(REPLACE "\n" ";" lines "${out}")
set(bad "")
foreach(line IN LISTS lines)
    string(STRIP "${line}" line)
    if(line MATCHES "(^|[ _])(${forbidden})$")
        list(APPEND bad "${line}")
    endif()
endforeach()

if(bad)
    list(REMOVE_DUPLICATES bad)
    string(REPLACE ";" "\n  " bad "${bad}")
    message(FATAL_ERROR "check-syms: forbidden references in ${LIB}:\n  ${bad}")
endif()
message(STATUS "check-syms: no C library memory/string functions referenced")
