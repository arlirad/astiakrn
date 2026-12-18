#include "pci_intx.hpp"

#include <astia/arch/interrupts.hpp>
#include <astia/log.hpp>

#include "gicv2.hpp"
#include "irq_dispatch.hpp"

// Bridge from the device-tree PCI host bridge interrupt-map to the GICv2
// distributor.  The platform line is the SPI number (INTID - 32), matching
// the shared callback namespace the rest of the port registers on; one GIC
// route per INTID fans the interrupt out to every listener of the line.
namespace astia::arch::armv7 {
    namespace {
        using logs = astia::log::context<"pci">::child<"intx">;

        constexpr u32 first_spi_id = 32;
        constexpr u32 last_spi_id  = 1019;
        /// The generic ARMv7 line table is indexed by u8.
        constexpr u32 max_line      = 255;
        constexpr u8  intx_priority = 0xa0;

        pci_intx_table table{};
        u8             target    = 0;
        bool           installed = false;

        struct spi_route {
            u32  intid = 0;
            u8   line  = 0;
            bool used  = false;
        };

        spi_route routes[max_pci_intx_entries]{};

        u32 delivered = 0;

        /// Owns the platform line so the generic dispatcher runs the line's
        /// callback list; the device work lives in those callbacks.
        void line_entry() {}

        [[nodiscard]] bool spi_of(u32 intid, u8& line) {
            if (intid < first_spi_id || intid > last_spi_id)
                return false;

            const u32 spi = intid - first_spi_id;
            if (spi > max_line)
                return false;

            line = static_cast<u8>(spi);

            return true;
        }

        [[nodiscard]] spi_route* route_of(u32 intid) {
            for (spi_route& entry : routes) {
                if (entry.used && entry.intid == intid)
                    return &entry;
            }

            return nullptr;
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

            if (route_of(intid) != nullptr)
                return true;

            spi_route* free_entry = nullptr;

            for (spi_route& entry : routes) {
                if (!entry.used) {
                    free_entry = &entry;

                    break;
                }
            }

            if (free_entry == nullptr)
                return false;

            // The line's owner has to exist before the GIC can deliver:
            // dispatch_irq_handler only runs callbacks behind a claimed line.
            if (!register_irq_handler(line, line_entry))
                return false;

            // Publish the INTID -> line route before enabling the SPI: the
            // first interrupt may arrive as soon as the GIC accepts it.
            *free_entry = {intid, line, true};

            // Shared SPI configuration: Group 1 when the GIC has Security
            // extensions (the port runs Non-secure), priority below the
            // timer, boot-CPU target, trigger type from the DT flags.
            gicv2::set_group(intid, gicv2::security_extensions());
            gicv2::set_priority(intid, intx_priority);
            gicv2::set_target(intid, target);
            gicv2::set_config(intid, (trigger & 1u) != 0);
            gicv2::clear_pending(intid);
            gicv2::enable_interrupt(intid);

            logs::info("route intid=%u line=%u trigger=%u", static_cast<unsigned>(intid),
                       static_cast<unsigned>(line), static_cast<unsigned>(trigger));

            return true;
        }
    } // namespace

    void install_pci_intx(const pci_intx_table& value, u8 gic_target) {
        table     = value;
        target    = gic_target;
        installed = true;

        set_pci_intx_ops({resolve, route});
    }

    bool dispatch_pci_intx(u32 intid) {
        const spi_route* entry = route_of(intid);
        if (entry == nullptr)
            return false;

        ++delivered;

        if (delivered <= 8 || (delivered % 1024) == 0)
            logs::info("intid=%u line=%u delivered=%u", static_cast<unsigned>(intid),
                       static_cast<unsigned>(entry->line),
                       static_cast<unsigned>(delivered));

        (void) dispatch_irq_handler(entry->line);

        return true;
    }
} // namespace astia::arch::armv7
