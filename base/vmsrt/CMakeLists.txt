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

# VMSRT core (zones, descriptors, STR$, LIB$MOVC3/MOVC5/MOVC5_64) for Windows.
#
#   cmake -S . -B build -G "Visual Studio 17 2022" -T ClangCL
#   cmake --build build --config Release
#   ctest --test-dir build -C Release --output-on-failure
#
# or with Ninja from a "x64 Native Tools" prompt:
#   cmake -S . -B build -G Ninja -DCMAKE_C_COMPILER=clang-cl
#
# The supported compiler is clang-cl. On Linux this file builds the same
# core (useful for checking the CMake build itself); the full Linux library
# with ASTs, $ENQ/$DEQ and $CMKRNL is built by the Makefile.

cmake_minimum_required(VERSION 3.20)
project(vmsrt VERSION 0.4.0 LANGUAGES C)

set(VMSRT_CORE_SOURCES
    src/movc.c
    src/ots.c
    src/vm_zone.c
    src/fatal.c
    src/descrip.c
    src/str.c)

add_library(vmsrt_core STATIC ${VMSRT_CORE_SOURCES})
target_include_directories(vmsrt_core PUBLIC include PRIVATE src)
set_target_properties(vmsrt_core PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)

# movc.c contains the routines that replace memmove and memset: long blocks
# go to the processor's block instructions (REP MOVSB, REP STOSB - inline
# assembler, which clang-cl, clang and GCC have), the rest to byte loops.
# Without -fno-builtin, clang and GCC recognise the fill loop and compile
# it into a call to memset - exactly the C library function the core must
# not use. The check-syms test below verifies the result.
if(CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # clang-cl: /W4 is -Wall -Wextra; /clang: passes an option through
    target_compile_options(vmsrt_core PRIVATE /W4 -Wno-unused-parameter)
    set_source_files_properties(src/movc.c PROPERTIES COMPILE_OPTIONS "/clang:-fno-builtin")
elseif(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(vmsrt_core PRIVATE -Wall -Wextra -Wno-unused-parameter)
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        set_source_files_properties(src/movc.c PROPERTIES
            COMPILE_OPTIONS "-fno-builtin;-fno-tree-loop-distribute-patterns")
    else()
        set_source_files_properties(src/movc.c PROPERTIES COMPILE_OPTIONS "-fno-builtin")
    endif()
elseif(MSVC)
    # cl.exe has no switch that stops it from turning loops into memset
    # calls; the check-syms test reports it if that happens. It has no
    # inline assembler for x64 either: movc.c is then its byte loops alone.
    message(WARNING "cl.exe is not tested; use clang-cl (-T ClangCL)")
    target_compile_options(vmsrt_core PRIVATE /W4)
endif()

if(WIN32)
    # No _CRT_SECURE_NO_WARNINGS for the core: it calls none of the C
    # runtime's routines those warnings are about. VRT_VM_CHECK is read
    # with GetEnvironmentVariableA (vm_zone.c, vrt$$env_value), not with getenv,
    # and the lines the core writes go to WriteFile (fatal.c).
    # BCryptGenRandom (zone keys)
    target_link_libraries(vmsrt_core PUBLIC bcrypt)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(vmsrt_core PUBLIC Threads::Threads)
endif()

# The farm (src/vrt_farm.h): the OpenVMS lock manager distributed over the
# servers of a farm - connection manager, circuits, lock manager - on top of
# the core. On Windows the farm is used through its own routines
# (VRT$FARM_*, the libdlm-like interface of vrt_dlm.h); $ENQ/$DEQ (enq.c,
# with ast.c and cmode.c) are not part of the Windows build yet.
add_library(vmsrt_farm STATIC src/farm.c src/farm_lock.c src/farm_net.c src/farm_crypto.c)
target_include_directories(vmsrt_farm PUBLIC include PRIVATE src)
set_target_properties(vmsrt_farm PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_compile_definitions(vmsrt_farm PRIVATE VRT_FARM_DLM)
target_link_libraries(vmsrt_farm PUBLIC vmsrt_core)
if(WIN32)
    # No _CRT_SECURE_NO_WARNINGS for the farm either: since the server's
    # 1.0.1920 its sources call none of the C runtime's text routines (the
    # configuration's text, the listing and the messages are put together
    # with the core's line routines, fatal.c).
    target_link_libraries(vmsrt_farm PUBLIC ws2_32 bcrypt)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(vrt_core_test test/vrt_core_test.c)
    target_link_libraries(vrt_core_test PRIVATE vmsrt_core)
    # src: the test takes the internal routines it tests - the byte moves,
    # the lines VMSRT says itself - from the library's own header
    # (vrt_int.h), which no program that uses the library sees
    target_include_directories(vrt_core_test PRIVATE src)
    if(WIN32)
        target_compile_definitions(vrt_core_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    add_test(NAME vrt_core COMMAND vrt_core_test)

    # No object of the core may refer to the C library's memory, string or
    # text functions. llvm-nm comes with LLVM for Windows (clang-cl).
    find_program(VMSRT_NM NAMES llvm-nm nm)
    if(VMSRT_NM)
        add_test(NAME check-syms
                 COMMAND ${CMAKE_COMMAND} -DNM=${VMSRT_NM} -DLIB=$<TARGET_FILE:vmsrt_core>
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_syms.cmake)
        # the farm's library is held to the same names: its sources call no
        # memory, string or text function of the C library either
        add_test(NAME check-syms-farm
                 COMMAND ${CMAKE_COMMAND} -DNM=${VMSRT_NM} -DLIB=$<TARGET_FILE:vmsrt_farm>
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_syms.cmake)
    else()
        message(WARNING "llvm-nm not found: check-syms test not registered")
    endif()
endif()
