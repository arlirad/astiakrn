#include <astia/arch/pci_intx.hpp>

#include "plic.hpp"

namespace astia::arch::riscv64 {
    namespace {
        pci_intx_table table{};
        u64            plic_base    = 0;
        u32            plic_context = 0;
        bool           installed    = false;
        u32            route_count[64]{};

        void plic_irq_entry() {}

        bool resolve(u8 bus, u8 device, u8 function, u8 pin, u8& line, u32& intid,
                     u32& trigger) {
            if (!installed)
                return false;

            const u32 address =
                (u32{bus} << 16) | (u32{device} << 11) | (u32{function} << 8);

            if (!pci_intx_lookup(table, address, pin, intid, trigger) || intid >= 64)
                return false;

            line = static_cast<u8>(intid);

            return true;
        }

        bool route(u8 line, u32 intid, u32) {
            if (!installed || line != intid || intid >= 64)
                return false;

            plic::set_priority(plic_base, intid, 1);

            if (route_count[line] == 0) {
                if (!astia::arch::register_irq_handler(line, plic_irq_entry))
                    return false;
            }

            ++route_count[line];

            return true;
        }

        bool release(u8 line, u32 intid, u32& remaining) {
            if (!installed || line != intid || intid >= 64 || route_count[line] == 0)
                return false;

            remaining = --route_count[line];
            if (remaining != 0)
                return true;

            plic::disable(plic_base, plic_context, intid);

            return astia::arch::unregister_irq_handler(line);
        }
    } // namespace

    void install_pci_intx(const pci_intx_table& value, u64 base, u32 context) {
        table        = value;
        plic_base    = base;
        plic_context = context;
        installed    = true;

        set_pci_intx_ops({resolve, route, release});
    }
} // namespace astia::arch::riscv64
