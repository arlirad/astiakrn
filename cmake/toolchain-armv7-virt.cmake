# Freestanding ARMv7-A cross toolchain for the QEMU virt kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-armv7-virt.cmake
# The x86 target keeps using the host/default toolchain.

set(ASTIA_PORT_ARCH armv7)
set(ASTIA_PORT_TRIPLE armv7a-none-eabi)
set(ASTIA_PORT_MACHINE_FLAGS "-march=armv7-a -marm -mfloat-abi=soft")

# 32-bit ARM needs the 64-bit integer helpers (__aeabi_uldivmod and friends)
# from a compiler runtime, and the bare-metal GCC installation provides both
# the C library headers and libstdc++ - Clang does not locate either for this
# triple on its own.
find_program(_astia_armv7_gcc NAMES arm-none-eabi-gcc)
if (_astia_armv7_gcc)
    execute_process(
            COMMAND ${_astia_armv7_gcc} -print-libgcc-file-name
            OUTPUT_VARIABLE _astia_armv7_libgcc
            OUTPUT_STRIP_TRAILING_WHITESPACE)
    get_filename_component(ASTIA_PORT_RUNTIME_LIBRARY_DIR
            "${_astia_armv7_libgcc}" DIRECTORY)

    execute_process(
            COMMAND ${_astia_armv7_gcc} -print-sysroot
            OUTPUT_VARIABLE _astia_armv7_sysroot
            OUTPUT_STRIP_TRAILING_WHITESPACE)
    if (NOT _astia_armv7_sysroot)
        set(_astia_armv7_sysroot "/usr/arm-none-eabi")
    endif ()
endif ()

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# Bare-metal targets have no C library headers of their own, but the host
# libstdc++ headers still pull in glibc's <features.h> through the target
# config.  The freestanding shim satisfies it (see the shim's comment).
set(CMAKE_CXX_FLAGS_INIT
        "${CMAKE_CXX_FLAGS_INIT} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")

# C library headers (assert.h and friends) live in the bare-metal sysroot.
# -isystem keeps them behind the kernel's own include directories.
if (_astia_armv7_sysroot)
    set(CMAKE_C_FLAGS_INIT
            "${CMAKE_C_FLAGS_INIT} -isystem ${_astia_armv7_sysroot}/include")
    set(CMAKE_CXX_FLAGS_INIT
            "${CMAKE_CXX_FLAGS_INIT} -isystem ${_astia_armv7_sysroot}/include")

    # libstdc++ headers, and the target-specific subdirectory that holds
    # bits/c++config.h.  -nostdinc++ keeps the host libc++ out of the search.
    file(GLOB _astia_armv7_cxx_versions "${_astia_armv7_sysroot}/include/c++/*")
    if (_astia_armv7_cxx_versions)
        list(SORT _astia_armv7_cxx_versions)
        list(GET _astia_armv7_cxx_versions -1 _astia_armv7_cxx_include)

        set(_astia_armv7_cxx_target "")
        file(GLOB _astia_armv7_cxx_targets "${_astia_armv7_cxx_include}/*")
        foreach (_candidate IN LISTS _astia_armv7_cxx_targets)
            if (IS_DIRECTORY "${_candidate}")
                get_filename_component(_candidate_name "${_candidate}" NAME)
                if (_candidate_name STREQUAL "arm-none-eabi")
                    set(_astia_armv7_cxx_target "${_candidate}")
                endif ()
            endif ()
        endforeach ()

        set(CMAKE_CXX_FLAGS_INIT
                "${CMAKE_CXX_FLAGS_INIT} -nostdinc++ -isystem ${_astia_armv7_cxx_include} -isystem ${_astia_armv7_cxx_target}")
    endif ()
endif ()

# The bare-metal driver does not consume every flag Compilers.cmake passes to
# the link step; -Werror turns that warning into a failure.
string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT " -Wno-unused-command-line-argument")

# Host C includes go after the bare-metal sysroot (see the helper).
astia_port_expose_host_c_includes()
