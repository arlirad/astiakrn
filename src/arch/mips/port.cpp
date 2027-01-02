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
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/dbg/panic_report.hpp>
#include <astia/mm/heap.hpp>

#if defined(ASTIA_MIPS_ALLEGREX)
#include "board.hpp"
#include "nommu.hpp"
#else
#include "../../plat/malta/arch/mips/malta_uart.hpp"
#endif
#include "context.hpp"
#include "cpu.hpp"
#include "timer.hpp"

extern "C" volatile astia::u32 astia_mips_prepare_snapshot[4]{};
extern "C" volatile astia::u32 astia_mips_eret_snapshot[6]{};
extern "C" volatile astia::u32 astia_mips_bootstrap_entered = 0;
extern "C" volatile astia::u32 astia_mips_switch_target[3]{};
// Top of the current thread's kernel stack, published for the exception
// vector (storage lives in exception.S so the bring-up image links too).
// Zero during early boot, when the dedicated exception stack is the only
// stack available.
extern "C" volatile astia::u32 astia_mips_kernel_stack_top;
// Exception nesting depth of the running execution, maintained by the
// exception vector and saved/restored by context_switch.
extern "C" volatile astia::u32 astia_mips_trap_depth;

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

        self.should_yield           = false;
        self.kernel_stack_top       = 0;
        astia_mips_kernel_stack_top = 0;

        return true;
    }

    namespace platform {
        u32 online_cpu_count() {
            return 1;
        }
    } // namespace platform

    // MIPS KSEG0: virtual 0x8000_0000 + physical for the low 512 MiB.  The
    // kernel image links at 0x8010_0000, which is physical 0x0010_0000.
    const u64 kernel_base     = 0x80000000ull;
    const u64 direct_map_base = kernel_base;
#if defined(ASTIA_MIPS_ALLEGREX)
    // PSP RAM starts at physical 0x08000000 and the image links at its base.
    const u64 image_base = 0x88000000ull;
#else
    const u64 image_base = 0x80100000ull;
#endif
    const u64 recursive_base   = 0;
    const u64 direct_map_limit = 0x20000000ull;

    bool direct_map_contains(u64 physical, u64 size) {
        return direct_map_range_fits(physical, size, direct_map_limit);
    }

    namespace {
        // KSEG1: physical p at 0xa0000000 + p for the first 512 MiB.
        constexpr u64 kseg1_start = 0xa0000000ull;
        constexpr u64 kseg_window = 0x20000000ull;
    } // namespace

    mmio_window_bounds mmio_window() {
        // Devices are reached through KSEG1, the uncached direct window:
        // KSEG0 is cached and must not back MMIO.
        return {kseg1_start, kseg1_start + kseg_window};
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
        if (mapped_bytes == 0)
            return mmio_conflict_status::absent;

        for (const mmio_reservation& reservation : reservations) {
            if (reservation.used &&
                ranges_overlap(base, mapped_bytes, reservation.base, reservation.size))
                return mmio_conflict_status::generic_owned;
        }

        // KSEG1 reaches every physical address in the first 512 MiB.
        if (base < kseg_window && mapped_bytes <= kseg_window - base)
            return mmio_conflict_status::direct_mapped;

        return mmio_conflict_status::absent;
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

        if (size == 0 || physical >= kseg_window || size > kseg_window - physical)
            return false;

        // The generic reservation table is page-granular while a BAR may be
        // smaller (rtl8139 is 256 bytes): reserve the covering pages and
        // publish the offset so the caller reaches the BAR itself.
        const u64 page_offset = physical & (page_bytes - 1);
        const u64 map_base    = physical - page_offset;
        const u64 map_size    = (page_offset + size + page_bytes - 1) & ~(page_bytes - 1);

        if (map_base >= kseg_window || map_size > kseg_window - map_base)
            return false;

        // KSEG1 needs no page-table entry: the mapping is the alias.
        const u64 virt = kseg1_start + map_base;

        if (mmio_reserve_generic(map_base, map_size, virt) != mmio_reserve_result::ok)
            return false;

        mapping = {physical, virt + page_offset, virt, map_size};

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        constexpr u64 page_bytes = 4096;

        const u64 map_base    = (virtual_address - kseg1_start) & ~(page_bytes - 1);
        const u64 page_offset = virtual_address - kseg1_start - map_base;
        // The caller passes the requested length back; the reservation was
        // keyed by the page-rounded range, so recompute it the same way.
        const u64 map_size = (page_offset + size + page_bytes - 1) & ~(page_bytes - 1);

        (void) mmio_release_generic(kseg1_start + map_base, map_size);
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
        local().kernel_stack_top    = stack_top;
        astia_mips_kernel_stack_top = static_cast<u32>(stack_top);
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

#if defined(ASTIA_MIPS_ALLEGREX)
    // ------------------------------------------------------------ entropy
    u32 hardware_random(u64*, u32) {
        return 0;
    }

    u64 cycle_counter() {
        return plat::psp::read32(plat::psp::systime_base);
    }

    bool wall_clock(u64& stamp) {
        // There is no syscon RTC driver yet. Count from a fixed epoch
        // (2027-01-01T00:00:00Z) plus the time since reset, so the clock is
        // monotonic and plausible, but not the real date.
        constexpr u64 epoch = 1798761600ull;

        stamp = epoch + mips::timer::now_ns() / 1'000'000'000ull;

        return true;
    }

    bool set_wall_clock(u64) {
        return false;
    }

#else
    // ------------------------------------------------------------ entropy
    namespace {
        // PIIX4 CMOS RTC through the GT64120 ISA I/O window (KSEG1 alias).
        constexpr u16 cmos_index_port = 0x70;
        constexpr u16 cmos_data_port  = 0x71;

        constexpr u8 cmos_register_status_a = 0x0a;
        constexpr u8 cmos_register_status_b = 0x0b;
        constexpr u8 cmos_register_century  = 0x32;

        astia::core::spinlock cmos_lock;

        u8 cmos_read(u8 index) {
            auto* index_port = reinterpret_cast<volatile u8*>(
                kseg1_start + 0x18000000ull + cmos_index_port);
            auto* data_port = reinterpret_cast<volatile u8*>(kseg1_start + 0x18000000ull +
                                                             cmos_data_port);

            // Bit 7 of the index register also gates NMI; keep it clear.
            *index_port = index;

            return *data_port;
        }

        /// BCD or binary RTC field, per status register B bit 2.
        u32 rtc_component(u8 value, bool binary) {
            return binary ? value : static_cast<u32>((value & 0x0fu) + (value >> 4) * 10);
        }

        /// Days since 1970-01-01 for a civil date (proleptic Gregorian).
        i64 days_from_civil(i64 year, u32 month, u32 day) {
            year -= month <= 2;

            const i64 era = (year >= 0 ? year : year - 399) / 400;
            const u32 yoe = static_cast<u32>(year - era * 400);
            const u32 doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
            const u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

            return era * 146097 + static_cast<i64>(doe) - 719468;
        }
    } // namespace

    u32 hardware_random(u64*, u32) {
        return 0;
    }

    u64 cycle_counter() {
        return mips::cpu::read_count();
    }

    bool wall_clock(u64& stamp) {
        // The PIIX4 RTC is the platform clock and the only strong entropy
        // source on Malta: the CPU has no RNG and the cycle counter is weak
        // material only.  The guard masks interrupts as well, so a CMOS
        // reader in an interrupt context cannot deadlock on the index port.
        interrupt_spinlock_guard guard(cmos_lock);

        for (u32 attempt = 0; attempt < 4; ++attempt) {
            // A read during the once-a-second update can tear: wait for UIP
            // to clear, bounded so a broken RTC cannot hang the boot.
            for (u32 spins = 0; spins < 1'000'000; ++spins) {
                if ((cmos_read(cmos_register_status_a) & 0x80u) == 0)
                    break;
            }

            constexpr u8  time_registers[] = {0x00, 0x02, 0x04, 0x07, 0x08, 0x09};
            constexpr usz register_count   = sizeof time_registers;

            u8 fields[register_count]{};

            for (usz i = 0; i < register_count; ++i) {
                fields[i] = cmos_read(time_registers[i]);
            }

            // A second read that agrees proves no update slipped in between.
            bool stable = true;

            for (usz i = 0; i < register_count; ++i) {
                if (fields[i] != cmos_read(time_registers[i]))
                    stable = false;
            }

            if (!stable)
                continue;

            const u8   status_b = cmos_read(cmos_register_status_b);
            const bool binary   = (status_b & 0x04u) != 0;
            const bool hour_24  = (status_b & 0x02u) != 0;

            const u32 second = rtc_component(fields[0], binary);
            const u32 minute = rtc_component(fields[1], binary);
            const u32 day    = rtc_component(fields[3], binary);
            const u32 month  = rtc_component(fields[4], binary);
            u32       year   = rtc_component(fields[5], binary);
            u32       hour   = 0;

            if (hour_24) {
                hour = rtc_component(fields[2], binary);
            }
            else {
                // In 12-hour mode bit 7 is the PM flag, not a BCD digit.
                const bool afternoon = (fields[2] & 0x80u) != 0;

                hour = rtc_component(static_cast<u8>(fields[2] & 0x7fu), binary);

                if (afternoon && hour != 12)
                    hour += 12;
                else if (!afternoon && hour == 12)
                    hour = 0;
            }

            // A valid century register beats the POSIX window: without it
            // 70-99 would map to 19xx forever.
            const u32 century = rtc_component(cmos_read(cmos_register_century), binary);

            if (century >= 19 && century <= 21)
                year += century * 100;
            else
                year += year < 70 ? 2000 : 1900;

            if (second > 59 || minute > 59 || hour > 23 || day == 0 || month == 0 ||
                month > 12)
                continue;

            // Reject an impossible day instead of letting the calendar
            // arithmetic roll it into the next month.
            constexpr u8 month_days[12] = {31, 28, 31, 30, 31, 30,
                                           31, 31, 30, 31, 30, 31};
            const bool   leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
            u32          last = month_days[month - 1];

            if (month == 2 && leap)
                last = 29;

            if (day > last)
                continue;

            stamp =
                static_cast<u64>(days_from_civil(static_cast<i64>(year), month, day)) *
                    86'400 +
                hour * 3'600 + minute * 60 + second;

            return true;
        }

        return false;
    }

    bool set_wall_clock(u64) {
        // Writing the PIIX4 RTC is not wired yet; clock_settime stays a no-op.
        return false;
    }

#endif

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

#if defined(ASTIA_MIPS_ALLEGREX)
    // ------------------------------------------------------- PCI config
    // No PCI on the PSP: every function reads as absent.
    u32 pci_config_read32(pci_bdf, u16) {
        return 0xffffffffu;
    }

    void pci_config_write32(pci_bdf, u16, u32) {}

    void pci_config_write8(pci_bdf, u16, u8) {}

#else
    // ------------------------------------------------------- PCI config
    // Malta routes PCI configuration through the GT64120 controller: QEMU's
    // bootloader moves its registers to physical 0x1be0_0000 and uses the
    // classic 0xcf8 address / 0xcfc data pair, so the kernel sees them at the
    // KSEG1 addresses below (same as the MIPS64 port).
    namespace {
        constexpr u64 pci_config_address = 0xbbe00cf8ull;
        constexpr u64 pci_config_data    = 0xbbe00cfcull;

        volatile u32& pci_word(u64 address) {
            return *reinterpret_cast<volatile u32*>(address);
        }

        /// The GT64120 config registers are little-endian: on this
        /// big-endian bus the address value must be byte-swapped, and so must
        /// the data value - except for the host bridge itself, which QEMU
        /// (like the hardware) leaves unswapped.
        u32 data_value(pci_bdf bdf, u32 value) {
            if (bdf.bus == 0 && bdf.device == 0)
                return value;

            return __builtin_bswap32(value);
        }

        u32 config_address(pci_bdf bdf, u16 offset) {
            const u32 value = 0x80000000u | (static_cast<u32>(bdf.bus) << 16) |
                              (static_cast<u32>(bdf.device) << 11) |
                              (static_cast<u32>(bdf.function) << 8) | (offset & 0xfcu);

            return ((value & 0x000000ffu) << 24) | ((value & 0x0000ff00u) << 8) |
                   ((value & 0x00ff0000u) >> 8) | ((value & 0xff000000u) >> 24);
        }
    } // namespace

    u32 pci_config_read32(pci_bdf address, u16 offset) {
        if (!address.valid())
            return 0xffffffffu;

        pci_word(pci_config_address) = config_address(address, offset & ~3u);

        return data_value(address, pci_word(pci_config_data));
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        if (!address.valid())
            return;

        pci_word(pci_config_address) = config_address(address, offset & ~3u);
        pci_word(pci_config_data)    = data_value(address, value);
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        const u32 shift = (offset & 3) * 8;
        u32       word  = pci_config_read32(address, offset & ~3u);

        word = (word & ~(0xffu << shift)) | (static_cast<u32>(value) << shift);

        pci_config_write32(address, offset & ~3u, word);
    }

#endif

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
        // One context per live thread.  The daemon image runs init, daemond,
        // sshd, its per-connection session and privsep children, plus the
        // forked service processes; eight slots ran out and made fork()
        // fail with EAGAIN under SSH load.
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
            u64 at;
            u64 t[10]; ///< t0-t9.
        };

        static_assert(sizeof(user_image) <= max_user_context_bytes);
    } // namespace

    extern "C" void astia_mips_context_bootstrap();
    extern "C" void astia_mips_user_fork_bootstrap();

    context* context_create() {
        // The static pool serves early boot, before the heap exists.  Runtime
        // threads (services, forks) come from the heap: a fixed pool runs out
        // as soon as a few processes are alive and makes fork fail with
        // EAGAIN.
        if (mm::heap::ready()) {
            if (context* value = new context{})
                return value;
        }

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

    bool context_prepare_user(context* value, u64 kernel_stack_top, u64 user_stack_top,
                              u64 entry, u64 fs_base) {
        return context_prepare_user_start(value, kernel_stack_top, user_stack_top, entry,
                                          fs_base, 0, 0);
    }

    extern "C" void astia_mips_user_bootstrap();
    extern "C" char __exception_stack_top[];

    bool context_prepare_user_start(context* value, u64 kernel_stack_top,
                                    u64 user_stack_top, u64 entry, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        if (value == nullptr || kernel_stack_top == 0 || user_stack_top == 0 ||
            entry == 0 || (kernel_stack_top & 7u) != 0 || (user_stack_top & 7u) != 0)
            return false;

        *value    = context{};
        value->s0 = static_cast<u32>(entry);
        value->s1 = static_cast<u32>(user_stack_top);
        value->s2 = static_cast<u32>(argument0);
        value->s3 = static_cast<u32>(argument1);
        value->s4 = static_cast<u32>(kernel_stack_top);
        value->s5 = static_cast<u32>(fs_base);
        value->ra = reinterpret_cast<u64>(&astia_mips_user_bootstrap);
        // The heap's KSEG2 alias is not guaranteed to have a TLB entry under
        // the incoming user ASID yet.  Use the always mapped exception stack
        // for the short bootstrap frame; the per-thread stack is still
        // published to the CPU state before eret.
        value->sp = reinterpret_cast<u64>(&__exception_stack_top) - 32;

        static_assert(__builtin_offsetof(context, s0) == 0);
        static_assert(__builtin_offsetof(context, s1) == 4);
        static_assert(__builtin_offsetof(context, s4) == 16);
        static_assert(__builtin_offsetof(context, s5) == 20);

        astia_mips_prepare_snapshot[0] = static_cast<u32>(entry);
        astia_mips_prepare_snapshot[1] = static_cast<u32>(user_stack_top);
        astia_mips_prepare_snapshot[2] = static_cast<u32>(argument0);
        astia_mips_prepare_snapshot[3] = static_cast<u32>(argument1);

#if !defined(ASTIA_MIPS_ALLEGREX)
        astia::plat::mips_malta::malta_console uart =
            astia::plat::mips_malta::malta_console::probe();

        uart.initialize();
        uart.write("MIPS PREP USER entry=0x");
        uart.write_hex(entry, 8);
        uart.write(" user_sp=0x");
        uart.write_hex(user_stack_top, 8);
        uart.write(" kernel_sp=0x");
        uart.write_hex(kernel_stack_top, 8);
        uart.write_line("");
#endif

        return true;
    }

    bool context_prepare_fork(context* value, u64 kernel_stack_top,
                              const user_context* image) {
        // The bootstrap in context.S hand-decodes these u64 slots (it adds
        // the offset of the low word for the target's byte order).  Keep
        // both sides pinned.
        static_assert(__builtin_offsetof(user_image, epc) == 0x48);
        static_assert(__builtin_offsetof(user_image, status) == 0x50);
        static_assert(__builtin_offsetof(user_image, sp) == 0x58);
        static_assert(__builtin_offsetof(user_image, callee) == 0x60);
        static_assert(__builtin_offsetof(user_image, ra) == 0xa8);
        static_assert(__builtin_offsetof(user_image, gp) == 0xb0);
        static_assert(__builtin_offsetof(user_image, at) == 0xc8);
        static_assert(__builtin_offsetof(user_image, t) == 0xd0);
        static_assert(__builtin_offsetof(user_image, t) + 9 * 8 == 0x118);

        if (value == nullptr || kernel_stack_top == 0 || image == nullptr)
            return false;

        const u64 image_bytes = sizeof(user_image);
        const u64 image_base  = (kernel_stack_top - image_bytes) & ~u64{15};

        if (image_base == 0 || image_base >= kernel_stack_top)
            return false;

        // The fork bootstrap on this context restores the image and erets.
        *reinterpret_cast<user_image*>(image_base) =
            *reinterpret_cast<const user_image*>(image->data());

        *value = context{};
        // Keep the bootstrap's kernel sp below the staged image: an exception
        // before it loads the user sp builds its 0x90-byte frame at sp - 0x90,
        // which must not overwrite the image it is about to restore.
        value->sp = static_cast<u32>(image_base);
        value->ra = reinterpret_cast<u64>(&astia_mips_user_fork_bootstrap);
        value->s0 = static_cast<u32>(image_base);

        return true;
    }

    void context_abandon(context* value) {
        if (value == nullptr)
            return;

        // The thread will never resume its trap: drop the depth it would
        // restore on resume, and the running depth this switch is about to
        // park into the abandoned context.
        value->trap_depth     = 0;
        astia_mips_trap_depth = 0;
    }

    void sync_instruction_cache(void* base, usz size) {
        if (base == nullptr || size == 0)
            return;

        // SYNCI (MIPS32r2) writes back and invalidates the data lines and
        // invalidates the matching instruction lines for the range.  The
        // write and the execution both use the KSEG0 alias, so the virtual
        // range is the one the hardware tracks.  Stepping by 16 bytes is
        // conservative for any I-cache line size.
        auto* bytes = static_cast<u8*>(base);

        __asm__ volatile("sync" ::: "memory");

        for (usz offset = 0; offset < size; offset += 16) {
            __asm__ volatile(
                ".set push\n\t.set mips32r2\n\tsynci 0(%0)\n\t.set pop" ::"r"(bytes +
                                                                              offset)
                : "memory");
        }

        __asm__ volatile("sync" ::: "memory");
    }

    void context_destroy(context* value) {
        for (u32 index = 0; index < context_pool_size; ++index) {
            if (&context_pool[index] == value) {
                // Stack-lifetime invariant: a context that may still resume
                // a trap frame must not be destroyed.
                if (value->trap_depth != 0)
                    __builtin_trap();

                context_pool_used[index] = false;
                context_pool[index]      = context{};

                return;
            }
        }

        if (value != nullptr) {
            // Same stack-lifetime invariant as the static pool.
            if (value->trap_depth != 0)
                __builtin_trap();

            delete value;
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

        out      = user_image{};
        out.mode = static_cast<u64>(return_mode::ordinary);
        out.a0   = a0;
        out.a1   = a1;
        out.a2   = a2;
        out.a3   = a3;
        out.arg4 = a4;
        out.arg5 = a5;
        // The child resumes after the syscall, like the parent's advanced
        // EPC.  The image carries no branch-delay bit, and a syscall in a
        // delay slot is not emitted.
        out.epc    = image.raw_.epc + 4;
        out.status = image.raw_.status;
        out.sp     = image.raw_.sp;

        for (u32 index = 0; index < 8; ++index) {
            out.callee[index] = image.raw_.callee[index];
        }

        out.fp   = image.raw_.fp;
        out.ra   = image.raw_.ra;
        out.gp   = image.raw_.gp;
        out.hi   = image.raw_.hi;
        out.lo   = image.raw_.lo;
        out.at   = image.raw_.at;
        out.t[0] = image.raw_.t0;
        out.t[1] = image.raw_.t1;
        out.t[2] = image.raw_.t2;
        out.t[3] = image.raw_.t3;
        out.t[4] = image.raw_.t4;
        out.t[5] = image.raw_.t5;
        out.t[6] = image.raw_.t6;
        out.t[7] = image.raw_.t7;
        out.t[8] = image.raw_.t8;
        out.t[9] = image.raw_.t9;

        return result;
    }

    void context_set_fs_base(context* value, u64 fs_base) {
        if (value != nullptr)
            value->userlocal = static_cast<u32>(fs_base);
    }

    void context_activate_fs_base(const context* value, syscall_return&) {
        if (value == nullptr)
            return;

        // The O32 TLS thread pointer is CP0 UserLocal, a register the trap
        // return does not restore from the frame, so write it live.  The
        // context switch does not clone it yet (the port's TLS TODO), which
        // is why only the current thread's context is valid here.
        mips::cpu::enable_user_local();
        mips::cpu::write_user_local(value->userlocal);
    }

    void syscall_entry_capture(syscall_return& image, const u64* args, u64 epc,
                               u64 status, u64 sp, const u64* callee, u64 fp, u64 ra,
                               u64 gp, u64 at, const u64* temporaries, u64 hi, u64 lo) {
        auto& out = *reinterpret_cast<user_image*>(&image);

        out        = user_image{};
        out.mode   = static_cast<u64>(return_mode::ordinary);
        out.epc    = epc;
        out.status = status;
        out.sp     = sp;
        out.a0     = args[0];
        out.a1     = args[1];
        out.a2     = args[2];
        out.a3     = args[3];
        out.arg4   = args[4];
        out.arg5   = args[5];

        for (u32 index = 0; index < 8; ++index) {
            out.callee[index] = callee[index];
        }

        out.fp = fp;
        out.ra = ra;
        out.gp = gp;
        out.hi = hi;
        out.lo = lo;
        out.at = at;

        for (u32 index = 0; index < 10; ++index) {
            out.t[index] = temporaries[index];
        }
    }

    void syscall_entry_return(syscall_return& image, u64* args, u64& epc, u64& status,
                              u64& sp, u64* callee, u64& fp, u64& ra, u64& gp, u64& at,
                              u64* temporaries, u64& hi, u64& lo, i64 result) {
        auto& in = *reinterpret_cast<user_image*>(&image);

        args[0] = static_cast<u64>(result);
        args[1] = in.a0;
        args[2] = in.a1;
        args[3] = in.a2;
        args[4] = in.a3;
        epc     = in.epc;
        status  = in.status;
        sp      = in.sp;

        for (u32 index = 0; index < 8; ++index) {
            callee[index] = in.callee[index];
        }

        fp = in.fp;
        ra = in.ra;
        gp = in.gp;
        hi = in.hi;
        lo = in.lo;
        at = in.at;

        for (u32 index = 0; index < 10; ++index) {
            temporaries[index] = in.t[index];
        }
    }
} // namespace astia::arch

extern "C" void astia_mips_user_entry_prepare(const astia::u32* frame) {
    if (frame == nullptr)
        return;

    const astia::u32 entry            = frame[0];
    const astia::u32 user_stack_top   = frame[1];
    const astia::u32 kernel_stack_top = frame[4];
    const astia::u32 user_local       = frame[5];

    astia::arch::cpu::set_kernel_stack(kernel_stack_top);
    astia::arch::mips::cpu::enable_user_local();
    astia::arch::mips::cpu::write_user_local(user_local);

#if defined(ASTIA_MIPS_ALLEGREX)
    (void) entry;
    (void) user_stack_top;

    astia::arch::mips::nommu_user_exit();
#else
    astia::plat::mips_malta::malta_console uart =
        astia::plat::mips_malta::malta_console::probe();

    uart.initialize();
    uart.write("MIPS USER FRAME");

    for (astia::u32 index = 0; index < 8; ++index) {
        uart.write(" w");
        uart.write_hex(index, 1);
        uart.write("=0x");
        uart.write_hex(frame[index], 8);
    }

    uart.write(" user_sp=0x");
    uart.write_hex(user_stack_top, 8);
    uart.write(" kernel_sp=0x");
    uart.write_hex(kernel_stack_top, 8);
    uart.write_line("");
    uart.write("MIPS USER ENTRY OK epc=0x");
    uart.write_hex(entry, 8);
    uart.write(" status=0x");
    uart.write_hex(astia::arch::mips::cpu::read_status(), 8);
    uart.write_line("");
#endif
}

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
