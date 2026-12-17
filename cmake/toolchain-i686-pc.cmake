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
# 32-bit x86 has no 64-bit atomic instruction outside cmpxchg8b: clang warns
# whenever an 8-byte atomic is not naturally aligned.  The kernel's atomics
# are the port's responsibility, not a compile error.
set(ASTIA_CPU_FLAGS "${ASTIA_CPU_FLAGS} -Wno-atomic-alignment")
# Freestanding C library headers (string.h, assert.h, stdlib.h) live after
# libc++'s wrappers on the search path, so libc++'s include_next finds them.
set(ASTIA_CPU_FLAGS "${ASTIA_CPU_FLAGS} -idirafter ${CMAKE_CURRENT_LIST_DIR}/../vendor/compat")
# The userspace ABI structs (<astia/api/aio.h>) are the 64-bit layout: a
# 32-bit port compiles the kernel against them but publishes no ABI, so it
# skips the width asserts.  The CMakeLists fallback keys on
# CMAKE_SIZEOF_VOID_P, which a freestanding static try-compile never sets.
set(ASTIA_CPU_FLAGS "${ASTIA_CPU_FLAGS} -DASTIA_API_32BIT")
set(ASTIA_ENDIAN little)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
