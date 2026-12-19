#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    /// Saved ppc64 kernel context.  The layout is shared with context.S:
    ///
    ///   0 r1, 8 r2, 16 r13, 24..168 r14..r31, 168 lr, 176 cr,
    ///   184 fpscr, 192 vscr, 200 vrsave, 208..1231 vsr0..vsr63 (16 bytes each).
    ///
    /// The VSR file covers the FPRs (VSR32..63 doubleword 1), the AltiVec
    /// registers (VSR0..31) and the VSX high halves, so one context carries
    /// every floating-point and vector register a user thread can hold.
    struct context {
        static constexpr u32 saved_gpr_first = 14;
        static constexpr u32 saved_gpr_count = 18;
        static constexpr u32 register_count  = 3 + saved_gpr_count + 2;

        static constexpr usz fpscr_offset = register_count * 8;
        static constexpr usz vscr_offset  = fpscr_offset + 8;
        static constexpr usz vsx_offset   = 208;
        static constexpr usz vsx_slots    = 64;
        static constexpr usz vsx_bytes    = vsx_slots * 16;

        /// Marks a context slot that is currently owned by a thread.  A
        /// destroyed slot carries 0, so a stale pointer cannot be prepared
        /// or destroyed a second time.
        static constexpr u64 live_magic = 0x4153544941505036ull; // "ASTIAPP6"

        u64 registers[register_count]{};
        u64 fpscr{};
        u64 vscr{};
        u64 vrsave{};
        alignas(16) u8 vsx[vsx_slots][16]{};
        bool used  = false;
        u64  magic = 0;
        /// Bumped by every successful claim.  Destroy compares it with the
        /// slot's current value, so a second destroy of the same claim is
        /// rejected even before the slot is recycled.
        u64 generation = 0;
        /// SRR0/SRR1 at the moment this context was switched out.  A context
        /// saved inside an exception handler must resume with ITS rfid state:
        /// the pair lives in SPRs shared by every thread on the CPU.
        u64 srr0 = 0;
        u64 srr1 = 0;
    };

    static_assert(context::fpscr_offset == 184);
    static_assert(context::vscr_offset == 192);
    static_assert(context::vsx_offset == 208);
    static_assert(context::vsx_offset + context::vsx_bytes == 1232);
    static_assert(sizeof(context) == 1280);
    static_assert(alignof(context) == 16);

    // Field-by-field pins against the offsets context.S hard-codes.
    static_assert(__builtin_offsetof(context, registers) == 0);
    static_assert(__builtin_offsetof(context, fpscr) == 184);
    static_assert(__builtin_offsetof(context, vscr) == 192);
    static_assert(__builtin_offsetof(context, vrsave) == 200);
    static_assert(__builtin_offsetof(context, vsx) == 208);
    static_assert(__builtin_offsetof(context, used) == 1232);
    static_assert(__builtin_offsetof(context, magic) == 1240);
    static_assert(__builtin_offsetof(context, generation) == 1248);
    static_assert(__builtin_offsetof(context, srr0) == 1256);
    static_assert(__builtin_offsetof(context, srr1) == 1264);

    extern "C" void astia_ppc64_context_start();
    extern "C" void astia_ppc64_user_bootstrap();
} // namespace astia::arch
