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
