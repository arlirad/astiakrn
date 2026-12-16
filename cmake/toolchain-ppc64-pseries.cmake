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
# The pseries hash MMU uses the 4 KiB base page size; the kernel page geometry
# is selected explicitly because common.hpp has no __powerpc__ default.
set(ASTIA_CPU_FLAGS "-mcpu=power8 -mabi=elfv2 -DASTIA_PAGE_SIZE_OVERRIDE=4096")
set(ASTIA_PORT_ENDIAN big)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
