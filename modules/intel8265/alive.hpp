#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::intel8265 {
    /*
     * UCODE_ALIVE_NTFY payload (fw/api/alive.h, UCODE_ALIVE_NTFY_API_S_VER_3):
     *
     *   status(2) flags(2)
     *   lmac: ucode_major(4) ucode_minor(4) subtype/type/mac/opt(4)
     *         timestamp(4) dbg_ptrs(8 * 4)
     *   umac: umac_major(4) umac_minor(4) dbg_ptrs(2 * 4)
     */
    struct alive_data {
        u16 status            = 0;
        u16 flags             = 0;
        u32 lmac_major        = 0;
        u32 lmac_minor        = 0;
        u32 error_event_table = 0;
        u32 log_event_table   = 0;
        u32 scd_base          = 0;
    };

    inline constexpr u16 alive_status_ok = 0xcafe;

    /// Parse one ALIVE notification payload.  False when it is too short.
    bool parse_alive(span<const u8> payload, alive_data& out);
} // namespace astia::intel8265
