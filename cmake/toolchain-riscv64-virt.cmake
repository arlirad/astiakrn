# Freestanding RISC-V 64-bit cross toolchain for the QEMU virt kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-riscv64-virt.cmake
# The x86 target keeps using the host/default toolchain.

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR riscv64)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(ASTIA_RISCV64_VIRT_C_COMPILER "" CACHE FILEPATH
        "Cross C compiler for the RISC-V 64-bit virt kernel target")
if (NOT ASTIA_RISCV64_VIRT_C_COMPILER)
    find_program(_astia_riscv64_virt_c_compiler
            NAMES riscv64-linux-gnu-gcc riscv64-unknown-elf-gcc riscv64-elf-gcc
            DOC "Cross C compiler for the RISC-V 64-bit virt kernel target")
    if (NOT _astia_riscv64_virt_c_compiler)
        message(FATAL_ERROR
                "A RISC-V 64-bit C compiler is required; install riscv64-linux-gnu-gcc "
                "or set ASTIA_RISCV64_VIRT_C_COMPILER")
    endif ()
    set(ASTIA_RISCV64_VIRT_C_COMPILER
            "${_astia_riscv64_virt_c_compiler}"
            CACHE FILEPATH
            "Cross C compiler for the RISC-V 64-bit virt kernel target"
            FORCE)
endif ()

set(ASTIA_RISCV64_VIRT_CXX_COMPILER "" CACHE FILEPATH
        "Cross C++ compiler for the RISC-V 64-bit virt kernel target")
if (NOT ASTIA_RISCV64_VIRT_CXX_COMPILER)
    find_program(_astia_riscv64_virt_cxx_compiler
            NAMES riscv64-linux-gnu-g++ riscv64-unknown-elf-g++ riscv64-elf-g++
            DOC "Cross C++ compiler for the RISC-V 64-bit virt kernel target")
    if (NOT _astia_riscv64_virt_cxx_compiler)
        message(FATAL_ERROR
                "A RISC-V 64-bit C++ compiler is required; install riscv64-linux-gnu-g++ "
                "or set ASTIA_RISCV64_VIRT_CXX_COMPILER")
    endif ()
    set(ASTIA_RISCV64_VIRT_CXX_COMPILER
            "${_astia_riscv64_virt_cxx_compiler}"
            CACHE FILEPATH
            "Cross C++ compiler for the RISC-V 64-bit virt kernel target"
            FORCE)
endif ()

set(CMAKE_C_COMPILER "${ASTIA_RISCV64_VIRT_C_COMPILER}" CACHE FILEPATH "" FORCE)
set(CMAKE_CXX_COMPILER "${ASTIA_RISCV64_VIRT_CXX_COMPILER}" CACHE FILEPATH "" FORCE)
set(CMAKE_ASM_COMPILER "${ASTIA_RISCV64_VIRT_C_COMPILER}" CACHE FILEPATH "" FORCE)

# Base integer ISA plus atomics, compressed instructions and the CSR/fence
# extensions the privileged code uses.  The kernel does not own floating-point
# state, so the ABI is soft-float (lp64).  medany keeps PC-relative references
# valid at the 0x80200000 load address.
set(_astia_riscv64_machine_flags
        "-march=rv64imac_zicsr_zifencei -mabi=lp64 -mcmodel=medany")

set(CMAKE_C_FLAGS_INIT
        "${_astia_riscv64_machine_flags} -ffreestanding -fno-builtin -fno-pie -fno-pic -fno-stack-protector")
set(CMAKE_CXX_FLAGS_INIT
        "${_astia_riscv64_machine_flags} -ffreestanding -fno-builtin -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-threadsafe-statics -fno-use-cxa-atexit")
set(CMAKE_ASM_FLAGS_INIT "${_astia_riscv64_machine_flags} -ffreestanding -fno-pie -fno-pic")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
