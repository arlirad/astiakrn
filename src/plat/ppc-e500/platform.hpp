#pragma once

#include <astia/arch/pci_intx.hpp>
#include <astia/common.hpp>

namespace astia::plat::ppc_e500 {
    /// Effective address of the NS16550 window.  The boot stage corrects it
    /// from the device tree before the generic 16550 driver initializes.
    void set_console_base(u64 base);

    /// Everything the boot stage learned about the ppce500 PCI host bridge.
    /// Addresses are the physical values from the device tree; the mapped
    /// CCSR window is given by its effective/physical pair.
    struct pci_host_parameters {
        u64 ccsr_effective_base = 0;
        u64 ccsr_physical_base  = 0;
        u64 ccsr_size           = 0;
        u64 reg_physical_base   = 0; ///< /pci register window.
        u64 reg_size            = 0;
        u64 mmio_child_base     = 0; ///< PCI address window.
        u64 mmio_parent_base    = 0; ///< CPU physical window it forwards to.
        u64 mmio_size           = 0;
        u64 mpic_physical_base  = 0;
        u64 mpic_size           = 0;
        u64 ram_base            = 0;
        u64 ram_size            = 0;
        const astia::arch::pci_intx_table* intx = nullptr;
    };

    /// Program the e500 PCI host bridge address-translation windows, publish
    /// the BAR window and MMIO mapper, and hand config space and INTx to the
    /// arch layer.  Returns false (leaving PCI unavailable) when the device
    /// tree description is incomplete or a window cannot be programmed.
    bool configure_pci(const pci_host_parameters& parameters);
} // namespace astia::plat::ppc_e500
