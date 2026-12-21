# Freestanding MIPS64 cross toolchain for the QEMU Malta kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-mips64-malta.cmake
#
# The shared half of the skeleton lives in toolchain-port-common.cmake; this
# file only names the target identity.  QEMU's Malta machine is big-endian,
# and the kernel runs in 64-bit kernel mode with KSEG0/KSEG1 sign-extended
# addresses, so -mabi=64 and -march=mips64 are mandatory.
set(ASTIA_PORT_ARCH mips64)
# The *-elf triple makes this clang delegate linking to the host g++ (which
# then picks the x86_64 linker); the Linux triple invokes ld.lld with
# "-m elf64btsmip" directly.  -nostdlib keeps the image freestanding.
set(ASTIA_PORT_TRIPLE mips64-linux-gnuabi64)
set(ASTIA_PORT_MACHINE_FLAGS
        "-march=mips64 -mabi=64 -mno-abicalls -mno-gpopt -msoft-float")
set(ASTIA_PORT_ENDIAN big)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# There is no MIPS-target libstdc++ on this host (only binutils), but the
# kernel headers use the freestanding parts of the C++ standard library
# (<new>, <type_traits>, <concepts>, <coroutine>).  Use the newest installed
# host libstdc++ headers header-only: nothing from the library is linked
# (-nostdlib), and the templates are compiled for the MIPS target.
astia_port_find_host_cxx_includes()
# The host libstdc++ headers still include glibc <features.h>; with no MIPS C
# library installed on the runner that breaks.  The shim answers libstdc++'s
# C-library probes without pulling in host glibc headers.
string(APPEND CMAKE_CXX_FLAGS_INIT
        " -nostdinc++ ${ASTIA_PORT_HOST_CXX_INCLUDES} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")
astia_port_expose_host_c_includes()
string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT " -Wno-unused-command-line-argument")
