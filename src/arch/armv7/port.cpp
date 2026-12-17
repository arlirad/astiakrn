// ARMv7 architecture port for the generic kernel graph.
//
// Implements the architecture contract declared under include/astia/arch:
// CPU state and interrupt masking, the timer surface, platform identity and
// the address-space constants.  The boot stage owns device setup; this file
// supplies the state and the operations the generic code polls.
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/timer.hpp>
#include <astia/arch/tls.hpp>
#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/log.hpp>

#include "cpu.hpp"
#include "gicv2.hpp"
#include "timer.hpp"

namespace astia::arch {
    const char* machine_name() {
        return "armv7";
    }

    // ARMv7 TLS variant I: the thread pointer (TPIDRURO) addresses the TCB and
    // the static TLS image follows it.  The userspace ABI fixes the TCB header
    // at two words (16 bytes), so the first variable is at TP + 16.
    u64 tls_thread_pointer_offset() {
        return 16;
    }

    namespace {
        astia::atomic<u32> online_cpu_total{1};

        constexpr u32 max_cpus = platform::max_cpu_count;

        /// Per-CPU state the scheduler contract reads.  The index lives in
        /// TPIDRPRW: a privileged-only register, so user code cannot touch it.
        struct per_cpu {
            volatile u32       interrupt_depth = 0;
            astia::atomic<u32> reschedule_pending{0};
            volatile bool      should_yield     = false;
            u64                kernel_stack_top = 0;
        };

        per_cpu cpus[8]{};
        u32     online_mask[8]{};

        timer_hook tick_hook = nullptr;

        /// Reload value of the periodic tick, in counter ticks.
        u32 timer_interval_ticks = 0;

        void timer_interrupt() {
            (void) astia::arch::armv7::timer::arm(timer_interval_ticks);
            astia::arch::armv7::timer::notify_timer_tick(false);
        }

        // TPIDRPRW is the privileged-only register: the kernel keeps its
        // per-CPU index there so user TLS (TPIDRURO) is never clobbered.
        [[nodiscard]] u32 cpu_index() {
            u32 value = 0;

            __asm__ volatile("mrc p15, 0, %0, c13, c0, 4" : "=r"(value));

            return value < 8 ? value : 0;
        }

        per_cpu& local() {
            return cpus[cpu_index()];
        }
    } // namespace

    namespace platform {
        u32 online_cpu_count() {
            return online_cpu_total.load(memory_order::acquire);
        }

        void debug_exit(u32 status) {
            (void) status;

            // The panic is already formatted into the log buffers; drain them
            // through the console backend so the reason reaches the serial
            // line before the CPU stops.
            astia::log::flush();

            while (true) {
                cpu::halt();
            }
        }
    } // namespace platform

    bool init_scheduler() {
        __asm__ volatile("mcr p15, 0, %0, c13, c0, 4" : : "r"(0) : "memory");

        per_cpu& self = local();

        self.interrupt_depth  = 0;
        self.should_yield     = false;
        self.kernel_stack_top = 0;

        self.reschedule_pending.store(0, memory_order::release);

        online_mask[0] = 1;

        return true;
    }

    // Identity-mapped kernel: the image is linked inside the RAM window.
    const u64 kernel_base = 0x40000000ull;

    mmio_window_bounds mmio_window() {
        return {0, kernel_base};
    }

    mmio_window_bounds pci_high_window() {
        return {0, 0};
    }

    bool write_combining_supported() {
        return false;
    }

    bool pci_mmio_map(u64, u64, bool, pci_mmio_mapping&) {
        // No PCI host or page map yet on the ARMv7 port.
        return false;
    }

    void pci_mmio_unmap(u64, u64) {}

    const u64 image_base = 0x40200000ull;
    // No recursive window and no direct map contract yet.
    const u64 recursive_base   = 0;
    const u64 direct_map_limit = 0;

    void cpu::halt() {
        __asm__ volatile("wfi");
    }

    void cpu::interrupts() {
        __asm__ volatile("cpsie i" ::: "memory");
    }

    void cpu::nointerrupts() {
        __asm__ volatile("cpsid i" ::: "memory");
    }

    void cpu::relax() noexcept {
        __asm__ volatile("yield");
    }

    void cpu::flush_write_combining() noexcept {
        __asm__ volatile("dsb" ::: "memory");
    }

    void cpu::store_fence() noexcept {
        __asm__ volatile("dmb" ::: "memory");
    }

    void cpu::full_fence() noexcept {
        __asm__ volatile("dsb" ::: "memory");
    }

    bool cpu::check_interrupts() {
        u32 cpsr = 0;

        __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));

        return (cpsr & (1u << 7)) == 0; // CPSR.I clear: IRQs open
    }

    void cpu::set_kernel_stack(u64 stack_top) {
        local().kernel_stack_top = stack_top;
    }

    void cpu::interrupt_enter() {
        per_cpu& state = local();

        state.interrupt_depth = state.interrupt_depth + 1;
    }

    void cpu::interrupt_exit() {
        per_cpu& state = local();

        if (state.interrupt_depth != 0)
            state.interrupt_depth = state.interrupt_depth - 1;

        if (state.interrupt_depth == 0 &&
            state.reschedule_pending.exchange(0, memory_order::acq_rel) != 0)
            state.should_yield = true;
    }

    bool cpu::in_interrupt() {
        return local().interrupt_depth != 0;
    }

    bool cpu::consume_should_yield() {
        per_cpu& state = local();

        const bool value = state.should_yield;

        state.should_yield = false;

        return value;
    }

    void cpu::request_reschedule() {
        request_local_reschedule();
    }

    void cpu::note_online(u32 cpu_index) {
        if (cpu_index >= max_cpus)
            return;

        online_mask[cpu_index / 32] |= 1u << (cpu_index % 32);
    }

    void cpu::note_offline(u32 cpu_index) {
        if (cpu_index >= max_cpus)
            return;

        online_mask[cpu_index / 32] &= ~(1u << (cpu_index % 32));
    }

    void cpu::request_local_reschedule() {
        local().reschedule_pending.store(1, memory_order::release);
    }

    bool cpu::consume_reschedule() {
        return local().reschedule_pending.exchange(0, memory_order::acq_rel) != 0;
    }

    u32 cpu::current_index() {
        return cpu_index();
    }

    bool init_interrupts() {
        // 100 Hz tick: the scheduler accounts time from the free-running
        // counter, the period only bounds how late a deadline can fire.
        constexpr u32 tick_hz = 100;

        const astia::arch::timers::timer_source& source =
            astia::arch::armv7::timer::source();

        if (!astia::arch::armv7::timer::available() || source.arm == nullptr ||
            source.frequency_hz < tick_hz) {
            astia::log::error("timer: no usable platform timer source registered");

            return false;
        }

        const u32 ppi = astia::arch::armv7::gicv2::timer_irq;

        if (!register_irq_handler(static_cast<u8>(ppi), timer_interrupt))
            return false;

        timer_interval_ticks = source.frequency_hz / tick_hz;

        // QEMU's Non-secure view only delivers group-0 PPIs to IRQ on this
        // machine, so the timer stays in group 0 (the bring-up proof found
        // the same).
        astia::arch::armv7::gicv2::set_group(ppi, false);
        astia::arch::armv7::gicv2::set_priority(ppi, 0xa0);
        astia::arch::armv7::gicv2::set_target(ppi, 0x01);
        astia::arch::armv7::gicv2::enable_interrupt(ppi);

        (void) astia::arch::armv7::timer::arm(timer_interval_ticks);

        return true;
    }

    u64 timer_ticks() {
        return astia::arch::armv7::timer::count();
    }

    u32 timer_hz() {
        return astia::arch::armv7::timer::frequency();
    }

    u64 timer_ns() {
        u64 ns = 0;

        if (!timer_ticks_to_ns(timer_ticks(), timer_hz(), ns))
            return 0;

        return ns;
    }

    u32 timer_resolution_ns() {
        const u32 frequency = timer_hz();

        return frequency == 0 ? 0 : 1000000000u / frequency;
    }

    void arm_next_event(u64 deadline_ns) {
        const astia::arch::timers::timer_source& source =
            astia::arch::armv7::timer::source();

        if (!astia::arch::armv7::timer::available() || source.arm == nullptr ||
            deadline_ns == 0)
            return;

        u64 deadline_ticks = 0;

        if (!timer_ns_to_ticks(deadline_ns, source.frequency_hz, deadline_ticks))
            return;

        const u64 now = source.counter(source.context);

        // An already-reached deadline is serviced by the next periodic tick;
        // arming it for one tick would re-enter the handler immediately.
        if (timer_deadline_reached(now, deadline_ticks, source.counter_mask))
            return;

        u64 relative = timer_relative_ticks(now, deadline_ticks, source.counter_mask);

        // Never push the periodic tick past its own period: the one-shot is
        // shared between the tick and parked-event deadlines.
        if (timer_interval_ticks != 0 && relative > timer_interval_ticks)
            relative = timer_interval_ticks;

        (void) astia::arch::armv7::timer::arm(relative);
    }

    timer_source current_timer_source() {
        return timer_source::generic;
    }

    bool register_timer_hook(timer_hook hook) {
        if (tick_hook != nullptr && tick_hook != hook)
            return false;

        tick_hook = hook;

        return true;
    }

    namespace armv7::timer {
        void notify_timer_tick(bool from_user) {
            if (tick_hook != nullptr)
                tick_hook(from_user);
        }
    } // namespace armv7::timer

    u32 hardware_random(u64*, u32) {
        // No entropy source on the port yet (the DTB rng-seed is the next
        // candidate).
        return 0;
    }

    u64 cycle_counter() {
        return astia::arch::armv7::timer::count();
    }

    bool wall_clock(u64& stamp) {
        stamp = 0;

        return false;
    }

    bool set_wall_clock(u64) {
        return false;
    }
} // namespace astia::arch
