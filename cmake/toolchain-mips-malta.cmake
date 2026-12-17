# Freestanding MIPS32 (O32, big-endian, soft-float) cross toolchain for the
# QEMU `malta` kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-mips-malta.cmake
#
# QEMU's malta machine is big-endian.  KSEG0 (0x80000000) and KSEG1
# (0xa0000000) are fixed unmapped windows onto physical memory and devices,
# so the kernel enters directly in KSEG0 without any TLB setup.

set(ASTIA_PORT_ARCH mips)
set(ASTIA_PORT_TRIPLE mips-unknown-elf)
# Clang rejects GCC's `-meb` spelling for MIPS; `-mbig-endian` selects the
# same big-endian ABI.
set(ASTIA_PORT_MACHINE_FLAGS
        "-march=mips32r2 -mabi=32 -mbig-endian -msoft-float -mno-abicalls -G0")
set(ASTIA_PORT_ENDIAN big)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# Clang's mips-unknown-elf driver hands the final link to the host gcc driver,
# which then runs ld.lld with the host default emulation.  Select the MIPS
# emulation and a hash style lld accepts for MIPS explicitly.
set(CMAKE_EXE_LINKER_FLAGS_INIT
        "${CMAKE_EXE_LINKER_FLAGS_INIT} -Wl,-m,elf32btsmip -Wl,--hash-style=sysv")
