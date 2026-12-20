#pragma once

#include <astia/arch/pci_config.hpp>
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

    /// Publish the default DMA window of the PHB/PE, from the
    /// `ibm,dma-window` device-tree property: the LIOBN naming the
    /// hypervisor TCE table, the I/O bus address where the window starts and
    /// its size.  PAPR gives the default window 4 KiB I/O pages.
    bool set_pci_dma_window(u32 liobn, u64 bus_base, u64 size, u32 page_shift = 12);

    /// Map a CPU physical buffer into the DMA window and return the I/O bus
    /// address the device must use.  The mapping keeps the buffer's offset
    /// inside its first page.  Refused when no window was published or the
    /// window has no free TCE range (fail closed).
    bool pci_dma_window_map(u64 physical, u64 size, u64& bus_address);

    /// Release a mapping returned by `pci_dma_window_map`.  The device must
    /// have stopped using the address.
    void pci_dma_window_unmap(u64 bus_address, u64 size);

    /// Publish the `ibm,ddw-applicable` RTAS tokens so the Dynamic DMA
    /// Window calls can be issued for a PE.
    void set_pci_ddw_tokens(u32 query, u32 create, u32 remove);

    /// Result of ibm,query-pe-dma-window (PAPR 7.3.30.1).  `pe_tces` is the
    /// largest contiguous TCE block reserved for the PE, `io_page_sizes` a
    /// bit mask (bit 31 = 4 KiB, bit 30 = 64 KiB, ...).
    struct dma_window_query {
        u32 status            = 0;
        u32 windows_available = 0;
        u64 pe_tces           = 0;
        u32 io_page_sizes     = 0;
        u32 migration_capable = 0;
    };

    /// Ask RTAS for the remaining DMA window resources of the PE owning
    /// `address`.  Returns false when RTAS or the DDW tokens are missing.
    bool pci_dma_query_window(pci_bdf address, dma_window_query& result);
} // namespace astia::arch::ppc64
