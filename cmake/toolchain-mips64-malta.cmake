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
file(GLOB _astia_cxx_versions "/usr/include/c++/[0-9]*")
if (NOT _astia_cxx_versions)
    message(FATAL_ERROR
            "toolchain-mips64-malta: no libstdc++ headers under /usr/include/c++")
endif ()
list(SORT _astia_cxx_versions COMPARE NATURAL ORDER DESCENDING)
list(GET _astia_cxx_versions 0 _astia_cxx_base)

find_path(ASTIA_PORT_CXX_HEADERS type_traits
        PATHS "${_astia_cxx_base}" NO_DEFAULT_PATH)

set(_astia_cxx_target_headers "")
file(GLOB _astia_cxx_target_dirs "${_astia_cxx_base}/*")
foreach (_astia_cxx_target_dir IN LISTS _astia_cxx_target_dirs)
    if (EXISTS "${_astia_cxx_target_dir}/bits/c++config.h")
        set(_astia_cxx_target_headers "${_astia_cxx_target_dir}")
        break()
    endif ()
endforeach ()

if (NOT ASTIA_PORT_CXX_HEADERS OR NOT _astia_cxx_target_headers)
    message(FATAL_ERROR
            "toolchain-mips64-malta: host libstdc++ headers are incomplete")
endif ()
string(APPEND CMAKE_CXX_FLAGS_INIT
        " -isystem ${ASTIA_PORT_CXX_HEADERS} -isystem ${_astia_cxx_target_headers}")
