cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED ASTIA_VERSION)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/AstiaVersion.cmake")
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/AstiaVersion.cmake)
    else()
        include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/AstiaVersion.cmake)
    endif()
endif()

project(astiakernel
        VERSION ${ASTIA_VERSION_major}.${ASTIA_VERSION_minor}.${ASTIA_VERSION_patch}
        DESCRIPTION "Modular kernel (C++20, no exceptions)"
        LANGUAGES C CXX ASM)

# Keep paths rooted at the kernel when it is included by the repository-level
# IDE project.  Direct `cmake -S kernel` builds get the same value.
# The initrd decoders are vendored in this repository; the integration tree
# keeps the historical copy under third_party/ for older checkouts.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vendor/zstd")
    set(ASTIA_VENDOR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vendor")
else()
    set(ASTIA_VENDOR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party")
endif()

set(ASTIA_KERNEL_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}" CACHE INTERNAL
        "Astia kernel source directory")

# CMake modules live in cmake/ inside the kernel checkout; the monorepo keeps
# them one level up, beside kernel/.  Resolve the directory once from a file
# both layouts contain and fail loudly if neither candidate has it.
set(ASTIA_CMAKE_DIR "${ASTIA_KERNEL_SOURCE_DIR}/cmake")
if(NOT EXISTS "${ASTIA_CMAKE_DIR}/initrd_rebuild_guard.cmake")
    set(ASTIA_CMAKE_DIR "${ASTIA_KERNEL_SOURCE_DIR}/../cmake")
endif()
if(NOT EXISTS "${ASTIA_CMAKE_DIR}/initrd_rebuild_guard.cmake")
    message(FATAL_ERROR
            "Astia: initrd_rebuild_guard.cmake not found; looked for "
            "${ASTIA_KERNEL_SOURCE_DIR}/cmake/initrd_rebuild_guard.cmake and "
            "${ASTIA_KERNEL_SOURCE_DIR}/../cmake/initrd_rebuild_guard.cmake")
endif()

# Generated test fixtures live in the tests subdirectory's build tree in both
# layouts: <build>/tests/fixtures standalone, <build>/kernel/tests/fixtures
# when the monorepo includes the kernel as a subproject.
set(ASTIA_TEST_FIXTURES_DIR "${CMAKE_CURRENT_BINARY_DIR}/tests/fixtures" CACHE INTERNAL
        "Astia generated test fixtures directory")

# Global settings
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-exceptions -fno-rtti -Wall -Wextra -pedantic")

# -mgeneral-regs-only: the kernel never uses SSE even though it is
# enabled for userspace (init_gdt_tss sets CR4.OSFXSR so ring-3 code
# may); kernel XMM codegen would have no state management behind it.
# Probing keeps the flag off targets whose compiler does not implement it
# (for example Clang's ARMv7 and MIPS targets).
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag("-mgeneral-regs-only" ASTIA_COMPILER_HAS_GENERAL_REGS_ONLY)
if (ASTIA_COMPILER_HAS_GENERAL_REGS_ONLY AND NOT ARCH STREQUAL "i686")
    # 32-bit x86 keeps x87 available: -mgeneral-regs-only makes clang reject
    # `long double`, which libc++'s <limits>/<cmath> instantiate even in
    # freestanding code.  SSE/MMX stay disabled through the port's own
    # -mno-sse/-mno-mmx flags.
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -mgeneral-regs-only")
endif ()
# operator new returns nullptr when the kernel heap is exhausted (the
# standard one throws instead).  Clang otherwise assumes a successful
# allocation and drops the null check before the array element constructors,
# so a failed `new T[n]` would construct T at address zero and corrupt low
# memory.  Honour the kernel contract.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-assume-sane-operator-new")
endif()

# Host-side unit tests (built with the system toolchain, run via CTest).
option(ASTIA_BUILD_TESTS "Build and register host-side unit tests" OFF)
option(ASTIA_PAGE_MAP_BENCH "Build the x86_64 page-table access benchmark image" OFF)

include(${ASTIA_CMAKE_DIR}/AstiaCTest.cmake)

# CTest only records add_test() calls made after enable_testing() in this
# directory tree, so enable it before the first subtree that registers tests.
if(ASTIA_BUILD_TESTS)
    enable_testing()
endif()

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    add_subdirectory(modules EXCLUDE_FROM_ALL)
    if(ASTIA_BUILD_TESTS)
        add_custom_target(astia_module_tests ALL)
        add_dependencies(astia_module_tests astia_module_test_binaries)
    endif()
endif()
option(ASTIA_EXPERIMENTAL_AARCH64
        "Expose the standalone, compile-only AArch64 bring-up port" OFF)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

include_directories(${ASTIA_VERSION_INCLUDE_DIR})

if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif ()

if (ARCH STREQUAL "mips64" AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_definitions(ASTIA_TASK_DEBUG=1)
endif ()

# The userspace ABI structs (<astia/api/aio.h>) are the 64-bit layout: a
# 32-bit port compiles the kernel against them but publishes no ABI, so it
# skips the width asserts.
# CMAKE_SIZEOF_VOID_P is empty for a freestanding cross toolchain whose
# try-compile cannot link or run the pointer-size probe, while the compiler
# ABI-info variable is still filled in by CMake.
if (CMAKE_SIZEOF_VOID_P EQUAL 4 OR CMAKE_CXX_SIZEOF_DATA_PTR EQUAL 4 OR
    CMAKE_C_SIZEOF_DATA_PTR EQUAL 4)
    set(ASTIA_TARGET_32BIT TRUE)
    add_compile_definitions(ASTIA_API_32BIT)
endif ()

# Architecture selection
set(ARCH "x86_64" CACHE STRING "Target architecture: x86_64, aarch64, armv7, i686, mips, mips64, ppc, ppc64, riscv32, riscv64, sparc, sparc64")
set_property(CACHE ARCH PROPERTY STRINGS x86_64 aarch64 armv7 i686 mips mips64 ppc ppc64 riscv32 riscv64 sparc sparc64)

# Platform/Boot selection (can be overridden)
set(PLATFORM "virt" CACHE STRING "Target platform: virt, pc, e500, pseries, sun4i, sun4m, sun4u")
set_property(CACHE PLATFORM PROPERTY STRINGS virt pc e500 pseries sun4i sun4m sun4u)
set(BOOT "virt" CACHE STRING "Target boot: virt, pc, pseries, sun4i, sun4m, sun4u")
set_property(CACHE BOOT PROPERTY STRINGS virt pc pseries sun4i sun4m sun4u)

if (ARCH STREQUAL "sparc64")
    if (NOT PLATFORM STREQUAL "sun4u" OR NOT BOOT STREQUAL "sun4u")
        message(FATAL_ERROR
                "Unsupported SPARC64 kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
                "the supported SPARC64 target is ARCH=sparc64, PLATFORM=sun4u, BOOT=sun4u")
    endif ()
elseif (ARCH STREQUAL "ppc64")
    if (NOT PLATFORM STREQUAL "pseries" OR NOT BOOT STREQUAL "pseries")
        message(FATAL_ERROR
                "Unsupported ppc64 kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
                "the supported ppc64 target is ARCH=ppc64, PLATFORM=pseries, BOOT=pseries")
    endif ()
elseif (ARCH STREQUAL "armv7")
    if (NOT ((PLATFORM STREQUAL "virt" AND BOOT STREQUAL "virt") OR
             (PLATFORM STREQUAL "sun4i" AND BOOT STREQUAL "sun4i")))
        message(FATAL_ERROR
                "Unsupported ARMv7 kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
                "the supported ARMv7 targets are ARCH=armv7, PLATFORM=virt, BOOT=virt "
                "and ARCH=armv7, PLATFORM=sun4i, BOOT=sun4i")
    endif ()
elseif (ARCH STREQUAL "i686")
    if (NOT PLATFORM STREQUAL "pc" OR NOT BOOT STREQUAL "pc")
        message(FATAL_ERROR
                "Unsupported i686 kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
                "the supported i686 target is ARCH=i686, PLATFORM=pc, BOOT=pc")
    endif ()
elseif (ARCH STREQUAL "ppc")
    if (NOT PLATFORM STREQUAL "e500" OR NOT BOOT STREQUAL "virt")
        message(FATAL_ERROR
                "Unsupported PowerPC kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
                "the supported PowerPC target is ARCH=ppc, PLATFORM=e500, BOOT=virt")
    endif ()
elseif (ARCH STREQUAL "riscv32")
    if (NOT PLATFORM STREQUAL "virt" OR NOT BOOT STREQUAL "virt")
        message(FATAL_ERROR
                "Unsupported RISC-V 32 kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
                "the supported RISC-V 32 target is ARCH=riscv32, PLATFORM=virt, BOOT=virt")
    endif ()
elseif (ARCH STREQUAL "riscv64")
    if (NOT PLATFORM STREQUAL "virt" OR NOT BOOT STREQUAL "virt")
        message(FATAL_ERROR
                "Unsupported RISC-V kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
                "the supported RISC-V target is ARCH=riscv64, PLATFORM=virt, BOOT=virt")
    endif ()
elseif (ARCH STREQUAL "aarch64")
    if (NOT PLATFORM STREQUAL "virt" OR NOT BOOT STREQUAL "virt")
        message(FATAL_ERROR
                "Unsupported AArch64 kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
                "the supported AArch64 target is ARCH=aarch64, PLATFORM=virt, BOOT=virt")
    endif ()
elseif (ARCH STREQUAL "mips")
    if (NOT (PLATFORM STREQUAL "malta" AND BOOT STREQUAL "malta") AND
        NOT (PLATFORM STREQUAL "psp" AND BOOT STREQUAL "psp"))
        message(FATAL_ERROR
                "Unsupported MIPS kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
                "the supported MIPS targets are ARCH=mips with PLATFORM/BOOT malta/malta or psp/psp")
    endif ()
elseif (ARCH STREQUAL "mips64")
    if (NOT PLATFORM STREQUAL "malta" OR NOT BOOT STREQUAL "malta")
        message(FATAL_ERROR
                "Unsupported MIPS64 kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
                "the supported MIPS64 target is ARCH=mips64, PLATFORM=malta, BOOT=malta")
    endif ()
elseif (ARCH STREQUAL "sparc")
    if (NOT PLATFORM STREQUAL "sun4m" OR NOT BOOT STREQUAL "sun4m")
        message(FATAL_ERROR
                "Unsupported SPARC kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
                "the supported SPARC target is ARCH=sparc, PLATFORM=sun4m, BOOT=sun4m")
    endif ()
elseif (NOT ARCH STREQUAL "x86_64" OR NOT BOOT STREQUAL "virt")
    message(FATAL_ERROR
            "Unsupported kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}); "
            "the supported targets are ARCH=x86_64, ARCH=aarch64, ARCH=armv7, ARCH=mips, ARCH=mips64 and ARCH=ppc with their documented PLATFORM/BOOT")
elseif (NOT PLATFORM STREQUAL "virt" AND NOT PLATFORM STREQUAL "pc")
    message(FATAL_ERROR
            "Unsupported x86_64 platform (PLATFORM=${PLATFORM}); use virt or pc")
endif ()

set(ASTIA_LINKER_SCRIPT
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/linker/${BOOT}-${ARCH}.ld"
        CACHE INTERNAL "Linker script selected by the kernel target")
if (NOT EXISTS "${ASTIA_LINKER_SCRIPT}")
    message(FATAL_ERROR
            "No linker script for kernel target (ARCH=${ARCH}, PLATFORM=${PLATFORM}, BOOT=${BOOT}): "
            "${ASTIA_LINKER_SCRIPT}")
endif ()

# The .kernel_symbols reservation is measured, not guessed: the generator
# records 25% headroom over the previous image's symbol table in this linker
# fragment, and the scripts INCLUDE it.  Seed it at configure time so the
# INCLUDE never sees a missing file; a build that grows the table records a
# larger budget and re-links with it on the next run (astiakrn#85).
set(ASTIA_KERNEL_SYMBOLS_DIR "${CMAKE_BINARY_DIR}/generated")
set(ASTIA_KERNEL_SYMBOLS_SIZE
        "${ASTIA_KERNEL_SYMBOLS_DIR}/kernel_symbols_size.ld")
file(MAKE_DIRECTORY "${ASTIA_KERNEL_SYMBOLS_DIR}")
if (NOT EXISTS "${ASTIA_KERNEL_SYMBOLS_SIZE}")
    file(WRITE "${ASTIA_KERNEL_SYMBOLS_SIZE}" "__kernel_symbols_bytes = 1048576;\n")
endif ()

# ARMv7 kernel identity window.  The address-space port shares
# [base, 4 GiB) into every process map, so a platform lowers it to its lowest
# device address (the A10 peripherals start at 0x01c0_0000).  The user layout
# derives its regions from the value; override at configure time with
# -DASTIA_ARMV7_KERNEL_WINDOW_BASE=0x01000000.
if (ARCH STREQUAL "armv7")
    set(ASTIA_ARMV7_KERNEL_WINDOW_BASE "0x08000000" CACHE STRING
            "First address of the ARMv7 kernel identity window")
    # Lowest identity-mapped device address, so the generic MMIO window can
    # stop below it.  0 means no cap: the window runs to kernel_base.
    set(ASTIA_ARMV7_DEVICE_WINDOW_BASE "0" CACHE STRING
            "Lowest identity-mapped ARMv7 device address (0: no cap)")
    # CPUs the port can run.  Normal memory becomes Shareable above one CPU;
    # on a uniprocessor that attribute breaks LDREX/STREX on real silicon.
    set(ASTIA_ARMV7_MAX_CPUS "1" CACHE STRING
            "Maximum CPUs the ARMv7 port runs (shareability policy)")
    add_compile_definitions(
            ASTIA_ARMV7_KERNEL_WINDOW_BASE=${ASTIA_ARMV7_KERNEL_WINDOW_BASE}
            ASTIA_ARMV7_DEVICE_WINDOW_BASE=${ASTIA_ARMV7_DEVICE_WINDOW_BASE}
            ASTIA_ARMV7_MAX_CPUS=${ASTIA_ARMV7_MAX_CPUS})
endif ()

# Generate compile_commands.json for tooling
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Port-selected header overlay.  include/arch/${ARCH}/ comes before include/,
# so a header such as <astia/arch/signal.hpp> resolves to the port's copy
# chosen by the build instead of by the compiler's predefined macros.  Adding
# a port means adding that directory, not editing generic headers.
include_directories(BEFORE ${CMAKE_CURRENT_SOURCE_DIR}/include/arch/${ARCH})

# Modules and helper scripts outside this directory tree still need the port
# overlay on their include path, so publish it as a build-wide variable.
set(ASTIA_ARCH_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include/arch/${ARCH}
        CACHE INTERNAL "Architecture port header overlay")

# Compiler-specific settings
include(cmake/Compilers.cmake)

# Fail at configure time when a port hook is missing (astiakrn#504).
include(cmake/AstiaArchHooks.cmake)

# Include module CMake files
add_subdirectory(src)

# The i686 early-boot stage is self-contained (arch + platform + boot only);
# its composition in src/CMakeLists.txt returns before the generic kernel
# targets, so there is nothing below to configure for it.
if (ARCH STREQUAL "i686")
    return()
endif ()

if (ASTIA_EXPERIMENTAL_AARCH64 AND NOT ARCH STREQUAL "aarch64")
    add_subdirectory(src/arch/aarch64)
endif ()

# Host-side unit tests (opt-in).
if (ASTIA_BUILD_TESTS)
    add_subdirectory(tests)
    astia_report_test_subtree("tests" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
endif ()

# UEFI (UKI) boot stub.  Built independently of the kernel toolchain because
# it is a PE32+ EFI application, not kernel code.
option(ASTIA_BUILD_UKI "Build the standalone UEFI (UKI) boot stub" OFF)
option(ASTIA_LOCK_DIAGNOSTICS "Report spinlocks held longer than a few milliseconds" OFF)
if (ASTIA_LOCK_DIAGNOSTICS)
    add_compile_definitions(ASTIA_LOCK_DIAGNOSTICS)
endif ()
if (ASTIA_BUILD_UKI)
    add_subdirectory(src/boot/efi/uki)
endif ()
