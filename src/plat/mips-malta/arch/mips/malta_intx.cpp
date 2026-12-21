#include "malta_intx.hpp"

#include <astia/arch/interrupts.hpp>
#include <astia/arch/mips/cp0.hpp>
#include <astia/arch/pci_config.hpp>
#include <astia/arch/pci_intx.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>

#include "malta_pic.hpp"

// Legacy PCI INTx on Malta: the GT64120 PCI bus swizzles INTx pins to PIIX4
// PIRQ[A:D] (hw/mips/malta.c malta_pci_slot_get_pirq), and the PIIX4 PIRQRC
// registers map those to ISA IRQ numbers (the firmware programs
// {10, 10, 11, 11}).  The ISA line then enters the 8259 pair, whose output is
// CPU interrupt pin IP2.
namespace astia::plat::mips_malta {
    namespace {
        using logs = astia::log::context<"pci">::child<"intx">;

        constexpr u8  piix4_device    = 10;
        constexpr u8  piix4_function  = 0;
        constexpr u16 pirq_route_base = 0x60;
        constexpr u8  isa_irq_count   = 16;

        /// Level-triggered flag shared with the PIC backend (bit 0).
        constexpr u32 trigger_level = 1;

        struct intx_line {
            u32  users = 0;
            bool used  = false;
        };

        intx_line             lines[isa_irq_count]{};
        astia::core::spinlock route_lock;

        /// Owns the ISA line so the generic dispatcher runs its callback
        /// list; the device work lives in the PCI IRQ callbacks.
        void line_entry() {}

        /// PIIX4 PIRQ index for one function's INTx pin, following QEMU's
        /// Malta swizzle.
        u8 pirq_of(u8 device, u8 pin) {
            const u8 irq_num = static_cast<u8>(pin - 1);

            switch (device) {
            case 10: // PIIX4 USB.
                return 3;
            case 11: // Ethernet.
                return 1;
            case 12: // Audio.
                return 2;
            default:
                if (device >= 18 && device <= 21)
                    return static_cast<u8>((device - 18 + irq_num) & 0x03u);

                return irq_num;
            }
        }

        bool resolve(u8 bus, u8 device, u8 function, u8 pin, u8& line, u32& intid,
                     u32& trigger) {
            (void) bus;
            (void) function;

            if (pin == 0 || pin > 4)
                return false;

            const u8 pirq = pirq_of(device, pin);

            // Read through the generic PCI layer, not the arch primitive.
            // The arch read byte-swaps the GT config-data dword, and on
            // this big-endian port that mirrors the PIRQRC bytes: the
            // rtl8139 on PIRQB was routed to IRQ 11 while QEMU (PIRQB=10)
            // delivers it on IRQ 10.  The generic layer applies the
            // matching conversion, so its value is the real PCI dword.
            u32 route = 0;

            if (!astia::hw::pci_config_read32({0, piix4_device, piix4_function},
                                              pirq_route_base, route))
                return false;

            const u8 isa_irq = static_cast<u8>((route >> (8u * pirq)) & 0xffu);

            if (isa_irq == 0 || isa_irq == 0xff || isa_irq >= isa_irq_count)
                return false;

            line    = isa_irq;
            intid   = isa_irq;
            trigger = trigger_level;

            return true;
        }

        bool route(u8 line, u32 intid, u32 trigger) {
            (void) intid;

            astia::arch::interrupt_spinlock_guard guard(route_lock);

            if (line >= isa_irq_count)
                return false;

            if (!lines[line].used) {
                if (!astia::arch::register_irq_handler(line, line_entry))
                    return false;

                lines[line].used = true;
            }

            // PCI INTx are level-triggered; the 8259 must know or it misses
            // a still-asserted line after the EOI.
            if (trigger != 0)
                pic::set_level_triggered(line, true);

            pic::unmask(line);
            astia::arch::mips::cp0::write_status(astia::arch::mips::cp0::read_status() |
                                                 astia::arch::mips::cp0::status_im(2));

            ++lines[line].users;

            return true;
        }

        bool release(u8 line, u32 intid, u32& remaining) {
            (void) intid;

            remaining = 0;

            astia::arch::interrupt_spinlock_guard guard(route_lock);

            if (line >= isa_irq_count || !lines[line].used || lines[line].users == 0)
                return true;

            --lines[line].users;

            remaining = lines[line].users;

            // Other claims keep the line enabled for them.
            if (remaining != 0)
                return true;

            pic::mask(line);

            if (astia::arch::unregister_irq_handler(line))
                lines[line] = {};

            return true;
        }
    } // namespace

    void install_pci_intx() {
        astia::arch::set_pci_intx_ops({resolve, route, release});
    }
} // namespace astia::plat::mips_malta
