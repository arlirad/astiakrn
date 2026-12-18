#include <astia/arch/io.hpp>

// SPARC V8 has no separate port address space: every device is memory
// mapped.  The generic pio interface still exists for the shared drivers, so
// the port answers with the honest absent-bus values: reads see all ones (no
// device) and writes are dropped.
namespace astia::arch {
    u8 pio::read8(u16 port) {
        (void) port;

        return 0xff;
    }

    u16 pio::read16(u16 port) {
        (void) port;

        return 0xffff;
    }

    u32 pio::read32(u16 port) {
        (void) port;

        return 0xffffffffu;
    }

    void pio::write8(u16 port, u8 value) {
        (void) port;
        (void) value;
    }

    void pio::write16(u16 port, u16 value) {
        (void) port;
        (void) value;
    }

    void pio::write32(u16 port, u32 value) {
        (void) port;
        (void) value;
    }
} // namespace astia::arch
