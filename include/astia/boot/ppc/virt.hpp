#pragma once

#include <astia/arch/pci_intx.hpp>
#include <astia/common.hpp>

// Typed handoff produced by the PowerPC `ppce500` device-tree parser.  Only
// the fields the early-boot stage consumes are represented; the parser
// validates the untrusted blob before anything here is filled in.
namespace astia::boot::ppc::virt {
    inline constexpr usz max_memory_regions = 8;
    inline constexpr usz path_capacity      = 128;
    inline constexpr usz model_capacity     = 64;

    struct address_range {
        u64 base = 0;
        u64 size = 0;
    };

    /// One `ranges` entry of a PCI host bridge: a PCI address window and the
    /// CPU physical window it is forwarded to.
    struct pci_range {
        u32 space  = 0; ///< Child address space: 0x01000000 I/O, 0x02000000 memory.
        u64 child  = 0; ///< Base address in PCI space.
        u64 parent = 0; ///< Base address in CPU physical space.
        u64 size   = 0;
    };

    inline constexpr usz max_pci_ranges = 4;

    /// What the /pci host bridge node describes: its CCSR register window,
    /// the PCI/CPU address windows and the INTx interrupt-map resolved to an
    /// architecture-neutral table.
    struct pci_host {
        bool                        present = false;
        address_range               reg{}; ///< Host bridge registers, root physical.
        pci_range                   ranges[max_pci_ranges]{};
        usz                         range_count = 0;
        astia::arch::pci_intx_table intx{};
        address_range               mpic{}; ///< OpenPIC registers, root physical.
        u32                         mpic_address_cells   = 0;
        u32                         mpic_interrupt_cells = 0;
    };

    struct boot_info {
        u32           dtb_address = 0;
        u32           dtb_size    = 0;
        address_range memory[max_memory_regions]{};
        usz           memory_count = 0;
        address_range ccsr{}; ///< SoC/CCSR window in physical space.
        address_range uart{}; ///< Serial node translated to physical.
        u32           uart_clock_hz = 0;
        u32           timebase_hz   = 0;
        u64           initrd_start = 0; ///< /chosen/linux,initrd-start (or initrd-start).
        u64           initrd_end   = 0; ///< /chosen/linux,initrd-end (or initrd-end).
        /// /chosen/rng-seed raw bytes (QEMU injects one per boot), 0 length
        /// when the loader provided none.
        u8       rng_seed[32]{};
        u32      rng_seed_length = 0;
        pci_host pci{};
        char     model[model_capacity]{};
        char     stdout_path[path_capacity]{};
    };

    /// First usable BAR memory range of the host bridge: plain or
    /// prefetchable, 32- or 64-bit.  Null when the bridge only describes I/O.
    const pci_range* memory_range(const pci_host& host);

    enum class error : u8 {
        none,
        bad_window,
        walk_failed,
        missing_memory,
        missing_console,
        bad_pci,
    };

    const char* describe(error value);
} // namespace astia::boot::ppc::virt
