# Freestanding ppc64 (64-bit big-endian PowerPC) pseries cross toolchain.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-ppc64-pseries.cmake
#
# There is no GNU PPC cross compiler requirement: the shared port toolchain
# uses clang with the powerpc64 target triple and ld.lld.  QEMU pseries boots
# big-endian ELF64 images.
#
# This file owns only the ppc64 target values; the shared skeleton owns the
# compiler/link flags.

set(ASTIA_PORT_ARCH ppc64)
set(ASTIA_TRIPLE powerpc64-unknown-linux-gnu)
# -mabi=elfv2 keeps function symbols direct (no ELFv1 .opd descriptors), so
# the assembly entry can branch to C++ code without a TOC-carrying descriptor.
# The pseries hash MMU uses the 4 KiB base page size.  common.hpp now has a
# __powerpc__ default, but the ppc64 hash-map page is kept explicit so it cannot
# silently inherit another PowerPC port's geometry.
set(ASTIA_CPU_FLAGS "-mcpu=power8 -mabi=elfv2 -DASTIA_PAGE_SIZE_OVERRIDE=4096")
set(ASTIA_PORT_ENDIAN big)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# The generic kernel graph uses header-only C++ standard library pieces
# (<type_traits>, <concepts>, <coroutine>, <new>).  There is no ppc64 sysroot
# on the host, so point at the host libstdc++ headers and its target config
# directory.  The ppc64 C library overlays under include/arch/ppc64 keep host
# glibc headers out of the way.
#
# The host GCC version is not fixed, so discover the newest libstdc++ tree
# instead of hardcoding it: a hardcoded /usr/include/c++/16 only works on
# hosts that happen to ship GCC 16.
set(_astia_host_cxx_root "")
file(GLOB _astia_host_cxx_candidates LIST_DIRECTORIES true "/usr/include/c++/*")
foreach (_dir IN LISTS _astia_host_cxx_candidates)
    get_filename_component(_name "${_dir}" NAME)
    if (_name MATCHES "^[0-9]+$")
        if (_astia_host_cxx_root STREQUAL "" OR _name GREATER _astia_host_cxx_best)
            set(_astia_host_cxx_root "${_dir}")
            set(_astia_host_cxx_best "${_name}")
        endif ()
    endif ()
endforeach ()
if (_astia_host_cxx_root STREQUAL "")
    message(FATAL_ERROR "No host libstdc++ headers found under /usr/include/c++")
endif ()
set(_astia_host_cxx_includes "-isystem ${_astia_host_cxx_root}")
file(GLOB _astia_host_cxx_arch_dirs LIST_DIRECTORIES true
        "${_astia_host_cxx_root}/*")
foreach (_dir IN LISTS _astia_host_cxx_arch_dirs)
    get_filename_component(_name "${_dir}" NAME)
    if (_name MATCHES "-")
        string(APPEND _astia_host_cxx_includes " -isystem ${_dir}")
    endif ()
endforeach ()
set(CMAKE_CXX_FLAGS_INIT
        "${CMAKE_CXX_FLAGS_INIT} -nostdinc++ ${_astia_host_cxx_includes} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")
