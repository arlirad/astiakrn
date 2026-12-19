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

    /// Program the GIC SPI behind `line` on or off.  Called by the generic
    /// IRQ layer's mask/unmask, so a masked line is quiet at the controller
    /// and not merely skipped in software.  False when the line has no live
    /// INTx route.
    bool set_pci_intx_line_enabled(u8 line, bool enabled);

    /// Map an acknowledged GIC INTID to its INTx platform line (the INTID
    /// itself, truncated to the u8 line table) and dispatch it.  False when
    /// the INTID has no INTx route.
    bool dispatch_pci_intx(u32 intid);
} // namespace astia::arch::armv7
