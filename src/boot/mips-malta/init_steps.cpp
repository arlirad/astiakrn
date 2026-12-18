// Init steps for the generic MIPS32 Malta kernel graph.
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mips/cp0.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "console.hpp"
#include "cpu.hpp"
#include "generic_boot.hpp"
#include "malta_console.hpp"

using logs = astia::log::context<"boot">::child<"mips">;

namespace astia::boot::mips::malta {
    // The heap window is a reserved physical arena seen through the KSEG0
    // direct map (heap_virtual = kernel_base + heap_physical).  It is already
    // mapped, and keeping it TLB-free means exception context can touch
    // kernel heap objects (locks, signal state) without a nested TLB fault.
    bool heap_map(astia::u64 virt, astia::u64) {
        return virt >= heap_virtual && virt < heap_virtual + heap_bytes;
    }

    /// Frames are reachable in KSEG0: physical p is at kernel_base + p.  The
    /// frame allocator places its metadata by physical address and then
    /// dereferences it, so configure this before the frames step runs (the
    /// generic identity access would use the unmapped USEG address).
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
        // Direct-mapped KSEG0 window: the mapper is a no-op, so there is
        // no unmap hook.  A failed init leaves the heap unpublished
        // and the frames leaked on purpose (the boot is fatal anyway).
        astia::mm::heap::configure(reinterpret_cast<void*>(heap_virtual), heap_bytes,
                                   heap_map);

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_interrupts(astia::init::context&) {
        co_return astia::arch::init_interrupts() ? astia::error_t::enone
                                                 : astia::error_t::eio;
    }

    astia::core::task<void> step_console(astia::init::context&) {
        co_return astia::dev::serial_console_init(
            astia::plat::mips_malta::console_backend())
            ? astia::error_t::enone
            : astia::error_t::eio;
    }

    /// M1 is uniprocessor.  The step exists because later steps name it as a
    /// dependency; SMP bring-up is a separate milestone.
    astia::core::task<void> step_smp(astia::init::context&) {
        co_return astia::error_t::enone;
    }

    /// Exercise the device-line dispatch path with a software interrupt:
    /// Cause.IP1 is writable and no device owns line 1, so both the masked
    /// skip and a real exception-path dispatch can be proven without
    /// hardware.  Runs in the late phase, when interrupts are open.
    namespace {
        constexpr astia::u8 selftest_line = 1;

        volatile bool selftest_ran                = false;
        volatile bool selftest_unregister_refused = false;

        void selftest_handler() {
            // Ack the software interrupt before returning, or the pending
            // line re-enters the handler forever.
            astia::arch::mips::cpu::write_cause(astia::arch::mips::cpu::read_cause() &
                                                ~(1u << (8 + selftest_line)));

            // A dispatch is in flight: unregistering must be refused.
            selftest_unregister_refused =
                !astia::arch::unregister_irq_handler(selftest_line);
            selftest_ran = true;
        }

        void raise_selftest_line(bool pending) {
            astia::u32 cause = astia::arch::mips::cpu::read_cause();

            if (pending)
                cause |= 1u << (8 + selftest_line);
            else
                cause &= ~(1u << (8 + selftest_line));

            astia::arch::mips::cpu::write_cause(cause);
        }
    } // namespace

    astia::core::task<void> step_irq_dispatch(astia::init::context&) {
        if (!astia::arch::register_irq_handler(selftest_line, selftest_handler))
            co_return astia::error_t::eio;

        const astia::u32 status = astia::arch::mips::cp0::read_status();

        astia::arch::mips::cp0::write_status(
            status | astia::arch::mips::cp0::status_im(selftest_line) | 1u);

        // A masked line is skipped even when dispatched.
        (void) astia::arch::mask_irq_handler(selftest_line);
        astia::arch::dispatch_irq(selftest_line);

        const bool skipped = !selftest_ran;

        // The mask also clears the CPU interrupt bit, so a pending line does
        // not re-enter the vector while its handler is skipped.
        raise_selftest_line(true);

        for (astia::u32 spin = 0; spin < 100000 && !selftest_ran; ++spin) {
        }

        const bool held = !selftest_ran;

        raise_selftest_line(false);

        // Unmasked: the same raise is taken for real and dispatched through
        // the exception vector, the path a device line uses.
        (void) astia::arch::unmask_irq_handler(selftest_line);
        raise_selftest_line(true);

        for (astia::u32 spin = 0; spin < 100000 && !selftest_ran; ++spin) {
        }

        const bool dispatched = selftest_ran;
        const bool refused    = selftest_unregister_refused;

        raise_selftest_line(false);
        astia::arch::mips::cp0::write_status(status);
        (void) astia::arch::unregister_irq_handler(selftest_line);

        logs::info("irq dispatch selftest masked_skip=%d masked_held=%d dispatched=%d "
                   "unregister_refused=%d",
                   skipped, held, dispatched, refused);

        co_return skipped&& held&& dispatched&& refused ? astia::error_t::enone
                                                        : astia::error_t::eio;
    }

    /// Exercise the 64-bit atomic runtime (support.cpp) end to end: on a
    /// 32-bit MIPS target the compiler lowers these to the 64-bit atomic
    /// runtime entry points in support.cpp, so a wrong two-word sequence
    /// shows up as a value mismatch here.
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
} // namespace astia::boot::mips::malta

ASTIA_INIT_STEP(early, boot_info, astia::boot::mips::malta::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::mips::malta::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::mips::malta::step_interrupts, "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::mips::malta::step_console, "fs",
                "interrupts")
ASTIA_INIT_STEP(devices, smp, astia::boot::mips::malta::step_smp, "boot_info",
                "interrupts")
ASTIA_INIT_STEP(late, irq_dispatch, astia::boot::mips::malta::step_irq_dispatch, "smp")
ASTIA_INIT_STEP(late, atomic64, astia::boot::mips::malta::step_atomic64, "smp")
