#include "platform.hpp"

#include <astia/dev/uart_platform.hpp>

#include "board.hpp"

// ppce500 platform hooks for the generic 16550 tty driver.
//
// The e500 has no x86 port space, so the driver's pio_bus is backed by MMIO at
// the UART's effective address.  The u16 "port" tokens the driver passes are
// 0x3f8 + register offset (see astia::dev::uart16550_base); the callbacks
// translate them to byte offsets in the mapped NS16550 window.
namespace astia::plat::ppc_e500 {
    namespace {
        u64 console_base = ccsr_effective_base + uart_offset;

        u32 register_offset(u16 port) {
            return port >= astia::dev::uart16550_base
                       ? static_cast<u32>(port - astia::dev::uart16550_base)
                       : 0;
        }

        volatile u8* register_pointer(u16 port) {
            return reinterpret_cast<volatile u8*>(console_base + register_offset(port));
        }

        u8 mmio_read8(void*, u16 port) {
            return *register_pointer(port);
        }

        u16 mmio_read16(void*, u16 port) {
            // The 16550 has byte-wide registers; combine two big-endian bytes
            // for callers that ask for a wider access.
            const volatile u8* low = register_pointer(port);

            return static_cast<u16>((low[0] << 8) | low[1]);
        }

        u32 mmio_read32(void*, u16 port) {
            const volatile u8* low = register_pointer(port);

            return (static_cast<u32>(low[0]) << 24) | (static_cast<u32>(low[1]) << 16) |
                   (static_cast<u32>(low[2]) << 8) | static_cast<u32>(low[3]);
        }

        void mmio_write8(void*, u16 port, u8 value) {
            *register_pointer(port) = value;
        }

        void mmio_write16(void*, u16 port, u16 value) {
            volatile u8* low = register_pointer(port);

            low[0] = static_cast<u8>(value >> 8);
            low[1] = static_cast<u8>(value);
        }

        void mmio_write32(void*, u16 port, u32 value) {
            volatile u8* low = register_pointer(port);

            low[0] = static_cast<u8>(value >> 24);
            low[1] = static_cast<u8>(value >> 16);
            low[2] = static_cast<u8>(value >> 8);
            low[3] = static_cast<u8>(value);
        }
    } // namespace

    void set_console_base(u64 base) {
        console_base = base;
    }
} // namespace astia::plat::ppc_e500

namespace astia::dev {
    // The NS16550 is a memory-mapped device here; the IRQ line stays invalid
    // until the e500 MPIC router lands, so the ring/IRQ half reports itself
    // unavailable instead of claiming a line.
    constinit pio_bus  uart16550_platform_pio{nullptr,
                                             astia::plat::ppc_e500::mmio_read8,
                                             astia::plat::ppc_e500::mmio_read16,
                                             astia::plat::ppc_e500::mmio_read32,
                                             astia::plat::ppc_e500::mmio_write8,
                                             astia::plat::ppc_e500::mmio_write16,
                                             astia::plat::ppc_e500::mmio_write32};
    constinit irq_line uart16550_platform_irq{};
} // namespace astia::dev
