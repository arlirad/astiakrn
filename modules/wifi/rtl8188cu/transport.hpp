#pragma once

#include <astia/common.hpp>
#include <astia/hw/usb.hpp>
#include <astia/mm/dma_buffer.hpp>

namespace astia::rtl8188cu {
    /// Register-file access the bring-up code needs.  The USB implementation
    /// below carries it over the Realtek vendor request; host tests use a
    /// recording fake instead.
    class register_io {
        public:
        virtual ~register_io() = default;

        /// Bytes are wire order (little-endian on this chip).
        virtual bool read(u32 address, void* data, usz length)        = 0;
        virtual bool write(u32 address, const void* data, usz length) = 0;
    };

    /// Millisecond waits the firmware handshake needs.  Abstract so the
    /// download sequence runs in host tests without a timer.
    class delay {
        public:
        virtual ~delay() = default;

        virtual void microseconds(u32 value) = 0;
        virtual void milliseconds(u32 value) = 0;
    };

    inline bool read8(register_io& io, u32 address, u8& value) {
        value = 0;

        return io.read(address, &value, sizeof value);
    }

    inline bool read16(register_io& io, u32 address, u16& value) {
        value = 0;

        return io.read(address, &value, sizeof value);
    }

    inline bool read32(register_io& io, u32 address, u32& value) {
        value = 0;

        return io.read(address, &value, sizeof value);
    }

    inline bool write8(register_io& io, u32 address, u8 value) {
        return io.write(address, &value, sizeof value);
    }

    inline bool write16(register_io& io, u32 address, u16 value) {
        return io.write(address, &value, sizeof value);
    }

    inline bool write32(register_io& io, u32 address, u32 value) {
        return io.write(address, &value, sizeof value);
    }

    /// The vendor control request: request 0x05, wValue = register address,
    /// wIndex 0, payload = register value.  Every transfer stages through a
    /// DMA buffer because the host controller DMAs to the pointer it gets.
    class usb_register_io final : public register_io {
        public:
        usb_register_io() = default;

        bool open(astia::hw::usb_function_host& host);
        void close();

        bool read(u32 address, void* data, usz length) override;
        bool write(u32 address, const void* data, usz length) override;

        private:
        astia::hw::usb_function_host* _host = nullptr;
        astia::mm::dma_buffer         _staging{};
    };
} // namespace astia::rtl8188cu
