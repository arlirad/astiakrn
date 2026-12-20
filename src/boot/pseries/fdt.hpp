#pragma once

#include <astia/boot/fdt.hpp>
#include <astia/common.hpp>

namespace astia::boot::pseries {
    constexpr u32 console_path_capacity  = 256;
    constexpr u32 max_memory_ranges      = 8;
    constexpr u32 max_console_candidates = 8;

    enum class console_kind : u8 { none, hvterm, uart16550 };

    struct memory_range {
        u64 base = 0;
        u64 size = 0;
    };

    /// A console node found in the device tree.  The pseries default is the
    /// PAPR virtual terminal (hvterm1); an NS16550-compatible serial node is
    /// kept as the DTB-driven fallback.
    struct console_candidate {
        char         path[console_path_capacity]{};
        console_kind kind            = console_kind::none;
        u64          base            = 0; ///< MMIO base, or vty reg for hvterm.
        u64          size            = 0;
        u64          termno          = 0; ///< H_PUT_TERM_CHAR first argument.
        u32          reg_shift       = 0;
        u32          reg_io_width    = 1;
        u32          clock_frequency = 0;
        bool         has_reg         = false;
    };

    struct boot_info {
        const u8* dtb      = nullptr;
        u32       dtb_size = 0;

        char stdout_path[console_path_capacity]{};
        char cmdline[console_path_capacity]{};

        memory_range memory[max_memory_ranges]{};

        /// PCI nodes seen in the device tree, in discovery order.
        static constexpr u32 max_pci_nodes  = 4;
        static constexpr u32 max_pci_ranges = 4;

        /// One `ranges` entry of a PCI host bridge: a PCI (child) address
        /// window translated to a CPU (parent) address window.
        struct pci_range {
            u32 flags       = 0; ///< PCI space code in bits 24..31.
            u64 pci_address = 0;
            u64 cpu_address = 0;
            u64 size        = 0;
        };

        struct pci_node {
            char path[96]{};
            u32  reg_length = 0;
            /// First four reg cells.  On pseries the PHB reg is
            /// <BUID (2 cells), size (2 cells)>; the size is zero because
            /// configuration space is reached through RTAS, not MMIO.
            u32       cells[4]      = {};
            u32       bus_first     = 0;
            u32       bus_last      = 0;
            bool      has_bus_range = false;
            pci_range ranges[max_pci_ranges]{};
            u32       range_count = 0;

            /// Default DMA window from `ibm,dma-window`:
            /// <LIOBN, bus address (ibm,#dma-address-cells),
            ///  size (ibm,#dma-size-cells)>.  The default window always uses
            /// 4 KiB I/O pages (PAPR R-7.3.30-4).
            u32  dma_liobn      = 0;
            u64  dma_bus_base   = 0;
            u64  dma_size       = 0;
            u32  dma_page_shift = 12;
            bool has_dma_window = false;

            /// `ibm,ddw-applicable`: RTAS tokens for
            /// query/create/remove-pe-dma-window.
            u32  ddw_tokens[3] = {};
            bool has_ddw       = false;
        };

        pci_node pci_nodes[max_pci_nodes]{};
        u32      pci_node_count = 0;
        u32      memory_count   = 0;

        console_candidate consoles[max_console_candidates]{};
        u32               console_count = 0;
        console_candidate console{};

        u32 htab_shift         = 0; ///< log2 of the hypervisor HPT size.
        u64 timebase_frequency = 0;

        bool rtas_present                = false;
        u64  rtas_base                   = 0;
        u64  rtas_entry                  = 0;
        u32  rtas_size                   = 0;
        u32  rtas_read_pci_config_token  = 0;
        u32  rtas_write_pci_config_token = 0;

        // SLOF hands the initrd over in r3/r4; generic boot fills these.
        u64 initrd_start = 0;
        u64 initrd_end   = 0;
    };

    enum class error : u8 {
        none,
        walk_failed,
        no_console,
    };

    const char* describe(error value);

    /// Interpret a validated pseries device tree through the shared bounded
    /// FDT walker.  `blob` must stay alive while `info` is used.
    error parse(const u8* blob, u32 size, boot_info& info);
} // namespace astia::boot::pseries
