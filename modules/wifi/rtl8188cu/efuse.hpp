#pragma once

#include <astia/common.hpp>

#include "transport.hpp"

namespace astia::rtl8188cu {
    /// Identity fields the driver needs from the one-time-programmable EFUSE,
    /// decoded like rtl92cu's adapter-info read.
    struct efuse_info {
        bool autoload_failed  = true;
        u16  vendor_id        = 0;
        u16  device_id        = 0;
        u16  subsystem_vendor = 0;
        u16  subsystem_device = 0;
        u8   mac[6]{};
        u8   channel_plan = 0;
        u16  version      = 0;
        u8   customer_id  = 0;
    };

    /// Size of the logical EFUSE map the RTL8192C exposes.
    inline constexpr usz efuse_map_bytes = 128;

    /// Read the logical map through the vendor PG-header walk, then decode
    /// the identity fields.  Leaves `autoload_failed` set when the chip's
    /// autoload did not finish or the map carries no valid EEPROM id.
    bool read_efuse_info(register_io& io, delay& wait, efuse_info& out);

    /// Raw logical map, for the TX-power slice and tests.
    bool read_efuse_map(register_io& io, delay& wait, u8* map, usz length);

    /// Whether a MAC address from EFUSE is usable (not all-zero/one, not
    /// multicast).
    bool valid_mac(const u8 mac[6]);
} // namespace astia::rtl8188cu
