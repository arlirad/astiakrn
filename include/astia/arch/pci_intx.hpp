#pragma once

#include <astia/arch/interrupts.hpp>
#include <astia/common.hpp>

// Legacy PCI INTx routing bridged from firmware description (device-tree
// interrupt-map) to the platform interrupt controller.  A platform installs
// its backend with set_pci_intx_ops(); pci_irq consults the wrappers when no
// ACPI _PRT is available.  The table is a plain value type so boot code,
// tests, and the arch layer can share it without linking anything.
//
// Shared lines: several PCI functions may resolve to one platform line, so a
// backend counts route() claims and must keep the line enabled while any
// claim remains; only the last release() may mask and tear it down.  The
// controller mask is per line, not per claim - mask/unmask gate every user of
// that line.  Per-function isolation comes from the function's own PCI
// INTx-disable bit, which pci_irq clears on claim and sets on release.
namespace astia::arch {
    /// PCI child unit address cells (`#address-cells = <3>` on the host
    /// bridge: phys.hi, phys.mid, phys.low).
    inline constexpr u32 pci_intx_address_cells = 3;
    /// Enough for a 32-slot host bridge whose interrupt-map covers four pins
    /// on every slot (32 * 4 entries).
    inline constexpr u32 max_pci_intx_entries = 128;

    struct pci_intx_entry {
        u32 address[pci_intx_address_cells]{}; ///< Child unit address cells.
        u32 pin     = 0; ///< Child interrupt specifier (PCI INTx pin 1..4).
        u32 intid   = 0; ///< Parent interrupt number (GIC INTID).
        u32 trigger = 0; ///< Parent flags (GIC: bit0 edge, bit1 active-low).
    };

    struct pci_intx_table {
        u32            address_mask[pci_intx_address_cells]{};
        u32            pin_mask = 0;
        u32            count    = 0;
        pci_intx_entry entries[max_pci_intx_entries]{};
    };

    /// Match one function against the table.  `address_hi` is the first child
    /// unit-address cell: bus << 16 | device << 11 | function << 8 (PCI bus
    /// binding); the remaining address cells are zero for an INTx lookup.
    /// `pin` is 1..4 (INTA#..INTD#).  Every cell is masked exactly like the
    /// device-tree interrupt-map-mask before it is compared.
    [[nodiscard]] inline bool pci_intx_lookup(const pci_intx_table& table, u32 address_hi,
                                              u32 pin, u32& intid, u32& trigger) {
        const u32 address[pci_intx_address_cells] = {address_hi, 0, 0};

        for (u32 index = 0; index < table.count && index < max_pci_intx_entries;
             ++index) {
            const pci_intx_entry& entry = table.entries[index];

            bool matches = (entry.pin & table.pin_mask) == (pin & table.pin_mask);

            for (u32 cell = 0; matches && cell < pci_intx_address_cells; ++cell) {
                matches = (entry.address[cell] & table.address_mask[cell]) ==
                          (address[cell] & table.address_mask[cell]);
            }

            if (!matches)
                continue;

            intid   = entry.intid;
            trigger = entry.trigger;

            return true;
        }

        return false;
    }

    struct pci_intx_ops {
        /// Translate one PCI function's pin into a platform IRQ line and
        /// controller interrupt number.
        bool (*resolve)(u8 bus, u8 device, u8 function, u8 pin, u8& line, u32& intid,
                        u32& trigger) = nullptr;
        /// Program the controller for one resolved line and connect it to the
        /// line's callback list.  Idempotent for a shared line.  The line is
        /// programmed but left masked; the IRQ layer's unmask opens it once
        /// its listeners are linked.
        bool (*route)(u8 line, u32 intid, u32 trigger) = nullptr;
        /// Drop one route() claim.  `remaining` reports the claims still on
        /// the line: when nonzero the caller must re-enable it for the other
        /// users.  The last claim masks the controller line, clears its
        /// pending state and disconnects the line handler.
        bool (*release)(u8 line, u32 intid, u32& remaining) = nullptr;
    };

    inline pci_intx_ops pci_intx_platform{};

    inline void set_pci_intx_ops(const pci_intx_ops& ops) {
        pci_intx_platform = ops;
    }

    inline bool resolve_pci_intx(u8 bus, u8 device, u8 function, u8 pin, u8& line,
                                 u32& intid, u32& trigger) {
        return pci_intx_platform.resolve != nullptr &&
               pci_intx_platform.resolve(bus, device, function, pin, line, intid,
                                         trigger);
    }

    inline bool route_pci_intx(u8 line, u32 intid, u32 trigger) {
        return pci_intx_platform.route != nullptr &&
               pci_intx_platform.route(line, intid, trigger);
    }

    /// A backend without the optional release hook has nothing to drop, so
    /// the operation succeeds trivially.
    inline bool release_pci_intx(u8 line, u32 intid, u32& remaining) {
        remaining = 0;

        return pci_intx_platform.release == nullptr ||
               pci_intx_platform.release(line, intid, remaining);
    }
} // namespace astia::arch

namespace astia::arch::riscv64 {
    void install_pci_intx(const astia::arch::pci_intx_table& table, u64 plic_base,
                          u32 plic_context);
} // namespace astia::arch::riscv64
