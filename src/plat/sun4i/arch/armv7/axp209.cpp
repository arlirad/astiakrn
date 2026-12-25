#include "axp209.hpp"

#include "board.hpp"
#include "sun4i_ccu.hpp"

// The AXP209 sits on TWI0: PB0 is SCL, PB1 is SDA (vendor script.fex
// [twi0_para]).  There is no I2C controller driver yet, so the bus is
// bit-banged with open-drain emulation: drive low as an output, release high
// as an input (the board has the I2C pull-ups).
namespace astia::plat::sun4i::axp209 {
    namespace {
        constexpr u32 pio_bank_stride = 0x24;
        constexpr u32 pio_cfg_offset  = 0x00;
        constexpr u32 pio_data_offset = 0x10;
        constexpr u32 pio_bank_b      = 1;

        constexpr u32 scl_pin = 0;
        constexpr u32 sda_pin = 1;

        constexpr u32 axp_address = 0x34;

        // Half an I2C bit at 100 kHz on a ~1 GHz Cortex-A8.  Only the order
        // of magnitude matters; the AXP tolerates a slow bus.
        constexpr u32 half_period = 800;

        volatile u32* bank(u32 offset) {
            return reinterpret_cast<volatile u32*>(pio_base +
                                                   pio_bank_b * pio_bank_stride +
                                                   offset);
        }

        volatile u32* cfg(u32 pin) {
            return bank(pio_cfg_offset) + pin / 8;
        }

        volatile u32* data() {
            return bank(pio_data_offset);
        }

        void mux(u32 pin, u32 function) {
            volatile u32* const reg   = cfg(pin);
            const u32           shift = (pin & 7u) * 4u;

            *reg = (*reg & ~(0xfu << shift)) | (function << shift);
        }

        void delay() {
            for (volatile u32 index = 0; index < half_period; index = index + 1) {
            }
        }

        void release(u32 pin) {
            mux(pin, 0); // input, pulled up externally
        }

        void drive_low(u32 pin) {
            *data() &= ~(1u << pin);
            mux(pin, 1); // output, low
        }

        bool level(u32 pin) {
            return (*data() & (1u << pin)) != 0;
        }

        void scl(bool high) {
            if (high)
                release(scl_pin);
            else
                drive_low(scl_pin);
        }

        void sda(bool high) {
            if (high)
                release(sda_pin);
            else
                drive_low(sda_pin);
        }

        void start_condition() {
            sda(true);
            scl(true);
            delay();
            sda(false);
            delay();
            scl(false);
            delay();
        }

        void stop_condition() {
            sda(false);
            delay();
            scl(true);
            delay();
            sda(true);
            delay();
        }

        bool write_byte(u8 value) {
            for (u32 bit = 0; bit < 8; ++bit) {
                scl(false);
                sda(((value >> (7u - bit)) & 1u) != 0);
                delay();
                scl(true);
                delay();
            }

            // Acknowledge: release SDA and clock the slave's answer.
            scl(false);
            sda(true);
            delay();
            scl(true);
            delay();

            const bool acknowledged = !level(sda_pin);

            scl(false);
            delay();

            return acknowledged;
        }

        u8 read_byte(bool acknowledge) {
            u8 value = 0;

            sda(true);

            for (u32 bit = 0; bit < 8; ++bit) {
                scl(false);
                delay();
                scl(true);
                delay();
                value = static_cast<u8>((value << 1) | (level(sda_pin) ? 1u : 0u));
            }

            scl(false);
            sda(!acknowledge);
            delay();
            scl(true);
            delay();
            scl(false);
            sda(true);
            delay();

            return value;
        }

        bool write_register(u8 reg, u8 value) {
            start_condition();

            const bool ok = write_byte(static_cast<u8>(axp_address << 1)) &&
                            write_byte(reg) && write_byte(value);

            stop_condition();

            return ok;
        }

        bool read_register(u8 reg, u8& value) {
            start_condition();

            if (!write_byte(static_cast<u8>(axp_address << 1)) || !write_byte(reg)) {
                stop_condition();

                return false;
            }

            start_condition();

            if (!write_byte(static_cast<u8>((axp_address << 1) | 1u))) {
                stop_condition();

                return false;
            }

            value = read_byte(false);
            stop_condition();

            return true;
        }
    } // namespace

    state probe() {
        ccu::enable_pio();

        sda(true);
        scl(true);
        delay();

        state result{};

        if (!read_register(0x03, result.chip_id))
            return result;

        // An all-zero/all-ones read is an unpopulated bus, not an AXP209
        // (whose chip ID is 0x41).
        if (result.chip_id == 0 || result.chip_id == 0xff)
            return result;

        result.valid = true;

        (void) read_register(0x00, result.power_status);
        (void) read_register(0x12, result.output_control);
        (void) read_register(0x28, result.ldo2);
        (void) read_register(0x29, result.ldo3);
        (void) read_register(0x2a, result.ldo4);

        for (u32 index = 0; index < 6; ++index)
            (void) read_register(static_cast<u8>(0x90 + index), result.gpio[index]);

        return result;
    }

    bool set_output(u8 mask, bool enabled) {
        ccu::enable_pio();

        u8 value = 0;

        if (!read_register(0x12, value))
            return false;

        const u8 wanted = enabled ? static_cast<u8>(value | mask)
                                  : static_cast<u8>(value & ~mask);

        if (wanted != value && !write_register(0x12, wanted))
            return false;

        u8 readback = 0;

        if (!read_register(0x12, readback))
            return false;

        return (readback & mask) == (enabled ? mask : 0);
    }
} // namespace astia::plat::sun4i::axp209
