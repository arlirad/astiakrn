// SPARC64 architecture port for the generic kernel.
//
// Implements the CPU, interrupt-state and timer-hook contract on the
// UltraSPARC-IIi.  SMP is not up yet: the per-CPU array has one live entry and
// current_index() is always 0 until secondary CPUs exist.

#include <astia/arch/cpu.hpp>
#include <astia/arch/entropy.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/timer.hpp>
#include <astia/arch/timer_source.hpp>
#include <astia/arch/tls.hpp>
#include <astia/atomic.hpp>

#include "board.hpp"
#include "timer.hpp"

namespace astia::arch {
    // Direct physical map: physical address `p` of RAM is reachable at
    // kernel_base + p.  The window is chosen so its TSB index range
    // (VA<28:13>) does not collide with the kernel image or the heap window,
    // and so modules loaded through the direct map stay within the 30-bit
    // PC-relative range of SPARC `call` instructions targeting kernel text.
    const u64 kernel_base      = 0x50000000ull;
    const u64 image_base       = astia::plat::sparc64_sun4u::kernel_virtual_base;
    const u64 recursive_base   = 0;
    const u64 direct_map_limit = astia::plat::sparc64_sun4u::ram_window;

    const char* machine_name() {
        return "sparc64-sun4u";
    }

    // SPARC V9 uses TLS variant I with the thread pointer in %g7.
    u64 tls_thread_pointer_offset() {
        return 0;
    }

    namespace {
        constexpr u32 max_cpus = platform::max_cpu_count;

        struct per_cpu {
            volatile u32       interrupt_depth = 0;
            astia::atomic<u32> reschedule_pending{0};
            volatile bool      should_yield     = false;
            u64                kernel_stack_top = 0;
            bool               online           = false;
        };

        per_cpu            cpus[max_cpus]{};
        astia::atomic<u32> online_cpu_total{1};

        per_cpu& local() {
            return cpus[0];
        }

        constexpr u64 pstate_interrupt_enable = 0x2;
    } // namespace

    namespace platform {
        u32 online_cpu_count() {
            return online_cpu_total.load(memory_order::acquire);
        }
    } // namespace platform

    void cpu::halt() {
        while (true) {
            __asm__ volatile("rd %%tick, %%g0" : : : "memory");
        }
    }

    void cpu::interrupts() {
        // Mask %g0: the written value is exactly %g1 (a nonzero mask makes
        // the result %g1 ^ mask under the xor model QEMU and LLVM implement,
        // which cleared PSTATE.PRIV and dropped the CPU to user mode).
        __asm__ volatile("rdpr %%pstate, %%g1\n\t"
                         "or %%g1, 0x2, %%g1\n\t"
                         "wrpr %%g1, %%g0, %%pstate"
                         :
                         :
                         : "g1", "memory");
    }

    void cpu::nointerrupts() {
        __asm__ volatile("rdpr %%pstate, %%g1\n\t"
                         "andn %%g1, 0x2, %%g1\n\t"
                         "wrpr %%g1, %%g0, %%pstate"
                         :
                         :
                         : "g1", "memory");
    }

    bool cpu::check_interrupts() {
        u64 pstate = 0;

        __asm__ volatile("rdpr %%pstate, %0" : "=r"(pstate));

        return (pstate & pstate_interrupt_enable) != 0;
    }

    void cpu::relax() noexcept {
        __asm__ volatile("nop");
    }

    void cpu::flush_write_combining() noexcept {
        __asm__ volatile("membar #Sync" : : : "memory");
    }

    void cpu::store_fence() noexcept {
        __asm__ volatile("membar #StoreStore" : : : "memory");
    }

    void cpu::full_fence() noexcept {
        __asm__ volatile("membar #Sync" : : : "memory");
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
        if (cpu_index < max_cpus)
            cpus[cpu_index].online = true;
    }

    void cpu::note_offline(u32 cpu_index) {
        if (cpu_index < max_cpus)
            cpus[cpu_index].online = false;
    }

    void cpu::request_local_reschedule() {
        local().reschedule_pending.store(1, memory_order::release);
    }

    bool cpu::consume_reschedule() {
        return local().reschedule_pending.exchange(0, memory_order::acq_rel) != 0;
    }

    u32 cpu::current_index() {
        return 0;
    }

    u64 timer_ticks() {
        return astia::arch::sparc64::timer::tick_count();
    }

    u32 timer_hz() {
        return static_cast<u32>(astia::plat::sparc64_sun4u::tick_hz);
    }

    u64 timer_ns() {
        u64 ns = 0;

        (void) timer_ticks_to_ns(timer_ticks(), timer_hz(), ns);

        return ns;
    }

    void arm_next_event(u64 deadline_ns) {
        if (deadline_ns == 0)
            return;

        u64 deadline_ticks = 0;

        if (!timer_ns_to_ticks(deadline_ns, timer_hz(), deadline_ticks))
            return;

        // %tick<63> is NPT and %tick_cmpr<63> is INT_DIS: keep the value in
        // the low 63 bits.
        deadline_ticks &= 0x7fffffffffffffffull;

        __asm__ volatile("wr %0, %%tick_cmpr" : : "r"(deadline_ticks) : "memory");
    }

    mmio_window_bounds mmio_window() {
        return {0, 0};
    }

    mmio_window_bounds pci_high_window() {
        return {0, 0};
    }

    bool write_combining_supported() {
        return false;
    }

    // No PCI or generic MMIO ownership on SPARC64 yet: fail closed rather
    // than hand out extents nothing maps.
    mmio_conflict_status mmio_conflict_status_of(u64, u64) {
        return mmio_conflict_status::absent;
    }

    mmio_reserve_result mmio_reserve_generic(u64, u64, u64) {
        return mmio_reserve_result::invalid;
    }

    bool mmio_release_generic(u64, u64) {
        return false;
    }

    bool pci_mmio_map(u64, u64, bool, pci_mmio_mapping&) {
        return false;
    }

    void pci_mmio_unmap(u64, u64) {}

    u64 cycle_counter() {
        return timer_ticks();
    }

    bool wall_clock(u64& stamp) {
        stamp = timer_ns();

        return true;
    }

    bool set_wall_clock(u64) {
        return false;
    }

    u32 hardware_random(u64*, u32) {
        // The UltraSPARC-IIi has no hardware random source.
        return 0;
    }

    u32 timer_resolution_ns() {
        return static_cast<u32>(1000000000ull / timer_hz());
    }

    bool register_timer_hook(timer_hook hook) {
        static timer_hook installed = nullptr;

        if (installed != nullptr && installed != hook)
            return false;

        installed = hook;

        return true;
    }

    bool init_scheduler() {
        per_cpu& self = local();

        self.interrupt_depth = 0;

        self.reschedule_pending.store(0, memory_order::release);

        self.should_yield     = false;
        self.kernel_stack_top = 0;

        return true;
    }
} // namespace astia::arch
