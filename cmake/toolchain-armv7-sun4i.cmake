# Freestanding ARMv7-A cross toolchain for the Allwinner A10 (sun4i) target.
#
# The A10 is a little-endian Cortex-A8: the same ARMv7-A base ISA, bare-metal
# sysroot and libgcc discovery as the ARMv7 virt port, so the virt wrapper is
# reused verbatim.  CPU tuning stays at -march=armv7-a; the port only adds
# platform code, not a new instruction set.
#
# Select it on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-armv7-sun4i.cmake
include(${CMAKE_CURRENT_LIST_DIR}/toolchain-armv7-virt.cmake)

# The A10 layout: user space ends where the peripheral window begins
# (0x01000000) and the generic MMIO window stops below the identity-mapped
# device window at 0x01c00000.
set(ASTIA_ARMV7_KERNEL_WINDOW_BASE 0x01000000 CACHE STRING "First address of the ARMv7 kernel identity window" FORCE)
set(ASTIA_ARMV7_DEVICE_WINDOW_BASE 0x01c00000 CACHE STRING "Lowest identity-mapped ARMv7 device address (0: no cap)" FORCE)
