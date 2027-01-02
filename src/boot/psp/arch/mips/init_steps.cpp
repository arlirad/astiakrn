// Init steps for the generic PSP kernel graph.
#include <astia/arch/cpu.hpp>
#include <astia/arch/entropy.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/atomic.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "board.hpp"
#include "console.hpp"
#include "cpu.hpp"
#include "generic_boot.hpp"
#include "psp_console.hpp"
#include "psp_intc.hpp"
#include "timer.hpp"

using logs = astia::log::context<"boot">::child<"mips">;

namespace astia::boot::mips::psp {
    bool heap_map(astia::u64 virt, astia::u64) {
        return virt >= heap_virtual && virt < heap_virtual + heap_bytes;
    }

    void* direct_access(astia::u64 physical) {
        return reinterpret_cast<void*>(
            static_cast<astia::usz>(astia::arch::kernel_base + physical));
    }

    astia::u64 direct_physical(const void* address) {
        return reinterpret_cast<astia::u64>(address) - astia::arch::kernel_base;
    }

    astia::core::task<void> step_boot(astia::init::context& ctx) {
        ctx.info = &info();

        astia::mm::kernel_frames().configure_access(direct_access, direct_physical);

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_paging(astia::init::context&) {
        astia::mm::heap::configure(reinterpret_cast<void*>(heap_virtual), heap_bytes,
                                   heap_map);

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_interrupts(astia::init::context&) {
        co_return astia::arch::init_interrupts() ? astia::error_t::enone
                                                 : astia::error_t::eio;
    }

    astia::core::task<void> step_console(astia::init::context&) {
        co_return astia::dev::serial_console_init(astia::plat::psp::console_backend())
            ? astia::error_t::enone
            : astia::error_t::eio;
    }

    astia::core::task<void> step_smp(astia::init::context&) {
        co_return astia::error_t::enone;
    }

    /// Prove the interrupt-controller dispatch path with system timer 1
    /// (line 16), which nothing else uses: a masked line is skipped, then an
    /// unmasked one is taken through the vector and reaches its handler.
    namespace {
        constexpr astia::u8  selftest_line = astia::plat::psp::irq_systimer0 + 1;
        constexpr astia::u32 systimer1     = astia::plat::psp::systimer0_base + 0x10;

        volatile bool selftest_ran                = false;
        volatile bool selftest_unregister_refused = false;

        void systimer1_stop() {
            astia::plat::psp::write32(systimer1 + astia::plat::psp::systimer_status, 0);
        }

        void selftest_handler() {
            // Reading the status word acks the timer; stop it so it fires once.
            (void) astia::plat::psp::read32(systimer1 +
                                            astia::plat::psp::systimer_status);
            systimer1_stop();

            selftest_unregister_refused =
                !astia::arch::unregister_irq_handler(selftest_line);
            selftest_ran = true;
        }

        void systimer1_start() {
            using namespace astia::plat::psp;

            write32(systimer1 + systimer_prescale_num, 1);
            write32(systimer1 + systimer_prescale_den, 48);
            write32(systimer1 + systimer_status, systimer_running | systimer_irq_enable |
                                                     (1000u & systimer_period_mask));
        }

        bool wait_for_selftest(astia::u32 microseconds) {
            const astia::u32 start =
                astia::plat::psp::read32(astia::plat::psp::systime_base);

            while (!selftest_ran) {
                if (astia::plat::psp::read32(astia::plat::psp::systime_base) - start >
                    microseconds)
                    return false;
            }

            return true;
        }
    } // namespace

    astia::core::task<void> step_irq_dispatch(astia::init::context&) {
        if (!astia::arch::register_irq_handler(selftest_line, selftest_handler))
            co_return astia::error_t::eio;

        const astia::u32 status = astia::arch::mips::cpu::read_status();

        astia::arch::mips::cpu::write_status(
            status | (1u << astia::plat::psp::status_im2_bit) | 1u);

        // Masked: the controller keeps the line off, so nothing is taken.
        (void) astia::arch::mask_irq_handler(selftest_line);
        systimer1_start();

        const bool held = !wait_for_selftest(20000);

        // Unmasked: the pending timer interrupt is delivered for real.
        (void) astia::arch::unmask_irq_handler(selftest_line);

        const bool dispatched = wait_for_selftest(100000);
        const bool refused    = selftest_unregister_refused;

        systimer1_stop();
        (void) astia::arch::mask_irq_handler(selftest_line);
        astia::arch::mips::cpu::write_status(status);
        (void) astia::arch::unregister_irq_handler(selftest_line);

        logs::info("irq dispatch selftest masked_held=%d dispatched=%d "
                   "unregister_refused=%d ticks=%llu",
                   held, dispatched, refused,
                   static_cast<unsigned long long>(astia::arch::mips::timer::ticks()));

        co_return held&& dispatched&& refused ? astia::error_t::enone
                                              : astia::error_t::eio;
    }

    astia::core::task<void> step_atomic64(astia::init::context&) {
        alignas(8) astia::u64 cell = 0;

        astia::atomic_ref<astia::u64> value(cell);

        bool ok = value.load(astia::memory_order::acquire) == 0;

        value.store(0x1122334455667788ull, astia::memory_order::release);

        ok = ok && value.load(astia::memory_order::acquire) == 0x1122334455667788ull;

        ok = ok && value.exchange(0x8877665544332211ull, astia::memory_order::acq_rel) ==
                       0x1122334455667788ull;

        astia::u64 expected = 0x8877665544332211ull;

        ok = ok && value.compare_exchange_strong(expected, 0x0102030405060708ull,
                                                 astia::memory_order::acq_rel,
                                                 astia::memory_order::acquire);

        expected = 0;
        ok       = ok &&
             !value.compare_exchange_strong(expected, 0, astia::memory_order::acq_rel,
                                            astia::memory_order::acquire) &&
             expected == 0x0102030405060708ull;

        ok = ok &&
             value.fetch_add(2, astia::memory_order::acq_rel) == 0x0102030405060708ull &&
             value.load(astia::memory_order::acquire) == 0x010203040506070aull;

        logs::info(
            "atomic64 selftest ok=%d value=%llx", ok,
            static_cast<unsigned long long>(value.load(astia::memory_order::acquire)));

        co_return ok ? astia::error_t::enone : astia::error_t::eio;
    }

    astia::core::task<void> step_wall_clock(astia::init::context&) {
        astia::u64 stamp = 0;

        const bool readable = astia::arch::wall_clock(stamp);

        logs::info("wall clock selftest readable=%d stamp=%llu", readable,
                   static_cast<unsigned long long>(stamp));

        co_return readable ? astia::error_t::enone : astia::error_t::eio;
    }
} // namespace astia::boot::mips::psp

ASTIA_INIT_STEP(early, boot_info, astia::boot::mips::psp::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::mips::psp::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::mips::psp::step_interrupts, "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::mips::psp::step_console, "fs",
                "interrupts")
ASTIA_INIT_STEP(devices, smp, astia::boot::mips::psp::step_smp, "boot_info", "interrupts")
ASTIA_INIT_STEP(late, irq_dispatch, astia::boot::mips::psp::step_irq_dispatch, "smp")
ASTIA_INIT_STEP(late, atomic64, astia::boot::mips::psp::step_atomic64, "smp")
ASTIA_INIT_STEP(late, wall_clock, astia::boot::mips::psp::step_wall_clock, "smp")
