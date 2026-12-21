# Freestanding ppc64 (64-bit big-endian PowerPC) pseries cross toolchain.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-ppc64-pseries.cmake
#
# There is no GNU PPC cross compiler requirement: the shared port toolchain
# uses clang with the powerpc64 target triple and ld.lld.  QEMU pseries boots
# big-endian ELF64 images.
#
# This file owns only the ppc64 target values; the shared skeleton owns the
# compiler/link flags.

set(ASTIA_PORT_ARCH ppc64)
set(ASTIA_TRIPLE powerpc64-unknown-linux-gnu)
# -mabi=elfv2 keeps function symbols direct (no ELFv1 .opd descriptors), so
# the assembly entry can branch to C++ code without a TOC-carrying descriptor.
# The pseries hash MMU uses the 4 KiB base page size.  common.hpp now has a
# __powerpc__ default, but the ppc64 hash-map page is kept explicit so it cannot
# silently inherit another PowerPC port's geometry.
# -msoft-float keeps the kernel out of the FPR file: user threads own the
# floating-point and vector registers, and only the context switch may touch
# them (arch/ppc64/context.S).
set(ASTIA_CPU_FLAGS "-mcpu=power8 -mabi=elfv2 -msoft-float -DASTIA_PAGE_SIZE_OVERRIDE=4096")
set(ASTIA_PORT_ENDIAN big)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# The generic kernel graph uses header-only C++ standard library pieces
# (<type_traits>, <concepts>, <coroutine>, <new>).  There is no ppc64 sysroot
# on the host, so point at the host libstdc++ headers and its target config
# directory.  The ppc64 C library overlays under include/arch/ppc64 keep host
# glibc headers out of the way.
astia_port_find_host_cxx_includes()
set(CMAKE_CXX_FLAGS_INIT
        "${CMAKE_CXX_FLAGS_INIT} -nostdinc++ ${ASTIA_PORT_HOST_CXX_INCLUDES} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")
astia_port_expose_host_c_includes()
string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT " -Wno-unused-command-line-argument")
