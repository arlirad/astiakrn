// Host test for the RISC-V 32-bit signal-context ABI.
//
// The host build selects include/arch/x86_64 first, so this target explicitly
// puts the riscv32 headers first and compiles the shipping
// src/arch/riscv32/signal.cpp and context.cpp against them.  It drives a
// syscall image through capture -> validate -> restore -> trap-frame return,
// then covers the fault-capture and rejection paths.

#include <astia/arch/context.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/user_layout.hpp>

#include "support/test.hpp"

namespace {
    using namespace astia;
    using namespace astia::arch;

    constexpr u32 trap_frame_slots = 36; // x[32] + sepc/sstatus/scause/stval
    constexpr u32 sepc_slot        = 32;
    constexpr u32 sstatus_slot     = 33;

    static_assert(trap_frame_slots * sizeof(u32) == 144);

    constexpr u32 callee_slots[12] = {8, 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
    constexpr u32 temp_slots[7]    = {5, 6, 7, 28, 29, 30, 31};

    constexpr u32 result  = 0x1234;
    constexpr u32 blocked = 0x5a5a;

    const astia_riscv32_signal_context_t& saved_context(const void* storage) {
        return *static_cast<const astia_riscv32_signal_context_t*>(storage);
    }

    // Distinct value per slot so a swapped register shows up as a failure.
    void fill_frame(u32* frame) {
        for (u32 index = 0; index < trap_frame_slots; ++index) {
            frame[index] = 0x1000u + index;
        }
    }
} // namespace

namespace astia::arch {
    // Host stub for the port's variant-I TCB lead (defined in
    // src/arch/riscv32/port.cpp, which drags in the whole port).  The handoff
    // under test is the image plumbing, not the offset arithmetic.
    u64 tls_thread_pointer_offset() {
        return 16;
    }
} // namespace astia::arch

ASTIA_TEST(riscv32_signal_syscall_round_trip) {
    ASTIA_CHECK(signal_context_bytes() == sizeof(astia_riscv32_signal_context_t));
    ASTIA_CHECK(signal_context_bytes() <= max_signal_context_bytes);
    ASTIA_CHECK(offsetof(astia_riscv32_signal_context_t, t0) == 108);
    ASTIA_CHECK(offsetof(astia_riscv32_signal_context_t, blocked) == 136);
    ASTIA_CHECK(sizeof(astia_riscv32_signal_context_t) == 148);

    u32 source[trap_frame_slots]{};

    fill_frame(source);

    source[1]            = 0x00400100u; // ra
    source[2]            = 0x30000000u; // sp
    source[4]            = 0x12345000u; // tp
    source[sepc_slot]    = 0x00400000u; // resume point
    source[sstatus_slot] = 0x20u;       // SPIE, SPP clear (return to U-mode)

    syscall_return image;

    riscv32_syscall_capture(image, source);

    alignas(16) u8 storage[max_signal_context_bytes]{};

    capture_signal_context(storage, image, result, blocked, true);

    const auto& saved = saved_context(storage);

    ASTIA_CHECK(saved.mode == 0u); // ordinary
    ASTIA_CHECK(saved.a0 == result);
    ASTIA_CHECK(saved.a1 == source[11]);
    ASTIA_CHECK(saved.a2 == source[12]);
    ASTIA_CHECK(saved.a3 == source[13]);
    ASTIA_CHECK(saved.a4 == source[14]);
    ASTIA_CHECK(saved.a5 == source[15]);
    ASTIA_CHECK(saved.a6 == source[16]);
    ASTIA_CHECK(saved.a7 == source[17]);
    ASTIA_CHECK(saved.sepc == source[sepc_slot] + 4);
    ASTIA_CHECK(saved.sstatus == source[sstatus_slot]);
    ASTIA_CHECK(saved.sp == source[2]);
    ASTIA_CHECK(saved.ra == source[1]);
    ASTIA_CHECK(saved.tp == source[4]);
    ASTIA_CHECK(saved.blocked == blocked);
    ASTIA_CHECK(saved.flags == 1u); // alt stack, no fault
    ASTIA_CHECK(saved.fault_sepc == 0u);

    const u32 saved_callee[12] = {saved.s0, saved.s1, saved.s2,  saved.s3,
                                  saved.s4, saved.s5, saved.s6,  saved.s7,
                                  saved.s8, saved.s9, saved.s10, saved.s11};

    for (u32 index = 0; index < 12; ++index) {
        ASTIA_CHECK(saved_callee[index] == source[callee_slots[index]]);
    }

    const u32 saved_temp[7] = {saved.t0, saved.t1, saved.t2, saved.t3,
                               saved.t4, saved.t5, saved.t6};

    for (u32 index = 0; index < 7; ++index) {
        ASTIA_CHECK(saved_temp[index] == source[temp_slots[index]]);
    }

    const signal_restore_state state = validate_signal_context(storage);

    ASTIA_CHECK(state.valid);
    ASTIA_CHECK(!state.faults);
    ASTIA_CHECK(state.blocked == blocked);
    ASTIA_CHECK(state.alt_stack);

    const i64 restored_result = image.restore_signal(storage);

    ASTIA_CHECK(restored_result == static_cast<i64>(result));

    u32 restored[trap_frame_slots]{};

    riscv32_syscall_return(image, restored, static_cast<i64>(result));

    ASTIA_CHECK(restored[sepc_slot] == source[sepc_slot] + 4);
    ASTIA_CHECK(restored[sstatus_slot] == source[sstatus_slot]);
    ASTIA_CHECK(restored[2] == source[2]);
    ASTIA_CHECK(restored[1] == source[1]);
    ASTIA_CHECK(restored[4] == source[4]);
    ASTIA_CHECK(restored[10] == result);

    for (u32 index = 1; index < 8; ++index) {
        ASTIA_CHECK(restored[10 + index] == source[10 + index]);
    }

    for (u32 index = 0; index < 12; ++index) {
        ASTIA_CHECK(restored[callee_slots[index]] == source[callee_slots[index]]);
    }

    for (u32 index = 0; index < 7; ++index) {
        ASTIA_CHECK(restored[temp_slots[index]] == source[temp_slots[index]]);
    }
}

ASTIA_TEST(riscv32_syscall_arguments_sign_extend) {
    using astia::arch::sign_extend_argument;

    // Negative 32-bit values must reach 64-bit handlers intact; pointers in
    // the user half (bit 31 clear) are unchanged.
    ASTIA_CHECK(sign_extend_argument(0xffffffffu) == -1);
    ASTIA_CHECK(sign_extend_argument(0x80000000u) == -2147483648ll);
    ASTIA_CHECK(sign_extend_argument(0xfffffffeu) == -2);
    ASTIA_CHECK(sign_extend_argument(0x7fffffffu) == 0x7fffffffl);
    ASTIA_CHECK(sign_extend_argument(0x00400000u) == 0x00400000l);
    ASTIA_CHECK(sign_extend_argument(0u) == 0);
}

ASTIA_TEST(riscv32_signal_fault_capture) {
    interrupt_frame frame{};

    frame.sepc    = 0x00402000u;
    frame.sstatus = 0x20u; // SPP clear
    frame.x[1]    = 0x00400200u;
    frame.x[2]    = 0x30001000u;
    frame.x[4]    = 0xdeadbeefu;
    frame.x[8]    = 0x80000008u;
    frame.x[9]    = 0x80000009u;

    for (u32 index = 0; index < 6; ++index) {
        frame.x[10 + index] = 0xaa00u + index;
    }

    for (u32 index = 0; index < 10; ++index) {
        frame.x[18 + index] = 0xbb00u + index;
    }

    alignas(16) u8 storage[max_signal_context_bytes]{};

    capture_fault_signal_context(storage, frame, blocked, false);

    const auto& saved = saved_context(storage);

    ASTIA_CHECK(saved.mode == 0u);
    ASTIA_CHECK(saved.sepc == frame.sepc);
    ASTIA_CHECK(saved.fault_sepc == frame.sepc);
    ASTIA_CHECK(saved.sstatus == frame.sstatus);
    ASTIA_CHECK(saved.sp == frame.x[2]);
    ASTIA_CHECK(saved.ra == frame.x[1]);
    ASTIA_CHECK(saved.tp == frame.x[4]);
    ASTIA_CHECK(saved.blocked == blocked);
    ASTIA_CHECK(saved.flags == 2u); // fault, no alt stack

    const u32 saved_args[8]    = {saved.a0, saved.a1, saved.a2, saved.a3,
                                  saved.a4, saved.a5, saved.a6, saved.a7};
    const u32 saved_callee[12] = {saved.s0, saved.s1, saved.s2,  saved.s3,
                                  saved.s4, saved.s5, saved.s6,  saved.s7,
                                  saved.s8, saved.s9, saved.s10, saved.s11};

    for (u32 index = 0; index < 8; ++index) {
        ASTIA_CHECK(saved_args[index] == frame.x[10 + index]);
    }

    for (u32 index = 0; index < 12; ++index) {
        ASTIA_CHECK(saved_callee[index] == frame.x[callee_slots[index]]);
    }

    const signal_restore_state state = validate_signal_context(storage);

    ASTIA_CHECK(state.valid);
    ASTIA_CHECK(state.faults);
    ASTIA_CHECK(state.blocked == blocked);
    ASTIA_CHECK(!state.alt_stack);
}

ASTIA_TEST(riscv32_signal_return_to_the_faulting_sepc_is_enforced) {
    // Termination-only is enforced for any fault-delivered signal: a handler
    // that returns without moving sepc is treated as a fault on sigreturn
    // (the handler would otherwise re-execute the faulting instruction), so
    // an unhandled breakpoint terminates the process.
    interrupt_frame frame{};

    frame.sepc    = 0x00403000u;
    frame.sstatus = 0x20u; // SPP clear
    frame.x[2]    = 0x30001000u;

    alignas(16) u8 storage[max_signal_context_bytes]{};

    capture_fault_signal_context(storage, frame, 0u, false);

    ASTIA_CHECK(validate_signal_context(storage).faults);

    // The handler moving the resume point (here: skipping the ebreak) clears
    // the fault verdict.
    constexpr astia::usz sepc_word =
        __builtin_offsetof(astia_riscv32_signal_context_t, sepc) / sizeof(astia::u32);

    reinterpret_cast<astia::u32*>(storage)[sepc_word] = frame.sepc + 4u;

    const signal_restore_state moved = validate_signal_context(storage);

    ASTIA_CHECK(moved.valid);
    ASTIA_CHECK(!moved.faults);
}

ASTIA_TEST(riscv32_signal_validate_rejects_bad_contexts) {
    ASTIA_CHECK(!validate_signal_context(nullptr).valid);

    astia_riscv32_signal_context_t candidate{};

    candidate.sepc    = 0x00400000u;
    candidate.sp      = 0x30000000u;
    candidate.sstatus = 0;

    ASTIA_CHECK(validate_signal_context(&candidate).valid);

    candidate.sepc = 0;

    ASTIA_CHECK(!validate_signal_context(&candidate).valid);

    candidate.sepc = 0x00400000u;
    candidate.sp   = 0;

    ASTIA_CHECK(!validate_signal_context(&candidate).valid);

    // A stack pointer at or above the user address limit is not user memory
    // (the kernel is identity-mapped above it).
    candidate.sp = static_cast<u32>(riscv32::user_layout_policy::address_limit);

    ASTIA_CHECK(!validate_signal_context(&candidate).valid);

    candidate.sp      = 0x30000000u;
    candidate.sstatus = 1u << 8; // SPP set: would return to S-mode

    ASTIA_CHECK(!validate_signal_context(&candidate).valid);

    candidate.sstatus = 0;
    candidate.sepc    = static_cast<u32>(riscv32::user_layout_policy::address_limit);

    ASTIA_CHECK(!validate_signal_context(&candidate).valid);
}

// execve resumes the caller's trap frame without a context switch.  RISC-V
// restores x4 (tp) from that frame, so the new TLS pointer has to travel
// through the syscall return image: storing it in the context alone must not
// silently do nothing.
ASTIA_TEST(riscv32_exec_thread_pointer_reaches_the_resumed_frame) {
    constexpr u32 old_tp       = 0x11110000u;
    constexpr u32 new_tls_base = 0x22220000u;
    constexpr u32 new_tp       = new_tls_base + 16; // variant-I TCB lead

    u32 source[trap_frame_slots]{};

    fill_frame(source);

    source[4] = old_tp;

    syscall_return image;

    riscv32_syscall_capture(image, source);

    context* value = context_create();

    ASTIA_CHECK(value != nullptr);

    context_set_fs_base(value, new_tls_base);

    // The store is context-only: the image the return path applies still
    // carries the interrupted thread pointer.
    ASTIA_CHECK(image.thread_pointer() == old_tp);

    context_activate_fs_base(value, image);

    ASTIA_CHECK(image.thread_pointer() == new_tp);

    u32 resumed[trap_frame_slots]{};

    riscv32_syscall_return(image, resumed, 0x42);

    ASTIA_CHECK(resumed[4] == new_tp);
    ASTIA_CHECK(resumed[10] == 0x42u);
    ASTIA_CHECK(resumed[sepc_slot] == source[sepc_slot] + 4);
    ASTIA_CHECK(resumed[2] == source[2]);
    ASTIA_CHECK(resumed[sstatus_slot] == source[sstatus_slot]);

    context_destroy(value);
}
