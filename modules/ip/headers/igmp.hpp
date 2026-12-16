#pragma once

#include <astia/core/endian.hpp>
#include <astia/net/checksum.hpp>
#include <astia/net/header.hpp>

#include "../types/address.hpp"

namespace astia::ip {
    /// IGMP message type (RFC 1112, 2236, 3376).
    enum class igmp_type : u8 {
        membership_query     = 0x11,
        v1_membership_report = 0x12,
        v2_membership_report = 0x16,
        leave_group          = 0x17,
        v3_membership_report = 0x22,
    };

    /// IGMP message: the 8-byte common header every version shares.
    struct igmp_header final : net::header {
        core::be<igmp_type>    type{};
        u8                     max_response{};
        net::internet_checksum checksum_value{};
        ipv4_address           group{};
    };

    static_assert(sizeof(igmp_header) == 8);
} // namespace astia::ip
