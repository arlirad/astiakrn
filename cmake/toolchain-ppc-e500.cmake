# Freestanding PowerPC 32-bit cross toolchain for the QEMU ppce500 target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-ppc-e500.cmake
# The e500v2 core is 32-bit big-endian; Clang and LLD provide the cross
# toolchain, so no GNU PowerPC compiler is required.

set(ASTIA_PORT_ARCH ppc)
set(ASTIA_PORT_TRIPLE powerpc-unknown-eabi)
set(ASTIA_PORT_MACHINE_FLAGS "-m32 -mno-altivec -mno-vsx")
set(ASTIA_PORT_ENDIAN big)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
