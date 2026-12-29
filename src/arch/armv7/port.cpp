// ARMv7 architecture port for the generic kernel graph.
//
// Implements the architecture contract declared under include/astia/arch:
// CPU state and interrupt masking, the timer surface, platform identity and
// the address-space constants.  The boot stage owns device setup; this file
// supplies the state and the operations the generic code polls.
#include <astia/arch/cpu.hpp>
#include <astia/arch/cpu_mask.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/timer.hpp>
#include <astia/arch/tls.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/log.hpp>

#include "cpu.hpp"
#include "gicv2.hpp"
#include "local_interrupts.hpp"
#include "memory_policy.hpp"
#include "mmu.hpp"
#include "pci_config.hpp"
#include "timer.hpp"

#if defined(ASTIA_ARMV7_GENERIC)
#include <astia/core/timer.hpp>

#include "../../proc/scheduler.hpp"
#include "../../sys/aio.hpp"
#endif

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

        constexpr u32 max_cpus = armv7::gicv2::max_cpus;

        /// Per-CPU state the scheduler contract reads.  The index lives in
        /// TPIDRPRW: a privileged-only register, so user code cannot touch it.
        struct per_cpu {
            volatile u32       interrupt_depth = 0;
            astia::atomic<u32> reschedule_pending{0};
            volatile bool      should_yield     = false;
            u64                kernel_stack_top = 0;
            /// GICv2 target-list bit of this CPU (CPU interface number).
            u32 gic_target = 0;
            /// Reschedule SGIs taken by this CPU; a bring-up probe reads it
            /// to prove the IPI path works before the scheduler relies on it.
            astia::atomic<u32> ipi_count{0};
            /// Whether the IRQ being dispatched interrupted user mode.
            volatile bool irq_from_user = false;
            /// Absolute counter value of this CPU's next periodic tick and
            /// whether it has been established.  The counter is system-wide
            /// but every CPU arms its own comparator, so the phase is local.
            u64  next_tick  = 0;
            bool tick_valid = false;
            /// Absolute counter target of the earliest parked deadline.
            /// Counter values are modular - a 32-bit counter wraps every few
            /// minutes - so 0 is a legal target and cannot double as "none":
            /// event_valid carries that, and every ordering test goes through
            /// the half-range signed delta (timer_delta), never a plain
            /// compare.  Keeping the target absolute (instead of only writing
            /// the comparator) lets a later arm avoid pushing out an earlier
            /// one.
            u64  event_target = 0;
            bool event_valid  = false;
            /// Bring-up outcome this CPU reports before entering the
            /// scheduler (see smp::bringup_state); the boot CPU polls it.
            astia::atomic<u32> bringup{0};
        };

        per_cpu cpus[max_cpus]{};

        /// Online bitset: makes the online-count transition happen exactly
        /// once even when bring-up and the scheduler both report a CPU.
        astia::atomic<u32> online_bits{0};

        /// CPU set an IPI may target, with the offline transition serialised
        /// against the send.
        ipi_targets online_targets;

        /// Set by the boot CPU once every online secondary has scheduler
        /// state; secondaries spin on it before entering their idle thread.
        astia::atomic<u32> scheduler_online{0};

        timer_hook tick_hook = nullptr;

        /// Reload value of the periodic tick, in counter ticks.
        astia::atomic<u32> timer_interval_ticks{0};

        /// One-shot latch for the rearm diagnostic: a failed arm leaves the
        /// tick dead, so say it once instead of on every (absent) tick.
        astia::atomic<u32> timer_rearm_failure_logged{0};

        [[nodiscard]] per_cpu& local();

        /// Advance this CPU's periodic-tick phase to `now`.  Returns true
        /// when the interrupt lands on a tick boundary, false when the
        /// comparator fired early for a parked-operation deadline.
        bool advance_tick_phase(u64 now, u32 interval, u64 counter_mask) {
            per_cpu& self = local();

            if (interval == 0)
                return true;

            if (!self.tick_valid) {
                self.tick_valid = true;
                self.next_tick  = now + interval;

                return true;
            }

            if (!timer_deadline_reached(now, self.next_tick, counter_mask))
                return false;

            // The handler may have been late: advance by whole periods so
            // the phase stays absolute and latency never accumulates.
            do {
                self.next_tick += interval;
            } while (timer_deadline_reached(now, self.next_tick, counter_mask));

            return true;
        }

        /// Program this CPU's comparator for the earliest of the next
        /// periodic tick and the pending parked deadline.
        ///
        /// Absolute targets live in the counter's modular domain: 0 is a
        /// legal counter value on a 32-bit source, so validity is explicit
        /// (tick_valid / event_valid) and ordering is the half-range signed
        /// delta, never a plain `<` or an `== 0` sentinel.  A target the
        /// counter has already reached fires immediately (1) rather than
        /// wrapping to a huge relative value.  A target farther out than half
        /// the range is indistinguishable from a past one; it arms the
        /// source's longest safe interval and is re-evaluated when the
        /// comparator fires.  Returns false only when the arm itself fails.
        bool arm_earliest(u64 now, u64 counter_mask, u32 fallback_interval) {
            per_cpu& self = local();

            bool have_target = self.event_valid;
            u64  target      = self.event_target;

            if (self.tick_valid &&
                (!have_target || timer_delta(self.next_tick, target, counter_mask) < 0)) {
                have_target = true;
                target      = self.next_tick;
            }

            if (!have_target) {
                if (fallback_interval == 0)
                    return true;

                return astia::arch::armv7::timer::arm(fallback_interval);
            }

            // target - now in the counter's width: positive while the target
            // is ahead, 0 when exactly due, negative once reached - or when
            // it is more than half a range ahead and the comparison wrapped.
            const i64 ahead    = timer_delta(target, now, counter_mask);
            u64       relative = ahead > 0 ? static_cast<u64>(ahead) : 1;

            // Never hand the mechanism an ambiguous interval: clamp to the
            // source's safe window (a wrapped far target re-arms here).
            const u64 longest = timer_max_interval(astia::arch::armv7::timer::source());

            if (longest != 0 && relative > longest)
                relative = longest;

            return astia::arch::armv7::timer::arm(relative);
        }

        void timer_interrupt() {
            const u32 interval = timer_interval_ticks.load(memory_order::acquire);

            const astia::arch::timers::timer_source& source =
                astia::arch::armv7::timer::source();

            const u64 now          = astia::arch::armv7::timer::count();
            const u64 counter_mask = source.counter_mask;

            per_cpu& self = local();

            // The event target this interrupt observed.  A reached target has
            // already made the comparator fire; the services below consume it.
            // Anything a service registers again is a new target.
            const u64  observed_target = self.event_valid ? self.event_target : 0;
            const bool observed_reached =
                self.event_valid &&
                timer_deadline_reached(now, self.event_target, counter_mask);

            const bool tick = advance_tick_phase(now, interval, counter_mask);

#if defined(ASTIA_ARMV7_GENERIC)
            if (tick) {
                astia::arch::armv7::timer::notify_timer_tick(armv7::smp::irq_from_user());
            }
            else {
                // The comparator fired early for a parked deadline: run both
                // deadline services without advancing the scheduler tick (and
                // without charging a full tick of CPU time).  io_poll_tick is
                // what wakes a short AIO sleep, so it cannot wait for the
                // periodic tick.
                astia::core::run_timers(astia::arch::timer_ns());
                astia::sys::io_poll_tick();
            }

            // The services above consumed or added deadlines, and
            // io_poll_tick folded the AIO ones in through arm_next_event:
            // re-arm for the earliest remaining core timer.
            const u64 next = astia::core::detail::earliest_timer_deadline();
            if (next != 0)
                arm_next_event(next);
#else
            (void) tick;
            astia::arch::armv7::timer::notify_timer_tick(armv7::smp::irq_from_user());
#endif

            // Final arm for the next periodic tick.  Read the counter again:
            // the services above may have taken a while.
            const u64 arm_now = astia::arch::armv7::timer::count();

            // The comparator already fired for the observed target and the
            // services above ran: a target still reached now is consumed, and
            // arming one tick for it would only repeat this interrupt.  Drop
            // it unless a service registered something newer; a deadline that
            // still needs an immediate wake re-arms itself through
            // arm_next_event().
            if (observed_reached && self.event_valid &&
                timer_delta(self.event_target, observed_target, counter_mask) == 0) {
                self.event_valid  = false;
                self.event_target = 0;
            }

            if (!arm_earliest(arm_now, counter_mask, interval) &&
                timer_rearm_failure_logged.exchange(1, memory_order::acq_rel) == 0)
                astia::log::error(
                    "timer: failed to rearm the periodic tick (interval=%u)", interval);
        }

        // TPIDRPRW is the privileged-only register: the kernel keeps its
        // per-CPU index there so user TLS (TPIDRURO) is never clobbered.
        [[nodiscard]] u32 cpu_index() {
            u32 value = 0;

            __asm__ volatile("mrc p15, 0, %0, c13, c0, 4" : "=r"(value));

            return value < max_cpus ? value : 0;
        }

        /// MPIDR affinity field of the calling CPU (U and reserved bits
        /// dropped).  The device tree's CPU `reg` values use the same form.
        [[nodiscard]] u32 current_affinity() {
            u32 value = 0;

            __asm__ volatile("mrc p15, 0, %0, c0, c0, 5" : "=r"(value));

            return value & 0x00ffffffu;
        }

        /// Target-list bit of the CPU with `mpidr`.  GICv2 has no
        /// architectural MPIDR-to-CPU-interface mapping: GICD_ITARGETSR is a
        /// bitmap of CPU interfaces numbered by the platform.  QEMU `virt`
        /// numbers interface n after the CPU with MPIDR.Aff0 = n, so the
        /// affinity field is the platform-specific part of the derivation.
        /// GICD_TYPER.CPUNumber (cpu_interface_count) bounds the interfaces
        /// that actually exist; 0 means the CPU has no usable target.
        [[nodiscard]] u32 gic_target_for_affinity(u32 mpidr) {
            const u32 interface   = mpidr & 0xffu; // Aff0
            const u32 implemented = armv7::gicv2::cpu_interface_count();

            if (implemented == 0 || interface >= implemented || interface >= 32)
                return 0;

            return 1u << interface;
        }

        per_cpu& local() {
            return cpus[cpu_index()];
        }

        void reschedule_interrupt() {
            local().ipi_count.add_fetch(1, memory_order::acq_rel);
            astia::arch::cpu::request_local_reschedule();
        }
    } // namespace

    /// Per-CPU interrupt plumbing shared by the boot CPU and the secondaries.
    namespace armv7::smp {
        bool configure_local_interrupts(u32 index, u32 mpidr) {
            if (index >= max_cpus)
                return false;

            const u32 target = gic_target_for_affinity(mpidr);
            if (target == 0)
                return false;

            cpus[index].gic_target = target;

            // SGI enable/priority/target registers are banked per CPU: the
            // boot CPU's writes do not configure a secondary's interface.
            const u32 sgi = armv7::gicv2::reschedule_sgi;

            // The port runs Non-secure.  On a GIC with Security extensions
            // the firmware owns private-IRQ grouping, so this write may be
            // ignored; the SGI is sent with NSATT matching Group 1 there.
            // With a single security state Group 0 is the working path.
            armv7::gicv2::set_group(sgi, armv7::gicv2::security_extensions());
            armv7::gicv2::set_priority(sgi, 0xa0);
            armv7::gicv2::set_target(sgi, static_cast<u8>(target));
            armv7::gicv2::enable_interrupt(sgi);

            return true;
        }

        bool arm_local_timer() {
            const u32 index  = cpu_index();
            const u32 target = cpus[index].gic_target;
            const u32 ppi    = armv7::gicv2::timer_irq;

            // Private interrupts follow one grouping policy: with the
            // Security extensions the Non-secure view only receives Group 1
            // (GICC_CTLR.EnableGrp0 is not writable there), so the timer PPI
            // joins the reschedule SGI in Group 1.  A GIC without them has a
            // single security state, ignores the group bits, and keeps the
            // Group 0 path the interface signals as IRQ.
            armv7::gicv2::set_group(ppi, armv7::gicv2::security_extensions());
            armv7::gicv2::set_priority(ppi, 0xa0);
            armv7::gicv2::set_target(ppi, static_cast<u8>(target));
            armv7::gicv2::enable_interrupt(ppi);

            const u32 interval = timer_interval_ticks.load(memory_order::acquire);
            if (interval == 0)
                return false;

            // Establish this CPU's tick phase before the first interrupt:
            // otherwise a short parked deadline armed before it could be
            // mistaken for a full tick.
            per_cpu& self = local();

            if (!self.tick_valid) {
                self.tick_valid = true;
                self.next_tick  = astia::arch::armv7::timer::count() + interval;
            }

            return astia::arch::armv7::timer::arm(interval);
        }

        u32 gic_target(u32 index) {
            return index < max_cpus ? cpus[index].gic_target : 0;
        }

        void report_bringup(u32 index, bringup_state state) {
            if (index < max_cpus)
                cpus[index].bringup.store(static_cast<u32>(state), memory_order::release);
        }

        bringup_state bringup_of(u32 index) {
            if (index >= max_cpus)
                return bringup_state::pending;

            return static_cast<bringup_state>(
                cpus[index].bringup.load(memory_order::acquire));
        }

        bool scheduler_ready() {
            return scheduler_online.load(memory_order::acquire) != 0;
        }

        u32 ipi_count(u32 index) {
            return index < max_cpus ? cpus[index].ipi_count.load(memory_order::acquire)
                                    : 0;
        }

        bool cpu_online(u32 index) {
            return index < max_cpus &&
                   (online_bits.load(memory_order::acquire) & (1u << index)) != 0;
        }

        void note_irq_context(bool from_user) {
            local().irq_from_user = from_user;
        }

        bool irq_from_user() {
            return local().irq_from_user;
        }
    } // namespace armv7::smp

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
        // Two CPUs on Non-shareable normal memory silently lose coherency:
        // refuse the bring-up instead (see memory_policy.hpp).
        if (astia::arch::platform::online_cpu_count() > 1 &&
            !armv7::shareable_normal_memory)
            return false;

        // The boot CPU is logical CPU 0 and runs on TPIDRPRW = 0.
        __asm__ volatile("mcr p15, 0, %0, c13, c0, 4" : : "r"(0) : "memory");

        per_cpu& self = local();

        self.interrupt_depth  = 0;
        self.should_yield     = false;
        self.kernel_stack_top = 0;

        self.reschedule_pending.store(0, memory_order::release);

        if (cpus[0].gic_target == 0)
            cpus[0].gic_target = gic_target_for_affinity(current_affinity());

        cpu::note_online(0);

#if defined(ASTIA_ARMV7_GENERIC)
        // Secondaries are parked in their entry path until their scheduler
        // state exists.  Publish it for every CPU that reported online, then
        // release them with the reschedule IPI: they enter the idle thread
        // from there and never return to the bring-up path.
        const u32 self_index = cpu_index();

        for (u32 index = 0; index < max_cpus; ++index) {
            if (index == self_index || !online_targets.is_online(index))
                continue;

            if (!proc::scheduler::init_cpu(index))
                return false;
        }

        scheduler_online.store(1, memory_order::release);

        cpu::request_reschedule();
#endif

        return true;
    }

    // Identity-mapped kernel: the image is linked inside the RAM window.
    const u64 kernel_base = 0x40000000ull;

#if defined(ASTIA_ARMV7_DEVICE_WINDOW_BASE) && ASTIA_ARMV7_DEVICE_WINDOW_BASE != 0
    static_assert(user_layout_policy::kernel_window_base < ASTIA_ARMV7_DEVICE_WINDOW_BASE,
                  "user space must end before the identity device window");
#endif

    mmio_window_bounds mmio_window() {
        // The generic window lives in the kernel half of the address space
        // ([kernel_window_base, kernel_base)): process page tables only
        // inherit slots at or above kernel_window_base, so a mapping below it
        // would exist solely in the kernel root and fault as soon as a user
        // address space is installed.  The null page is therefore never
        // handed out either.
        //
        // On platforms with an identity-mapped device window the allocator is
        // capped below it: first-fit would otherwise hand out addresses that
        // split those sections once the free gap is exhausted.
        u64 high = kernel_base;

#if defined(ASTIA_ARMV7_DEVICE_WINDOW_BASE) && ASTIA_ARMV7_DEVICE_WINDOW_BASE != 0
        if (ASTIA_ARMV7_DEVICE_WINDOW_BASE < high)
            high = ASTIA_ARMV7_DEVICE_WINDOW_BASE;
#endif

        return {user_layout_policy::kernel_window_base, high};
    }

    mmio_window_bounds pci_high_window() {
        return {0, 0};
    }

    bool write_combining_supported() {
        return false;
    }

    bool pci_mmio_map(u64 physical, u64 size, bool, pci_mmio_mapping& mapping) {
        // The early identity map covers the whole device window below RAM;
        // the BAR itself must additionally sit inside the PCI MMIO window
        // parsed from the device tree and outside the ECAM window.
        if (!armv7::pci_bar_window_valid(physical, size))
            return false;

        mapping = {physical, physical, physical, size};

        return true;
    }

    void pci_mmio_unmap(u64, u64) {}

    const u64 image_base = 0x40200000ull;
    // RAM remains identity-mapped, while kernel_base marks the kernel/user
    // split. The runtime query narrows the 4 GiB ceiling to the normal RAM
    // interval installed by the selected board's early boot stage.
    const u64 recursive_base   = 0;
    const u64 direct_map_base  = 0;
    const u64 direct_map_limit = 1ull << 32;

    bool direct_map_contains(u64 physical, u64 size) {
        return armv7::mmu::direct_map_contains(physical, size);
    }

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

        const u32 self = cpu_index();

        online_targets.broadcast(self, [](u32 index) {
            cpus[index].reschedule_pending.store(1, memory_order::release);

            armv7::gicv2::send_sgi(armv7::gicv2::reschedule_sgi,
                                   static_cast<u8>(cpus[index].gic_target));
        });
    }

    void cpu::note_online(u32 cpu_index) {
        if (cpu_index >= max_cpus)
            return;

        const u32 bit = 1u << cpu_index;
        const u32 old = online_bits.fetch_or(bit, memory_order::acq_rel);

        online_targets.mark_online(cpu_index);

        // CPU 0 is the boot CPU, already part of the initial count.
        if (cpu_index != 0 && (old & bit) == 0)
            online_cpu_total.add_fetch(1, memory_order::acq_rel);
    }

    void cpu::note_offline(u32 cpu_index) {
        if (cpu_index >= max_cpus)
            return;

        const u32 bit = 1u << cpu_index;
        const u32 old = online_bits.fetch_and(~bit, memory_order::acq_rel);

        online_targets.mark_offline(cpu_index);

        if (cpu_index != 0 && (old & bit) != 0)
            online_cpu_total.sub_fetch(1, memory_order::acq_rel);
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

        const u64 interval = source.frequency_hz / tick_hz;
        const u64 longest  = timer_max_interval(source);

        // arm() is the only way the tick reloads itself: a source that cannot
        // represent one tick period would either die on the first interrupt or
        // silently run at a shorter clamped interval.
        if (longest == 0) {
            astia::log::error(
                "timer: source has no one-shot range (max_interval_ticks=0)");

            return false;
        }

        if (interval > longest) {
            astia::log::error(
                "timer: tick interval %llu exceeds the source's %llu-tick range",
                interval, longest);

            return false;
        }

        const u32 ppi = astia::arch::armv7::gicv2::timer_irq;

        if (!register_irq_handler(static_cast<u8>(ppi), timer_interrupt))
            return false;

        if (!register_irq_handler(
                static_cast<u8>(astia::arch::armv7::gicv2::reschedule_sgi),
                reschedule_interrupt))
            return false;

        timer_interval_ticks.store(static_cast<u32>(interval), memory_order::release);

        // The boot CPU configures its own banked lines and starts the tick;
        // every secondary repeats this for itself in its entry path.
        if (!armv7::smp::configure_local_interrupts(0, current_affinity()))
            return false;

        if (!armv7::smp::arm_local_timer()) {
            astia::log::error("timer: failed to arm the periodic tick");

            return false;
        }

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

        if (!astia::arch::armv7::timer::available() || source.arm == nullptr)
            return;

        // arm() (and a source's ack()) requires masked or exception context.
        // The scheduler and AIO callers run with interrupts open, so close
        // the gate for the counter read and the arm; the guard restores the
        // caller's state on every return path.
        astia::arch::interrupt_guard gate;

        const u64 now  = source.counter(source.context);
        const u64 mask = source.counter_mask;

        per_cpu& self = local();

        // Maintain the single earliest parked target.  A deadline of 0 means
        // the caller has none left: drop it so the periodic tick owns the
        // comparator again.  A later deadline never replaces an earlier
        // pending one, or the one-shot would fire late; a target the counter
        // has already reached is no longer pending, so the new earliest
        // replaces it instead of being kept and re-fired.
        if (deadline_ns == 0) {
            self.event_valid  = false;
            self.event_target = 0;
        }
        else {
            u64 deadline_ticks = 0;

            if (!timer_ns_to_ticks(deadline_ns, source.frequency_hz, deadline_ticks))
                return;

            // A target more than half a counter range ahead is
            // indistinguishable from a past one in the modular comparison
            // (the counter may be only 32 bits wide).  Clamp it to the edge
            // of the representable window: the comparator fires there,
            // re-registers the true earliest deadline from the queues and
            // clamps again.  A deadline the nanosecond clock has already
            // reached is not clamped - it fires now.
            const u64 longest = timer_max_interval(source);
            u64       now_ns  = 0;

            if (longest != 0 && timer_ticks_to_ns(now, source.frequency_hz, now_ns) &&
                deadline_ns > now_ns && timer_delta(deadline_ticks, now, mask) < 0)
                deadline_ticks = (now + longest) & mask;

            const bool pending =
                self.event_valid && !timer_deadline_reached(now, self.event_target, mask);

            if (!self.event_valid || !pending ||
                timer_delta(deadline_ticks, self.event_target, mask) < 0) {
                self.event_target = deadline_ticks;
                self.event_valid  = true;
            }
        }

        (void) arm_earliest(now, mask, timer_interval_ticks.load(memory_order::acquire));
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

    u64 cycle_counter() {
        return astia::arch::armv7::timer::count();
    }
} // namespace astia::arch
