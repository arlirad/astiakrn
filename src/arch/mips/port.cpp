// MIPS32 architecture port for the generic kernel graph.
//
// This file implements the machine identity, virtual layout, MMIO window,
// CPU primitives and timer hooks the generic scheduling and device code read.
// The interrupt vector itself lives in interrupts.cpp; KSEG0 identity paging
// lives in page_map.cpp.
#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/entropy.hpp>
#include <astia/arch/hpet.hpp>
#include <astia/arch/io.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/pci_config.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/dbg/panic_report.hpp>

#include "context.hpp"
#include "cpu.hpp"
#include "timer.hpp"

namespace astia::arch {
    namespace {
        constexpr u32 max_cpus = platform::max_cpu_count;

        /// Per-CPU state the scheduler contract reads.  SMP has not landed on
        /// MIPS, so only index 0 is ever live; the array is the same shape the
        /// AArch64 port uses so the contract does not change with the port.
        struct per_cpu {
            volatile u32       interrupt_depth = 0;
            astia::atomic<u32> reschedule_pending{0};
            volatile bool      should_yield     = false;
            u64                kernel_stack_top = 0;
            bool               online           = false;
        };

        per_cpu    cpus[max_cpus]{};
        timer_hook tick_hook = nullptr;

        per_cpu& local() {
            return cpus[0];
        }
    } // namespace

    const char* machine_name() {
        return "mips";
    }

    bool init_scheduler() {
        per_cpu& self = local();

        self.interrupt_depth = 0;
        self.reschedule_pending.store(0, memory_order::release);
        self.should_yield     = false;
        self.kernel_stack_top = 0;

        return true;
    }

    namespace platform {
        u32 online_cpu_count() {
            return 1;
        }
    } // namespace platform

    // MIPS KSEG0: virtual 0x8000_0000 + physical for the low 512 MiB.  The
    // kernel image links at 0x8010_0000, which is physical 0x0010_0000.
    const u64 kernel_base      = 0x80000000ull;
    const u64 image_base       = 0x80100000ull;
    const u64 recursive_base   = 0;
    const u64 direct_map_limit = 0x20000000ull;

    mmio_window_bounds mmio_window() {
        // Devices on Malta live in low physical space (the FPGA UART at
        // 0x1f00_0900, PCI windows below 0x2000_0000), so the KSEG0 direct
        // window is also the MMIO window.
        return {kernel_base, kernel_base + direct_map_limit};
    }

    mmio_window_bounds pci_high_window() {
        return {0, 0};
    }

    namespace {
        constexpr usz max_mmio_reservations = 64;

        struct mmio_reservation {
            u64  base            = 0;
            u64  size            = 0;
            u64  virtual_address = 0;
            bool used            = false;
        };

        mmio_reservation reservations[max_mmio_reservations]{};

        bool ranges_overlap(u64 first, u64 first_size, u64 second, u64 second_size) {
            return first < second + second_size && second < first + first_size;
        }
    } // namespace

    mmio_conflict_status mmio_conflict_status_of(u64 base, u64 mapped_bytes) {
        for (const mmio_reservation& reservation : reservations) {
            if (reservation.used &&
                ranges_overlap(base, mapped_bytes, reservation.base, reservation.size))
                return mmio_conflict_status::generic_owned;
        }

        return mmio_conflict_status::direct_mapped;
    }

    mmio_reserve_result mmio_reserve_generic(u64 base, u64 mapped_bytes,
                                             u64 virtual_address) {
        constexpr u64 page_bytes = 4096;

        if (mapped_bytes == 0 || (base & (page_bytes - 1)) != 0 ||
            (mapped_bytes & (page_bytes - 1)) != 0)
            return mmio_reserve_result::invalid;

        for (const mmio_reservation& reservation : reservations) {
            if (reservation.used &&
                ranges_overlap(base, mapped_bytes, reservation.base, reservation.size))
                return mmio_reserve_result::busy;
        }

        for (mmio_reservation& reservation : reservations) {
            if (!reservation.used) {
                reservation = {base, mapped_bytes, virtual_address, true};

                return mmio_reserve_result::ok;
            }
        }

        return mmio_reserve_result::full;
    }

    bool mmio_release_generic(u64 virtual_address, u64 mapped_bytes) {
        for (mmio_reservation& reservation : reservations) {
            if (reservation.used && reservation.virtual_address == virtual_address &&
                reservation.size == mapped_bytes) {
                reservation = {};

                return true;
            }
        }

        return false;
    }

    bool write_combining_supported() {
        return false;
    }

    bool pci_mmio_map(u64 physical, u64 size, bool, pci_mmio_mapping& mapping) {
        constexpr u64 page_bytes = 4096;

        if (size == 0 || (physical & (page_bytes - 1)) != 0 ||
            (size & (page_bytes - 1)) != 0)
            return false;

        page_map* map = kernel_page_map();

        if (map == nullptr || !map->valid())
            return false;

        const u64 virt = kernel_base + physical;

        for (u64 offset = 0; offset < size; offset += page_bytes) {
            if (!map->map_4k(virt + offset, physical + offset, mmio_device_page_flags()))
                return false;
        }

        mapping = {physical, virt, virt, size};

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        constexpr u64 page_bytes = 4096;

        page_map* map = kernel_page_map();

        if (map == nullptr)
            return;

        for (u64 offset = 0; offset < size; offset += page_bytes) {
            (void) map->unmap(virtual_address + offset);
        }
    }

    // ---------------------------------------------------------------- CPU
    void cpu::halt() {
        mips::cpu::wait_instruction();
    }

    void cpu::interrupts() {
        mips::cpu::interrupts();
    }

    void cpu::nointerrupts() {
        mips::cpu::nointerrupts();
    }

    void cpu::relax() noexcept {
        __asm__ volatile("sll $0, $0, 0" ::: "memory");
    }

    void cpu::flush_write_combining() noexcept {
        __asm__ volatile("sync" ::: "memory");
    }

    void cpu::store_fence() noexcept {
        __asm__ volatile("sync" ::: "memory");
    }

    void cpu::full_fence() noexcept {
        __asm__ volatile("sync" ::: "memory");
    }

    bool cpu::check_interrupts() {
        return (mips::cpu::read_status() & 1u) != 0;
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

    // -------------------------------------------------------------- timer
    u64 timer_ticks() {
        return mips::timer::ticks();
    }

    u32 timer_hz() {
        return mips::timer::tick_hz;
    }

    u64 timer_ns() {
        return mips::timer::now_ns();
    }

    void arm_next_event(u64 deadline_ns) {
        mips::timer::arm_next_event_ns(deadline_ns);
    }

    u32 timer_resolution_ns() {
        return mips::timer::resolution_ns();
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

    // ------------------------------------------------------------ entropy
    u32 hardware_random(u64*, u32) {
        return 0;
    }

    u64 cycle_counter() {
        return mips::cpu::read_count();
    }

    bool wall_clock(u64&) {
        return false;
    }

    bool set_wall_clock(u64) {
        return false;
    }

    // ------------------------------------------------------------- port IO
    // Malta has no programmed-I/O bus; devices are memory mapped.  The shared
    // 16550 driver only touches these when the platform publishes a valid PIO
    // bus, which the Malta platform does not.
    u8 pio::read8(u16) {
        return 0;
    }

    u16 pio::read16(u16) {
        return 0;
    }

    u32 pio::read32(u16) {
        return 0;
    }

    void pio::write8(u16, u8) {}

    void pio::write16(u16, u16) {}

    void pio::write32(u16, u32) {}

    // ------------------------------------------------------- PCI config
    // Malta routes PCI configuration through the GT64120 controller window
    // at 0xbe00_0000 (config address/data pair).  M1 does not enumerate PCI;
    // this keeps the generic PCI code linkable and fails closed on absent
    // functions.
    namespace {
        constexpr u64 pci_config_address = 0xbe000cf8ull;
        constexpr u64 pci_config_data    = 0xbe000cfcull;

        volatile u32& pci_word(u64 address) {
            return *reinterpret_cast<volatile u32*>(address);
        }

        u32 config_address(pci_bdf bdf, u16 offset) {
            return 0x80000000u | (static_cast<u32>(bdf.bus) << 16) |
                   (static_cast<u32>(bdf.device) << 11) |
                   (static_cast<u32>(bdf.function) << 8) | (offset & 0xfcu);
        }
    } // namespace

    u32 pci_config_read32(pci_bdf address, u16 offset) {
        if (!address.valid())
            return 0xffffffffu;

        pci_word(pci_config_address) = config_address(address, offset & ~3u);

        return pci_word(pci_config_data);
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        if (!address.valid())
            return;

        pci_word(pci_config_address) = config_address(address, offset & ~3u);
        pci_word(pci_config_data)    = value;
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        const u32 shift = (offset & 3) * 8;
        u32       word  = pci_config_read32(address, offset & ~3u);

        word = (word & ~(0xffu << shift)) | (static_cast<u32>(value) << shift);

        pci_config_write32(address, offset & ~3u, word);
    }

    // -------------------------------------------------------------- HPET
    // No HPET on Malta; the ACPI step only calls these when a table exists.
    namespace hpet {
        bool initialize(u64) {
            return false;
        }

        bool available() {
            return false;
        }

        u64 read_counter() {
            return 0;
        }

        u64 frequency_hz() {
            return 0;
        }

        u64 elapsed_ns(u64) {
            return 0;
        }

        u64 uptime_ns() {
            return 0;
        }

        u32 comparators() {
            return 0;
        }

        bool counter_64() {
            return false;
        }
    } // namespace hpet

    // ------------------------------------------------------------ panic
    const char* panic_arch_name() {
        return "mips";
    }

    u64 panic_address_space_root() {
        return 0;
    }

    void panic_report_registers(dbg::sink_fn sink, void* context, const void* frame) {
        (void) sink;
        (void) context;
        (void) frame;
        // Register dump formatting lands with the M2a exception work.
    }

    // ----------------------------------------------------------- contexts
    namespace {
        constexpr u32 context_pool_size = 8;

        context context_pool[context_pool_size]{};
        bool    context_pool_used[context_pool_size]{};

        /// The user image a forked child resumes from.  Mirrors the
        /// syscall_return layout so the two can be copied opaquely.
        struct user_image {
            u64 mode;
            u64 v0;
            u64 v1;
            u64 a0;
            u64 a1;
            u64 a2;
            u64 a3;
            u64 arg4;
            u64 arg5;
            u64 epc;
            u64 status;
            u64 sp;
            u64 callee[8];
            u64 fp;
            u64 ra;
            u64 gp;
            u64 hi;
            u64 lo;
        };

        static_assert(sizeof(user_image) <= max_user_context_bytes);
    } // namespace

    extern "C" void astia_mips_context_bootstrap();

    context* context_create() {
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
        if (value == nullptr || stack_top == 0 || entry == 0 || (stack_top & 7u) != 0)
            return false;

        *value = context{};

        value->s0 = entry;
        value->s1 = argument;
        value->fp = 0;
        value->ra = reinterpret_cast<u64>(&astia_mips_context_bootstrap);
        value->sp = stack_top;
        value->gp = 0;
        value->hi = 0;
        value->lo = 0;

        return true;
    }

    bool context_prepare_kernel(context* value, u64 stack_top, u64 entry) {
        return context_prepare_kernel_entry(value, stack_top, entry, 0);
    }

    bool context_prepare_user(context*, u64, u64, u64, u64) {
        // User-mode entry is M2b.
        return false;
    }

    bool context_prepare_user_start(context*, u64, u64, u64, u64, u64, u64) {
        // User-mode entry is M2b.
        return false;
    }

    bool context_prepare_fork(context*, u64, const user_context*) {
        // User-mode entry is M2b.
        return false;
    }

    void context_destroy(context* value) {
        for (u32 index = 0; index < context_pool_size; ++index) {
            if (&context_pool[index] == value) {
                context_pool_used[index] = false;
                context_pool[index]      = context{};

                return;
            }
        }
    }

    usz user_context_bytes() {
        return sizeof(user_image);
    }

    u64 user_context::stack_pointer() const noexcept {
        return static_cast<const user_image*>(data())->sp;
    }

    u64 user_resume_flags() {
        return 0; // O32 has no PSTATE-style resume word.
    }

    user_context caller_image(const syscall_return& image, u64 a0, u64 a1, u64 a2, u64 a3,
                              u64 a4, u64 a5, u64) {
        user_context result;

        auto& out = *static_cast<user_image*>(result.data());

        out        = user_image{};
        out.mode   = static_cast<u64>(return_mode::ordinary);
        out.a0     = a0;
        out.a1     = a1;
        out.a2     = a2;
        out.a3     = a3;
        out.arg4   = a4;
        out.arg5   = a5;
        out.epc    = image.raw_.epc;
        out.status = image.raw_.status;
        out.sp     = image.raw_.sp;

        for (u32 index = 0; index < 8; ++index) {
            out.callee[index] = image.raw_.callee[index];
        }

        out.fp = image.raw_.fp;
        out.ra = image.raw_.ra;
        out.gp = image.raw_.gp;
        out.hi = image.raw_.hi;
        out.lo = image.raw_.lo;

        return result;
    }

    void context_set_fs_base(context*, u64) {
        // The MIPS thread pointer register is still an open ABI decision.
    }
} // namespace astia::arch

extern "C" void astia_mips_context_start(void (*function)(void*), void* argument) {
    if (function != nullptr)
        function(argument);
}

extern "C" [[noreturn]] void astia_mips_context_returned() {
    while (true) {
        astia::arch::cpu::halt();
    }
}

namespace astia::arch::mips::timer {
    void notify_tick_hook(bool from_user) {
        if (tick_hook != nullptr)
            tick_hook(from_user);
    }
} // namespace astia::arch::mips::timer
