# Freestanding SPARC64 cross toolchain for the QEMU sun4u (OpenBIOS) target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-sparc64-sun4u.cmake
#
# Clang supplies the SPARC V9 compiler. GNU as and ld from a
# sparc64-linux-gnu binutils build handle assembly and linking because the
# integrated assembler rejects a sun4u special-register operand and LLD has no
# SPARC backend.

set(ASTIA_PORT_ARCH sparc64)
set(ASTIA_PORT_TRIPLE sparcv9-linux-gnu)
set(ASTIA_PORT_MACHINE_FLAGS
        "-m64 -mcpu=ultrasparc -DASTIA_PAGE_SIZE_OVERRIDE=8192")
set(ASTIA_PORT_ENDIAN big)
# GNU SPARC selects big-endian by default and rejects -mbig-endian.
set(ASTIA_PORT_ENDIAN_FLAGS "")

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# LLVM's SPARC assembler rejects the sun4u %clear_softint register operand.
# Use GNU as for assembly while keeping Clang for C and C++ compilation.
string(APPEND CMAKE_ASM_FLAGS_INIT " -fno-integrated-as -Wa,-Av9b")

# The kernel uses a small freestanding subset of the C++ standard library
# (<type_traits>, <concepts>, <coroutine>, <cstddef>, <new>).  There is no
# sparcv9 libstdc++, so use the host's libc++ headers: that subset is
# architecture-independent and nothing from libc++ is linked.
set(ASTIA_SPARC64_LIBCXX_INCLUDE "/usr/include/c++/v1" CACHE PATH
        "libc++ header directory used for the freestanding C++ subset")
if (NOT EXISTS "${ASTIA_SPARC64_LIBCXX_INCLUDE}/type_traits")
    message(FATAL_ERROR
            "libc++ headers not found in ${ASTIA_SPARC64_LIBCXX_INCLUDE}; "
            "set ASTIA_SPARC64_LIBCXX_INCLUDE")
endif ()
string(APPEND CMAKE_CXX_FLAGS_INIT
        " -nostdinc++ -isystem ${ASTIA_SPARC64_LIBCXX_INCLUDE}")

# No sparc64 C library headers exist, so the freestanding shims the vendored
# decoders already use also stand in for the C headers libc++ wraps.
get_filename_component(_astia_sparc64_compat
        "${CMAKE_CURRENT_LIST_DIR}/../vendor/compat" ABSOLUTE)
string(APPEND CMAKE_C_FLAGS_INIT " -isystem ${_astia_sparc64_compat}")
string(APPEND CMAKE_CXX_FLAGS_INIT " -isystem ${_astia_sparc64_compat}")

# Module custom commands do not inherit CMAKE_*_FLAGS_INIT: publish the
# sparc64 C++ header identity in the variable the module rules also read.
set(ASTIA_PORT_MODULE_FLAGS
        "-nostdinc++ -isystem ${ASTIA_SPARC64_LIBCXX_INCLUDE} -isystem ${_astia_sparc64_compat}")

set(ASTIA_SPARC64_BINUTILS "" CACHE PATH
        "sparc64-linux-gnu binutils prefix (GNU ld is required)")

if (NOT ASTIA_SPARC64_BINUTILS)
    find_program(_astia_sparc64_ld
            NAMES sparc64-linux-gnu-ld
            HINTS
                /home/tymk/Projects/_prg/tools/sparc-binutils/install-sparc64-linux-gnu/bin
            DOC "GNU ld for SPARC64")
    if (NOT _astia_sparc64_ld)
        message(FATAL_ERROR
                "A SPARC64 GNU ld is required (LLD has no SPARC backend); "
                "install sparc64-linux-gnu binutils or set ASTIA_SPARC64_BINUTILS")
    endif ()
    get_filename_component(_astia_sparc64_bin "${_astia_sparc64_ld}" DIRECTORY)
    get_filename_component(ASTIA_SPARC64_BINUTILS "${_astia_sparc64_bin}" DIRECTORY)
endif ()

set(_astia_sparc64_ld "${ASTIA_SPARC64_BINUTILS}/bin/sparc64-linux-gnu-ld")

foreach (_tool ld as ar nm objcopy objdump ranlib readelf)
    find_program(_astia_sparc64_${_tool}
            NAMES sparc64-linux-gnu-${_tool}
            HINTS "${ASTIA_SPARC64_BINUTILS}/bin"
            NO_DEFAULT_PATH)
    if (NOT _astia_sparc64_${_tool})
        message(FATAL_ERROR
                "sparc64-linux-gnu-${_tool} not found in ${ASTIA_SPARC64_BINUTILS}/bin")
    endif ()
endforeach ()

set(CMAKE_LINKER "${_astia_sparc64_ld}")
set(CMAKE_AR "${_astia_sparc64_ar}")
set(CMAKE_RANLIB "${_astia_sparc64_ranlib}")
set(CMAKE_NM "${_astia_sparc64_nm}")
set(CMAKE_OBJCOPY "${_astia_sparc64_objcopy}")
set(CMAKE_OBJDUMP "${_astia_sparc64_objdump}")
set(CMAKE_READELF "${_astia_sparc64_readelf}")

# The compiler runtime helpers (__clzdi2, __multi3, ...) come from the
# sparc64-elf GCC's libgcc: LLVM's compiler-rt has no SPARC backend.  Only the
# helper library is linked, never GCC's startup or C library.
set(ASTIA_SPARC64_LIBGCC "" CACHE FILEPATH
        "sparc64 libgcc.a providing the compiler runtime helpers")
if (NOT ASTIA_SPARC64_LIBGCC)
    file(GLOB _astia_sparc64_libgcc_candidates
            "/home/tymk/Projects/_prg/tools/cross/sparc64-elf/install/lib/gcc/sparc64-elf/*/libgcc.a")
    if (_astia_sparc64_libgcc_candidates)
        list(SORT _astia_sparc64_libgcc_candidates)
        list(GET _astia_sparc64_libgcc_candidates -1 ASTIA_SPARC64_LIBGCC)
    endif ()
endif ()
if (ASTIA_SPARC64_LIBGCC)
    get_filename_component(ASTIA_PORT_RUNTIME_LIBRARY_DIR
            "${ASTIA_SPARC64_LIBGCC}" DIRECTORY)
    # The shared toolchain file already ran, so add the search path here.
    string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT
            " -L${ASTIA_PORT_RUNTIME_LIBRARY_DIR}")
endif ()

# The compiler driver still performs the link; point it at GNU ld and keep the
# freestanding flags the shared file installed.
string(REPLACE "-fuse-ld=lld" "--ld-path=${_astia_sparc64_ld}"
        CMAKE_EXE_LINKER_FLAGS_INIT "${CMAKE_EXE_LINKER_FLAGS_INIT}")
