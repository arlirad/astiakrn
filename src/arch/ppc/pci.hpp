#pragma once

#include <astia/arch/pci_config.hpp>
#include <astia/arch/pci_intx.hpp>
#include <astia/common.hpp>

// ppce500 PCI host bridge glue.  Config space is reached through the indirect
// address/data pair in CCSR; INTx lines come from the device tree's
// interrupt-map and are delivered through the MPIC.
namespace astia::arch::ppc::pci {
    /// Effective addresses of the big-endian config address register and the
    /// little-endian config data register.  The platform derives them from
    /// the /pci node before any PCI access.
    void set_config_window(u64 address, u64 data);

    /// Publish the host bridge interrupt-map (from the /pci node) and install
    /// the INTx backend that routes entries through the MPIC.
    void install_intx(const astia::arch::pci_intx_table& table);

    /// Indirect configuration-space accessors; the 8-bit write is a locked
    /// read-modify-write of the selected dword.
    u32  config_read32(astia::arch::pci_bdf device, u16 offset);
    void config_write32(astia::arch::pci_bdf device, u16 offset, u32 value);
    void config_write8(astia::arch::pci_bdf device, u16 offset, u8 value);
} // namespace astia::arch::ppc::pci
