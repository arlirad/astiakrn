// Host test for the RISC-V 64-bit exec thread-pointer handoff.
//
// The host build selects include/arch/x86_64 first, so this target explicitly
// puts the riscv64 headers in front and compiles the shipping
// src/arch/riscv64/context.cpp against them.  execve resumes the caller's trap
// frame without a context switch, and trap.S restores x4 (tp) from that frame:
// the new TLS pointer must therefore travel through the syscall return image,
// not just the thread context.

#include <astia/arch/context.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>

#include "context.hpp"
#include "support/test.hpp"

namespace astia::arch {
    // Host stub for the port's variant-I TCB lead (defined in
    // src/arch/riscv64/port.cpp, which drags in the whole port).  The handoff
    // under test is the image plumbing, not the offset arithmetic.
    u64 tls_thread_pointer_offset() {
        return 16;
    }
} // namespace astia::arch

// The host test validates the copied fork image, not the assembly bootstrap.
extern "C" void astia_riscv64_user_fork_bootstrap() {}

namespace {
    using namespace astia;
    using namespace astia::arch;

    constexpr u32 trap_frame_slots = 70; // GPRs, CSRs, FPRs, fcsr, reserved
    constexpr u32 sepc_slot        = 32;
    constexpr u32 sstatus_slot     = 33;
    constexpr u32 temp_slots[7]    = {5, 6, 7, 28, 29, 30, 31};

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

ASTIA_TEST(riscv64_fork_image_preserves_user_floating_point_state) {
    using namespace astia;
    using namespace astia::arch;

    u64 source[trap_frame_slots]{};

    fill_frame(source);

    source[sstatus_slot] = sstatus_fs_dirty;

    for (u32 index = 0; index < user_fp_register_count; ++index) {
        source[36 + index] = 0xf000000000000000ull + index;
    }

    source[68] = 0xa5;

    syscall_return syscall_image;

    riscv64_syscall_capture(syscall_image, source);

    const user_context caller = caller_image(syscall_image, 0, 0, 0, 0, 0, 0, 0);

    context* child = context_create();

    ASTIA_CHECK(child != nullptr);

    alignas(16) u8 child_stack[1024]{};

    const u64 child_stack_top = reinterpret_cast<u64>(child_stack + sizeof(child_stack));

    ASTIA_CHECK(context_prepare_fork(child, child_stack_top, &caller));

    constexpr usz user_image_words = 58;

    const u64* copied_image =
        reinterpret_cast<const u64*>(child_stack_top - user_image_words * sizeof(u64));

    for (u32 index = 0; index < user_fp_register_count; ++index) {
        ASTIA_CHECK(copied_image[25 + index] == 0xf000000000000000ull + index);
    }

    ASTIA_CHECK(copied_image[57] == 0xa5);

    context_destroy(child);
}

ASTIA_TEST(riscv64_signal_round_trip_preserves_user_floating_point_state) {
    using namespace astia;
    using namespace astia::arch;

    u64 frame[trap_frame_slots]{};

    fill_frame(frame);

    frame[sstatus_slot] = sstatus_fs_dirty;

    for (u32 index = 0; index < user_fp_register_count; ++index) {
        frame[36 + index] = 0x5a00000000000000ull + index;
    }

    frame[68] = 0x85;

    syscall_return image;

    riscv64_syscall_capture(image, frame);

    astia_riscv64_signal_context_t saved{};

    capture_signal_context(&saved, image, 0, 0, false);

    ASTIA_CHECK(saved.f[0] == 0x5a00000000000000ull);
    ASTIA_CHECK(saved.f[31] == 0x5a0000000000001full);
    ASTIA_CHECK(saved.fcsr == 0x85);

    syscall_return resumed;

    ASTIA_CHECK(resumed.restore_signal(&saved) == 0);

    u64 restored[trap_frame_slots]{};

    riscv64_syscall_return(resumed, restored, 0);

    for (u32 index = 0; index < user_fp_register_count; ++index) {
        ASTIA_CHECK(restored[36 + index] == frame[36 + index]);
    }

    ASTIA_CHECK(restored[68] == frame[68]);
    ASTIA_CHECK((restored[sstatus_slot] & sstatus_fs_mask) == sstatus_fs_dirty);
}

ASTIA_TEST(riscv64_signal_round_trip_preserves_caller_saved_temporaries) {
    u64 frame[trap_frame_slots]{};

    fill_frame(frame);

    syscall_return image;

    riscv64_syscall_capture(image, frame);

    astia_riscv64_signal_context_t saved{};

    capture_signal_context(&saved, image, 0, 0, false);

    ASTIA_CHECK(offsetof(astia_riscv64_signal_context_t, t) == 200);
    ASTIA_CHECK(offsetof(astia_riscv64_signal_context_t, f) == 256);
    ASTIA_CHECK(sizeof(astia_riscv64_signal_context_t) == 544);

    for (u32 index = 0; index < 7; ++index) {
        ASTIA_CHECK(saved.t[index] == frame[temp_slots[index]]);
    }

    syscall_return resumed;

    ASTIA_CHECK(resumed.restore_signal(&saved) == 0);

    u64 restored[trap_frame_slots]{};

    riscv64_syscall_return(resumed, restored, 0);

    for (u32 index = 0; index < 7; ++index) {
        ASTIA_CHECK(restored[temp_slots[index]] == frame[temp_slots[index]]);
    }
}
