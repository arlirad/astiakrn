// Host test for the ppc32 syscall return image.
//
// ppc's syscall return restores r13 (the thread pointer) from the trap frame,
// not from the live register, so execve's new TLS value has to round-trip
// through the image that the entry applies to the frame.

#include <astia/arch/syscall_image.hpp>

#include "support/test.hpp"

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
