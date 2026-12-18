// Host test for the RISC-V 64-bit exec thread-pointer handoff.
//
// The host build selects include/arch/x86_64 first, so this target explicitly
// puts the riscv64 headers in front and compiles the shipping
// src/arch/riscv64/context.cpp against them.  execve resumes the caller's trap
// frame without a context switch, and trap.S restores x4 (tp) from that frame:
// the new TLS pointer must therefore travel through the syscall return image,
// not just the thread context.

#include <astia/arch/context.hpp>
#include <astia/arch/syscall_image.hpp>

#include "support/test.hpp"

namespace astia::arch {
    // Host stub for the port's variant-I TCB lead (defined in
    // src/arch/riscv64/port.cpp, which drags in the whole port).  The handoff
    // under test is the image plumbing, not the offset arithmetic.
    u64 tls_thread_pointer_offset() {
        return 16;
    }
} // namespace astia::arch

namespace {
    using namespace astia;
    using namespace astia::arch;

    constexpr u32 trap_frame_slots = 36; // x[32] + sepc/sstatus/scause/stval
    constexpr u32 sepc_slot        = 32;
    constexpr u32 sstatus_slot     = 33;

    void fill_frame(u64* frame) {
        for (u32 index = 0; index < trap_frame_slots; ++index) {
            frame[index] = 0x1000u + index;
        }
    }
} // namespace

ASTIA_TEST(riscv64_exec_thread_pointer_reaches_the_resumed_frame) {
    constexpr u64 old_tp       = 0x11110000u;
    constexpr u64 new_tls_base = 0x22220000u;
    constexpr u64 new_tp       = new_tls_base + 16; // variant-I TCB lead

    u64 source[trap_frame_slots]{};

    fill_frame(source);

    source[4] = old_tp;

    syscall_return image;

    riscv64_syscall_capture(image, source);

    context* value = context_create();

    ASTIA_CHECK(value != nullptr);

    context_set_fs_base(value, new_tls_base);

    // The store is context-only: the image the return path applies still
    // carries the interrupted thread pointer.
    ASTIA_CHECK(image.thread_pointer() == old_tp);

    context_activate_fs_base(value, image);

    ASTIA_CHECK(image.thread_pointer() == new_tp);

    u64 resumed[trap_frame_slots]{};

    riscv64_syscall_return(image, resumed, 0x42);

    ASTIA_CHECK(resumed[4] == new_tp);
    ASTIA_CHECK(resumed[10] == 0x42u);
    ASTIA_CHECK(resumed[sepc_slot] == source[sepc_slot] + 4);
    ASTIA_CHECK(resumed[2] == source[2]);
    ASTIA_CHECK(resumed[sstatus_slot] == source[sstatus_slot]);

    context_destroy(value);
}
