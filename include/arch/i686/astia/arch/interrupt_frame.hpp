#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    /// The register/iret image the 32-bit ISR stubs push.  The asm owns the
    /// layout (isr_common in src/arch/i686/irq/isrs.S); this definition is
    /// port-private so generic code only sees an opaque frame handle.
    ///
    /// A privilege-change exception also pushes the interrupted SS:ESP, so
    /// `esp_user`/`ss_user` are only valid when `cs` has RPL 3.
    struct interrupt_frame {
        u32 edi, esi, ebp, esp, ebx, edx, ecx, eax;
        u32 vector, error;
        u32 eip, cs, eflags;
        u32 esp_user, ss_user;
    };

    // The asm owns the layout: isr_common's `pushal` (edi first at the lowest
    // address) then the stub's [vector][error], then the CPU's iret frame
    // (eip, cs, eflags, and the SS:ESP pair only on a ring transition).
    // context_prepare_fork hand-builds the same iret order, so a drift here
    // starts applications at a wrong address.
    static_assert(sizeof(interrupt_frame) == 15 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, edi) == 0);
    static_assert(__builtin_offsetof(interrupt_frame, esi) == 1 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, ebp) == 2 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, esp) == 3 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, ebx) == 4 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, edx) == 5 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, ecx) == 6 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, eax) == 7 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, vector) == 8 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, error) == 9 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, eip) == 10 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, cs) == 11 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, eflags) == 12 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, esp_user) == 13 * sizeof(u32));
    static_assert(__builtin_offsetof(interrupt_frame, ss_user) == 14 * sizeof(u32));
} // namespace astia::arch
