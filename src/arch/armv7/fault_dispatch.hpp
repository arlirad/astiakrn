#pragma once

#include <astia/arch/exception_frame.hpp>
#include <astia/common.hpp>

namespace astia::arch {
    /// Offer a user data abort to the process layer so it can repair the
    /// fault (lazy stack growth, copy-on-write).  True when the faulting
    /// instruction can be retried.
    bool repair_user_fault(u32 far, bool write);

    /// Offer an unrepairable user fault to the process layer's signal hook.
    /// `address` is the faulting virtual address and `status` the fault
    /// status register contents (DFSR/IFSR, or zero for an undefined
    /// instruction).  The frame is rewritten in place when a handler frame
    /// is installed; true means the stub may return through RFEIA.
    bool deliver_user_fault(armv7::exception_frame& frame, u32 address, u32 status);
} // namespace astia::arch

namespace astia::arch::armv7 {
    /// The ARMv7 fault classes the signal path distinguishes.  ARMv7 has two
    /// fault-status encodings: the short-descriptor format keeps the status in
    /// FSR[10,3:0] (FSR[9] clear), the long-descriptor (LPAE) format sets
    /// FSR[9] and keeps a 6-bit status in FSR[5:0].
    enum class fault_class : u32 {
        translation, ///< no translation covers the address.
        permission,  ///< a translation exists, the access is not allowed.
        other,       ///< alignment, external abort, undefined instruction, ...
    };

    [[nodiscard]] constexpr fault_class classify_fault(u32 fsr) noexcept {
        // Long-descriptor (LPAE) format is indicated by DFSR[9]/IFSR[9].
        const bool long_descriptor = (fsr & (1u << 9)) != 0;
        if (long_descriptor) {
            // ARM ARM Table 12.24: the class is the high bits and the level
            // the low two - 0001LL translation, 0010LL access flag, 0011LL
            // permission; aborts and parity errors stay "other".
            switch (fsr & 0x3fu) {
            case 0x4: // Translation fault, level 0.
            case 0x5: // Translation fault, level 1.
            case 0x6: // Translation fault, level 2.
            case 0x7: // Translation fault, level 3.
                return fault_class::translation;
            case 0xc: // Permission fault, level 0.
            case 0xd: // Permission fault, level 1.
            case 0xe: // Permission fault, level 2.
            case 0xf: // Permission fault, level 3.
                return fault_class::permission;
            default:
                // Access-flag faults (0x8-0xb) have a valid translation, and
                // the abort/parity statuses are not missing mappings either.
                return fault_class::other;
            }
        }

        // Short-descriptor status is FSR[10,3:0]: FS[4] is bit 10, FS[3:0]
        // bits 3-0.
        const u32 status = (fsr & 0xfu) | ((fsr >> 6) & 0x10u);

        switch (status) {
        case 0x5: // Translation fault, section.
        case 0x7: // Translation fault, page.
            return fault_class::translation;
        case 0xd: // Permission fault, section.
        case 0xf: // Permission fault, page.
            return fault_class::permission;
        default:
            return fault_class::other;
        }
    }

    /// The generic fault hook decodes an x86-style error word: bit 0 set
    /// means a protection violation (SEGV_ACCERR), clear a missing mapping
    /// (SEGV_MAPERR).  Translate the ARM status into that shape here, in the
    /// ARM fault path, so the generic decoder keeps its meaning for the
    /// ports that feed it hardware error codes.  Anything that is not a
    /// missing translation (permission, alignment, external abort, an
    /// undefined instruction's zero status) reports as an access error.
    [[nodiscard]] constexpr u32 generic_fault_error(u32 fsr) noexcept {
        return classify_fault(fsr) == fault_class::translation ? 0u : 1u;
    }
} // namespace astia::arch::armv7
