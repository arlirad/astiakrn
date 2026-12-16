#pragma once

#include <astia/common.hpp>

// ARMv7-A interrupt entry frame.  The arch vector stub saves r0-r12, the
// banked lr, the captured user sp/lr, the interrupted pc and cpsr; the generic
// IRQ boundary uses the same image for fault and signal paths.
namespace astia::arch {
    struct interrupt_frame {
        u32 r[13];
        u32 lr;
        u32 usr_sp;
        u32 usr_lr;
        u32 pc;
        u32 cpsr;
    };

    static_assert(sizeof(interrupt_frame) == 0x48);
    static_assert(alignof(interrupt_frame) == 4);
} // namespace astia::arch
