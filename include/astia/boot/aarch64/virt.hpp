#pragma once

#include <astia/arch/mmio.hpp>
#include <astia/arch/pci_intx.hpp>
#include <astia/common.hpp>
#include <astia/mm/memory_map.hpp>

namespace astia::boot::aarch64::virt {
    inline constexpr usz console_path_capacity = 256;
    inline constexpr usz cmdline_capacity      = 512;
    inline constexpr u32 max_cpus              = 8;
    inline constexpr u32 max_virtio_mmio       = 32;
    inline constexpr u32 max_pci_ranges        = 8;

    enum class console_source : u8 {
        device_tree,
        platform_default,
    };

    struct console_info {
        u64            base     = 0;
        u32            size     = 0;
        u32            clock_hz = 0; ///< UART input clock from the FDT, 0 if absent.
        u32            irq    = 0; ///< GIC INTID from the FDT `interrupts`, 0 if absent.
        console_source source = console_source::platform_default;
        char           path[console_path_capacity]{};
    };

    struct gic_info {
        u64  distributor_base      = 0;
        u64  distributor_size      = 0;
        u64  redistributor_base    = 0;
        u64  redistributor_size    = 0;
        u32  redistributor_regions = 0;
        bool present               = false;
    };

    struct cpu_info {
        u64 mpidr = 0;
    };

    struct rtc_info {
        u64  base    = 0;
        u32  size    = 0;
        bool present = false;
    };

    struct virtio_mmio_info {
        u64 base = 0;
        u32 size = 0;
    };

    inline constexpr u32 max_pci_mmio_windows = max_pci_ranges;

    /// One entry of the PCI host bridge `ranges` property, already
    /// translated to the CPU address space. Only memory ranges are kept.
    struct pci_range_info {
        u64  base         = 0;
        u64  size         = 0;
        bool is_64bit     = false;
        bool prefetchable = false;
    };

    /// One CPU-address MMIO window from the PCI host bridge `ranges`.
    using pci_mmio_window = astia::arch::pci_mmio_window;

    struct pci_ecam_info {
        u64  base      = 0;
        u64  size      = 0;
        u8   bus_start = 0;
        u8   bus_end   = 0;
        bool present   = false;
        /// Legacy INTx pin routing from the host bridge interrupt-map.
        astia::arch::pci_intx_table intx;
        /// Canonical `ranges` parse: CPU-address memory windows with the
        /// DTB space code's 64-bit and prefetchable bits.
        pci_range_info ranges[max_pci_ranges];
        u32            range_count = 0;
        /// Simpler view derived from ranges[] for the MMIO mapper.
        pci_mmio_window mmio[max_pci_mmio_windows]{};
        u32             mmio_count = 0;
    };

    struct psci_info {
        bool present = false;
        bool smc     = false; ///< true for the SMC conduit, false for HVC.
        u32  version = 0;
        /// Function ID from the /psci `cpu_on` property, defaulting to the
        /// PSCI 0.1 32-bit call when the firmware omits it.
        u64 cpu_on_function = 0x84000003ULL;
    };

    /// Typed boundary between the flattened device tree and the AArch64 early
    /// boot stage.  Only fields this stage consumes are represented; later
    /// boot stages grow this type instead of exposing parser internals.
    struct boot_info {
        const u8*      dtb      = nullptr;
        u32            dtb_size = 0;
        mm::memory_map memory; ///< Usable RAM ranges from /memory nodes.
        mm::memory_map
                     reserved; ///< Memory reservation block plus static /reserved-memory.
        console_info console; ///< Boot console selected from /chosen or platform default.
        gic_info     gic;     ///< Validated GICv3 distributor/redistributor windows.
        psci_info    psci;    ///< /psci conduit and version.
        cpu_info     cpus[max_cpus]; ///< CPUs whose enable-method is psci.
        u32          cpu_count = 0;
        virtio_mmio_info virtio_mmio[max_virtio_mmio]; ///< /virtio_mmio windows.
        u32              virtio_mmio_count = 0;
        pci_ecam_info    pci; ///< /pcie ecam-generic config window.
        rtc_info         rtc; ///< PL031 real-time clock, when the FDT has one.
        char             cmdline[cmdline_capacity]{}; ///< /chosen/bootargs.
        u64              initrd_start = 0;            ///< /chosen/linux,initrd-start.
        u64              initrd_end   = 0;            ///< /chosen/linux,initrd-end.
        u8               rng_seed[32]{};              ///< /chosen/rng-seed.
        u32              rng_seed_length = 0;
    };
} // namespace astia::boot::aarch64::virt
