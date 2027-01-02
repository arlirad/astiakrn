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

# The generic kernel graph uses the freestanding subset of the C++ standard
# library (<type_traits>, <concepts>, <coroutine>, <new>).  There is no ppc
# C++ standard library on the host, so borrow the host libstdc++ headers
# header-only (nothing from the library is linked with -nostdlib) together
# with their target config directory.  The freestanding shim answers
# libstdc++'s C-library probes.
astia_port_find_host_cxx_includes()
set(CMAKE_CXX_FLAGS_INIT
        "${CMAKE_CXX_FLAGS_INIT} -nostdinc++ ${ASTIA_PORT_HOST_CXX_INCLUDES} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")
astia_port_expose_host_c_includes()

# The bare-metal driver does not consume every flag Compilers.cmake passes to
# the link step; -Werror turns that warning into a failure.
string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT " -Wno-unused-command-line-argument")
