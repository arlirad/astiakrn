// Host fixture for the ppc32 FPR context work (astiakrn#896).
//
// QEMU's ppce500 e500v2 CPU model does not implement the classic FPR facility
// (PPC_FLOAT omitted): any stfd/lfd/mffs/mtfsf faults with HV_EMU, even in
// supervisor mode and with MSR[FP] set.  The moves in context.S therefore
// cannot run here, and a real ppc runtime fixture would only trap.  What this
// fixture proves on the host is the data half:
//   - the context and signal-context layouts are pinned exactly as
//     context.S / generic_support.cpp address them (#877 style),
//   - a value kept in the FPR image survives a simulated context switch,
//     and a switch with MSR[FP] clear moves nothing - the only case e500v2
//     ever runs,
//   - a fork of the image structs keeps the FP tail,
//   - the sigreturn FP guard policy rejects every inconsistent pair.
//
// The QEMU smokes cover the other half: that the guarded path is inert.

#include <astia/arch/signal_context.h>
#include <astia/common.hpp>

#include "context.hpp"
#include "msr.hpp"
#include "signal_image.hpp"
#include "support/test.hpp"

namespace {
    using namespace astia;
    using namespace astia::arch;
    using namespace astia::arch::ppc;

    /// The FPR file as the assembly sees it: 32 doubleword registers plus
    /// FPSCR.
    struct fpr_file {
        u64 fpr[32]{};
        u64 fpscr = 0;
    };

    /// Mirror of the guard in context.S context_switch: save the live file
    /// only when the outgoing context's MSR has MSR[FP], install the incoming
    /// image only when its MSR does.  The assembly additionally enables
    /// MSR[FP] around the incoming loads; that is a hardware detail this
    /// model does not need.
    void switch_fpr_file(context& outgoing, context& incoming, fpr_file& live) {
        if (floating_point_enabled(outgoing.msr)) {
            for (u32 index = 0; index < 32; ++index) {
                outgoing.fpr[index] = live.fpr[index];
            }

            outgoing.fpscr = live.fpscr;
        }

        if (floating_point_enabled(incoming.msr)) {
            for (u32 index = 0; index < 32; ++index) {
                live.fpr[index] = incoming.fpr[index];
            }

            live.fpscr = incoming.fpscr;
        }
    }

    /// The problem-state MSR this port enters user code with: no MSR[FP].
    constexpr u32 user_msr = msr_problem_state | msr_instruction_space | msr_data_space |
                             msr_external_interrupt;

    constexpr u64 kept_value  = 0x1122334455667788ull;
    constexpr u64 other_value = 0x8877665544332211ull;
} // namespace

ASTIA_TEST(ppc_fpr_context_layout_is_pinned) {
    // CONTEXT_* in context.S: 0x68 f0 .. 0x160 f31, 0x168 FPSCR.
    static_assert(sizeof(context) == 368);
    static_assert(alignof(context) == 8);
    static_assert(__builtin_offsetof(context, fpr) == 0x68);
    static_assert(__builtin_offsetof(context, fpr[31]) == 0x160);
    static_assert(__builtin_offsetof(context, fpscr) == 0x168);

    // MSR[FP] is bit 13 from the LSB; MSR[WE] is bit 18 (they were once
    // aliased, which would have made the wait path set FP).
    static_assert(msr_floating_point == 0x00002000u);
    static_assert(msr_wait == 0x00040000u);

    ASTIA_CHECK(sizeof(context) == 0x170);
}

ASTIA_TEST(ppc_fpr_switch_moves_nothing_without_msr_fp) {
    // e500v2: neither side ever has MSR[FP], so the guarded assembly moves no
    // register and the live file stays with the running thread.
    context outgoing{};
    context incoming{};

    outgoing.msr = user_msr;
    incoming.msr = user_msr;

    fpr_file live{};

    live.fpr[7] = kept_value;
    live.fpscr  = 0x9f;

    switch_fpr_file(outgoing, incoming, live);

    ASTIA_CHECK(live.fpr[7] == kept_value);
    ASTIA_CHECK(live.fpscr == 0x9f);
    ASTIA_CHECK(outgoing.fpr[7] == 0);
    ASTIA_CHECK(outgoing.fpscr == 0);
}

ASTIA_TEST(ppc_fpr_value_survives_a_guarded_switch) {
    // FPR-capable hardware (future user allowlist): the file follows the
    // thread out and back, and each side keeps its own value.
    context first{};
    context second{};

    first.msr  = user_msr | msr_floating_point;
    second.msr = user_msr | msr_floating_point;

    fpr_file live{};

    live.fpr[7] = kept_value;
    live.fpscr  = 0x1f;

    switch_fpr_file(first, second, live);

    ASTIA_CHECK(first.fpr[7] == kept_value);
    ASTIA_CHECK(first.fpscr == 0x1f);

    live.fpr[7] = other_value;
    live.fpscr  = 0x2f;

    switch_fpr_file(second, first, live);

    ASTIA_CHECK(second.fpr[7] == other_value);
    ASTIA_CHECK(second.fpscr == 0x2f);
    ASTIA_CHECK(live.fpr[7] == kept_value);
    ASTIA_CHECK(live.fpscr == 0x1f);
}

ASTIA_TEST(ppc_fork_of_the_signal_image_keeps_the_fp_tail) {
    astia_ppc_signal_context_v2_t parent{};

    parent.base.srr1  = user_msr;
    parent.fp.fpr[3]  = kept_value;
    parent.fp.fpscr   = 0x5f;
    parent.fp.version = ASTIA_PPC_SIGNAL_FP_VERSION;

    // fork duplicates the saved image; the child's copy must carry the tail.
    const astia_ppc_signal_context_v2_t child = parent;

    ASTIA_CHECK(child.fp.fpr[3] == kept_value);
    ASTIA_CHECK(child.fp.fpscr == 0x5f);
    ASTIA_CHECK(child.fp.version == ASTIA_PPC_SIGNAL_FP_VERSION);

    // context.S installs the child tail only when the resumed image has
    // MSR[FP].  e500v2 user images never do; an FP-capable image does.
    ASTIA_CHECK(!fp_image_restorable(child.fp.version, child.base.srr1));
    ASTIA_CHECK(
        fp_image_restorable(child.fp.version, child.base.srr1 | msr_floating_point));
}

ASTIA_TEST(ppc_sigreturn_fp_guard_requires_a_consistent_image) {
    // Version 0 with MSR[FP] clear is what every e500v2 context looks like:
    // consistent, but there is nothing to install.
    ASTIA_CHECK(fp_image_consistent(0, user_msr));
    ASTIA_CHECK(!fp_image_restorable(0, user_msr));

    // A tail claiming a live file while the image cannot use one, and the
    // reverse, are both rejected.
    ASTIA_CHECK(!fp_image_consistent(0, user_msr | msr_floating_point));
    ASTIA_CHECK(!fp_image_consistent(ASTIA_PPC_SIGNAL_FP_VERSION, user_msr));
    ASTIA_CHECK(!fp_image_restorable(ASTIA_PPC_SIGNAL_FP_VERSION, user_msr));

    // FPR-capable hardware: the pair agrees and the tail is restorable.
    ASTIA_CHECK(
        fp_image_consistent(ASTIA_PPC_SIGNAL_FP_VERSION, user_msr | msr_floating_point));
    ASTIA_CHECK(
        fp_image_restorable(ASTIA_PPC_SIGNAL_FP_VERSION, user_msr | msr_floating_point));

    // Unknown versions never install, whatever the MSR says.
    ASTIA_CHECK(!fp_image_consistent(2, user_msr | msr_floating_point));
    ASTIA_CHECK(!fp_image_restorable(2, user_msr | msr_floating_point));
    ASTIA_CHECK(!fp_image_consistent(0xffffffffu, user_msr | msr_floating_point));
    ASTIA_CHECK(!fp_image_restorable(0xffffffffu, user_msr | msr_floating_point));
}
