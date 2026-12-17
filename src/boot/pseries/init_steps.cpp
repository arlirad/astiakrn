#include <astia/arch/page_map.hpp>
#include <astia/arch/ppc64/page_map.hpp>
#include <astia/arch/ppc64/timer.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/task.hpp>
#include <astia/init.hpp>
#include <astia/mm/heap.hpp>

#include "boot_handoff.hpp"
#include "console.hpp"
#include "generic_console.hpp"

namespace astia::boot::pseries::early {
    namespace {
        constexpr u64 heap_base  = 0x20000000ULL;
        constexpr usz heap_bytes = 32ULL * 1024 * 1024;

        /// Heap backing pages are arbitrary frames mapped into the kernel
        /// page map at their heap virtual address.
        bool heap_map(u64 virt, u64 phys) {
            static u32 mapped = 0;

            ++mapped;

            if (mapped == 1 || (mapped % 2048) == 0) {
                astia::plat::pseries::console output{0};

                output.write("ppc64-init: heap-map pages=");
                output.write_hex(mapped, 8);
                output.write_line("");
            }

            const bool mapped_ok = astia::arch::kernel_page_map()->map_4k(
                virt, phys,
                astia::arch::page_flags::present | astia::arch::page_flags::writable |
                    astia::arch::page_flags::no_execute);
            if (!mapped_ok) {
                astia::plat::pseries::console output{0};

                output.write("ppc64-init: heap-map FAILED virt=0x");
                output.write_hex(virt, 16);
                output.write(" phys=0x");
                output.write_hex(phys, 16);
                output.write(" h-enter=0x");
                output.write_hex(astia::arch::ppc64::last_hash_error(), 16);
                output.write_line("");
            }

            return mapped_ok;
        }
    } // namespace

    core::task<void> step_boot(init::context& ctx) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step boot_info");

        ctx.info = &published_boot_info();

        co_return astia::error_t::enone;
    }

    core::task<void> step_paging(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step paging");
        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map);

        co_return astia::error_t::enone;
    }

    /// Arm the decrementer as the periodic tick source.  The ppc64 handler
    /// re-arms a 32-bit interval and the budget is effectively unbounded for
    /// the running system.
    core::task<void> step_interrupts(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step interrupts");

        u64 interval = astia::arch::ppc64::timebase_frequency() / 100;
        if (interval == 0)
            interval = 10000000;

        if (interval > 0x7fffffffull)
            interval = 0x7fffffffull;

        astia::arch::ppc64::decrementer_start(static_cast<astia::u32>(interval),
                                              0xffffffffu);
        astia::arch::ppc64::interrupts_enable();

        co_return astia::error_t::enone;
    }

    core::task<void> step_console(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step console_tty");

        const bool registered = astia::dev::serial_console_init(
            astia::plat::pseries::serial_console_backend());

        astia::plat::pseries::console{0}.write_line(
            registered ? "ppc64-init: console registered"
                       : "ppc64-init: console registration FAILED");

        if (!registered)
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }

    core::task<void> step_smp(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step smp");
        astia::plat::pseries::console{0}.write_line("ppc64-init: init steps complete");

        co_return astia::error_t::enone;
    }
} // namespace astia::boot::pseries::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::pseries::early::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::pseries::early::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::pseries::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::pseries::early::step_console, "fs",
                "interrupts")
ASTIA_INIT_STEP(devices, smp, astia::boot::pseries::early::step_smp, "boot_info",
                "interrupts")
