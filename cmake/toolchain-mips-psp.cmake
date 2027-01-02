# Freestanding MIPS (O32, little-endian, soft-float) toolchain for the Sony
# PSP (Allegrex CPU).
#
#   cmake -S kernel -B build/mips-psp -G Ninja \
#     -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-mips-psp.cmake \
#     -DARCH=mips -DPLATFORM=psp -DBOOT=psp
#
# Allegrex is MIPS II plus a few MIPS32 and Allegrex-only instructions. It
# decodes MIPS32's SPECIAL2 space differently: `mul`, `madd`, `clz` and `clo`
# from -march=mips32 turn into other instructions or halt the CPU. So code is
# generated for mips2. Assembly that needs `eret` or Allegrex opcodes sets the
# ISA locally. scripts/psp/check-allegrex-isa.sh checks the linked image.
#
# -mno-check-zero-division: MIPS II has no `teq`, and the trap clang emits
# for a zero divisor is not an Allegrex instruction.

set(ASTIA_PORT_ARCH mips)
set(ASTIA_PORT_TRIPLE mipsel-unknown-elf)
set(ASTIA_PORT_ENDIAN little)
set(ASTIA_PORT_ENDIAN_FLAGS "-mlittle-endian")
set(ASTIA_PORT_MACHINE_FLAGS
        "-march=mips2 -mabi=32 -mlittle-endian -msoft-float -mno-abicalls -G0 -mno-check-zero-division")

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# Same header arrangement as toolchain-mips-malta.cmake: host libstdc++
# headers header-only, with the freestanding shim ahead of the host C headers.
if (ASTIA_PORT_MIPS_CXX_HEADERS)
    set(ASTIA_PORT_HOST_CXX_INCLUDES "")
    foreach (_header_dir IN LISTS ASTIA_PORT_MIPS_CXX_HEADERS)
        string(APPEND ASTIA_PORT_HOST_CXX_INCLUDES " -isystem ${_header_dir}")
    endforeach ()
else ()
    astia_port_find_host_cxx_includes()
endif ()
string(APPEND CMAKE_CXX_FLAGS_INIT
        " -nostdinc++ ${ASTIA_PORT_HOST_CXX_INCLUDES} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")

execute_process(
        COMMAND g++ -dumpmachine
        OUTPUT_VARIABLE _astia_psp_host_triple
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
if (_astia_psp_host_triple)
    string(APPEND CMAKE_CXX_FLAGS_INIT
            " -idirafter /usr/include/${_astia_psp_host_triple}")
endif ()
string(APPEND CMAKE_CXX_FLAGS_INIT " -idirafter /usr/include")

# No 64-bit atomics on MIPS II; src/arch/mips/support.cpp has the helpers.
string(APPEND CMAKE_CXX_FLAGS_INIT " -Wno-atomic-alignment")

# clang's mipsel-unknown-elf driver links through the host gcc driver, which
# runs ld.lld with the host's default emulation.
set(CMAKE_EXE_LINKER_FLAGS_INIT
        "${CMAKE_EXE_LINKER_FLAGS_INIT} -Wl,-m,elf32ltsmip -Wl,--hash-style=sysv")
