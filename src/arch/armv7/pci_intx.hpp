#pragma once

#include <astia/arch/pci_intx.hpp>
#include <astia/common.hpp>

// Legacy PCI INTx routing for the ARMv7 `virt` port: the host bridge
// interrupt-map is translated into a fixed table at boot, and each resolved
// pin is programmed as a GICv2 SPI and fanned out through the generic line
// dispatcher.
namespace astia::arch::armv7 {
    /// Publish the host bridge INTx table.  `target` is the GICv2 target-list
    /// bit of the boot CPU (GICD_ITARGETSR encoding).  Must run after the GIC
    /// distributor is initialized.
    void install_pci_intx(const pci_intx_table& table, u8 target);

    /// Map an acknowledged GIC INTID to its INTx platform line and dispatch
    /// it.  False when the INTID has no INTx route.
    bool dispatch_pci_intx(u32 intid);
} // namespace astia::arch::armv7
