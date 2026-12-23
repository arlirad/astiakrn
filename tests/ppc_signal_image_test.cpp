// Host test for the ppc32 sigreturn image policy.
//
// validate_signal_context() is the gate between a signal context the user
// process owns and an rfi that loads SRR0/SRR1 wholesale.  The pure policy is
// factored into restorable_image() so every accept/reject case is pinned here
// instead of only by the QEMU smoke fixture.

#include "signal_image.hpp"
#include "support/test.hpp"

namespace {
    using namespace astia;
    using namespace astia::arch;
    using namespace astia::arch::ppc;

    // A plausible captured image: user text, a problem-state MSR with both
    // translation spaces selected and interrupts open (the e500 reads a real
    // image back as 0xc030), and a 16-byte aligned user stack.
    constexpr u32 user_srr0 = 0x20000100;
    constexpr u32 user_srr1 = msr_problem_state | msr_instruction_space | msr_data_space |
                              msr_external_interrupt;
    constexpr u32 user_sp = 0x7ff00000;

    constexpr restore_image user_image{user_srr0, user_srr1, user_sp};

    // MSR[IP]: exception prefix, a kernel-only bit.
    constexpr u32 msr_exception_prefix = 1u << 6;

    // Transactional-memory state (MSR[TS0]) is a Book3s field of the 64-bit
    // MSR with no e500 counterpart: the 32-bit image has reserved bits in its
    // place, and none of them may survive the allowlist.
    constexpr u32 msr_ts0 = 1u << 29;
} // namespace

ASTIA_TEST(ppc_sigreturn_accepts_a_user_image) {
    ASTIA_CHECK(restorable_image(user_image));

    // RI is part of the allowlist but not required: first entry sets it,
    // while the e500 does not preserve it across a trap.
    ASTIA_CHECK(restorable_image({user_srr0, user_srr1 | msr_recoverable, user_sp}));
}

ASTIA_TEST(ppc_sigreturn_rejects_supervisor_msr) {
    // PR=0 alone resumes in supervisor state.
    ASTIA_CHECK(!restorable_image({user_srr0, user_srr1 & ~msr_problem_state, user_sp}));

    // Kernel-only bits are outside the fixed allowlist even when every
    // required user bit is present.
    ASTIA_CHECK(
        !restorable_image({user_srr0, user_srr1 | msr_exception_prefix, user_sp}));
    ASTIA_CHECK(!restorable_image({user_srr0, user_srr1 | msr_ts0, user_sp}));

    // An image made of nothing but kernel bits is still refused: the
    // allowlist bounds the set, it does not make PR optional.
    ASTIA_CHECK(!restorable_image({user_srr0, msr_exception_prefix, user_sp}));
}

ASTIA_TEST(ppc_sigreturn_rejects_misaligned_stack) {
    // Word-aligned but not 16-byte aligned: the ppc32 EABI requires 16.
    ASTIA_CHECK(!restorable_image({user_srr0, user_srr1, user_sp + 8}));
    ASTIA_CHECK(!restorable_image({user_srr0, user_srr1, user_sp + 4}));
    ASTIA_CHECK(!restorable_image({user_srr0, user_srr1, user_sp - 15}));

    // One slot lower is still a legal stack pointer.
    ASTIA_CHECK(restorable_image({user_srr0, user_srr1, user_sp - 16}));
}

ASTIA_TEST(ppc_sigreturn_rejects_kernel_addresses) {
    // srr0 and sp must both be inside [image_base, address_limit): the low
    // kernel identity window and CCSR/the top of the address space are out.
    ASTIA_CHECK(!restorable_image({0x01000000, user_srr1, user_sp}));
    ASTIA_CHECK(!restorable_image({user_srr0, user_srr1, 0x01000000}));

    ASTIA_CHECK(
        !restorable_image({user_layout_policy::image_base - 4, user_srr1, user_sp}));
    ASTIA_CHECK(!restorable_image(
        {user_srr0, user_srr1, static_cast<u32>(user_layout_policy::image_base) - 4}));

    ASTIA_CHECK(!restorable_image(
        {static_cast<u32>(user_layout_policy::address_limit), user_srr1, user_sp}));
    ASTIA_CHECK(!restorable_image(
        {user_srr0, user_srr1, static_cast<u32>(user_layout_policy::address_limit)}));

    // The lowest aligned user address is accepted.
    ASTIA_CHECK(restorable_image(
        {static_cast<u32>(user_layout_policy::image_base), user_srr1, user_sp}));
}

ASTIA_TEST(ppc_sigreturn_rejects_misaligned_nip) {
    ASTIA_CHECK(!restorable_image({user_srr0 + 2, user_srr1, user_sp}));
    ASTIA_CHECK(restorable_image({user_srr0 + 4, user_srr1, user_sp}));
}

ASTIA_TEST(ppc_signal_context_fp_extension_is_pinned) {
    // The FP tail is appended after the frozen 39-word image and its three
    // bookkeeping words (#877 style pin table in generic_support.cpp).
    static_assert(sizeof(astia_ppc_signal_context_t) == 168);
    static_assert(sizeof(astia_ppc_signal_fp_t) == 264);
    static_assert(__builtin_offsetof(astia_ppc_signal_fp_t, fpr) == 0);
    static_assert(__builtin_offsetof(astia_ppc_signal_fp_t, fpr[31]) == 248);
    static_assert(__builtin_offsetof(astia_ppc_signal_fp_t, fpscr) == 256);
    static_assert(__builtin_offsetof(astia_ppc_signal_fp_t, version) == 260);
    static_assert(__builtin_offsetof(astia_ppc_signal_context_v2_t, fp) == 168);
    static_assert(sizeof(astia_ppc_signal_context_v2_t) == 432);

    // 39 image words + blocked/flags/fault_srr0: the tail starts exactly
    // after the ABI prefix, so every old offset keeps its meaning.
    static_assert(__builtin_offsetof(astia_ppc_signal_context_v2_t, fp) ==
                  39 * sizeof(uint32_t) + 3 * sizeof(uint32_t));

    ASTIA_CHECK(sizeof(astia_ppc_signal_context_v2_t) == 432);
}

ASTIA_TEST(ppc_sigreturn_fp_guard_rejects_inconsistent_images) {
    // Version 0 with MSR[FP] clear: a context captured without a live FPR
    // file.  It validates the base image but installs no FP state.
    ASTIA_CHECK(fp_image_consistent(0, user_srr1));
    ASTIA_CHECK(!fp_image_restorable(0, user_srr1));

    // A tail and an image that disagree are rejected in both directions.
    ASTIA_CHECK(!fp_image_consistent(0, user_srr1 | msr_floating_point));
    ASTIA_CHECK(!fp_image_consistent(ASTIA_PPC_SIGNAL_FP_VERSION, user_srr1));
    ASTIA_CHECK(!fp_image_restorable(ASTIA_PPC_SIGNAL_FP_VERSION, user_srr1));

    // FPR-capable hardware (future allowlist): both agree and the tail is
    // installed.
    ASTIA_CHECK(
        fp_image_consistent(ASTIA_PPC_SIGNAL_FP_VERSION, user_srr1 | msr_floating_point));
    ASTIA_CHECK(
        fp_image_restorable(ASTIA_PPC_SIGNAL_FP_VERSION, user_srr1 | msr_floating_point));

    // Unknown versions never install.
    ASTIA_CHECK(!fp_image_consistent(2, user_srr1 | msr_floating_point));
    ASTIA_CHECK(!fp_image_restorable(2, user_srr1 | msr_floating_point));
    ASTIA_CHECK(!fp_image_consistent(0xffffffffu, user_srr1 | msr_floating_point));
    ASTIA_CHECK(!fp_image_restorable(0xffffffffu, user_srr1 | msr_floating_point));
}
