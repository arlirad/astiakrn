#include <astia/arch/x86/pit.hpp>

#include <astia/arch/x86/io.hpp>

// PIT channel 0 only (IRQ0).  Mode 3 runs a free-running square wave - the
// tick interrupt; mode 0 counts one span down to 0 and stops - the
// calibration yardstick, pollable without any interrupt delivery.

namespace astia::arch::x86::pit {
    namespace {
        constexpr u16 ch0_data = 0x40;
        constexpr u16 mode_cmd = 0x43;

        // 8254 channel 0 command bytes: lo/hi divisor writes, then mode.
        constexpr u8 command_square_wave = 0x36; // mode 3
        constexpr u8 command_one_shot    = 0x30; // mode 0
        constexpr u8 command_latch_count = 0x00;

        /// Write a 16-bit divisor to channel 0 (lo/hi access mode set by the
        /// preceding mode_cmd).
        void write_divisor(u16 divisor) {
            outb(ch0_data, static_cast<u8>(divisor & 0xff));
            outb(ch0_data, static_cast<u8>(divisor >> 8));
        }
    } // namespace

    void start(u32 hz) {
        const u32 divisor = hz == 0 ? 0 : input_hz / hz;

        outb(mode_cmd, command_square_wave); // ch0, lo/hi, mode 3 (square wave)
        write_divisor(static_cast<u16>(divisor));
    }

    void start_one_shot(u32 counts) {
        outb(mode_cmd, command_one_shot); // ch0, lo/hi, mode 0 (one-shot)
        write_divisor(static_cast<u16>(counts));
    }

    u32 read_count() {
        outb(mode_cmd, command_latch_count); // latch ch0

        const u8 lo = inb(ch0_data);
        const u8 hi = inb(ch0_data);

        return static_cast<u32>(lo | (hi << 8));
    }
} // namespace astia::arch::x86::pit
