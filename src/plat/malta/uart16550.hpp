#pragma once

#include <astia/common.hpp>

namespace astia::plat::malta {
    /// 16550-compatible UART on the Malta FPGA.
    ///
    /// QEMU models the register file with regshift 3 (8-byte stride) and
    /// DEVICE_NATIVE_ENDIAN.  This port is big-endian, and only the low byte
    /// lane of a 32-bit store reaches the device, so every access is a 32-bit
    /// native word with the character in the low byte.  Byte stores at offset
    /// zero transmit NUL on this machine.
    class uart16550 final {
        public:
        explicit constexpr uart16550(u64 base) : base_(base) {}

        /// 8N1, FIFO enabled, interrupts masked.  There is no baud divisor to
        /// program: QEMU's model ignores the baud rate.
        void initialize() const;

        void write(const char* text) const;
        void write_line(const char* text) const;
        void write_hex(u64 value, u32 digits) const;

        private:
        void write_char(char value) const;

        [[nodiscard]] u32 read_register(u32 index) const;
        void write_register(u32 index, u32 value) const;

        u64 base_;
    };
} // namespace astia::plat::malta
