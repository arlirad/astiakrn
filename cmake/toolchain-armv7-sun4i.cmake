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
