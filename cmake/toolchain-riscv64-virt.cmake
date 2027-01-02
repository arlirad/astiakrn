# Freestanding RISC-V 64-bit port toolchain for the QEMU virt kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-riscv64-virt.cmake
# The x86 target keeps using the host/default toolchain.

set(ASTIA_PORT_ARCH riscv64)
set(ASTIA_TRIPLE riscv64-unknown-elf)
# The toolchain's C library is the lp64d one; the kernel itself stays
# integer-only.
set(ASTIA_CPU_FLAGS
        "-march=rv64imac_zicsr_zifencei_zicntr -mabi=lp64d -mcmodel=medany -msmall-data-limit=0")
set(ASTIA_ENDIAN little)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# The generic kernel graph uses the freestanding subset of the C++ standard
# library (<type_traits>, <concepts>, <coroutine>, <new>).  A cross GCC may
# be installed without target C++ headers, so do not depend on it: borrow the
# host libstdc++ headers header-only (nothing from the library is linked with
# -nostdlib) together with their target config directory.  The freestanding
# shim answers libstdc++'s C-library probes.
astia_port_find_host_cxx_includes()
set(CMAKE_CXX_FLAGS_INIT
        "${CMAKE_CXX_FLAGS_INIT} -nostdinc++ ${ASTIA_PORT_HOST_CXX_INCLUDES} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")
astia_port_expose_host_c_includes()

# The bare-metal driver does not consume every link flag; -Werror turns that
# warning into a failure.
string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT " -Wno-unused-command-line-argument")
