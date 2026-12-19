#pragma once

#include <astia/arch/exception_frame.hpp>
#include <astia/common.hpp>
#include <astia/signal.hpp>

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

    /// Offer a user undefined-instruction exception to the process layer.
    /// `fp_exception` is true when the trap was a VFP exception (FPEXC.EX was
    /// set): the thread gets SIGFPE, POSIX's arithmetic-exception signal.  A
    /// plain undefined instruction - including a VFP instruction on a core
    /// where the unit is unavailable or disabled - gets SIGILL.  Same
    /// frame/return contract as deliver_user_fault.
    bool deliver_user_undefined(armv7::exception_frame& frame, u32 address,
                                bool fp_exception);
} // namespace astia::arch

namespace astia::arch::armv7 {
    /// Error words the generic fault hook receives beyond its memory-fault
    /// 0/1 word.  user_exception_signal() maps these to SIGILL (a plain
    /// undefined instruction) and SIGFPE (a trapped VFP exception); they sit
    /// outside 0/1 so the generic SEGV si_code derivation keeps its meaning.
    inline constexpr u32 fault_error_ill = 2;
    inline constexpr u32 fault_error_fpe = 3;

    /// POSIX signal for an exception error word: SIGILL for a plain
    /// undefined instruction, SIGFPE for a trapped VFP exception (FPEXC.EX).
    /// signal_number{} (0) means "not classified" - the generic layer keeps
    /// its SIGSEGV/SIGBUS mapping for memory faults.
    [[nodiscard]] constexpr signal_number exception_signal(u32 error) noexcept {
        switch (error) {
        case fault_error_ill:
            return signal_number::ill;
        case fault_error_fpe:
            return signal_number::fpe;
        default:
            return signal_number{};
        }
    }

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
