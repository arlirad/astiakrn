// Host test for the ppc32 syscall return image.
//
// ppc's syscall return restores r13 (the thread pointer) from the trap frame,
// not from the live register, so execve's new TLS value has to round-trip
// through the image that the entry applies to the frame.  The signal context
// stores the same image layout followed by its bookkeeping, so a restore must
// never read the blocked-signal mask as the thread pointer.

#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>

#include "support/test.hpp"
#include "user_image.hpp"

namespace {
    using namespace astia;
    using namespace astia::arch;

    /// The r13 save slot of the ppc syscall frame.
    struct fake_frame {
        u32 gpr13 = 0;
    };

    /// Host stand-in for the guarded context.S helper: the FPR moves cannot
    /// run on the host (or on e500v2), so record what restore_signal asked
    /// for and let the test check the tail pointer and guard word.
    const astia_ppc_signal_fp_t* restored_fp   = nullptr;
    uint32_t                     restored_srr1 = 0;
} // namespace

extern "C" void astia_ppc_restore_signal_fp(const astia_ppc_signal_fp_t* fp,
                                            uint32_t                     srr1) {
    restored_fp   = fp;
    restored_srr1 = srr1;
}

ASTIA_TEST(ppc_syscall_image_round_trips_the_thread_pointer) {
    syscall_return image;
    fake_frame     frame{};

    frame.gpr13 = 0x12345678u;

    image.capture_thread_pointer(frame);

    ASTIA_CHECK(image.thread_pointer() == 0x12345678u);

    // exec replaces the pointer; the return path applies it back.
    image.set_thread_pointer(0x9abcdef0u);

    ASTIA_CHECK(image.thread_pointer() == 0x9abcdef0u);

    image.apply_thread_pointer(frame);

    ASTIA_CHECK(frame.gpr13 == 0x9abcdef0u);

    // Rewriting the resume point leaves the pending thread pointer alone.
    image.set_resume_point(0x1000, 0x2000, 0x3000);

    ASTIA_CHECK(image.thread_pointer() == 0x9abcdef0u);
}

ASTIA_TEST(ppc_signal_context_layout_matches_the_syscall_image) {
    // The plain user image mirrors the syscall image word for word, and the C
    // signal context starts with that image before its bookkeeping.
    static_assert(sizeof(ppc::user_image) == syscall_return::bytes);
    static_assert(__builtin_offsetof(ppc::user_image, tp) ==
                  __builtin_offsetof(astia_ppc_signal_context_t, tp));
    static_assert(__builtin_offsetof(ppc::user_image, resume.r0) ==
                  __builtin_offsetof(astia_ppc_signal_context_t, r0));
    static_assert(__builtin_offsetof(ppc::user_image, resume.r2) ==
                  __builtin_offsetof(astia_ppc_signal_context_t, r2));
    static_assert(__builtin_offsetof(ppc::user_image, resume.r9) ==
                  __builtin_offsetof(astia_ppc_signal_context_t, r9));
    static_assert(__builtin_offsetof(ppc::user_image, resume.r10) ==
                  __builtin_offsetof(astia_ppc_signal_context_t, r10));
    static_assert(__builtin_offsetof(ppc::user_image, resume.r11) ==
                  __builtin_offsetof(astia_ppc_signal_context_t, r11));
    static_assert(__builtin_offsetof(ppc::user_image, resume.r12) ==
                  __builtin_offsetof(astia_ppc_signal_context_t, r12));
    static_assert(__builtin_offsetof(ppc::user_image, resume.xer) ==
                  __builtin_offsetof(astia_ppc_signal_context_t, xer));
    static_assert(__builtin_offsetof(ppc::user_image, resume.ctr) ==
                  __builtin_offsetof(astia_ppc_signal_context_t, ctr));

    ASTIA_CHECK(sizeof(ppc::user_image) == syscall_return::bytes);
    ASTIA_CHECK(sizeof(resume_registers) == 8 * sizeof(u32));
    ASTIA_CHECK(__builtin_offsetof(astia_ppc_signal_context_t, blocked) ==
                sizeof(ppc::user_image));
}

ASTIA_TEST(ppc_signal_restore_carries_the_resume_registers) {
    syscall_return image;

    astia_ppc_signal_context_v2_t saved{};

    auto& base = saved.base;

    base.mode    = static_cast<u32>(return_mode::sigreturn);
    base.gpr[0]  = 0x7;
    base.srr1    = 0;
    base.r0      = 0x20;
    base.r2      = 0x7010;
    base.r9      = 0x09090909u;
    base.r10     = 0x10101010u;
    base.r11     = 0x11111111u;
    base.r12     = 0x12121212u;
    base.xer     = 0xe0000000u;
    base.ctr     = 0xc7c7c7c7u;
    base.blocked = 0xdeadbeefu;

    ASTIA_CHECK(image.restore_signal(&saved) == 0x7);

    // The whole syscall image prefix is adopted, not just its GPR window.
    ASTIA_CHECK(image.tls_base() == base.r2);
    ASTIA_CHECK(image.tls_base() != base.blocked);

    // The FP tail is handed to the guarded helper at its real offset, with
    // the image MSR as the guard word.
    ASTIA_CHECK(restored_fp == &saved.fp);
    ASTIA_CHECK(restored_srr1 == base.srr1);
}

ASTIA_TEST(ppc_signal_restore_keeps_the_mask_out_of_the_thread_pointer) {
    syscall_return image;

    astia_ppc_signal_context_v2_t saved{};

    auto& base = saved.base;

    base.mode    = static_cast<u32>(return_mode::sigreturn);
    base.gpr[0]  = 0x7;
    base.tp      = 0xaaaa0000u;
    base.blocked = 0xdeadbeefu;

    ASTIA_CHECK(image.restore_signal(&saved) == 0x7);

    // restore_signal copies exactly the syscall image layout: tp comes from
    // the image word, never from the signal mask that follows it.
    ASTIA_CHECK(image.thread_pointer() == base.tp);
    ASTIA_CHECK(image.thread_pointer() != base.blocked);
}
