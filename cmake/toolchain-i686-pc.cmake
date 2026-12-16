# Freestanding i686 (32-bit x86) toolchain for the QEMU `pc` early-boot
# target.  Select it explicitly on the configure line:
#
#   cmake -S kernel -B build/i686-pc -G Ninja \
#     -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-i686-pc.cmake \
#     -DARCH=i686 -DPLATFORM=pc -DBOOT=pc
#
# Clang targets i686-unknown-elf directly (ELF32, little endian); the shared
# file supplies the clang/lld setup and freestanding flags.

set(ASTIA_PORT_ARCH i686)
set(ASTIA_PORT_TRIPLE i686-unknown-elf)
# Protected mode, no FPU/SSE state is owned by the kernel.
set(ASTIA_PORT_MACHINE_FLAGS "-march=i686 -mno-mmx -mno-sse -mno-sse2")

# 32-bit libgcc from the host GCC multilib is the compiler runtime for the
# 64-bit arithmetic helpers i386 code needs (__udivdi3, ...).  Clang's
# bare-metal search path does not include it, so point the shared toolchain
# at the directory the host gcc reports.
find_program(_astia_i686_host_gcc NAMES gcc)
if (_astia_i686_host_gcc)
    execute_process(
            COMMAND ${_astia_i686_host_gcc} -m32 -print-libgcc-file-name
            OUTPUT_VARIABLE _astia_i686_libgcc
            OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE _astia_i686_libgcc_result
            ERROR_QUIET)
    if (_astia_i686_libgcc_result EQUAL 0 AND EXISTS "${_astia_i686_libgcc}")
        get_filename_component(ASTIA_PORT_RUNTIME_LIBRARY_DIR
                "${_astia_i686_libgcc}" DIRECTORY)
    endif ()
endif ()

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
