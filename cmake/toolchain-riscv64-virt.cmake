# Freestanding RISC-V 64-bit port toolchain for the QEMU virt kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-riscv64-virt.cmake
# The x86 target keeps using the host/default toolchain.

set(ASTIA_PORT_ARCH riscv64)
set(ASTIA_TRIPLE riscv64-unknown-elf)
set(ASTIA_CPU_FLAGS
        "-march=rv64imac_zicsr_zifencei_zicntr -mabi=lp64 -mcmodel=medany -msmall-data-limit=0")
set(ASTIA_ENDIAN little)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
