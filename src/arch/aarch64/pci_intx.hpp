#pragma once

#include <astia/arch/pci_intx.hpp>
#include <astia/common.hpp>

#include "gic.hpp"

namespace astia::arch::aarch64 {
    /// Install the device-tree legacy INTx routing table and the GIC state
    /// needed to enable its SPIs.  Must run on the boot CPU after GICv3
    /// initialization; later PCI INTx claims resolve through the table and
    /// route their GIC INTID through the line callback list.
    void install_pci_intx(const pci_intx_table& table, gicv3::region distributor,
                          u32 affinity);
} // namespace astia::arch::aarch64
