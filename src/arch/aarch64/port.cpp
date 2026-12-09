// AArch64 architecture port for the boot-CPU scheduler stage.
//
// This file implements the context, CPU, interrupt-state, and timer-hook
// contract the stage scheduler uses.  The stage owns GIC/timer setup and the
// boot-CPU IRQ router; this port supplies the real switch and the state the
// scheduler polls.
#include "port.hpp"

#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/timer.hpp>
#include <astia/arch/tls.hpp>
#include <astia/atomic.hpp>
#include <astia/mm/heap.hpp>

#include "context.hpp"
#include "page_map_policy.hpp"
#include "timer.hpp"

namespace astia::arch {
    const char* machine_name() {
        return "aarch64";
    }

    // AArch64 uses TLS variant I: the TCB sits at TPIDR_EL0 and the static
    // image follows it.  The linker bakes TP + 0x10 as the first variable.
    u64 tls_thread_pointer_offset() {
        return 16;
    }

    namespace {
        astia::atomic<u32> online_cpu_total{1};
    } // namespace

    namespace platform {
        u32 online_cpu_count() {
            return online_cpu_total.load(memory_order::acquire);
        }
    } // namespace platform

    namespace {
        constexpr u64 pstate_daif_masked = 0x3c0; // D, A, I, F set
        constexpr u32 context_pool_size  = 8;

        context context_pool[context_pool_size]{};
        bool    context_pool_used[context_pool_size]{};

        volatile u32         interrupt_depth    = 0;
        volatile bool        reschedule_pending = false;
        volatile bool        should_yield       = false;
        [[maybe_unused]] u64 kernel_stack_top   = 0;
        timer_hook           tick_hook          = nullptr;
    } // namespace

    bool init_scheduler() {
        // The boot CPU is the only CPU and already owns its per-CPU state.
        // Reset the interrupt-depth and reschedule handshake so a caller
        // that runs before the boot stage's timer setup starts clean.
        interrupt_depth    = 0;
        reschedule_pending = false;
        should_yield       = false;
        kernel_stack_top   = 0;

        return true;
    }

    extern "C" void astia_aarch64_context_bootstrap();

    context* context_create() {
        // The static pool serves early boot, before the heap exists.  Runtime
        // threads (services, forks) come from the heap: a fixed pool of eight
        // runs out as soon as a few processes are alive and makes fork fail
        // with EAGAIN.
#if defined(ASTIA_AARCH64_GENERIC)
        if (mm::heap::ready()) {
            if (context* value = new context{})
                return value;
        }
#endif

        for (u32 index = 0; index < context_pool_size; ++index) {
            if (!context_pool_used[index]) {
                context_pool_used[index] = true;
                context_pool[index]      = context{};

                return &context_pool[index];
            }
        }

        return nullptr;
    }

    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument) {
        if (value == nullptr || stack_top == 0 || entry == 0 || (stack_top & 15u) != 0)
            return false;

        *value = context{};

        value->x19  = entry;
        value->x20  = argument;
        value->fp   = 0;
        value->lr   = reinterpret_cast<u64>(&astia_aarch64_context_bootstrap);
        value->sp   = stack_top;
        value->daif = pstate_daif_masked;

        return true;
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        return context_prepare_kernel_entry(value, stack_top, entry, 0);
    }

    bool context_prepare_user(context* value, u64 kernel_stack_top, u64 user_stack_top,
                              u64 entry, u64 fs_base) {
        return context_prepare_user_start(value, kernel_stack_top, user_stack_top, entry,
                                          fs_base, 0, 0);
    }

    extern "C" void astia_aarch64_user_bootstrap();

    bool context_prepare_user_start(context* value, u64 kernel_stack_top,
                                    u64 user_stack_top, u64 entry, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        if (value == nullptr || kernel_stack_top == 0 || user_stack_top == 0 ||
            entry == 0 || (kernel_stack_top & 15u) != 0 || (user_stack_top & 15u) != 0)
            return false;

        *value = context{};

        value->x19   = entry;
        value->x20   = user_stack_top;
        value->x21   = argument0;
        value->x22   = argument1;
        value->fp    = 0;
        value->lr    = reinterpret_cast<u64>(&astia_aarch64_user_bootstrap);
        value->sp    = kernel_stack_top;
        value->daif  = pstate_daif_masked;
        value->tpidr = fs_base;

        return true;
    }

    void context_destroy(context* value) {
        for (u32 index = 0; index < context_pool_size; ++index) {
            if (&context_pool[index] == value) {
                context_pool_used[index] = false;
                context_pool[index]      = context{};

                return;
            }
        }

#if defined(ASTIA_AARCH64_GENERIC)
        delete value;
#endif
    }

    // aarch64 (48-bit translation, TTBR1): the high half covers
    // 0xFFFF000000000000..0xFFFFFFFFFFFFFFFF; the image would link near the
    // top of it. Conventional values until a real port exists — each arch
    // must provide its kernel start address (see <astia/arch/layout.hpp>).
    const u64 kernel_base = 0xFFFF000000000000ull;

    mmio_window_bounds mmio_window() {
        return {kernel_base, kernel_base + 0x400000000000ull};
    }

    // No high-BAR window yet (the port has no page_map or PCI host).
    mmio_window_bounds pci_high_window() {
        return {0, 0};
    }

    bool write_combining_supported() {
        return false;
    }

    bool pci_mmio_map(u64 physical, u64 size, bool, pci_mmio_mapping& mapping) {
        if (size == 0 || (physical & (aarch64::page_map_policy::page_size - 1)) != 0 ||
            (size & (aarch64::page_map_policy::page_size - 1)) != 0)
            return false;

        page_map* map = kernel_page_map();

        if (map == nullptr || !map->valid())
            return false;

        for (u64 address = physical; address < physical + size;
             address += aarch64::page_map_policy::page_size) {
            if (!map->map_4k(address, address, mmio_device_page_flags()))
                return false;
        }

        mapping = {physical, physical, physical, size};

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        page_map* map = kernel_page_map();
        if (map == nullptr)
            return;

        for (u64 address = virtual_address; address < virtual_address + size;
             address += aarch64::page_map_policy::page_size) {
            (void) map->unmap(address);
        }
    }

    const u64 image_base = 0xFFFFFF8000000000ull;
    // No recursive window yet (no page_map port); 0 = disabled.
    const u64 recursive_base = 0;
    // No direct-map contract yet (no page_map port); 0 = disabled.
    const u64 direct_map_limit = 0;

    void cpu::halt() {
        __asm__ volatile("wfi");
    }

    void cpu::interrupts() {
        __asm__ volatile("msr daifclr, #2" ::: "memory"); // unmask IRQs
    }

    void cpu::nointerrupts() {
        __asm__ volatile("msr daifset, #2" ::: "memory"); // mask IRQs
    }

    void cpu::relax() noexcept {
        __asm__ volatile("yield");
    }

    void cpu::flush_write_combining() noexcept {
        __asm__ volatile("dsb sy" ::: "memory");
    }

    void cpu::store_fence() noexcept {
        __asm__ volatile("dsb st" ::: "memory");
    }

    void cpu::full_fence() noexcept {
        __asm__ volatile("dsb sy" ::: "memory");
    }

    bool cpu::check_interrupts() {
        u64 daif;

        __asm__ volatile("mrs %0, daif" : "=r"(daif));

        return (daif & (1ull << 7)) == 0; // DAIF.I
    }

    void cpu::set_kernel_stack(u64 stack_top) {
        kernel_stack_top = stack_top;
    }

    void cpu::interrupt_enter() {
        interrupt_depth = interrupt_depth + 1;
    }

    void cpu::interrupt_exit() {
        if (interrupt_depth != 0)
            interrupt_depth = interrupt_depth - 1;

        if (interrupt_depth == 0 && reschedule_pending) {
            reschedule_pending = false;
            should_yield       = true;
        }
    }

    bool cpu::in_interrupt() {
        return interrupt_depth != 0;
    }

    bool cpu::consume_should_yield() {
        const bool value = should_yield;

        should_yield = false;

        return value;
    }

    void cpu::request_reschedule() {
        reschedule_pending = true;
    }

    void cpu::note_online(u32 cpu_index) {
        (void) cpu_index;
    }

    void cpu::note_offline(u32 cpu_index) {
        (void) cpu_index;
    }

    void cpu::request_local_reschedule() {
        reschedule_pending = true;
    }

    bool cpu::consume_reschedule() {
        const bool value = reschedule_pending;

        reschedule_pending = false;

        return value;
    }

    u32 cpu::current_index() {
        return 0;
    }

    // The stage owns GICv3, PPI 30, and the boot-CPU local IRQ router; the
    // full generic interrupt graph (SPIs, vectors, module guards) is not part
    // of this target yet.
    bool init_interrupts() {
        return false;
    }

    u64 timer_ticks() {
        return astia::arch::aarch64::timer::tick_count();
    }

    u32 timer_hz() {
        return astia::arch::aarch64::timer::tick_hz;
    }

    u64 timer_ns() {
        const u32 hz = timer_hz();
        if (hz == 0)
            return 0;

        return (timer_ticks() * 1'000'000'000ull) / hz;
    }

    u32 timer_resolution_ns() {
        const u32 hz = timer_hz();

        return hz == 0 ? 0 : (1'000'000'000u + hz - 1) / hz;
    }

    timer_source current_timer_source() {
        return timer_source::generic;
    }

    u64 breakpoint_hits() {
        return 0;
    }

    bool register_timer_hook(timer_hook hook) {
        if (tick_hook != nullptr && tick_hook != hook)
            return false;

        tick_hook = hook;

        return true;
    }
} // namespace astia::arch

namespace astia::arch::aarch64 {
    u32 note_cpu_online() {
        return online_cpu_total.add_fetch(1, memory_order::acq_rel);
    }

    void reset_online_cpu_count() {
        online_cpu_total.store(1, memory_order::release);
    }

    void notify_timer_tick() {
        if (tick_hook != nullptr)
            tick_hook(false);
    }
} // namespace astia::arch::aarch64
