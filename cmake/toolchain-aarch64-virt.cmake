# Freestanding AArch64 cross toolchain for the QEMU virt kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-aarch64-virt.cmake
# The x86 target keeps using the host/default toolchain.
#
# The shared freestanding flags, linker defaults and root-path modes live in
# toolchain-port-common.cmake.  This wrapper only selects the compiler and the
# AArch64 target identity.

set(ASTIA_TRIPLE aarch64-unknown-elf)
set(ASTIA_CPU_FLAGS "-mno-outline-atomics -mstrict-align")
set(ASTIA_ENDIAN little)

set(ASTIA_AARCH64_VIRT_C_COMPILER "" CACHE FILEPATH
        "Cross C compiler for the AArch64 virt kernel target")
if (NOT ASTIA_AARCH64_VIRT_C_COMPILER)
    find_program(_astia_aarch64_virt_c_compiler
            NAMES aarch64-linux-gnu-gcc aarch64-none-elf-gcc
            DOC "Cross C compiler for the AArch64 virt kernel target")
    if (NOT _astia_aarch64_virt_c_compiler)
        message(FATAL_ERROR
                "An AArch64 C compiler is required; install gcc-aarch64-linux-gnu "
                "or set ASTIA_AARCH64_VIRT_C_COMPILER")
    endif ()
    set(ASTIA_AARCH64_VIRT_C_COMPILER
            "${_astia_aarch64_virt_c_compiler}"
            CACHE FILEPATH
            "Cross C compiler for the AArch64 virt kernel target"
            FORCE)
endif ()

set(ASTIA_AARCH64_VIRT_CXX_COMPILER "" CACHE FILEPATH
        "Cross C++ compiler for the AArch64 virt kernel target")
if (NOT ASTIA_AARCH64_VIRT_CXX_COMPILER)
    find_program(_astia_aarch64_virt_cxx_compiler
            NAMES aarch64-linux-gnu-g++ aarch64-none-elf-g++
            DOC "Cross C++ compiler for the AArch64 virt kernel target")
    if (NOT _astia_aarch64_virt_cxx_compiler)
        message(FATAL_ERROR
                "An AArch64 C++ compiler is required; install g++-aarch64-linux-gnu "
                "or set ASTIA_AARCH64_VIRT_CXX_COMPILER")
    endif ()
    set(ASTIA_AARCH64_VIRT_CXX_COMPILER
            "${_astia_aarch64_virt_cxx_compiler}"
            CACHE FILEPATH
            "Cross C++ compiler for the AArch64 virt kernel target"
            FORCE)
endif ()

set(ASTIA_PORT_C_COMPILER "${ASTIA_AARCH64_VIRT_C_COMPILER}")
set(ASTIA_PORT_CXX_COMPILER "${ASTIA_AARCH64_VIRT_CXX_COMPILER}")

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
