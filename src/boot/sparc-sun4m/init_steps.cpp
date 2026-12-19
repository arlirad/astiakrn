#include <astia/arch/page_map.hpp>
#include <astia/core/timer.hpp>
#include <astia/init.hpp>
#include <astia/mm/heap.hpp>

#include "../../dev/console.hpp"
#include "board.hpp"
#include "early_boot.hpp"
#include "intc.hpp"
#include "lance.hpp"
#include "smp.hpp"
#include "timer.hpp"

namespace astia::boot::sparc::sun4m::early {
    namespace {
        namespace platform = astia::plat::sparc_sun4m;

        /// Heap window: 32 MiB just past the on-board I/O window.  It must
        /// not overlap the identity-mapped RAM range: physical frames are
        /// addressed by their identity address, and a heap mapping over RAM
        /// would shadow it.
        constexpr astia::u64 heap_base  = 0x72000000;
        constexpr astia::usz heap_bytes = 32 * 1024 * 1024;

        constexpr astia::u32 timer_interval_ms =
            astia::plat::sparc_sun4m::timer::interrupt_interval_ms;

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

    core::task<void> step_paging(init::context&) {
        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map);

        co_return astia::error_t::enone;
    }

    /// Route the Slavio system timer to the boot CPU and start its periodic
    /// tick.  The C trap dispatcher is still the stage's; the generic ISR
    /// router and the timer hook are a later milestone.
    core::task<void> step_interrupts(init::context&) {
        platform::intc::disable(platform::interrupt_master_base, 0x7fffffffu);
        platform::intc::set_target_cpu(platform::interrupt_master_base, 0);
        platform::timer::set_limit(
            platform::system_timer_base,
            platform::timer::limit_for_milliseconds(timer_interval_ms));
        platform::intc::enable(platform::interrupt_master_base,
                               1u << platform::timer_irq_bit);

        co_return astia::error_t::enone;
    }

    /// Expose the ESCC ttya as the process console.  The ESCC driver is
    /// transmit-only, so the step succeeds with a write-only console.
    core::task<void> step_console(init::context&) {
        if (!astia::dev::serial_console_init(serial_console_backend()))
            co_return astia::error_t::eio;

        (void) serial_console_enable_receive();

        co_return astia::error_t::enone;
    }

    /// Probe the on-board Lance, publish its netdev and route its Slavio
    /// interrupt source.  The controller only needs the page map and the
    /// interrupt controller windows, so it sits after both.
    core::task<void> step_lance(init::context&) {
        if (!astia::plat::sparc_sun4m::lance::probe())
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }

    /// Round-trip an ARP request through the generic transmit and receive
    /// paths once interrupts are live.  This runs before init is launched;
    /// a missing reply is reported but does not fail the boot.
    core::task<void> step_lance_selftest(init::context&) {
        co_await astia::plat::sparc_sun4m::lance::selftest();

        // Always unmask the Lance after the self-test: when a link driver
        // already owns the device the self-test returns without doing it, and
        // received frames are only serviced from the interrupt.
        astia::plat::sparc_sun4m::lance::enable_irq();

        co_return astia::error_t::enone;
    }

    /// SMP on sun4m is out of scope until init runs on the boot CPU; the
    /// boot layer reports the single CPU it actually runs on.
    core::task<void> step_smp(init::context&) {
        smp::cpu_result results[smp::max_cpus]{};
        astia::u32      online = 1;

        if (!smp::start(platform_info(), results, smp::max_cpus, online))
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }
} // namespace astia::boot::sparc::sun4m::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::sparc::sun4m::early::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::sparc::sun4m::early::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::sparc::sun4m::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::sparc::sun4m::early::step_console,
                "fs", "interrupts")
ASTIA_INIT_STEP(devices, smp, astia::boot::sparc::sun4m::early::step_smp, "boot_info")
ASTIA_INIT_STEP(devices, lance, astia::boot::sparc::sun4m::early::step_lance,
                "interrupts", "paging")
ASTIA_INIT_STEP(late, lance_selftest,
                astia::boot::sparc::sun4m::early::step_lance_selftest, "lance")
