#pragma once

#include <astia/common.hpp>

// ppc64 PCI support shared by the pseries boot stage and the generic kernel.
//
// On pseries the PCI host bridge configuration space is not memory mapped:
// the PHB `reg` property carries the BUID (the config-space address used by
// RTAS) with a zero size, and configuration accesses go through the RTAS
// calls "ibm,read-pci-config"/"ibm,write-pci-config".  The firmware image is
// instantiated once during early boot; this layer owns the runtime calls.
//
// Device MMIO (PCI BARs) is mapped on demand into a dedicated kernel virtual
// window, far above the low identity map, with non-cacheable and guarded
// attributes.
namespace astia::arch::ppc64 {
    /// Kernel virtual window for device MMIO that the low identity map
    /// cannot reach (high PCI BARs).
    inline constexpr u64 mmio_window_base = 0xE000000000000000ull;
    inline constexpr u64 mmio_window_size = 0x40000000ull; // 1 GiB

    /// Publish the RTAS configuration-space backend discovered by the boot
    /// stage.  `entry` is the instantiated RTAS entry point, the tokens are
    /// the firmware function handles and `buid` is the PHB unit id used as
    /// the config-space address.  The bus range bounds the addresses RTAS
    /// will be asked about.
    bool set_pci_rtas(u64 entry, u32 read_token, u32 write_token, u64 buid, u32 first_bus,
                      u32 last_bus);

    bool pci_rtas_configured();

    /// One host-bridge address window: a PCI address range that the PHB
    /// translates to a CPU address range (the device-tree `ranges` entry).
    struct pci_window {
        u32 flags       = 0; ///< PCI space code in bits 24..31.
        u64 pci_address = 0;
        u64 cpu_address = 0;
        u64 size        = 0;
    };

    /// Publish the host bridge windows discovered by the boot stage.  Device
    /// BARs are translated through them before mapping; an address outside
    /// every window is refused (fail closed).
    bool set_pci_windows(const pci_window* values, u32 count);
} // namespace astia::arch::ppc64
