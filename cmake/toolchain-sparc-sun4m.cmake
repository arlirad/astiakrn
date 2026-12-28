# Freestanding SPARC V8 (sun4m) cross toolchain for the QEMU SS-5 kernel
# target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-sparc-sun4m.cmake
#
# Clang compiles and assembles SPARC, but LLD has no SPARC backend, so the
# link step uses GNU ld from a sparc-elf binutils installation.  Point
# ASTIA_SPARC_BINUTILS at that installation's prefix (the directory that
# contains bin/sparc-elf-ld).

set(ASTIA_PORT_ARCH sparc)
set(ASTIA_PORT_TRIPLE sparc-unknown-elf)
# 64-bit atomics lower to libatomic-style calls on 32-bit SPARC; the port
# provides those in src/arch/sparc/atomic.cpp, so the access-size warning is
# expected rather than a mistake.
set(ASTIA_PORT_MACHINE_FLAGS
        "-mcpu=v8 -DASTIA_PAGE_SIZE_OVERRIDE=4096 -Wno-atomic-alignment")
set(ASTIA_PORT_ENDIAN big)
# GNU SPARC selects big-endian by default and rejects -mbig-endian.
set(ASTIA_PORT_ENDIAN_FLAGS "")

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
set(CMAKE_CXX_FLAGS_INIT
        "${CMAKE_CXX_FLAGS_INIT} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")
astia_port_expose_host_c_includes()

# toolchain-port-common requires ld.lld for the architectures it serves and
# initializes the link flags for the Clang driver.  SPARC overrides both: the
# Clang driver is only used for compiling, and GNU ld links the image
# directly, because no LLVM linker implements SPARC.
find_program(ASTIA_SPARC_LD
        NAMES sparc-elf-ld
        HINTS "$ENV{ASTIA_SPARC_BINUTILS}/bin"
        DOC "GNU ld from a sparc-elf binutils installation")
if (NOT ASTIA_SPARC_LD)
    message(FATAL_ERROR
            "toolchain-sparc-sun4m: sparc-elf-ld not found; set "
            "ASTIA_SPARC_BINUTILS to the binutils prefix (for example "
            "/home/tymk/Projects/_prg/tools/sparc-binutils/install-sparc-elf)")
endif ()

set(CMAKE_EXE_LINKER_FLAGS_INIT "")
set(CMAKE_LINKER "${ASTIA_SPARC_LD}")
set(CMAKE_C_LINK_EXECUTABLE
        "<CMAKE_LINKER> <LINK_FLAGS> <OBJECTS> -o <TARGET> <LINK_LIBRARIES>")
set(CMAKE_CXX_LINK_EXECUTABLE
        "<CMAKE_LINKER> <LINK_FLAGS> <OBJECTS> -o <TARGET> <LINK_LIBRARIES>")

# There is no SPARC C++ standard library installation for Clang to find.
# The kernel only uses freestanding headers (<new>, <type_traits>,
# <concepts>, <cstdint>, <cstddef>), so borrow the host libstdc++ headers;
# they are header-only and target independent for that set.  Override
# ASTIA_CXX_STD_INCLUDE on a machine with a different layout.
if (NOT ASTIA_CXX_STD_INCLUDE)
    file(GLOB _astia_cxx_include_candidates LIST_DIRECTORIES true
            "/usr/include/c++/*")
    list(FILTER _astia_cxx_include_candidates EXCLUDE REGEX "/v1$")
    list(SORT _astia_cxx_include_candidates)
    list(REVERSE _astia_cxx_include_candidates)
    list(GET _astia_cxx_include_candidates 0 ASTIA_CXX_STD_INCLUDE)
    get_filename_component(_astia_cxx_version
            "${ASTIA_CXX_STD_INCLUDE}" NAME)
    file(GLOB _astia_cxx_target_candidates LIST_DIRECTORIES true
            "${ASTIA_CXX_STD_INCLUDE}/*-linux-gnu"
            "/usr/include/*/c++/${_astia_cxx_version}")
    if (NOT _astia_cxx_target_candidates)
        message(FATAL_ERROR
                "toolchain-sparc-sun4m: no host C++ target headers found for "
                "${ASTIA_CXX_STD_INCLUDE}")
    endif ()
    list(GET _astia_cxx_target_candidates 0 _astia_cxx_target_include)
    set(ASTIA_CXX_STD_INCLUDE
            "${ASTIA_CXX_STD_INCLUDE};${_astia_cxx_target_include}"
            CACHE STRING "Host C++ freestanding header directories")
endif ()
foreach (_astia_cxx_include IN LISTS ASTIA_CXX_STD_INCLUDE)
    set(CMAKE_CXX_FLAGS_INIT "${CMAKE_CXX_FLAGS_INIT} -isystem ${_astia_cxx_include}")
endforeach ()
