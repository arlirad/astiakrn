#pragma once

#include <astia/common.hpp>

// Book E (e500) MSR policy.  Pure constants: cpu.hpp adds the instruction
// wrappers, and host tests can include the policy without an assembler.
namespace astia::arch::ppc {
    // MSR bits, numbered from the LSB of the 32-bit register (the e500
    // manual numbers them MSB-first; MSR[PR] there is bit 17, here bit 14).
    inline constexpr u32 msr_recoverable        = 1u << 1;  // RI
    inline constexpr u32 msr_data_space         = 1u << 4;  // DS
    inline constexpr u32 msr_instruction_space  = 1u << 5;  // IS
    inline constexpr u32 msr_debug_interrupt    = 1u << 9;  // DE
    inline constexpr u32 msr_floating_point     = 1u << 13; // FP
    inline constexpr u32 msr_problem_state      = 1u << 14; // PR
    inline constexpr u32 msr_external_interrupt = 1u << 15; // EE
    inline constexpr u32 msr_critical_interrupt = 1u << 17; // CE
    inline constexpr u32 msr_wait               = 1u << 18; // WE

    /// Whether the saved MSR says the FPR file belongs to the context: with
    /// MSR[FP] clear an FP instruction is unavailable, so the file is neither
    /// live nor restorable.  The context switch and the signal/fork helpers
    /// guard every stfd/lfd/mffs/mtfsf on this test.
    constexpr bool floating_point_enabled(u32 msr) {
        return (msr & msr_floating_point) != 0;
    }

    /// Every software-maskable interrupt class.  MSR[EE] alone gates the
    /// external input and the decrementer; a critical input (CE) or debug
    /// interrupt (DE) still arrives with EE clear, so code that must not be
    /// interrupted (the 64-bit atomic fallback's two-word access) closes all
    /// three - the same set the exception vectors mask on entry.
    inline constexpr u32 msr_software_maskable =
        msr_external_interrupt | msr_critical_interrupt | msr_debug_interrupt;

    /// Bits a problem-state image must carry: problem state, both
    /// translation-space selects (the user TLB1 windows are tagged space 1),
    /// external interrupts open (the decrementer preempts user threads), and
    /// RI set (an exception taken with RI clear can checkstop the CPU).
    inline constexpr u32 user_msr_required = msr_recoverable | msr_data_space |
                                             msr_instruction_space | msr_problem_state |
                                             msr_external_interrupt;

    /// Fixed allowlist for an image sigreturn may restore.  This is the
    /// port's user-image policy, deliberately not the live kernel MSR: what a
    /// forged image may carry must not depend on what the kernel happened to
    /// have set when it validated.  RI is allowed because first entry sets
    /// it, even though the e500 does not preserve it across a trap.  A bit
    /// user code legitimately runs with (FP once the port enables it) must be
    /// added here and to user_msr() together.
    inline constexpr u32 user_msr_allowlist = user_msr_required;

    /// Bits the restore path requires: the allowlist minus RI, which is
    /// allowed but not required (a real e500 image reads back without it).
    inline constexpr u32 user_msr_restore_required = user_msr_required & ~msr_recoverable;
} // namespace astia::arch::ppc
