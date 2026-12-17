#include "pci_intx.hpp"

#include "irq.hpp"

// Bridge from the device-tree PCI host bridge interrupt-map to the GICv3
// router.  The platform line namespace is the SPI number (INTID - 32): PCI
// INTx listeners register on that line through the generic
// register_irq_callback family, and one SPI route per INTID fans the GIC
// interrupt out to every listener on the line.
namespace astia::arch::aarch64 {
    namespace {
        pci_intx_table table{};
        gicv3::region  distributor{};
        u32            affinity  = 0;
        bool           installed = false;

        struct line_route {
            u8   line  = 0;
            u32  intid = 0;
            bool used  = false;
        };

        line_route routes[max_pci_intx_entries]{};

        void spi_entry(void* context) {
            // The line is carried as the context value; line 0 is the null
            // pointer and decodes back to 0.
            const auto line = static_cast<u8>(reinterpret_cast<u64>(context));

            irq::dispatch_line(line);
        }

        [[nodiscard]] bool spi_of(u32 intid, u8& line) {
            if (intid < irq::first_spi_id || intid > irq::last_spi_id)
                return false;

            const u32 spi = intid - irq::first_spi_id;

            if (spi > 0xff)
                return false;

            line = static_cast<u8>(spi);

            return true;
        }

        bool resolve(u8 bus, u8 device, u8 function, u8 pin, u8& line, u32& intid,
                     u32& trigger) {
            if (!installed || pin == 0 || pin > 4)
                return false;

            // PCI child unit address: bus << 16 | device << 11 | function << 8.
            const u32 address_hi =
                (u32{bus} << 16) | (u32{device} << 11) | (u32{function} << 8);

            u32 resolved_intid   = 0;
            u32 resolved_trigger = 0;

            if (!pci_intx_lookup(table, address_hi, pin, resolved_intid,
                                 resolved_trigger))
                return false;

            u8 resolved_line = 0;

            if (!spi_of(resolved_intid, resolved_line))
                return false;

            line    = resolved_line;
            intid   = resolved_intid;
            trigger = resolved_trigger;

            return true;
        }

        bool route(u8 line, u32 intid, u32 trigger) {
            u8 expected_line = 0;

            if (!installed || !spi_of(intid, expected_line) || expected_line != line)
                return false;

            // A shared line is programmed once; later claims only attach
            // their callback to the same line list.
            if (!irq::registered_spi(intid)) {
                if (irq::register_spi_route(intid, spi_entry,
                                            reinterpret_cast<void*>(static_cast<u64>(
                                                line))) != irq::route_error::none)
                    return false;

                if (!gicv3::enable_spi(distributor, intid, affinity,
                                       (trigger & 1u) != 0 ? gicv3::trigger::edge
                                                           : gicv3::trigger::level)) {
                    // Do not leave a registered-but-disabled route behind:
                    // a retry would skip enable_spi and report success.
                    (void) irq::unregister_spi_route(intid);

                    return false;
                }
            }

            for (const line_route& entry : routes) {
                if (entry.used && entry.line == line)
                    return true;
            }

            for (line_route& entry : routes) {
                if (!entry.used) {
                    entry = {line, intid, true};

                    return true;
                }
            }

            return false;
        }
    } // namespace

    void install_pci_intx(const pci_intx_table& value, gicv3::region gic_distributor,
                          u32 gic_affinity) {
        table       = value;
        distributor = gic_distributor;
        affinity    = gic_affinity;
        installed   = true;

        set_pci_intx_ops({resolve, route});
    }
} // namespace astia::arch::aarch64
