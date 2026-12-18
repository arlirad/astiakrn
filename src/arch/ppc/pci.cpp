#include "pci.hpp"

#include <astia/arch/interrupts.hpp>
#include <astia/arch/pci_config.hpp>
#include <astia/log.hpp>

#include "mpic.hpp"

// ppce500 PCI host bridge: indirect configuration space and INTx routing.
//
// QEMU models the Freescale controller (hw/pci-host/ppce500.c): CFGADDR at
// CCSR+0x0 and CFGDATA at CCSR+0x4 inside the /pci register window.  The
// address register is big-endian and carries the classic 0x80000000 enable
// bit, bus << 16, device << 11, function << 8 and the dword offset.  The data
// register is *little*-endian (pci_host_data_le_ops), so on this big-endian
// CPU a plain 32-bit load/store moves the byte-swapped dword; the generic PCI
// core in src/hw/pci.cpp performs the PCI-space byte swap on top.  Keeping the
// raw value here is what makes that single conversion correct.
namespace astia {
    namespace {
        u64 config_address = 0;
        u64 config_data    = 0;

        /// The e500 host bridge exposes the classic 256-byte configuration
        /// space through CF8/CFC; extended configuration space needs ECAM,
        /// which this controller does not implement.
        constexpr u16 config_space_limit = 0x100;

        astia::arch::pci_intx_table intx_table{};
        bool                        intx_installed = false;

        using intx_logs = astia::log::context<"pci">::child<"intx">;

        /// Claims per platform line.  The line namespace is the MPIC source
        /// number, which is u8-wide for the INTx inputs.
        u32 line_users[256]{};

        /// Owner of a routed line: the work lives in the shared callbacks.
        void line_entry() {}

        u32 config_address_value(astia::arch::pci_bdf device, u16 offset) {
            return 0x80000000u | (static_cast<u32>(device.bus) << 16) |
                   (static_cast<u32>(device.device) << 11) |
                   (static_cast<u32>(device.function) << 8) | (offset & 0xfcu);
        }

        void select_config_address(astia::arch::pci_bdf device, u16 offset) {
            *reinterpret_cast<volatile u32*>(static_cast<usz>(config_address)) =
                config_address_value(device, offset);

            // The address register must reach the controller before the data
            // access; both live in guarded CCSR memory, and eieio makes the
            // ordering explicit for the PCI bridge.
            asm volatile("eieio" ::: "memory");
        }

        u32 read_config_dword(astia::arch::pci_bdf device, u16 offset) {
            if (!device.valid() || offset >= config_space_limit || config_address == 0 ||
                config_data == 0)
                return ~u32{0};

            select_config_address(device, offset);

            return *reinterpret_cast<volatile const u32*>(static_cast<usz>(config_data));
        }

        void write_config_dword(astia::arch::pci_bdf device, u16 offset, u32 value) {
            if (!device.valid() || offset >= config_space_limit || config_address == 0 ||
                config_data == 0)
                return;

            select_config_address(device, offset);

            *reinterpret_cast<volatile u32*>(static_cast<usz>(config_data)) = value;
        }

        bool intx_resolve(u8 bus, u8 device, u8 function, u8 pin, u8& line, u32& intid,
                          u32& trigger) {
            if (!intx_installed || pin == 0 || pin > 4)
                return false;

            // PCI child unit address: bus << 16 | device << 11 | function << 8.
            const u32 address_hi =
                (u32{bus} << 16) | (u32{device} << 11) | (u32{function} << 8);

            u32 resolved_intid   = 0;
            u32 resolved_trigger = 0;

            if (!astia::arch::pci_intx_lookup(intx_table, address_hi, pin, resolved_intid,
                                              resolved_trigger))
                return false;

            if (resolved_intid > 0xffu)
                return false;

            line    = static_cast<u8>(resolved_intid);
            intid   = resolved_intid;
            trigger = resolved_trigger;

            return true;
        }

        bool intx_route(u8 line, u32 intid, u32) {
            if (!intx_installed || line != intid || intid > 0xffu)
                return false;

            if (line_users[line] == 0 &&
                !astia::arch::register_irq_handler(line, line_entry))
                return false;

            if (!astia::arch::ppc::mpic::route(intid)) {
                if (line_users[line] == 0)
                    (void) astia::arch::unregister_irq_handler(line);

                return false;
            }

            ++line_users[line];

            intx_logs::info("source=%u line=%u", intid, line);

            return true;
        }

        bool intx_release(u8 line, u32 intid, u32& remaining) {
            remaining = 0;

            if (line != intid || line_users[line] == 0)
                return true;

            --line_users[line];

            if (!astia::arch::ppc::mpic::release(intid, remaining))
                return false;

            if (remaining == 0)
                (void) astia::arch::unregister_irq_handler(line);

            return true;
        }
    } // namespace
} // namespace astia

namespace astia::arch::ppc::pci {
    void set_config_window(u64 address, u64 data) {
        config_address = address;
        config_data    = data;
    }

    void install_intx(const astia::arch::pci_intx_table& table) {
        intx_table     = table;
        intx_installed = true;

        set_pci_intx_ops({intx_resolve, intx_route, intx_release});
    }
} // namespace astia::arch::ppc::pci

namespace astia::arch {
    u32 pci_config_read32(pci_bdf address, u16 offset) {
        return read_config_dword(address, offset);
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        write_config_dword(address, offset, value);
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        // The raw dword is byte-swapped relative to PCI order, so PCI byte
        // `offset & 3` sits at (3 - (offset & 3)) in the register value.
        const u32 shift = (3u - (offset & 3u)) * 8u;
        u32       word  = read_config_dword(address, static_cast<u16>(offset & ~3u));

        word = (word & ~(0xffu << shift)) | (static_cast<u32>(value) << shift);

        write_config_dword(address, static_cast<u16>(offset & ~3u), word);
    }
} // namespace astia::arch
