# Shared freestanding Clang/LLD toolchain for the architecture ports.
#
# A per-architecture toolchain file sets the port variables and includes this
# module:
#
#   set(ASTIA_PORT_ARCH armv7)
#   set(ASTIA_PORT_TRIPLE armv7a-none-eabi)
#   set(ASTIA_PORT_MACHINE_FLAGS "-march=armv7-a -marm -mfloat-abi=soft")
#   set(ASTIA_PORT_RUNTIME_LIBRARY_DIR /path/to/libgcc)  # optional
#   include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
#
# The compiler is Clang and the linker LLD.  A port whose code needs compiler
# runtime helpers (64-bit division on 32-bit targets and similar) points
# ASTIA_PORT_RUNTIME_LIBRARY_DIR at the directory holding them; the kernel
# targets link that runtime explicitly because src/CMakeLists.txt clears
# CMake's implicit link libraries.

if (NOT ASTIA_PORT_ARCH)
    message(FATAL_ERROR "toolchain-port-common: ASTIA_PORT_ARCH is not set")
endif ()
if (NOT ASTIA_PORT_TRIPLE)
    message(FATAL_ERROR "toolchain-port-common: ASTIA_PORT_TRIPLE is not set")
endif ()

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR ${ASTIA_PORT_ARCH})
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

find_program(ASTIA_PORT_CLANG NAMES clang)
find_program(ASTIA_PORT_CLANGXX NAMES clang++)
find_program(ASTIA_PORT_LLD NAMES ld.lld)
if (NOT ASTIA_PORT_CLANG OR NOT ASTIA_PORT_CLANGXX OR NOT ASTIA_PORT_LLD)
    message(FATAL_ERROR
            "toolchain-port-common: clang, clang++ and ld.lld are required")
endif ()

set(CMAKE_C_COMPILER "${ASTIA_PORT_CLANG}")
set(CMAKE_CXX_COMPILER "${ASTIA_PORT_CLANGXX}")
set(CMAKE_ASM_COMPILER "${ASTIA_PORT_CLANG}")
set(CMAKE_LINKER "${ASTIA_PORT_LLD}")

set(_astia_port_target
        "--target=${ASTIA_PORT_TRIPLE} ${ASTIA_PORT_MACHINE_FLAGS}")

set(CMAKE_C_FLAGS_INIT
        "${_astia_port_target} -ffreestanding -fno-builtin -fno-pie -fno-pic -fno-stack-protector")
set(CMAKE_CXX_FLAGS_INIT
        "${_astia_port_target} -ffreestanding -fno-builtin -fno-pie -fno-pic -fno-stack-protector -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -fno-asynchronous-unwind-tables -fno-unwind-tables")
set(CMAKE_ASM_FLAGS_INIT
        "${_astia_port_target} -ffreestanding -fno-pie -fno-pic")
set(CMAKE_EXE_LINKER_FLAGS_INIT
        "${_astia_port_target} -fuse-ld=lld -nostdlib -static")

if (ASTIA_PORT_RUNTIME_LIBRARY_DIR)
    set(CMAKE_EXE_LINKER_FLAGS_INIT
            "${CMAKE_EXE_LINKER_FLAGS_INIT} -L${ASTIA_PORT_RUNTIME_LIBRARY_DIR}")
endif ()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
