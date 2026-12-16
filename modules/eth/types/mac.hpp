#pragma once

#include <astia/common.hpp>
#include <astia/net/address.hpp>

namespace astia::eth {
    /// 48-bit Ethernet hardware address.
    struct mac {
        static constexpr u32 size = 6;

        u8 bytes[size]{};

        constexpr bool operator==(const mac& other) const {
            for (u32 i = 0; i < size; ++i) {
                if (bytes[i] != other.bytes[i])
                    return false;
            }

            return true;
        }

        constexpr bool operator!=(const mac& other) const {
            return !(*this == other);
        }

        /// Group bit of the first octet: multicast and broadcast frames.
        constexpr bool multicast() const {
            return (bytes[0] & 0x01) != 0;
        }

        constexpr bool broadcast() const {
            for (u32 i = 0; i < size; ++i) {
                if (bytes[i] != 0xff)
                    return false;
            }

            return true;
        }

        /// Ethernet group address for an IPv4 multicast group: the
        /// 01:00:5e prefix and the low 23 bits of the address (RFC 1112).
        static constexpr mac multicast(u32 group) {
            mac result{};

            result.bytes[0] = 0x01;
            result.bytes[1] = 0x00;
            result.bytes[2] = 0x5e;
            result.bytes[3] = static_cast<u8>((group >> 16) & 0x7f);
            result.bytes[4] = static_cast<u8>((group >> 8) & 0xff);
            result.bytes[5] = static_cast<u8>(group & 0xff);

            return result;
        }

        static constexpr mac broadcast_address() {
            mac result{};

            for (u32 i = 0; i < size; ++i) {
                result.bytes[i] = 0xff;
            }

            return result;
        }

        static constexpr mac from(const u8* value) {
            mac result{};

            if (value == nullptr)
                return result;

            for (u32 i = 0; i < size; ++i) {
                result.bytes[i] = value[i];
            }

            return result;
        }

        constexpr net::address to_link_address() const {
            return net::address::from_packet(bytes, size);
        }

        static constexpr mac from_link_address(const net::address& value) {
            if (value.family != net::address_family::packet || value.length != size)
                return {};

            return from(value.bytes);
        }
    };

    static_assert(sizeof(mac) == 6);
} // namespace astia::eth
