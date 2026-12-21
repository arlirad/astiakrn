# Freestanding MIPS32 (O32, big-endian, soft-float) cross toolchain for the
# QEMU `malta` kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-mips-malta.cmake
#
# QEMU's malta machine is big-endian.  KSEG0 (0x80000000) and KSEG1
# (0xa0000000) are fixed unmapped windows onto physical memory and devices,
# so the kernel enters directly in KSEG0 without any TLB setup.

set(ASTIA_PORT_ARCH mips)
set(ASTIA_PORT_TRIPLE mips-unknown-elf)
# QEMU's malta machine is big-endian.
set(ASTIA_PORT_ENDIAN big)
set(ASTIA_PORT_ENDIAN_FLAGS "-mbig-endian")
# Clang rejects GCC's `-meb` spelling for MIPS; `-mbig-endian` selects the
# same big-endian ABI.
set(ASTIA_PORT_MACHINE_FLAGS
        "-march=mips32r2 -mabi=32 -mbig-endian -msoft-float -mno-abicalls -G0")
set(ASTIA_PORT_ENDIAN big)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# clang's bare-metal MIPS driver finds no C++ standard library for
# mips-unknown-elf.  The kernel headers use the freestanding subset of the
# C++ standard library (<new>, <type_traits>, <concepts>, <coroutine>), so
# use the host libstdc++ headers header-only: nothing from the library is
# linked (-nostdlib) and the templates compile for the MIPS target.  The
# helper picks one consistent base + target-config pair (mismatched
# versions made bits/c++config.h disagree with the -isystem headers).  A
# project that ships its own freestanding C++ headers can override this
# with ASTIA_PORT_MIPS_CXX_HEADERS.
if (ASTIA_PORT_MIPS_CXX_HEADERS)
    set(ASTIA_PORT_HOST_CXX_INCLUDES "")
    foreach (_header_dir IN LISTS ASTIA_PORT_MIPS_CXX_HEADERS)
        string(APPEND ASTIA_PORT_HOST_CXX_INCLUDES " -isystem ${_header_dir}")
    endforeach ()
else ()
    astia_port_find_host_cxx_includes()
endif ()
# The host libstdc++ headers still include glibc <features.h>; with no MIPS C
# library installed on the runner that breaks.  The shim answers libstdc++'s
# C-library probes without pulling in host glibc headers.
string(APPEND CMAKE_CXX_FLAGS_INIT
        " -nostdinc++ ${ASTIA_PORT_HOST_CXX_INCLUDES} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")

# MIPS32 has no 64-bit atomic instruction: clang lowers 8-byte atomics to
# libatomic helpers, which the port provides in src/arch/mips/support.cpp.
# The warning about non-lock-free access is expected and not an error here.
string(APPEND CMAKE_CXX_FLAGS_INIT " -Wno-atomic-alignment")

# Clang's mips-unknown-elf driver hands the final link to the host gcc driver,
# which then runs ld.lld with the host default emulation.  Select the MIPS
# emulation and a hash style lld accepts for MIPS explicitly.
set(CMAKE_EXE_LINKER_FLAGS_INIT
        "${CMAKE_EXE_LINKER_FLAGS_INIT} -Wl,-m,elf32btsmip -Wl,--hash-style=sysv")
