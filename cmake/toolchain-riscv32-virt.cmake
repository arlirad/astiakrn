# Freestanding RISC-V 32-bit cross toolchain for the QEMU virt kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-riscv32-virt.cmake

set(ASTIA_PORT_ARCH riscv32)
set(ASTIA_PORT_TRIPLE riscv32-unknown-elf)
set(ASTIA_PORT_MACHINE_FLAGS
        "-march=rv32imac_zicsr_zifencei_zicntr -mabi=ilp32 -mcmodel=medany")

# No riscv32 compiler runtime (libgcc / compiler-rt builtins) is installed on
# this host, so the stage must not emit calls to 64-bit division helpers.

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# The bare-metal driver has no target C library headers, and libc++'s C++
# headers need the global C names the kernel itself provides.  The prelude
# also selects libc++'s no-threads configuration, which a freestanding
# single-threaded target requires.
set(CMAKE_CXX_FLAGS_INIT
        "${CMAKE_CXX_FLAGS_INIT} -isystem ${CMAKE_CURRENT_LIST_DIR}/libcxx-riscv32 -include ${CMAKE_CURRENT_LIST_DIR}/riscv32-cxx-prelude.hpp")

# RV32 has no 64-bit atomics in hardware.  The port provides the 8-byte
# __atomic_* runtime with a lock, so clang's "not lock-free" warning is
# expected rather than a defect to fix.
set(CMAKE_CXX_FLAGS_INIT "${CMAKE_CXX_FLAGS_INIT} -Wno-atomic-alignment")

# Flags for the module custom commands, which invoke the compiler driver
# directly instead of going through CMake's flag variables.
set(ASTIA_PORT_MODULE_FLAGS
        "${ASTIA_CPU_FLAGS} -isystem ${CMAKE_CURRENT_LIST_DIR}/libcxx-riscv32 -include ${CMAKE_CURRENT_LIST_DIR}/riscv32-cxx-prelude.hpp -idirafter ${CMAKE_CURRENT_LIST_DIR}/riscv32-libc")
