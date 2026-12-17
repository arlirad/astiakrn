# Freestanding i686 (32-bit x86) toolchain for the QEMU `pc` early-boot
# target.  Select it explicitly on the configure line:
#
#   cmake -S kernel -B build/i686-pc -G Ninja \
#     -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-i686-pc.cmake \
#     -DARCH=i686 -DPLATFORM=pc -DBOOT=pc
#
# Clang targets i686-unknown-elf directly (ELF32, little endian); the shared
# skeleton supplies the clang/lld setup and freestanding flags, and picks up
# the host GCC multilib's 32-bit libgcc for 64-bit arithmetic helpers.

set(ASTIA_TRIPLE i686-unknown-elf)
# Protected mode, no FPU/SSE state is owned by the kernel.
set(ASTIA_CPU_FLAGS "-march=i686 -mno-mmx -mno-sse -mno-sse2")
set(ASTIA_ENDIAN little)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
