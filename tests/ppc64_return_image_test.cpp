// Host unit for the ppc64 return-image policy: the rfid invariant and the
// stricter sigreturn image validation.

#include "msr.hpp"
#include "support/test.hpp"

namespace {
    using namespace astia;

    constexpr u64 user_code  = arch::ppc64::user_layout_policy::image_base + 0x1000;
    constexpr u64 user_sp    = arch::ppc64::user_layout_policy::stack_top - 0x100;
    constexpr u64 kernel_pc  = 0x400000;
    constexpr u64 kernel_msr = 0x1000; // ME only: supervisor state
} // namespace

ASTIA_TEST(ppc64_rfid_requires_problem_state_only_in_user_range) {
    ASTIA_CHECK(arch::ppc64::valid_return_image(user_code, arch::ppc64::user_msr_image));
    ASTIA_CHECK(!arch::ppc64::valid_return_image(kernel_pc, arch::ppc64::user_msr_image));
    ASTIA_CHECK(arch::ppc64::valid_return_image(kernel_pc, kernel_msr));
    ASTIA_CHECK(!arch::ppc64::valid_return_image(user_code, kernel_msr));

    // A non-canonical/high half kernel address is outside the user window.
    ASTIA_CHECK(arch::ppc64::valid_return_image(0xc000000000000000ull, kernel_msr));
    ASTIA_CHECK(!arch::ppc64::valid_return_image(0xc000000000000000ull,
                                                 arch::ppc64::user_msr_image));
}

ASTIA_TEST(ppc64_sigreturn_rejects_a_foreign_msr_or_bad_address) {
    constexpr u64 user_msr = arch::ppc64::user_msr_image;

    ASTIA_CHECK(arch::ppc64::valid_signal_image(user_code, user_msr, user_sp));

    // RI is allowed but not required.
    ASTIA_CHECK(arch::ppc64::valid_signal_image(user_code, user_msr | arch::ppc64::msr_ri,
                                                user_sp));

    // Supervisor state, a bit outside the fixed user allowlist, or a missing
    // mandatory bit must all be refused.
    ASTIA_CHECK(!arch::ppc64::valid_signal_image(
        user_code, user_msr & ~arch::ppc64::msr_pr, user_sp));
    ASTIA_CHECK(
        !arch::ppc64::valid_signal_image(user_code, user_msr | (1ull << 10), user_sp));
    ASTIA_CHECK(!arch::ppc64::valid_signal_image(
        user_code, user_msr & ~arch::ppc64::msr_ee, user_sp));

    // The resumed NIP and SP have to be aligned addresses in the user window.
    ASTIA_CHECK(!arch::ppc64::valid_signal_image(kernel_pc, user_msr, user_sp));
    ASTIA_CHECK(!arch::ppc64::valid_signal_image(user_code + 2, user_msr, user_sp));
    ASTIA_CHECK(!arch::ppc64::valid_signal_image(user_code, user_msr, kernel_pc));
    ASTIA_CHECK(!arch::ppc64::valid_signal_image(user_code, user_msr, user_sp + 8));
}
