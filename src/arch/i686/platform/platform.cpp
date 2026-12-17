#include <astia/arch/entropy.hpp>
#include <astia/arch/platform.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/dev/uart_platform.hpp>

#include "io.hpp"
#include "pic.hpp"

// Platform facts for the i686 PC port: machine identity, the single boot
// CPU of M1, the debug-exit device, the UART's port/IRQ plumbing and the
// optional entropy hooks.  Mirrors the x86_64 platform layer with 32-bit
// register widths.

namespace {
    using namespace astia;
    using namespace astia::arch::i686;

    constexpr u16  cmos_index_port        = 0x70;
    constexpr u16  cmos_data_port         = 0x71;
    constexpr u8   cmos_register_status_a = 0x0A;
    constexpr u8   cmos_register_status_b = 0x0B;
    core::spinlock cmos_lock;

    u8 cmos_read(u8 index) {
        outb(cmos_index_port, index);

        return inb(cmos_data_port);
    }

    /// BCD or binary RTC field, per status register B bit 2.
    u32 rtc_component(u8 value, bool binary) {
        return binary ? value : static_cast<u32>((value & 0x0Fu) + (value >> 4) * 10);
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

    u8 pio_read8(void*, u16 port) {
        return inb(port);
    }

    u16 pio_read16(void*, u16 port) {
        return inw(port);
    }

    u32 pio_read32(void*, u16 port) {
        return inl(port);
    }

    void pio_write8(void*, u16 port, u8 value) {
        outb(port, value);
    }

    void pio_write16(void*, u16 port, u16 value) {
        outw(port, value);
    }

    void pio_write32(void*, u16 port, u32 value) {
        outl(port, value);
    }

    constexpr u8 com1_irq = 4; // legacy COM1 line on the master PIC

    bool uart_irq_claim(void*, astia::dev::irq_handler handler) {
        return astia::arch::register_irq_handler(com1_irq, handler);
    }

    bool uart_irq_unmask(void*) {
        astia::arch::i686::pic::unmask(com1_irq);

        return true;
    }
} // namespace

namespace astia::dev {
    constinit pio_bus uart16550_platform_pio{
        nullptr, pio_read8, pio_read16, pio_read32, pio_write8, pio_write16, pio_write32};

    constinit irq_line uart16550_platform_irq{nullptr, uart_irq_claim, uart_irq_unmask};
} // namespace astia::dev

namespace astia::arch {
    const char* machine_name() {
        return "pc-i686";
    }

    bool init_scheduler() {
        return true;
    }

    namespace platform {
        u32 online_cpu_count() {
            return 1;
        }

        void debug_exit(u32 status) {
            // QEMU isa-debug-exit sits at this I/O port by default.  Writing
            // it is a no-op when the device is not attached.
            constexpr u16 port = 0x501;

            for (u32 attempt = 0; attempt < 8; ++attempt) {
                i686::outb(port, static_cast<u8>(status));
            }
        }
    } // namespace platform

    u32 hardware_random(u64* words, u32 capacity) {
        // No architectural RNG on i686; QEMU's qemu32 CPU has none either.
        (void) words;
        (void) capacity;

        return 0;
    }

    u64 cycle_counter() {
        u32 low  = 0;
        u32 high = 0;

        asm volatile("rdtsc" : "=a"(low), "=d"(high));

        return (static_cast<u64>(high) << 32) | low;
    }

    bool wall_clock(u64& stamp) {
        // The CMOS RTC is the platform clock: strong entropy for the pool
        // (there is no architectural RNG on i686).  Serialise port access:
        // the index port is shared state.
        core::spinlock_guard guard(cmos_lock);

        for (u32 attempt = 0; attempt < 4; ++attempt) {
            // A read during the once-a-second update can tear: wait for UIP
            // (register A bit 7) to clear, bounded so a broken RTC cannot
            // hang.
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
                // In 12-hour mode bit 7 is the PM flag - it is not part of
                // the BCD digits and must be taken before the conversion.
                const bool afternoon = (fields[2] & 0x80u) != 0;

                hour = rtc_component(static_cast<u8>(fields[2] & 0x7Fu), binary);

                if (afternoon && hour != 12)
                    hour += 12;
                else if (!afternoon && hour == 12)
                    hour = 0;
            }

            // Two-digit year with no century register: the POSIX window.
            year += year < 70 ? 2000 : 1900;

            if (second > 59 || minute > 59 || hour > 23 || day == 0 || day > 31 ||
                month == 0 || month > 12)
                continue;

            stamp =
                static_cast<u64>(days_from_civil(static_cast<i64>(year), month, day)) *
                    86'400 +
                hour * 3'600 + minute * 60 + second;

            return true;
        }

        return false;
    }

    bool set_wall_clock(u64 stamp) {
        (void) stamp;

        return false;
    }
} // namespace astia::arch
