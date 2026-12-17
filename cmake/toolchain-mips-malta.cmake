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
# QEMU's malta machine is big-endian.
set(ASTIA_PORT_ENDIAN big)
set(ASTIA_PORT_ENDIAN_FLAGS "-mbig-endian")
# Clang rejects GCC's `-meb` spelling for MIPS; `-mbig-endian` selects the
# same big-endian ABI.
set(ASTIA_PORT_MACHINE_FLAGS
        "-march=mips32r2 -mabi=32 -mbig-endian -msoft-float -mno-abicalls -G0")
set(ASTIA_PORT_ENDIAN big)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# clang's bare-metal MIPS driver finds no C++ standard library for
# mips-unknown-elf.  The host libstdc++ headers are target-independent for
# the subset the kernel uses (<type_traits>, <concepts>, <coroutine>, <new>),
# so point the compiler at the newest installed one when it exists.  A
# project that ships its own freestanding C++ headers can override this with
# ASTIA_PORT_MIPS_CXX_HEADERS.
file(GLOB _astia_mips_cxx_dirs "/usr/include/c++/*")
list(FILTER _astia_mips_cxx_dirs INCLUDE REGEX "/[0-9]+$")
if (_astia_mips_cxx_dirs AND NOT ASTIA_PORT_MIPS_CXX_HEADERS)
    list(SORT _astia_mips_cxx_dirs COMPARE NATURAL ORDER DESCENDING)
    list(GET _astia_mips_cxx_dirs 0 _astia_mips_cxx_dir)
    file(GLOB _astia_mips_cxx_configs RELATIVE "${_astia_mips_cxx_dir}"
            "${_astia_mips_cxx_dir}/*/bits/c++config.h")
    set(_astia_mips_cxx_headers "${_astia_mips_cxx_dir}")
    foreach (_config IN LISTS _astia_mips_cxx_configs)
        if (NOT _config MATCHES "/32/")
            get_filename_component(_arch_dir "${_astia_mips_cxx_dir}/${_config}" DIRECTORY)
            get_filename_component(_arch_dir "${_arch_dir}" DIRECTORY)
            list(APPEND _astia_mips_cxx_headers "${_arch_dir}")
            break()
        endif ()
    endforeach ()
    set(ASTIA_PORT_MIPS_CXX_HEADERS "${_astia_mips_cxx_headers}" CACHE STRING
            "C++ standard library header directories for the bare MIPS target")
endif ()
foreach (_header_dir IN LISTS ASTIA_PORT_MIPS_CXX_HEADERS)
    string(APPEND CMAKE_CXX_FLAGS_INIT " -isystem ${_header_dir}")
endforeach ()

# MIPS32 has no 64-bit atomic instruction: clang lowers 8-byte atomics to
# libatomic helpers, which the port provides in src/arch/mips/support.cpp.
# The warning about non-lock-free access is expected and not an error here.
string(APPEND CMAKE_CXX_FLAGS_INIT " -Wno-atomic-alignment")

# Clang's mips-unknown-elf driver hands the final link to the host gcc driver,
# which then runs ld.lld with the host default emulation.  Select the MIPS
# emulation and a hash style lld accepts for MIPS explicitly.
set(CMAKE_EXE_LINKER_FLAGS_INIT
        "${CMAKE_EXE_LINKER_FLAGS_INIT} -Wl,-m,elf32btsmip -Wl,--hash-style=sysv")
