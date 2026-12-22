#pragma once

#include <astia/common.hpp>

// Sabre APB interrupt block, shared by the INTx backend and the TT_IVEC entry.
namespace astia::arch::sparc64 {
    /// Install the Sabre PCI INTx backend (resolve/route/release) into the
    /// generic PCI INTx bridge.  Called once from the sun4u interrupt step.
    void install_sabre_intx();

    /// Gate one Sabre map line through its IMAP ENABLE bit.  `ino` is the
    /// Sabre interrupt number (0..63).
    bool sabre_line_enabled(u32 ino, bool enabled);

    /// Acknowledge a delivered INO: write its ICLR group register so the
    /// Sabre drops the request and the ivec line.
    void sabre_acknowledge(u32 ino);
} // namespace astia::arch::sparc64
