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

# Bare-metal targets have no C library headers of their own, but the host
# libstdc++ headers still pull in glibc's <features.h> through the target
# config.  The freestanding shim satisfies it (see the shim's comment).
set(CMAKE_CXX_FLAGS_INIT
        "${CMAKE_CXX_FLAGS_INIT} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")
astia_port_expose_host_c_includes()

# The toolchain file is read once per enabled language; apply the port-local
# flags only on the first pass so they are not duplicated.
if (NOT ASTIA_RISCV32_LOCAL_FLAGS_APPLIED)
    set(ASTIA_RISCV32_LOCAL_FLAGS_APPLIED TRUE)

    # The bare-metal driver has no target C library headers, and libc++'s C++
    # headers need the global C names the kernel itself provides.  The prelude
    # also selects libc++'s no-threads configuration, which a freestanding
    # single-threaded target requires.  The C headers live after the C++
    # headers so libc++'s own wrappers keep precedence for include_next.
    #
    # RV32 has no 64-bit atomics in hardware.  The port provides the 8-byte
    # __atomic_* runtime with a lock, so clang's "not lock-free" warning is
    # expected rather than a defect to fix.
    set(_astia_riscv32_cxx_flags
            -isystem ${CMAKE_CURRENT_LIST_DIR}/libcxx-riscv32
            -idirafter ${CMAKE_CURRENT_LIST_DIR}/riscv32-libc
            -include ${CMAKE_CURRENT_LIST_DIR}/riscv32-cxx-prelude.hpp
            -Wno-atomic-alignment)

    string(JOIN " " _astia_riscv32_cxx_flag_text ${_astia_riscv32_cxx_flags})

    set(CMAKE_CXX_FLAGS_INIT
            "${CMAKE_CXX_FLAGS_INIT} ${_astia_riscv32_cxx_flag_text}")

    # Flags for the module custom commands, which invoke the compiler driver
    # directly instead of going through CMake's flag variables.
    set(ASTIA_PORT_MODULE_FLAGS
            "--target=${ASTIA_PORT_TRIPLE} ${ASTIA_CPU_FLAGS} ${_astia_riscv32_cxx_flag_text} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")
endif ()

# The bare-metal driver does not consume every flag Compilers.cmake passes to
# the link step; -Werror turns that warning into a failure.
string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT " -Wno-unused-command-line-argument")
