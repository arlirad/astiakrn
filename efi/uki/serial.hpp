#pragma once

// COM1 output for the UKI stub.  A serial reader sees the stub's diagnostics
// even when the firmware console is a GOP framebuffer, which keeps the boot
// test independent of the firmware console configuration.

namespace astia::uki {
    void serial_init();
    void serial_write(const char* text);
    void serial_write_hex(unsigned long long value);
    void serial_write_dec(unsigned long long value);
} // namespace astia::uki
