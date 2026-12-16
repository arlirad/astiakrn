#pragma once

#include <astia/common.hpp>

// PAPR hypervisor calls used by the pseries bring-up stage.  QEMU pseries
// implements them directly; SLOF's system-call vector forwards `sc 1` while
// the firmware vectors are still installed.
namespace astia::plat::pseries {
    constexpr u64 h_success   = 0;
    constexpr u64 h_parameter = static_cast<u64>(-4);

    constexpr u64 h_put_term_char = 0x58;
    constexpr u64 h_get_term_char = 0x54;
    constexpr u64 h_xirr          = 0x74;
    constexpr u64 h_cppr          = 0x68;
    constexpr u64 h_eoi           = 0x64;
    constexpr u64 h_ipi           = 0x6c;

    /// H_PUT_TERM_CHAR: write up to 16 bytes to the PAPR virtual terminal.
    u64 put_term_char(u64 termno, const char* data, u64 count);
} // namespace astia::plat::pseries
