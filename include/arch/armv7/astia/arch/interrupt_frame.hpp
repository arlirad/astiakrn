#pragma once

#include <astia/common.hpp>

// ARMv7-A interrupt entry frame.  The arch vector stub saves r0-r12, the
// banked lr, the interrupted pc and cpsr; the generic IRQ boundary uses the
// same image for fault and signal paths.  The banked user sp/lr are not part
// of it - they are read or written through SYS mode when needed.
namespace astia::arch {
    struct interrupt_frame {
        u32 r[13];
        u32 lr;
        u32 pc;
        u32 cpsr;
    };

    static_assert(sizeof(interrupt_frame) == 0x40);
    static_assert(alignof(interrupt_frame) == 4);
} // namespace astia::arch
