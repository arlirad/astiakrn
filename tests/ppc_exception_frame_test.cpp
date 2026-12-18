/*
 * The ppc32 exception frame is shared by C++ and vectors.S, which carries the
 * same offsets as literal constants.  Pin the layout so a field reorder cannot
 * silently desynchronize the assembly frame.
 */
#include <astia/arch/ppc/exception_frame.hpp>

#include "test.hpp"

#include <cstddef>

namespace {
    using astia::arch::ppc::exception_frame;
    using astia::arch::ppc::return_register;
} // namespace

ASTIA_TEST(ppc_exception_frame_layout) {
    ASTIA_CHECK(sizeof(exception_frame) == 96);
    ASTIA_CHECK(alignof(exception_frame) == 4);

    ASTIA_CHECK(offsetof(exception_frame, link) == 0);
    ASTIA_CHECK(offsetof(exception_frame, interrupted_stack) == 8);
    ASTIA_CHECK(offsetof(exception_frame, gpr0) == 12);
    ASTIA_CHECK(offsetof(exception_frame, exception) == 16);
    ASTIA_CHECK(offsetof(exception_frame, cr) == 20);
    ASTIA_CHECK(offsetof(exception_frame, lr) == 24);
    ASTIA_CHECK(offsetof(exception_frame, xer) == 28);
    ASTIA_CHECK(offsetof(exception_frame, gpr2) == 32);
    ASTIA_CHECK(offsetof(exception_frame, gpr3) == 36);
    ASTIA_CHECK(offsetof(exception_frame, gpr4) == 40);
    ASTIA_CHECK(offsetof(exception_frame, gpr5) == 44);
    ASTIA_CHECK(offsetof(exception_frame, gpr6) == 48);
    ASTIA_CHECK(offsetof(exception_frame, gpr7) == 52);
    ASTIA_CHECK(offsetof(exception_frame, gpr8) == 56);
    ASTIA_CHECK(offsetof(exception_frame, gpr9) == 60);
    ASTIA_CHECK(offsetof(exception_frame, gpr10) == 64);
    ASTIA_CHECK(offsetof(exception_frame, gpr11) == 68);
    ASTIA_CHECK(offsetof(exception_frame, gpr12) == 72);
    ASTIA_CHECK(offsetof(exception_frame, srr0) == 76);
    ASTIA_CHECK(offsetof(exception_frame, srr1) == 80);
    ASTIA_CHECK(offsetof(exception_frame, ctr) == 84);
    ASTIA_CHECK(offsetof(exception_frame, gpr13) == 88);
    ASTIA_CHECK(offsetof(exception_frame, return_kind) == 92);
}

ASTIA_TEST(ppc_return_register_values) {
    // Must match RETURN_SRR/RETURN_CSRR/RETURN_MCSRR in src/arch/ppc/vectors.S.
    ASTIA_CHECK(static_cast<astia::u32>(return_register::srr) == 0);
    ASTIA_CHECK(static_cast<astia::u32>(return_register::csrr) == 1);
    ASTIA_CHECK(static_cast<astia::u32>(return_register::mcsrr) == 2);
}
