#pragma once

#include <astia/common.hpp>

// PCI INTx routing on Malta: the PIIX4 PIRQ registers map the four swizzled
// PCI interrupt lines to ISA IRQs, which the 8259 pair delivers on CPU IP2.
namespace astia::plat::mips_malta {
    /// Install the pci_intx backend.  Call before the PCI step binds drivers.
    void install_pci_intx();
} // namespace astia::plat::mips_malta
