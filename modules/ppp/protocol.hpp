#pragma once

#include <astia/common.hpp>

namespace astia::ppp {
    /// PPP protocol field values (RFC 1661, 1332, 1994).
    inline constexpr u16 protocol_ipv4 = 0x0021;
    inline constexpr u16 protocol_ipv6 = 0x0057;
    inline constexpr u16 protocol_lcp  = 0xc021;
    inline constexpr u16 protocol_pap  = 0xc023;
    inline constexpr u16 protocol_chap = 0xc223;
    inline constexpr u16 protocol_ipcp = 0x8021;

    /// True for the link control protocols (LCP, NCP, authentication),
    /// which the PPP control machine handles instead of the network
    /// registry.
    inline constexpr bool control_protocol(u16 protocol) {
        return (protocol & 0xc000) == 0xc000 || (protocol & 0x8000) == 0x8000;
    }
} // namespace astia::ppp
