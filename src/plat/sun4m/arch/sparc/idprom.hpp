#pragma once

#include <astia/common.hpp>

// Sun IDPROM header, the last 16 bytes of the NVRAM timekeeper.
//
// sun4m has no device tree to ask for a MAC address, and the Lance has no
// address PROM of its own: the board identity lives in the M48T08 NVRAM as
// the IDPROM structure below (QEMU builds it from the NIC's MAC in
// hw/nvram/sun_nvram.c; on real hardware OpenBOOT writes it).  The parser is
// pure so the host test can cover the checksum and address sanity rules
// without an emulated NVRAM.
namespace astia::plat::sparc_sun4m::idprom {
    inline constexpr u32 offset = 0x1fd8;
    inline constexpr u32 length = 16;

    inline constexpr u8 type_sun = 1;

    /// XOR of the first 15 bytes, compared with the stored 16th.
    inline u8 checksum(const u8* raw) {
        u8 value = 0;

        for (u32 index = 0; index + 1 < length; ++index) {
            value ^= raw[index];
        }

        return value;
    }

    /// Extract the Ethernet address from the raw IDPROM bytes.  Fails unless
    /// the header is a Sun IDPROM with a matching checksum and the stored
    /// address is a usable unicast address (not all-zero, all-ones or
    /// multicast).
    inline bool parse_mac(const u8* raw, u8 (&mac)[6]) {
        if (raw == nullptr || raw[0] != type_sun || checksum(raw) != raw[length - 1])
            return false;

        bool any    = false;
        bool all_ff = true;

        for (u32 index = 0; index < 6; ++index) {
            mac[index] = raw[2 + index];

            any    = any || mac[index] != 0;
            all_ff = all_ff && mac[index] == 0xff;
        }

        if (!any || all_ff || (mac[0] & 0x01) != 0)
            return false;

        return true;
    }
} // namespace astia::plat::sparc_sun4m::idprom
