# Freestanding SPARC64 cross toolchain for the QEMU sun4u (OpenBIOS) target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-sparc64-sun4u.cmake
#
# Clang supplies the SPARC V9 compiler and integrated assembler.  LLD has no
# SPARC backend, so GNU ld from a sparc64-linux-gnu binutils build replaces the
# shared port toolchain's LLD default.

set(ASTIA_PORT_ARCH sparc64)
set(ASTIA_PORT_TRIPLE sparcv9-linux-gnu)
set(ASTIA_PORT_MACHINE_FLAGS "-mcpu=ultrasparc")
set(ASTIA_PORT_ENDIAN big)
# GNU SPARC selects big-endian by default and rejects -mbig-endian.
set(ASTIA_PORT_ENDIAN_FLAGS "")

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# sun4u's MMU uses 8 KiB pages; the generic default is 4 KiB.
set(CMAKE_C_FLAGS_INIT "${CMAKE_C_FLAGS_INIT} -DASTIA_PAGE_SIZE_OVERRIDE=8192")
set(CMAKE_CXX_FLAGS_INIT "${CMAKE_CXX_FLAGS_INIT} -DASTIA_PAGE_SIZE_OVERRIDE=8192")
set(CMAKE_ASM_FLAGS_INIT "${CMAKE_ASM_FLAGS_INIT} -DASTIA_PAGE_SIZE_OVERRIDE=8192")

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

# The compiler driver still performs the link; point it at GNU ld and keep the
# freestanding flags the shared file installed.
string(REPLACE "-fuse-ld=lld" "--ld-path=${_astia_sparc64_ld}"
        CMAKE_EXE_LINKER_FLAGS_INIT "${CMAKE_EXE_LINKER_FLAGS_INIT}")
