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
} // namespace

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

    ASTIA_CHECK(sizeof(ppc::user_image) == syscall_return::bytes);
    ASTIA_CHECK(__builtin_offsetof(astia_ppc_signal_context_t, blocked) ==
                sizeof(ppc::user_image));
}

ASTIA_TEST(ppc_signal_restore_keeps_the_mask_out_of_the_thread_pointer) {
    syscall_return image;

    astia_ppc_signal_context_t saved{};

    saved.mode    = static_cast<u32>(return_mode::sigreturn);
    saved.gpr[0]  = 0x7;
    saved.tp      = 0xaaaa0000u;
    saved.blocked = 0xdeadbeefu;

    ASTIA_CHECK(image.restore_signal(&saved) == 0x7);

    // restore_signal copies exactly the syscall image layout: tp comes from
    // the image word, never from the signal mask that follows it.
    ASTIA_CHECK(image.thread_pointer() == saved.tp);
    ASTIA_CHECK(image.thread_pointer() != saved.blocked);
}
