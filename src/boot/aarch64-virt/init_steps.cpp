#include <astia/arch/cpu.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/timer.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/mm/heap.hpp>

#include "../../dev/console.hpp"
#include "../../sys/aio.hpp"
#include "early_boot.hpp"
#include "gic.hpp"
#include "irq.hpp"
#include "pci_intx.hpp"
#include "port.hpp"
#include "smp.hpp"
#include "timer.hpp"

namespace astia::boot::aarch64::virt::early {
    namespace {
        /// Ticks per CNTP_TVAL reload, captured when the periodic service
        /// starts.  The PPI is level-triggered, so the handler must rearm the
        /// comparator before returning or the source stays asserted.
        astia::u32 timer_interval_ticks = 0;

        /// Redistributor of the boot CPU, published by the interrupts step for
        /// the secondary bring-up.
        astia::u64 boot_redistributor_base = 0;

        /// Affinity of the boot CPU: SPI routing targets it explicitly.
        astia::u32 boot_affinity = 0;

        /// Reschedule IPI: another CPU asked this one to look at its run queue.
        void reschedule_ipi(void*) {
            astia::arch::cpu::request_local_reschedule();
        }

        void timer_ppi(void*) {
            using namespace astia::arch::aarch64;

            const astia::u64 now = timer::now_ms();

            if (timer::tick_due(now)) {
                (void) timer::account_tick(now);
                (void) timer::dispatch_due(now);
                notify_timer_tick();

                astia::u32 control = 0;

                (void) timer::arm_interval(timer_interval_ticks, control);
            }
            else {
                // The comparator fired early for a parked deadline: run the
                // deadline services without advancing the tick.
                astia::core::run_timers(timer::now_ns());
                astia::sys::io_poll_tick();
            }

            // arm_interval/io_poll_tick program the comparator for their own
            // deadlines; a remaining core timer may be earlier than both.
            const astia::u64 next = astia::core::detail::earliest_timer_deadline();
            if (next != 0)
                astia::arch::arm_next_event(next);
        }

        /// Heap backing pages are freshly allocated frames mapped into the
        /// identity page map at their physical address.
        bool heap_map(astia::u64 virt, astia::u64 phys) {
            return astia::arch::kernel_page_map()->map_4k(
                virt, phys,
                astia::arch::page_flags::present | astia::arch::page_flags::writable |
                    astia::arch::page_flags::no_execute);
        }
    } // namespace

    core::task<void> step_boot(init::context& ctx) {
        ctx.info = &info();

        co_return astia::error_t::enone;
    }

    /// Publish the PCI host bridge memory windows the FDT `ranges` property
    /// describes, so the generic PCI core can assign BARs on a -kernel boot
    /// where no firmware programmed them.
    core::task<void> step_pci_window(init::context&) {
        const astia::boot::aarch64::virt::boot_info& platform = platform_info();

        for (astia::u32 index = 0; index < platform.pci.mmio_count; ++index) {
            const astia::boot::aarch64::virt::pci_mmio_window& range =
                platform.pci.mmio[index];

            if (range.size == 0 || range.base > ~astia::u64{0} - range.size)
                continue;

            astia::hw::pci_bar_window window{};

            window.base     = range.base;
            window.limit    = range.base + range.size;
            window.is_64bit = range.base >= 0x1'0000'0000ULL;

            // A malformed or surplus range must not fail the whole boot:
            // PCI just keeps the BARs it could not place unassigned.
            (void) astia::hw::pci_add_bar_window(window);
        }

        co_return astia::error_t::enone;
    }

    /// The early entry already built and activated the identity map; publish
    /// the heap window so the generic heap step can map its frames.
    core::task<void> step_paging(init::context&) {
        constexpr astia::u64 heap_base  = 0x20000000ULL;
        constexpr astia::usz heap_bytes = 32_mib;

        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map, astia::mm::heap::unmap_kernel_page);

        co_return astia::error_t::enone;
    }

    /// Publish the AArch64 PCI BAR mapper before the late PCI enumeration
    /// binds drivers: a driver's BAR acquire goes through this hook.
    core::task<void> step_pci_mmio(init::context&) {
        const bool registered = astia::hw::pci_set_mmio_mapper(
            astia::arch::pci_mmio_map, astia::arch::pci_mmio_unmap);

        co_return registered ? astia::error_t::enone : astia::error_t::eio;
    }

    /// Bring up GICv3, route the EL1 physical timer PPI, and start the
    /// periodic tick service the scheduler's timer hook consumes.
    core::task<void> step_interrupts(init::context&) {
        using namespace astia::arch::aarch64;

        const astia::boot::aarch64::virt::boot_info& platform = platform_info();

        if (!platform.gic.present)
            co_return astia::error_t::eio;

        const gicv3::boot_config config{
            {platform.gic.distributor_base, platform.gic.distributor_size},
            {platform.gic.redistributor_base, platform.gic.redistributor_size}};

        gicv3::init_result gic{};

        if (gicv3::initialize(config, gic) != gicv3::error::none)
            co_return astia::error_t::eio;

        boot_redistributor_base = gic.redistributor_base;
        boot_affinity           = gic.affinity;

        // Publish the host bridge INTx routes now that the GIC is up; a PCI
        // driver later claims its pin through pci_irq without ACPI.
        astia::arch::aarch64::install_pci_intx(
            platform.pci.intx,
            astia::arch::aarch64::gicv3::region{platform.gic.distributor_base,
                                                platform.gic.distributor_size},
            gic.affinity);

        if (irq::register_route(timer::ppi_id, timer_ppi, nullptr) !=
            irq::route_error::none)
            co_return astia::error_t::eio;

        if (irq::register_route(gicv3::ipi_sgi_id, reschedule_ipi, nullptr) !=
            irq::route_error::none)
            co_return astia::error_t::eio;

        timer::periodic_result armed{};

        if (timer::start_periodic(armed) != timer::error::none)
            co_return astia::error_t::eio;

        timer_interval_ticks = armed.ticks;

        astia::arch::cpu::interrupts();

        co_return astia::error_t::enone;
    }

    /// Expose the PL011 diagnostic console as `/dev/console` so process
    /// standard streams have a character device (there is no 16550 tty),
    /// then wire its receive interrupt into the tty input path.
    core::task<void> step_console(init::context&) {
        if (!astia::dev::serial_console_init(serial_console_backend()))
            co_return astia::error_t::eio;

        const astia::boot::aarch64::virt::boot_info& platform = platform_info();

        const astia::u32 intid = platform.console.irq;

        // No FDT interrupt specifier: leave the console write-only rather than
        // guess a GIC line.
        if (intid == 0 || !platform.gic.present)
            co_return astia::error_t::enone;

        if (intid < astia::arch::aarch64::irq::first_spi_id ||
            intid > astia::arch::aarch64::irq::last_spi_id)
            co_return astia::error_t::eio;

        if (astia::arch::aarch64::irq::register_spi_route(intid, serial_console_irq,
                                                          nullptr) !=
            astia::arch::aarch64::irq::route_error::none)
            co_return astia::error_t::eio;

        const astia::arch::aarch64::gicv3::region distributor{
            platform.gic.distributor_base, platform.gic.distributor_size};

        if (!astia::arch::aarch64::gicv3::enable_spi(distributor, intid, boot_affinity))
            co_return astia::error_t::eio;

        co_return serial_console_enable_receive() ? astia::error_t::enone
                                                  : astia::error_t::eio;
    }

    /// Bring up every secondary CPU the FDT describes.  They install the boot
    /// CPU's translation regime and their own GIC redistributor, then park
    /// until the scheduler publishes their per-CPU state.
    core::task<void> step_smp(init::context&) {
        using namespace astia::boot::aarch64::virt;

        const boot_info& platform = platform_info();

        smp::cpu_result results[max_cpus]{};
        astia::u32      online = 1;

        if (!smp::start(platform, boot_redistributor_base, results, max_cpus, online))
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }
} // namespace astia::boot::aarch64::virt::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::aarch64::virt::early::step_boot)
ASTIA_INIT_STEP(devices, pci_window, astia::boot::aarch64::virt::early::step_pci_window,
                "boot_info")
ASTIA_INIT_STEP(memory, paging, astia::boot::aarch64::virt::early::step_paging, "frames")
ASTIA_INIT_STEP(memory, pci_mmio, astia::boot::aarch64::virt::early::step_pci_mmio,
                "paging")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::aarch64::virt::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::aarch64::virt::early::step_console,
                "fs", "interrupts")
ASTIA_INIT_STEP(devices, smp, astia::boot::aarch64::virt::early::step_smp, "boot_info",
                "interrupts")
