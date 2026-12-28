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
# whenever an 8-byte atomic is not naturally aligned.  On ILP32 the u64*
# behind atomic_ref has 4-byte alignment by ABI even for alignas(8) objects,
# and the i686 runtime implements the __atomic_* ABI itself (support.cpp);
# docs/32-bit-atomics.md records the alignment audit.
set(ASTIA_CPU_FLAGS "${ASTIA_CPU_FLAGS} -Wno-atomic-alignment")
# Freestanding C library headers (string.h, assert.h, stdlib.h) live after
# libc++'s wrappers on the search path, so libc++'s include_next finds them.
set(ASTIA_CPU_FLAGS "${ASTIA_CPU_FLAGS} -idirafter ${CMAKE_CURRENT_LIST_DIR}/../vendor/compat")
set(ASTIA_ENDIAN little)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

astia_port_find_host_cxx_includes()
set(CMAKE_CXX_FLAGS_INIT
        "${CMAKE_CXX_FLAGS_INIT} -nostdinc++ ${ASTIA_PORT_HOST_CXX_INCLUDES} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")
astia_port_expose_host_c_includes()
