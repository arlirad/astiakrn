#pragma once

#include <astia/common.hpp>

// PPC64 Book3S server exception handling for the pseries bring-up stage.
//
// Unlike Book E, the server ISA has no IVOR registers: interrupts enter a
// classic interrupt vector table at fixed offsets from 0x0 (or 0xC0000000
// when MSR[IP] is set, and relocated when LPCR[AIL] is non-zero).  SLOF runs
// with the real-mode table at 0x0, so the stage installs branches in the
// entries it owns and leaves the firmware's system-call entry untouched for
// hypervisor calls.
namespace astia::arch::ppc64 {
    constexpr u64 interrupt_prefix = 0x0;

    constexpr u64 vector_system_reset        = 0x100;
    constexpr u64 vector_machine_check       = 0x200;
    constexpr u64 vector_data_storage        = 0x300;
    constexpr u64 vector_data_segment        = 0x380;
    constexpr u64 vector_instruction_storage = 0x400;
    constexpr u64 vector_instruction_segment = 0x480;
    constexpr u64 vector_external            = 0x500;
    constexpr u64 vector_alignment           = 0x600;
    constexpr u64 vector_program             = 0x700;
    constexpr u64 vector_fp_unavailable      = 0x800;
    constexpr u64 vector_decrementer         = 0x900;
    constexpr u64 vector_system_call         = 0xc00;

    /// Branch-instruction entries installed in the classic IVT.  The
    /// firmware's system-call entry (0xc00) is deliberately preserved.
    constexpr u32 installed_vector_count = 8;

    struct installed_vector {
        u64         address  = 0;
        const char* name     = "";
        u32         original = 0;
        u32         branch   = 0;
        u32         readback = 0;
    };

    /// State captured by the fatal vector stubs before halting.  The registers
    /// are the Book3S interrupt-time SPRs, not a resumable context.
    struct exception_state {
        u64 vector = 0;
        u64 srr0   = 0;
        u64 srr1   = 0;
        u64 dar    = 0;
        u64 dsisr  = 0;
        u64 msr    = 0;
        u64 lr     = 0;
        u64 sp     = 0;
        /// Saved exception frame (see exception.S), or 0 when the vector
        /// did not keep one.  Slots: 12 r0, 13..22 r3..r12, 23 LR, 24 CTR,
        /// 25 r1, 26 XER, 27 CR, 28 repair, 29 r2, 30 SRR0, 31 SRR1.
        u64 frame  = 0;
    };

    using fatal_reporter = void (*)(const exception_state&);

    /// Install the platform reporter used before the fatal halt.
    void set_fatal_reporter(fatal_reporter reporter);

    /// Overwrite the owned IVT entries with branches to the stage handlers
    /// and flush the modified instructions.  Must run before interrupts are
    /// enabled.
    void install_exception_vectors();

    const installed_vector* exception_vectors();

    /// Fatal exception entry called from the vector stubs with the IVT offset
    /// in r3.  Reports and halts.
    extern "C" [[noreturn]] void fatal_exception(u64 vector, u64 lr, u64 sp, u64 frame);
} // namespace astia::arch::ppc64
