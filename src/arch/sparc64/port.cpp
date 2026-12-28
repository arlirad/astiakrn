// SPARC64 architecture port for the generic kernel.
//
// Implements the CPU, interrupt-state and timer-hook contract on the
// UltraSPARC-IIi.  SMP is not up yet: the per-CPU array has one live entry and
// current_index() is always 0 until secondary CPUs exist.

#include <astia/arch/cpu.hpp>
#include <astia/arch/entropy.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/arch/timer_source.hpp>
#include <astia/arch/tls.hpp>
#include <astia/atomic.hpp>

#include "board.hpp"
#include "timer.hpp"

namespace astia::arch::sparc64 {
    // Trap stack top of the running thread: written here, read by the trap
    // entry in traps.S (astiakrn#1114).
    extern "C" u64 active_kernel_stack_top;
}

namespace astia::arch {
    // Direct physical map: physical address `p` of RAM is reachable at
    // kernel_base + p.  The window is chosen so its TSB index range
    // (VA<28:13>) does not collide with the kernel image or the heap window,
    // and so modules loaded through the direct map stay within the 30-bit
    // PC-relative range of SPARC `call` instructions targeting kernel text.
    const u64 kernel_base      = 0x50000000ull;
    const u64 direct_map_base  = kernel_base;
    const u64 image_base       = astia::plat::sparc64_sun4u::kernel_virtual_base;
    const u64 recursive_base   = 0;
    const u64 direct_map_limit = astia::plat::sparc64_sun4u::ram_window;

    bool direct_map_contains(u64 physical, u64 size) {
        return direct_map_range_fits(physical, size, direct_map_limit);
    }

    const char* machine_name() {
        return "sparc64-sun4u";
    }

    // SPARC V9 uses TLS variant I with the thread pointer in %g7.
    u64 tls_thread_pointer_offset() {
        return 0;
    }

    namespace {
        constexpr u32 max_cpus = platform::max_cpu_count;

        // Kernel virtual window reserved for MMIO mappings.  The TSB index is
        // VA<28:13>: this window (0x58000000) maps to 0xc000-0xc7ff, directly
        // above the 128 MiB direct map (0x8000-0xbfff), clear of the kernel
        // image (from 0x0002) and the heap window (0x4000-0x4fff).
        constexpr u64 mmio_window_base = 0x58000000ull;
        constexpr u64 mmio_window_size = 0x01000000ull;
        // SPARC V9 physical addresses are limited to 43 bits on this target.
        constexpr u64 mmio_physical_limit = 1ull << 43;

        struct mmio_reservation {
            u64  physical        = 0;
            u64  virtual_address = 0;
            u64  size            = 0;
            bool used            = false;
        };

        constexpr usz    max_mmio_reservations = 32;
        mmio_reservation mmio_reservations[max_mmio_reservations]{};

        // One lock for the reservation table.  Callers used to serialise it
        // with two different outer locks (the generic mmio lock and the PCI
        // registry lock), so the same array had no single discipline
        // (astiakrn#850).  Always taken after those outer locks.
        core::spinlock mmio_table_lock;

        u64 page_align_up(u64 value) {
            return (value + mm::page_mask) & ~static_cast<u64>(mm::page_mask);
        }

        bool overlaps(u64 base, u64 bytes, u64 other_base, u64 other_bytes) {
            return base < other_base + other_bytes && other_base < base + bytes;
        }

        /// First free virtual extent of `bytes` in the MMIO window, or 0.
        /// The caller holds mmio_table_lock.
        u64 mmio_find_free_locked(u64 bytes) {
            const u64 limit  = mmio_window_base + mmio_window_size;
            u64       cursor = mmio_window_base;

            while (cursor + bytes <= limit) {
                u64 next = cursor;

                for (const mmio_reservation& entry : mmio_reservations) {
                    if (entry.used &&
                        overlaps(cursor, bytes, entry.virtual_address, entry.size))
                        next = page_align_up(entry.virtual_address + entry.size);
                }

                if (next == cursor)
                    return cursor;

                cursor = next;
            }

            return 0;
        }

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

        // Trap entry in traps.S places its C stack and the syscall return
        // image on this thread's kernel stack; it reads the top from here
        // (astiakrn#1114).  One word is enough on this uniprocessor port.
        astia::arch::sparc64::active_kernel_stack_top = stack_top;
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
        // Kernel virtual window reserved for MMIO (TSB index 0x3000-0x37ff):
        // clear of the kernel image, heap, direct map, module payload, ring
        // and process TLS windows.
        return {mmio_window_base, mmio_window_base + mmio_window_size};
    }

    mmio_window_bounds pci_high_window() {
        // Every PCI BAR physical address (0x1ff...) is above the 128 MiB
        // direct map, so BARs use the same virtual window.
        return mmio_window();
    }

    bool write_combining_supported() {
        return false;
    }

    mmio_conflict_status mmio_conflict_status_of(u64 base, u64 mapped_bytes) {
        interrupt_spinlock_guard guard(mmio_table_lock);

        if (mapped_bytes == 0)
            return mmio_conflict_status::absent;

        if (base >= mmio_physical_limit || mapped_bytes > mmio_physical_limit - base)
            return mmio_conflict_status::out_of_range;

        for (const mmio_reservation& entry : mmio_reservations) {
            if (entry.used && overlaps(base, mapped_bytes, entry.physical, entry.size))
                return mmio_conflict_status::generic_owned;
        }

        if (direct_map_contains(base, mapped_bytes))
            return mmio_conflict_status::direct_mapped;

        return mmio_conflict_status::absent;
    }

    namespace {
        mmio_reserve_result mmio_reserve_locked(u64 base, u64 mapped_bytes,
                                                u64 virtual_address) {
            if (mapped_bytes == 0 || (base & mm::page_mask) != 0 ||
                (mapped_bytes & mm::page_mask) != 0 ||
                virtual_address < mmio_window_base || mapped_bytes > mmio_window_size ||
                virtual_address - mmio_window_base > mmio_window_size - mapped_bytes)
                return mmio_reserve_result::invalid;

            for (const mmio_reservation& entry : mmio_reservations) {
                if (entry.used && overlaps(virtual_address, mapped_bytes,
                                           entry.virtual_address, entry.size))
                    return mmio_reserve_result::busy;
            }

            for (mmio_reservation& entry : mmio_reservations) {
                if (!entry.used) {
                    entry = {base, virtual_address, mapped_bytes, true};

                    return mmio_reserve_result::ok;
                }
            }

            return mmio_reserve_result::full;
        }

        bool mmio_release_locked(u64 virtual_address, u64 mapped_bytes) {
            for (mmio_reservation& entry : mmio_reservations) {
                if (entry.used && entry.virtual_address == virtual_address &&
                    entry.size == mapped_bytes) {
                    entry.used = false;

                    return true;
                }
            }

            return false;
        }
    } // namespace

    mmio_reserve_result mmio_reserve_generic(u64 base, u64 mapped_bytes,
                                             u64 virtual_address) {
        interrupt_spinlock_guard guard(mmio_table_lock);

        return mmio_reserve_locked(base, mapped_bytes, virtual_address);
    }

    bool mmio_release_generic(u64 virtual_address, u64 mapped_bytes) {
        interrupt_spinlock_guard guard(mmio_table_lock);

        return mmio_release_locked(virtual_address, mapped_bytes);
    }

    bool pci_mmio_map(u64 physical, u64 size, bool prefetchable,
                      pci_mmio_mapping& mapping) {
        (void) prefetchable;

        if (size == 0 || physical >= mmio_physical_limit ||
            size > mmio_physical_limit - physical)
            return false;

        // Hold the table across find + reserve so two mappers cannot pick the
        // same virtual extent.
        interrupt_spinlock_guard guard(mmio_table_lock);

        page_map* map = kernel_page_map();
        if (map == nullptr)
            return false;

        // The MMU collapses 4 KiB requests onto its 8 KiB page and requires
        // matching offsets, so the virtual allocation keeps the physical
        // page offset.
        const u64 offset       = physical & mm::page_mask;
        const u64 base         = physical - offset;
        const u64 span         = offset + size;
        const u64 mapped_bytes = page_align_up(span);

        // `physical` is the PCI bus address taken from the BAR.  The Sabre
        // maps the whole PCI memory space into CPU physical space at
        // pci_mem_base, so the page table is filled with the CPU-side
        // address while the reservation stays keyed by the PCI address.
        const u64 cpu_base = astia::plat::sparc64_sun4u::pci_mem_base + base;

        u64 virtual_base = mmio_find_free_locked(mapped_bytes);
        if (virtual_base == 0)
            return false;

        if (mmio_reserve_locked(base, mapped_bytes, virtual_base) !=
            mmio_reserve_result::ok)
            return false;

        for (u64 page = 0; page < mapped_bytes; page += mm::page_size) {
            if (!map->map_4k(virtual_base + page, cpu_base + page,
                             mmio_device_page_flags())) {
                for (u64 done = 0; done < page; done += mm::page_size) {
                    (void) map->unmap(virtual_base + done);
                }

                (void) mmio_release_locked(virtual_base, mapped_bytes);

                return false;
            }
        }

        mapping = {physical, virtual_base + offset, virtual_base, mapped_bytes};

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        interrupt_spinlock_guard guard(mmio_table_lock);

        page_map* map = kernel_page_map();

        const u64 base = virtual_address & ~static_cast<u64>(mm::page_mask);

        // The caller may pass the BAR length while the reservation is the
        // page-aligned span: release what was actually reserved.
        for (const mmio_reservation& entry : mmio_reservations) {
            if (entry.used && entry.virtual_address == base) {
                size = entry.size;

                break;
            }
        }

        if (map != nullptr) {
            for (u64 page = 0; page < size; page += mm::page_size) {
                (void) map->unmap(base + page);
            }
        }

        (void) mmio_release_locked(base, size);
    }

    u64 cycle_counter() {
        return timer_ticks();
    }

    // Set by the %tick trap: whether the pending tick interrupted user mode,
    // so the scheduler's deferred drain can charge it correctly
    // (astiakrn#1194).
    extern "C" astia::u64 tick_from_user;

    extern "C" bool astia_timer_tick_from_user() {
        return tick_from_user != 0;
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

    // The decrementer trap counts the tick but cannot run its callbacks there
    // (run_timers may resume a coroutine), so the scheduler drains the tick at
    // schedule points instead (astiakrn#1194).  No other port defers it.
    extern "C" bool astia_timer_tick_deferred() {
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
