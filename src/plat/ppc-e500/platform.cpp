#include "platform.hpp"

#include <astia/arch/mmio.hpp>
#include <astia/arch/page_flags.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/dev/uart_platform.hpp>
#include <astia/hw/pci.hpp>

#include "../../arch/ppc/mpic.hpp"
#include "../../arch/ppc/pci.hpp"
#include "board.hpp"

// ppce500 platform hooks for the generic 16550 tty driver.
//
// The e500 has no x86 port space, so the driver's pio_bus is backed by MMIO at
// the UART's effective address.  The u16 "port" tokens the driver passes are
// 0x3f8 + register offset (see astia::dev::uart16550_base); the callbacks
// translate them to byte offsets in the mapped NS16550 window.
namespace astia::plat::ppc_e500 {
    namespace {
        u64 console_base = ccsr_effective_base + uart_offset;

        u32 register_offset(u16 port) {
            return port >= astia::dev::uart16550_base
                       ? static_cast<u32>(port - astia::dev::uart16550_base)
                       : 0;
        }

        volatile u8* register_pointer(u16 port) {
            return reinterpret_cast<volatile u8*>(console_base + register_offset(port));
        }

        u8 mmio_read8(void*, u16 port) {
            return *register_pointer(port);
        }

        u16 mmio_read16(void*, u16 port) {
            // The 16550 has byte-wide registers; combine two big-endian bytes
            // for callers that ask for a wider access.
            const volatile u8* low = register_pointer(port);

            return static_cast<u16>((low[0] << 8) | low[1]);
        }

        u32 mmio_read32(void*, u16 port) {
            const volatile u8* low = register_pointer(port);

            return (static_cast<u32>(low[0]) << 24) | (static_cast<u32>(low[1]) << 16) |
                   (static_cast<u32>(low[2]) << 8) | static_cast<u32>(low[3]);
        }

        void mmio_write8(void*, u16 port, u8 value) {
            *register_pointer(port) = value;
        }

        void mmio_write16(void*, u16 port, u16 value) {
            volatile u8* low = register_pointer(port);

            low[0] = static_cast<u8>(value >> 8);
            low[1] = static_cast<u8>(value);
        }

        void mmio_write32(void*, u16 port, u32 value) {
            volatile u8* low = register_pointer(port);

            low[0] = static_cast<u8>(value >> 24);
            low[1] = static_cast<u8>(value >> 16);
            low[2] = static_cast<u8>(value >> 8);
            low[3] = static_cast<u8>(value);
        }

        // ---- PCI host bridge windows -----------------------------------
        //
        // QEMU's e500-pcihost (hw/pci-host/ppce500.c) exposes the outbound
        // (CPU -> PCI) and inbound (PCI -> CPU) address translation windows
        // as CCSR registers.  With -kernel nothing has programmed them, so
        // the kernel does what firmware otherwise would: forward the PCI
        // memory window to the CPU window the device tree describes, and give
        // the bus master a DMA window over RAM.

        constexpr u32 outbound_1_offset = 0xC20; // PCI outbound window 1.
        constexpr u32 inbound_3_offset  = 0xDA0; // PCI inbound window 3.

        constexpr u32 potar_offset   = 0x00;
        constexpr u32 potear_offset  = 0x04;
        constexpr u32 powbar_offset  = 0x08;
        constexpr u32 powar_offset   = 0x10;
        constexpr u32 pitar_offset   = 0x00;
        constexpr u32 piwbar_offset  = 0x08;
        constexpr u32 piwbear_offset = 0x0C;
        constexpr u32 piwar_offset   = 0x10;

        constexpr u32 window_enable     = 0x80000000;
        constexpr u32 piwar_read_snoop  = 0x00050000;
        constexpr u32 piwar_write_snoop = 0x00005000;

        /// The register value encodes size as 2 << exponent.
        bool window_exponent(u64 size, u32& exponent) {
            u32 value = 0;

            while ((2ull << value) < size) {
                ++value;
            }

            if ((2ull << value) != size)
                return false;

            exponent = value;

            return true;
        }

        volatile u32* window_register(u64 pci_base, u32 offset) {
            return reinterpret_cast<volatile u32*>(pci_base + offset);
        }

        bool program_outbound(u64 pci_base, u64 target, u64 cpu_window, u64 size) {
            u32 exponent = 0;

            if (!window_exponent(size, exponent) || (target & (size - 1)) != 0 ||
                (cpu_window & (size - 1)) != 0)
                return false;

            volatile u32* window = window_register(pci_base, outbound_1_offset);

            window[potar_offset / 4]  = static_cast<u32>(target >> 12);
            window[potear_offset / 4] = static_cast<u32>(target >> 32);
            window[powbar_offset / 4] = static_cast<u32>(cpu_window >> 12);
            window[powar_offset / 4]  = window_enable | exponent;

            return true;
        }

        bool program_inbound(u64 pci_base, u64 cpu_target, u64 pci_window, u64 size) {
            u32 exponent = 0;

            if (!window_exponent(size, exponent) || (cpu_target & (size - 1)) != 0 ||
                (pci_window & (size - 1)) != 0)
                return false;

            volatile u32* window = window_register(pci_base, inbound_3_offset);

            window[pitar_offset / 4]   = static_cast<u32>(cpu_target >> 12);
            window[piwbar_offset / 4]  = static_cast<u32>(pci_window >> 12);
            window[piwbear_offset / 4] = static_cast<u32>((pci_window + size - 1) >> 12);
            window[piwar_offset / 4] =
                window_enable | piwar_read_snoop | piwar_write_snoop | exponent;

            return true;
        }

        // ---- PCI MMIO mapping ------------------------------------------

        /// Kernel effective window for the PCI memory range.  The ppc32 user
        /// layout ends at 0x80000000 and CCSR starts at 0xE0000000, so this
        /// range is not shared with either.
        constexpr u64 pci_mmio_effective_base = 0x80000000ull;
        constexpr usz max_pci_mappings        = 8;

        struct pci_mapping {
            u64  requested = 0; ///< Address the driver was given.
            u64  effective = 0; ///< Page-aligned window actually mapped.
            u64  size      = 0;
            bool used      = false;
        };

        pci_mapping mappings[max_pci_mappings]{};

        bool pci_configured = false;

        u64 mmio_child  = 0;
        u64 mmio_parent = 0;
        u64 mmio_size   = 0;

        bool bar_window_valid(u64 address, u64 size) {
            if (!pci_configured || size == 0 || address < mmio_child)
                return false;

            const u64 offset = address - mmio_child;

            return offset <= mmio_size && size <= mmio_size - offset;
        }

        bool map_pci_mmio(u64 physical, u64 size, bool,
                          astia::arch::pci_mmio_mapping& result) {
            if (!bar_window_valid(physical, size))
                return false;

            constexpr u64 page = mm::page_size;

            const u64 offset      = physical - mmio_child;
            const u64 page_offset = offset & (page - 1);
            const u64 map_offset  = offset & ~(page - 1);
            const u64 map_size    = (page_offset + size + page - 1) & ~(page - 1);

            if (map_size == 0 || map_offset > mmio_size ||
                map_size > mmio_size - map_offset)
                return false;

            const u64 effective = pci_mmio_effective_base + map_offset;
            const u64 target    = mmio_parent + map_offset;

            pci_mapping* slot = nullptr;

            for (pci_mapping& entry : mappings) {
                if (!entry.used) {
                    slot = &entry;

                    break;
                }
            }

            if (slot == nullptr)
                return false;

            astia::arch::page_map* map = astia::arch::kernel_page_map();

            if (map == nullptr || !map->valid())
                return false;

            constexpr auto flags =
                astia::arch::page_flags::present | astia::arch::page_flags::writable |
                astia::arch::page_flags::no_execute | astia::arch::page_flags::device;

            u64 mapped = 0;

            for (; mapped < map_size; mapped += page) {
                if (!map->map_4k(effective + mapped, target + mapped, flags))
                    break;
            }

            if (mapped != map_size) {
                for (u64 undo = 0; undo < mapped; undo += page) {
                    (void) map->unmap(effective + undo);
                }

                return false;
            }

            *slot = {effective + page_offset, effective, map_size, true};

            result = {physical, effective + page_offset, effective, map_size};

            return true;
        }

        void unmap_pci_mmio(u64 virtual_address, u64 size) {
            astia::arch::page_map* map = astia::arch::kernel_page_map();
            if (map == nullptr)
                return;

            constexpr u64 page = mm::page_size;

            for (pci_mapping& entry : mappings) {
                if (!entry.used || entry.requested != virtual_address ||
                    entry.size < size)
                    continue;

                for (u64 offset = 0; offset < entry.size; offset += page) {
                    (void) map->unmap(entry.effective + offset);
                }

                entry = {};

                return;
            }
        }
    } // namespace

    void set_console_base(u64 base) {
        console_base = base;
    }

    bool configure_pci(const pci_host_parameters& parameters) {
        if (pci_configured || parameters.ccsr_physical_base == 0 ||
            parameters.reg_size == 0 || parameters.mmio_size == 0 ||
            parameters.mmio_child_base == 0 || parameters.mmio_parent_base == 0 ||
            parameters.mpic_physical_base == 0)
            return false;

        if (parameters.reg_physical_base < parameters.ccsr_physical_base)
            return false;

        const u64 reg_offset =
            parameters.reg_physical_base - parameters.ccsr_physical_base;
        const u64 reg_base = parameters.ccsr_effective_base + reg_offset;

        if (parameters.mpic_physical_base < parameters.ccsr_physical_base)
            return false;

        const u64 mpic_base =
            parameters.ccsr_effective_base +
            (parameters.mpic_physical_base - parameters.ccsr_physical_base);

        mmio_child  = parameters.mmio_child_base;
        mmio_parent = parameters.mmio_parent_base;
        mmio_size   = parameters.mmio_size;

        if (!program_outbound(reg_base, parameters.mmio_child_base,
                              parameters.mmio_parent_base, parameters.mmio_size))
            return false;

        if (parameters.ram_size != 0 &&
            !program_inbound(reg_base, parameters.ram_base, 0, parameters.ram_size))
            return false;

        if (!astia::arch::ppc::mpic::install(mpic_base))
            return false;

        astia::arch::ppc::pci::set_config_window(reg_base, reg_base + 4);

        if (parameters.intx != nullptr)
            astia::arch::ppc::pci::install_intx(*parameters.intx);

        astia::hw::pci_bar_window window{};

        window.base     = parameters.mmio_child_base;
        window.limit    = parameters.mmio_child_base + parameters.mmio_size;
        window.is_64bit = false;

        if (!astia::hw::pci_add_bar_window(window) ||
            !astia::hw::pci_set_bar_validator(bar_window_valid) ||
            !astia::hw::pci_set_mmio_mapper(map_pci_mmio, unmap_pci_mmio))
            return false;

        pci_configured = true;

        return true;
    }
} // namespace astia::plat::ppc_e500

namespace astia::dev {
    // The NS16550 is a memory-mapped device here; its IRQ line stays invalid
    // (the MPIC deliverer is shared with the PCI INTx sources), so the
    // ring/IRQ half reports itself unavailable instead of claiming a line.
    constinit pio_bus  uart16550_platform_pio{nullptr,
                                             astia::plat::ppc_e500::mmio_read8,
                                             astia::plat::ppc_e500::mmio_read16,
                                             astia::plat::ppc_e500::mmio_read32,
                                             astia::plat::ppc_e500::mmio_write8,
                                             astia::plat::ppc_e500::mmio_write16,
                                             astia::plat::ppc_e500::mmio_write32};
    constinit irq_line uart16550_platform_irq{};
} // namespace astia::dev
