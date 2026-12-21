// Sabre PCI INTx routing for the sun4u port.
//
// QEMU models the Sabre APB interrupt block (hw/pci-host/sabre.c): a PCI
// INTx line is swizzled by the Simba bridge into one of 32 INOs, the IMAP
// group register gates it, and a pending INO is delivered to the CPU as
// TT_IVEC with the vector readable through ASI_INTR_R (0x7f).  The guest
// acknowledges by writing the ICLR group register, which drops the request
// and the ivec line.  Register facts are shared with scratch/sabre-intx.md.

#include <astia/arch/pci_intx.hpp>
#include <astia/common.hpp>
#include <astia/hw/pci.hpp>

#include "board.hpp"
#include "sabre_intx.hpp"

namespace astia::arch::sparc64 {
    namespace {
        constexpr u32 bypass_asi     = 0x15;
        constexpr u32 pci_imap_base  = 0xc00;
        constexpr u32 obio_imap_base = 0x1000;
        constexpr u32 pci_iclr_base  = 0x1400;
        constexpr u32 obio_iclr_base = 0x1800;
        constexpr u32 imap_enable    = 0x80000000u;
        constexpr u32 pci_ino_count  = 32;
        constexpr u32 max_claims     = 4;

        bool installed = false;

        // One claim counter per Sabre line: the IMAP ENABLE bit stays set
        // while any listener holds the line.
        u32 claims[64]{};

        u64 sabre_base() {
            return astia::plat::sparc64_sun4u::sabre_config_base;
        }

        u32 sabre_read(u32 offset) {
            u32 value = 0;

            __asm__ volatile("lduwa [%1] %2, %0"
                             : "=r"(value)
                             : "r"(sabre_base() + offset), "i"(bypass_asi)
                             : "memory");

            return value;
        }

        void sabre_write(u32 offset, u32 value) {
            __asm__ volatile("stwa %0, [%1] %2"
                             :
                             : "r"(value), "r"(sabre_base() + offset), "i"(bypass_asi)
                             : "memory");
        }

        u32 imap_offset(u32 ino) {
            return ino < pci_ino_count ? pci_imap_base + 8 * (ino >> 2) + 4
                                       : obio_imap_base + 8 * (ino - pci_ino_count) + 4;
        }

        u32 iclr_offset(u32 ino) {
            return ino < pci_ino_count ? pci_iclr_base + 0x20 * (ino >> 2) + 4
                                       : obio_iclr_base + 8 * (ino - pci_ino_count) + 4;
        }

        // CONTROL word: ENABLE | INO[10:6] | map-group[4:2].
        u32 imap_value(u32 ino) {
            return (ino << 6) | ((ino >> 2) << 2);
        }

        // The two Simba bridges are functions 0 and 1 of bus-0 device 1.  The
        // firmware assigns their secondary bus numbers; the swizzle is chosen
        // by which bridge owns the device's bus.
        bool bridge_secondary_bus(u8 function, u8& bus) {
            astia::hw::pci_bdf address{};

            address.bus      = 0;
            address.device   = 1;
            address.function = function;

            return astia::hw::pci_config_read8(address, 0x19, bus);
        }

        bool resolve(u8 bus, u8 device, u8 function, u8 pin, u8& line, u32& intid,
                     u32& trigger) {
            (void) function;

            if (!installed || pin < 1 || pin > 4)
                return false;

            const u32 irq = pin - 1;

            for (u8 bridge = 0; bridge < 2; ++bridge) {
                u8 secondary = 0;

                if (!bridge_secondary_bus(bridge, secondary) || secondary != bus)
                    continue;

                // QEMU wires Simba B to function 0 and Simba A to function 1
                // (hw/pci-host/sabre.c): A starts at INO 0, B at 0x10.  The
                // slot is the device number on the secondary bus.
                const u32 base = bridge == 0 ? 0x10 : 0;
                const u32 ino  = (base + (static_cast<u32>(device) << 2) + irq) & 0x1f;

                line    = static_cast<u8>(ino);
                intid   = ino;
                trigger = 0; // level, active low

                return true;
            }

            return false;
        }

        bool route(u8 line, u32 intid, u32 trigger) {
            (void) trigger;

            if (!installed || line >= pci_ino_count || intid != line ||
                claims[line] == max_claims)
                return false;

            if (claims[line] == 0)
                sabre_write(imap_offset(line), imap_value(line));

            ++claims[line];

            return true;
        }

        bool release(u8 line, u32 intid, u32& remaining) {
            remaining = 0;

            if (!installed || line >= pci_ino_count || intid != line || claims[line] == 0)
                return false;

            --claims[line];

            remaining = claims[line];

            if (remaining == 0) {
                sabre_write(imap_offset(line), imap_value(line));
                sabre_acknowledge(line);
            }

            return true;
        }
    } // namespace

    void install_sabre_intx() {
        astia::arch::set_pci_intx_ops({resolve, route, release});

        installed = true;
    }

    bool sabre_line_enabled(u32 ino, bool enabled) {
        if (!installed || ino >= 64)
            return false;

        const u32 offset = imap_offset(ino);
        u32       value  = sabre_read(offset);

        if (enabled)
            value |= imap_enable;
        else
            value &= ~imap_enable;

        sabre_write(offset, value);

        return true;
    }

    void sabre_acknowledge(u32 ino) {
        if (!installed || ino >= 64)
            return;

        sabre_write(iclr_offset(ino), 0);
    }
} // namespace astia::arch::sparc64
