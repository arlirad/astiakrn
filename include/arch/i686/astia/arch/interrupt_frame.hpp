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
} // namespace astia::arch
