#include "pci_intx.hpp"

#include <astia/arch/interrupts.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/log.hpp>

#include "gicv2.hpp"
#include "irq_dispatch.hpp"

// Bridge from the device-tree PCI host bridge interrupt-map to the GICv2
// distributor.  The generic ARMv7 line table is u8-wide, so a platform line
// is the GIC INTID truncated to eight bits: every line user on the port
// (timer PPI, reschedule SGI, serial console, PCI INTx) names that one
// namespace.  One GIC route per INTID fans the interrupt out to every
// listener registered on the same line.
namespace astia::arch::armv7 {
    namespace {
        using logs = astia::log::context<"pci">::child<"intx">;

        constexpr u32 first_spi_id = 32;
        constexpr u32 last_spi_id  = 1019;
        /// Highest INTID the u8 line table can name: SPI 0..223 (INTID
        /// 32..255).  Wider GIC SPIs exist but cannot reach a line.
        constexpr u32 max_line      = 255;
        constexpr u8  intx_priority = 0xa0;

        pci_intx_table table{};
        u8             target    = 0;
        bool           installed = false;

        /// Serialises the route table between process-context routing and
        /// interrupt-context dispatch.  Interrupt-safe: dispatch runs from
        /// the IRQ path, so the guard also masks IRQs on the holding CPU.
        core::spinlock route_lock;

        struct spi_route {
            u32 intid = 0;
            u8  line  = 0;
            /// Live route() claims.  The SPI is unmasked while this is
            /// nonzero and torn down when the last claim is released.
            u32  users = 0;
            bool used  = false;
        };

        /// One entry per routed INTID.  Entries are reused once their last
        /// claim is released; max_pci_intx_entries is the hard bound and
        /// exhaustion fails the claim instead of stealing a live route.
        spi_route routes[max_pci_intx_entries]{};

        astia::atomic<u32> delivered;

        /// Owns the platform line so the generic dispatcher runs the line's
        /// callback list; the device work lives in those callbacks.
        void line_entry() {}

        [[nodiscard]] bool spi_of(u32 intid, u8& line) {
            if (intid < first_spi_id || intid > last_spi_id)
                return false;

            // The line is the INTID itself (u8-truncated), so it stays in
            // the namespace the rest of the port registers on.  Wider GIC
            // SPIs exist, but the platform line type is u8:
            // install_pci_intx reports the entries this limit drops.
            if (intid > max_line)
                return false;

            line = static_cast<u8>(intid);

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

            astia::arch::interrupt_spinlock_guard guard(route_lock);

            if (spi_route* existing = route_of(intid); existing != nullptr) {
                if (existing->line != line)
                    return false;

                ++existing->users;

                return true;
            }

            spi_route* free_entry = nullptr;

            for (spi_route& entry : routes) {
                if (!entry.used) {
                    free_entry = &entry;

                    break;
                }
            }

            if (free_entry == nullptr) {
                logs::error("route table full (%u): intid=%u line=%u not routed",
                            static_cast<unsigned>(max_pci_intx_entries),
                            static_cast<unsigned>(intid), static_cast<unsigned>(line));

                return false;
            }

            // The line's owner has to exist before the GIC can deliver:
            // dispatch_irq_handler only runs callbacks behind a claimed line.
            if (!register_irq_handler(line, line_entry))
                return false;

            // Publish the INTID -> line route before the SPI is enabled: the
            // first interrupt may arrive as soon as the GIC accepts it.
            *free_entry = {intid, line, 1, true};

            // Shared SPI configuration: Group 1 when the GIC has Security
            // extensions (the port runs Non-secure), priority below the
            // timer, boot-CPU target, trigger type from the DT flags.  The
            // SPI stays disabled until the claiming listener is linked and
            // calls enable(), so a pending INTx cannot dispatch an empty
            // callback list.
            gicv2::set_group(intid, gicv2::security_extensions());
            gicv2::set_priority(intid, intx_priority);
            gicv2::set_target(intid, target);
            gicv2::set_config(intid, (trigger & 1u) != 0);
            gicv2::clear_pending(intid);

            logs::info("route intid=%u line=%u trigger=%u", static_cast<unsigned>(intid),
                       static_cast<unsigned>(line), static_cast<unsigned>(trigger));

            return true;
        }

        /// Open or quiet the SPI owning `line`.  The route's claim count is
        /// the line refcount: no user means the SPI must stay masked.
        bool set_line_enabled(u8 line, bool enabled) {
            astia::arch::interrupt_spinlock_guard guard(route_lock);

            for (spi_route& entry : routes) {
                if (!entry.used || entry.line != line || entry.users == 0)
                    continue;

                if (enabled) {
                    gicv2::enable_interrupt(entry.intid);
                }
                else {
                    gicv2::disable_interrupt(entry.intid);
                    gicv2::clear_pending(entry.intid);
                }

                return true;
            }

            return false;
        }

        bool release(u8 line, u32 intid, u32& remaining) {
            remaining = 0;

            astia::arch::interrupt_spinlock_guard guard(route_lock);

            spi_route* entry = route_of(intid);

            if (entry == nullptr)
                return true;

            if (entry->line != line)
                return false;

            if (entry->users != 0)
                --entry->users;

            remaining = entry->users;

            // Other claims keep the SPI: the caller re-enables the line for
            // them after the callback is unlinked.
            if (remaining != 0)
                return true;

            // Last user: a still-asserted level line must stop reaching the
            // CPU before the handler behind it goes away.
            gicv2::disable_interrupt(intid);
            gicv2::clear_pending(intid);

            // A dispatch in flight keeps the line handler; the entry stays
            // with zero users and the next claim or release retries.
            if (astia::arch::unregister_irq_handler(line))
                *entry = {};

            return true;
        }
    } // namespace

    void install_pci_intx(const pci_intx_table& value, u8 gic_target) {
        table     = value;
        target    = gic_target;
        installed = true;

        // The line namespace is u8-wide: report INTx entries the port can
        // never resolve instead of silently falling back to polling later.
        for (u32 index = 0; index < value.count && index < max_pci_intx_entries;
             ++index) {
            const u32 intid = value.entries[index].intid;

            if (intid >= first_spi_id && intid <= last_spi_id && intid > max_line)
                logs::warning("intx intid=%u exceeds the u8 line namespace (max %u); "
                              "entry ignored",
                              static_cast<unsigned>(intid),
                              static_cast<unsigned>(max_line));
        }

        set_pci_intx_ops({resolve, route, release});
    }

    bool set_pci_intx_line_enabled(u8 line, bool enabled) {
        return set_line_enabled(line, enabled);
    }

    bool dispatch_pci_intx(u32 intid) {
        u8  line  = 0;
        u32 total = 0;

        {
            astia::arch::interrupt_spinlock_guard guard(route_lock);

            const spi_route* entry = route_of(intid);
            if (entry == nullptr)
                return false;

            line  = entry->line;
            total = delivered.fetch_add(1, astia::memory_order::relaxed) + 1;
        }

        if (total <= 8 || (total % 1024) == 0)
            logs::info("intid=%u line=%u delivered=%u", static_cast<unsigned>(intid),
                       static_cast<unsigned>(line), static_cast<unsigned>(total));

        (void) dispatch_irq_handler(line);

        return true;
    }
} // namespace astia::arch::armv7
