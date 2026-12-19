#include "platform.hpp"

#include <astia/arch/mmio.hpp>
#include <astia/arch/page_flags.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/dev/uart_platform.hpp>
#include <astia/hw/pci.hpp>

#include "../../arch/ppc/mpic.hpp"
#include "../../arch/ppc/pci.hpp"
#include "../../arch/ppc/tlb.hpp"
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

        bool ranges_overlap(u64 first, u64 first_size, u64 second, u64 second_size) {
            return first < second + second_size && second < first + first_size;
        }

        // ---- PCI host bridge windows -----------------------------------
        //
        // QEMU's e500-pcihost (hw/pci-host/ppce500.c) exposes the outbound
        // (CPU -> PCI) and inbound (PCI -> CPU) address translation windows
        // as CCSR registers.  With -kernel nothing has programmed them, so
        // the kernel does what firmware otherwise would: forward the PCI
        // memory window to the CPU window the device tree describes, and give
        // the bus master a DMA window over RAM.
        //
        // A window's size is encoded as 2 << exponent, so any power of two is
        // representable but a range that is not one power of two needs one
        // window per aligned chunk.  The controller has several windows of
        // each kind, so a typical non-power-of-two RAM size still works.

        constexpr u32 outbound_window_offsets[] = {0xC20, 0xC40, 0xC60, 0xC80};
        constexpr u32 inbound_window_offsets[]  = {0xDE0, 0xDC0, 0xDA0};

        /// The config window must hold CFGADDR/CFGDATA and every ATMU
        /// register: the last one is PIWAR of inbound window 3 at 0xDF0.
        constexpr u64 reg_window_required = 0xDF4;
        constexpr u32 outbound_window_count =
            sizeof(outbound_window_offsets) / sizeof(outbound_window_offsets[0]);
        constexpr u32 inbound_window_count =
            sizeof(inbound_window_offsets) / sizeof(inbound_window_offsets[0]);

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

        constexpr u32 minimum_window_log2 = 12;
        constexpr u32 maximum_window_log2 = 31;

        /// The register value encodes size as 2 << exponent.
        bool window_exponent(u64 size, u32& exponent) {
            if (size < 2)
                return false;

            u32 value  = 0;
            u64 window = 2;

            while (window < size && value < 63) {
                window <<= 1;

                ++value;
            }

            if (window != size)
                return false;

            exponent = value;

            return true;
        }

        volatile u32* window_register(u64 pci_base, u32 offset) {
            return reinterpret_cast<volatile u32*>(pci_base + offset);
        }

        /// Largest aligned power-of-two chunk both addresses and the range
        /// can take; zero when even the 4 KiB minimum does not fit.
        u64 window_chunk(u64 cpu, u64 pci, u64 remaining) {
            for (u32 exponent = maximum_window_log2; exponent >= minimum_window_log2;
                 --exponent) {
                const u64 candidate = u64{1} << exponent;

                if (candidate <= remaining && ((cpu | pci) & (candidate - 1)) == 0)
                    return candidate;
            }

            return 0;
        }

        bool program_outbound_window(u64 pci_base, u32 offset, u64 target, u64 cpu_window,
                                     u64 size) {
            u32 exponent = 0;

            if (!window_exponent(size, exponent))
                return false;

            volatile u32* window = window_register(pci_base, offset);

            // Disable while retargeting: QEMU rebuilds the alias on every
            // register write from the values programmed so far.
            window[powar_offset / 4]  = 0;
            window[potar_offset / 4]  = static_cast<u32>(target >> 12);
            window[potear_offset / 4] = static_cast<u32>(target >> 32);
            window[powbar_offset / 4] = static_cast<u32>(cpu_window >> 12);
            window[powar_offset / 4]  = window_enable | exponent;

            return true;
        }

        bool program_inbound_window(u64 pci_base, u32 offset, u64 cpu_target,
                                    u64 pci_window, u64 size) {
            u32 exponent = 0;

            if (!window_exponent(size, exponent))
                return false;

            volatile u32* window = window_register(pci_base, offset);

            window[piwar_offset / 4]   = 0;
            window[pitar_offset / 4]   = static_cast<u32>(cpu_target >> 12);
            window[piwbar_offset / 4]  = static_cast<u32>(pci_window >> 12);
            window[piwbear_offset / 4] = static_cast<u32>((pci_window + size - 1) >> 12);
            window[piwar_offset / 4] =
                window_enable | piwar_read_snoop | piwar_write_snoop | exponent;

            return true;
        }

        /// Program [cpu_window, cpu_window+size) in CPU space onto
        /// [target, target+size) in PCI space, splitting into aligned chunks
        /// across the controller's outbound windows.
        bool program_outbound(u64 pci_base, u64 target, u64 cpu_window, u64 size) {
            u32 index = 0;
            u64 done  = 0;

            while (done < size) {
                const u64 cpu   = cpu_window + done;
                const u64 pci   = target + done;
                const u64 chunk = window_chunk(cpu, pci, size - done);

                if (chunk == 0 || index == outbound_window_count ||
                    !program_outbound_window(pci_base, outbound_window_offsets[index],
                                             pci, cpu, chunk))
                    return false;

                done += chunk;

                ++index;
            }

            for (; index < outbound_window_count; ++index) {
                window_register(pci_base,
                                outbound_window_offsets[index])[powar_offset / 4] = 0;
            }

            return true;
        }

        /// Program the PCI -> CPU window: a bus master address in
        /// [pci_window, pci_window+size) reaches [cpu_target, ...).
        bool program_inbound(u64 pci_base, u64 cpu_target, u64 pci_window, u64 size) {
            u32 index = 0;
            u64 done  = 0;

            while (done < size) {
                const u64 cpu   = cpu_target + done;
                const u64 pci   = pci_window + done;
                const u64 chunk = window_chunk(cpu, pci, size - done);

                if (chunk == 0 || index == inbound_window_count ||
                    !program_inbound_window(pci_base, inbound_window_offsets[index], cpu,
                                            pci, chunk))
                    return false;

                done += chunk;

                ++index;
            }

            for (; index < inbound_window_count; ++index) {
                window_register(pci_base,
                                inbound_window_offsets[index])[piwar_offset / 4] = 0;
            }

            return true;
        }

        // ---- PCI MMIO mapping ------------------------------------------
        //
        // The PCI memory range is forwarded to a CPU window, but the kernel
        // only touches the BARs it maps.  Each BAR range is installed in TLB1
        // with the largest aligned power-of-four windows (TLB1 sizes are
        // powers of four), not one 4 KiB entry per page: a 64 KiB BAR is one
        // entry instead of sixteen.  Overlapping BARs share a window through
        // a per-window user count, so unmapping one never tears down the
        // translation another still owns.

        /// Kernel effective window for the PCI memory range.  The ppc32 user
        /// layout ends at 0x80000000 and CCSR starts at 0xE0000000, so this
        /// range is not shared with either.
        constexpr u64 pci_mmio_effective_base = 0x80000000ull;

        constexpr usz max_pci_mappings = 8;
        constexpr usz max_tlb_windows  = astia::arch::ppc::tlb::entry_count;

        struct tlb_window_record {
            u64  effective = 0;
            u64  size      = 0;
            u32  users     = 0;
            bool used      = false;
        };

        tlb_window_record tlb_windows[max_tlb_windows]{};

        struct pci_mapping {
            u64  requested   = 0; ///< Address the driver was given.
            u64  effective   = 0; ///< Page-aligned window base actually mapped.
            u64  size        = 0; ///< Requested BAR size.
            u64  map_size    = 0; ///< Page-rounded window size.
            u32  window_mask = 0; ///< Bit per tlb_windows entry this request uses.
            bool used        = false;
        };

        pci_mapping mappings[max_pci_mappings]{};

        bool pci_configured = false;

        u64 mmio_child  = 0;
        u64 mmio_parent = 0;
        u64 mmio_size   = 0;

        int find_tlb_window(u64 effective) {
            for (u32 index = 0; index < max_tlb_windows; ++index) {
                if (tlb_windows[index].used && tlb_windows[index].effective == effective)
                    return static_cast<int>(index);
            }

            return -1;
        }

        int claim_tlb_window(u64 effective, u64 size) {
            for (u32 index = 0; index < max_tlb_windows; ++index) {
                if (tlb_windows[index].used)
                    continue;

                tlb_windows[index] = {effective, size, 1, true};

                return static_cast<int>(index);
            }

            return -1;
        }

        void release_tlb_window(u32 index) {
            tlb_window_record& window = tlb_windows[index];

            if (!window.used || window.users == 0)
                return;

            if (--window.users != 0)
                return;

            (void) astia::arch::ppc::tlb::unmap(window.effective);

            window = {};
        }

        void release_tlb_windows(u32 mask) {
            for (u32 index = 0; index < max_tlb_windows; ++index) {
                if ((mask & (1u << index)) != 0)
                    release_tlb_window(index);
            }
        }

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

            if (page_offset > ~u64{0} - size || page_offset + size > ~u64{0} - (page - 1))
                return false;

            const u64 map_size = (page_offset + size + page - 1) & ~(page - 1);

            if (map_size == 0 || map_offset > mmio_size ||
                map_size > mmio_size - map_offset)
                return false;

            const u64 effective_base = pci_mmio_effective_base + map_offset;
            const u64 target_base    = mmio_parent + map_offset;

            if (effective_base > 0xffffffffull ||
                map_size - 1 > 0xffffffffull - effective_base)
                return false;

            pci_mapping* slot = nullptr;

            for (pci_mapping& entry : mappings) {
                if (!entry.used) {
                    slot = &entry;

                    break;
                }
            }

            if (slot == nullptr)
                return false;

            const u64 range_end = effective_base + map_size;
            u32       mask      = 0;
            u64       done      = 0;

            while (done < map_size) {
                const u64 effective = effective_base + done;
                const u64 target    = target_base + done;

                astia::arch::ppc::tlb::mapping existing{};

                if (astia::arch::ppc::tlb::lookup(effective, existing)) {
                    const u64 window_end = existing.effective + existing.size;
                    const u64 covered =
                        (window_end < range_end ? window_end : range_end) - effective;

                    if (existing.physical + (effective - existing.effective) != target) {
                        release_tlb_windows(mask);

                        return false;
                    }

                    // A window installed before this request (by this mapper
                    // or by the boot stage) already covers the range: only
                    // count it when it is one of ours, so sharing is safe.
                    const int index = find_tlb_window(existing.effective);
                    if (index >= 0) {
                        ++tlb_windows[static_cast<u32>(index)].users;

                        mask |= 1u << static_cast<u32>(index);
                    }

                    done += covered;

                    continue;
                }

                u64 chunk = 0;

                for (u32 exponent = 30; exponent >= 12; exponent -= 2) {
                    const u64 candidate = u64{1} << exponent;

                    if (candidate > map_size - done ||
                        ((effective | target) & (candidate - 1)) != 0)
                        continue;

                    if (!astia::arch::ppc::tlb::map(
                            {effective, target, candidate, true, true}))
                        continue;

                    const int index = claim_tlb_window(effective, candidate);
                    if (index < 0) {
                        (void) astia::arch::ppc::tlb::unmap(effective);

                        break;
                    }

                    mask |= 1u << static_cast<u32>(index);
                    chunk = candidate;

                    break;
                }

                if (chunk == 0) {
                    release_tlb_windows(mask);

                    return false;
                }

                done += chunk;
            }

            *slot = {
                effective_base + page_offset, effective_base, size, map_size, mask, true};

            result = {physical, effective_base + page_offset, effective_base, map_size};

            return true;
        }

        void unmap_pci_mmio(u64 virtual_address, u64 size) {
            for (pci_mapping& entry : mappings) {
                // map_pci_mmio reports the page-rounded size, so match that
                // field: a sub-page BAR (rtl8139 is 256 B) would otherwise
                // never be found and its window would leak.
                if (!entry.used || entry.requested != virtual_address ||
                    entry.map_size < size)
                    continue;

                release_tlb_windows(entry.window_mask);

                entry = {};

                return;
            }
        }
    } // namespace

    void set_console_base(u64 base) {
        console_base = base;
    }

    bool configure_pci(const pci_host_parameters& parameters) {
        if (pci_configured || parameters.ccsr_effective_base == 0 ||
            parameters.ccsr_physical_base == 0 || parameters.ccsr_size == 0 ||
            parameters.reg_size < reg_window_required || parameters.mmio_size == 0 ||
            parameters.mmio_child_base == 0 || parameters.mmio_parent_base == 0 ||
            parameters.mpic_physical_base == 0 || parameters.mpic_size == 0)
            return false;

        // The /pci register window and the MPIC must lie inside the CCSR
        // region the boot stage mapped; a stray device-tree address would
        // otherwise be dereferenced as if it were.
        if (parameters.reg_physical_base < parameters.ccsr_physical_base)
            return false;

        const u64 reg_offset =
            parameters.reg_physical_base - parameters.ccsr_physical_base;

        if (reg_offset > parameters.ccsr_size ||
            parameters.reg_size > parameters.ccsr_size - reg_offset)
            return false;

        if (parameters.mpic_physical_base < parameters.ccsr_physical_base)
            return false;

        const u64 mpic_offset =
            parameters.mpic_physical_base - parameters.ccsr_physical_base;

        if (mpic_offset > parameters.ccsr_size ||
            parameters.mpic_size > parameters.ccsr_size - mpic_offset)
            return false;

        // The e500 local-access windows carry 36-bit physical addresses.
        constexpr u64 physical_limit = 1ull << 36;

        if (parameters.ccsr_physical_base > ~u64{0} - parameters.ccsr_size ||
            parameters.ccsr_physical_base + parameters.ccsr_size > physical_limit)
            return false;

        if (parameters.mmio_child_base > ~u64{0} - parameters.mmio_size ||
            parameters.mmio_parent_base > ~u64{0} - parameters.mmio_size ||
            parameters.mmio_parent_base + parameters.mmio_size > physical_limit)
            return false;

        // The BAR window is addressed through 32-bit effective addresses.
        if (parameters.mmio_size > 0x80000000ull)
            return false;

        if (parameters.ram_size != 0) {
            if (parameters.ram_base > ~u64{0} - parameters.ram_size ||
                parameters.ram_base + parameters.ram_size > physical_limit)
                return false;

            // The outbound CPU window must not shadow RAM or CCSR, and the
            // inbound DMA window must not translate over CCSR either.
            if (ranges_overlap(parameters.mmio_parent_base, parameters.mmio_size,
                               parameters.ram_base, parameters.ram_size) ||
                ranges_overlap(parameters.mmio_parent_base, parameters.mmio_size,
                               parameters.ccsr_physical_base, parameters.ccsr_size) ||
                ranges_overlap(parameters.ram_base, parameters.ram_size,
                               parameters.ccsr_physical_base, parameters.ccsr_size))
                return false;
        }

        const u64 reg_base  = parameters.ccsr_effective_base + reg_offset;
        const u64 mpic_base = parameters.ccsr_effective_base + mpic_offset;

        mmio_child  = parameters.mmio_child_base;
        mmio_parent = parameters.mmio_parent_base;
        mmio_size   = parameters.mmio_size;

        if (!program_outbound(reg_base, parameters.mmio_child_base,
                              parameters.mmio_parent_base, parameters.mmio_size))
            return false;

        // Identity DMA window: drivers program absolute CPU physical
        // addresses into their bus-master registers, so the PCI address the
        // device emits must equal the CPU address.  Mapping PCI 0.. onto RAM
        // instead would double the offset whenever RAM does not start at 0.
        if (parameters.ram_size != 0 &&
            !program_inbound(reg_base, parameters.ram_base, parameters.ram_base,
                             parameters.ram_size))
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
