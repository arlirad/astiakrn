# Shared freestanding Clang/LLD toolchain skeleton for Astia's ports.
#
# A per-architecture wrapper selects the target identity and includes this
# module:
#
#   set(ASTIA_TRIPLE aarch64-unknown-elf)
#   set(ASTIA_CPU_FLAGS "-mno-outline-atomics -mstrict-align")
#   set(ASTIA_ENDIAN little)
#   include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
#
# Inputs (all optional; defaults keep a minimal wrapper working):
#   ASTIA_TRIPLE              Target triple. Default: <arch>-unknown-elf.
#   ASTIA_CPU_FLAGS           Machine/CPU flags for compiler and linker.
#   ASTIA_ENDIAN              little (default) or big.
#   ASTIA_PORT_ENDIAN_FLAGS   Optional compiler flags for selecting
#                             endianness.  Leave unset when the compiler
#                             or target triple already selects it (for
#                             example GNU SPARC rejects -mbig-endian).
#   ASTIA_PORT_ARCH           Port name. Default: first component of the triple.
#   ASTIA_PORT_C_COMPILER     GNU cross compiler override (skips clang/lld).
#   ASTIA_PORT_CXX_COMPILER   Matching C++ driver (derived from the C driver).
#   ASTIA_PORT_RUNTIME_LIBRARY_DIR
#                             Optional directory with compiler runtime helpers
#                             (for example libgcc for 32-bit targets).
#   ASTIA_PORT_HOST_LIBGCC_32BIT
#                             Append the host's `gcc -m32` libgcc directory.
#                             Default: on for i386/i486/i586/i686/x86 triples.
#
# The ASTIA_PORT_TRIPLE/ASTIA_PORT_MACHINE_FLAGS/ASTIA_PORT_ENDIAN spellings
# from the first draft are accepted as aliases.  A wrapper keeps only compiler
# selection, triple, CPU flags and endianness; every other flag is shared.

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# Canonicalize the two spellings of the target identity.  ASTIA_PORT_* wins
# when both are present.
if (NOT ASTIA_PORT_TRIPLE AND ASTIA_TRIPLE)
    set(ASTIA_PORT_TRIPLE "${ASTIA_TRIPLE}")
endif ()
if (NOT ASTIA_PORT_MACHINE_FLAGS AND ASTIA_CPU_FLAGS)
    set(ASTIA_PORT_MACHINE_FLAGS "${ASTIA_CPU_FLAGS}")
endif ()
if (NOT ASTIA_PORT_ENDIAN AND ASTIA_ENDIAN)
    set(ASTIA_PORT_ENDIAN "${ASTIA_ENDIAN}")
endif ()

if (NOT ASTIA_PORT_ARCH)
    if (ASTIA_PORT_TRIPLE)
        string(REGEX MATCH "^[^-]+" ASTIA_PORT_ARCH "${ASTIA_PORT_TRIPLE}")
    elseif (CMAKE_SYSTEM_PROCESSOR)
        set(ASTIA_PORT_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
    else ()
        set(ASTIA_PORT_ARCH unknown)
    endif ()
endif ()

if (NOT ASTIA_PORT_TRIPLE)
    set(ASTIA_PORT_TRIPLE "${ASTIA_PORT_ARCH}-unknown-elf")
endif ()
if (NOT ASTIA_PORT_ENDIAN)
    set(ASTIA_PORT_ENDIAN little)
endif ()
string(TOLOWER "${ASTIA_PORT_ENDIAN}" ASTIA_PORT_ENDIAN)

# Publish the agreed names for consumers (CMake code, linker scripts, docs).
set(ASTIA_TRIPLE "${ASTIA_PORT_TRIPLE}" CACHE STRING "Target triple" FORCE)
set(ASTIA_CPU_FLAGS "${ASTIA_PORT_MACHINE_FLAGS}" CACHE STRING
        "Target/CPU flags" FORCE)
set(ASTIA_ENDIAN "${ASTIA_PORT_ENDIAN}" CACHE STRING "Target endianness" FORCE)

set(CMAKE_SYSTEM_PROCESSOR "${ASTIA_PORT_ARCH}")

# Compiler selection: clang targeting the triple by default, or the GNU cross
# compiler a wrapper provides.
if (ASTIA_PORT_C_COMPILER)
    set(CMAKE_C_COMPILER "${ASTIA_PORT_C_COMPILER}" CACHE FILEPATH "" FORCE)
    set(CMAKE_ASM_COMPILER "${ASTIA_PORT_C_COMPILER}" CACHE FILEPATH "" FORCE)
    if (ASTIA_PORT_CXX_COMPILER)
        set(CMAKE_CXX_COMPILER "${ASTIA_PORT_CXX_COMPILER}"
                CACHE FILEPATH "" FORCE)
    else ()
        get_filename_component(_astia_port_cc_dir
                "${ASTIA_PORT_C_COMPILER}" DIRECTORY)
        get_filename_component(_astia_port_cc_name
                "${ASTIA_PORT_C_COMPILER}" NAME)
        string(REGEX REPLACE "gcc([-0-9.]*)$" "g++\\1"
                _astia_port_cxx_name "${_astia_port_cc_name}")
        if (EXISTS "${_astia_port_cc_dir}/${_astia_port_cxx_name}")
            set(CMAKE_CXX_COMPILER
                    "${_astia_port_cc_dir}/${_astia_port_cxx_name}"
                    CACHE FILEPATH "" FORCE)
        else ()
            set(CMAKE_CXX_COMPILER "${ASTIA_PORT_C_COMPILER}"
                    CACHE FILEPATH "" FORCE)
        endif ()
    endif ()
endif ()

if (NOT CMAKE_C_COMPILER)
    find_program(_astia_port_clang NAMES clang)
    find_program(_astia_port_clangxx NAMES clang++)
    if (NOT _astia_port_clang OR NOT _astia_port_clangxx)
        message(FATAL_ERROR
                "toolchain-port-common: clang/clang++ are required; set "
                "ASTIA_PORT_C_COMPILER to use a GNU cross compiler")
    endif ()
    set(CMAKE_C_COMPILER "${_astia_port_clang}" CACHE FILEPATH "" FORCE)
    set(CMAKE_CXX_COMPILER "${_astia_port_clangxx}" CACHE FILEPATH "" FORCE)
    set(CMAKE_ASM_COMPILER "${_astia_port_clang}" CACHE FILEPATH "" FORCE)
endif ()

if (NOT CMAKE_CXX_COMPILER)
    set(CMAKE_CXX_COMPILER "${CMAKE_C_COMPILER}" CACHE FILEPATH "" FORCE)
endif ()

if (CMAKE_C_COMPILER MATCHES "clang")
    set(_astia_port_clang TRUE)
    # Clang needs the triple explicitly; a GNU cross driver already encodes it.
    set(CMAKE_C_COMPILER_TARGET "${ASTIA_PORT_TRIPLE}")
    set(CMAKE_CXX_COMPILER_TARGET "${ASTIA_PORT_TRIPLE}")
    set(CMAKE_ASM_COMPILER_TARGET "${ASTIA_PORT_TRIPLE}")
    find_program(_astia_port_lld NAMES ld.lld)
    if (_astia_port_lld)
        set(CMAKE_LINKER "${_astia_port_lld}")
    endif ()
else ()
    set(_astia_port_clang FALSE)
endif ()

# Target identity flags, shared by compile and link steps.  CMake reads the
# toolchain file once per enabled language, so apply the flag block once.
if (NOT ASTIA_PORT_TOOLCHAIN_FLAGS_APPLIED)
set(ASTIA_PORT_TOOLCHAIN_FLAGS_APPLIED TRUE)

set(_astia_port_target_flags)
if (_astia_port_clang)
    list(APPEND _astia_port_target_flags "--target=${ASTIA_PORT_TRIPLE}")
endif ()
if (ASTIA_PORT_MACHINE_FLAGS)
    separate_arguments(_astia_port_machine_flags
            NATIVE_COMMAND "${ASTIA_PORT_MACHINE_FLAGS}")
    list(APPEND _astia_port_target_flags ${_astia_port_machine_flags})
endif ()
# Endian metadata is always published, but compiler flags are opt-in: GNU
# SPARC drivers reject the generic -mbig-endian spelling while Clang accepts it.
if (ASTIA_PORT_ENDIAN_FLAGS)
    separate_arguments(_astia_port_endian_flags
            NATIVE_COMMAND "${ASTIA_PORT_ENDIAN_FLAGS}")
    list(APPEND _astia_port_target_flags ${_astia_port_endian_flags})
endif ()
string(JOIN " " _astia_port_target ${_astia_port_target_flags})

string(APPEND CMAKE_C_FLAGS_INIT
        " ${_astia_port_target} -ffreestanding -fno-builtin -fno-pie -fno-pic -fno-stack-protector")
string(APPEND CMAKE_CXX_FLAGS_INIT
        " ${_astia_port_target} -ffreestanding -fno-builtin -fno-pie -fno-pic -fno-stack-protector -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -fno-asynchronous-unwind-tables -fno-unwind-tables")
string(APPEND CMAKE_ASM_FLAGS_INIT
        " ${_astia_port_target} -ffreestanding -fno-pie -fno-pic")

# Freestanding link: no implicit libraries or startup files.  A port that
# needs compiler runtime helpers opts in through ASTIA_PORT_RUNTIME_LIBRARY_DIR.
set(_astia_port_link_flags -nostdlib -static)
if (_astia_port_clang)
    list(APPEND _astia_port_link_flags -fuse-ld=lld)
endif ()
string(JOIN " " _astia_port_link_text ${_astia_port_link_flags})
string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT
        " ${_astia_port_target} ${_astia_port_link_text}")

# 32-bit x86 targets need the host's 32-bit libgcc for 64-bit division helpers.
if (NOT DEFINED ASTIA_PORT_HOST_LIBGCC_32BIT)
    if (ASTIA_PORT_TRIPLE MATCHES "^(i[3-6]86|x86)-")
        set(ASTIA_PORT_HOST_LIBGCC_32BIT ON)
    else ()
        set(ASTIA_PORT_HOST_LIBGCC_32BIT OFF)
    endif ()
endif ()
if (ASTIA_PORT_HOST_LIBGCC_32BIT AND NOT ASTIA_PORT_RUNTIME_LIBRARY_DIR)
    find_program(_astia_port_host_gcc NAMES gcc)
    if (_astia_port_host_gcc)
        execute_process(
                COMMAND "${_astia_port_host_gcc}" -m32 -print-libgcc-file-name
                OUTPUT_VARIABLE _astia_port_host_libgcc
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET)
        if (_astia_port_host_libgcc AND EXISTS "${_astia_port_host_libgcc}")
            get_filename_component(ASTIA_PORT_RUNTIME_LIBRARY_DIR
                    "${_astia_port_host_libgcc}" DIRECTORY)
        endif ()
    endif ()
endif ()

if (ASTIA_PORT_RUNTIME_LIBRARY_DIR)
    string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT
            " -L${ASTIA_PORT_RUNTIME_LIBRARY_DIR}")
endif ()

endif () # ASTIA_PORT_TOOLCHAIN_FLAGS_APPLIED

# Host libstdc++ headers for ports whose target has no C++ standard library.
# The target config directory (bits/c++config.h) is not always inside
# /usr/include/c++/<version>: Debian and Ubuntu keep it under
# /usr/include/<triple>/c++/<version>.  Sets ASTIA_PORT_HOST_CXX_INCLUDES to
# "-isystem <base> -isystem <target>".
function(astia_port_find_host_cxx_includes)
    file(GLOB _astia_host_cxx_versions LIST_DIRECTORIES true "/usr/include/c++/*")
    list(FILTER _astia_host_cxx_versions INCLUDE REGEX "/[0-9]+(\\.[0-9]+)*$")
    list(SORT _astia_host_cxx_versions COMPARE NATURAL ORDER DESCENDING)

    foreach (_astia_host_cxx_version IN LISTS _astia_host_cxx_versions)
        get_filename_component(_astia_host_cxx_number
                "${_astia_host_cxx_version}" NAME)
        if (NOT EXISTS "${_astia_host_cxx_version}/type_traits")
            continue()
        endif ()

        file(GLOB _astia_host_cxx_inside LIST_DIRECTORIES true
                "${_astia_host_cxx_version}/*")
        file(GLOB _astia_host_cxx_triples LIST_DIRECTORIES true
                "/usr/include/*/c++/${_astia_host_cxx_number}")

        foreach (_astia_host_cxx_candidate IN LISTS _astia_host_cxx_inside
                _astia_host_cxx_triples)
            if (EXISTS "${_astia_host_cxx_candidate}/bits/c++config.h")
                set(ASTIA_PORT_HOST_CXX_INCLUDES
                        "-isystem ${_astia_host_cxx_version} -isystem ${_astia_host_cxx_candidate}"
                        PARENT_SCOPE)
                return()
            endif ()
        endforeach ()
    endforeach ()

    message(FATAL_ERROR "No usable host libstdc++ headers found under /usr/include/c++")
endfunction()

# Host C library headers for the freestanding-shim fallback.
#
# The shim answers libstdc++'s C-library probes, but newer host
# libstdc++/glibc also include real C headers ("assert.h", "string.h") that the
# shim does not provide and that a bare-metal target has no C library for.
# Appends the host C includes *after* the shim (and after any target sysroot
# already in the flags): the shim still decides "features.h" and everything it
# does not define falls through to the host.
function(astia_port_expose_host_c_includes)
    # Only newer host C libraries need this: glibc >= 2.44's <assert.h> uses
    # __GLIBC_USE, which the shim cannot provide.  Keeping the host includes
    # out below that keeps 32-bit-target ports from picking the host glibc's
    # multilib headers (gnu/stubs-32.h).
    file(STRINGS /usr/include/features.h _astia_glibc_minor_line
            REGEX "^#define __GLIBC_MINOR__ ")
    if (_astia_glibc_minor_line)
        string(REGEX MATCH "[0-9]+" _astia_glibc_minor "${_astia_glibc_minor_line}")
        if (_astia_glibc_minor LESS 44)
            return()
        endif ()
    endif ()

    execute_process(COMMAND g++ -dumpmachine
            OUTPUT_VARIABLE _astia_host_triple
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
    set(_astia_host_c_includes "")
    if (_astia_host_triple)
        set(_astia_host_c_includes "-isystem /usr/include/${_astia_host_triple}")
    endif ()
    set(CMAKE_CXX_FLAGS_INIT
            "${CMAKE_CXX_FLAGS_INIT} ${_astia_host_c_includes} -isystem /usr/include"
            PARENT_SCOPE)
endfunction()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
