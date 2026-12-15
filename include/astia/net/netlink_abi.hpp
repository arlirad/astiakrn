#pragma once

#include <astia/api/aio.h>
#include <astia/api/netlink.h>
#include <astia/common.hpp>
#include <astia/net/address.hpp>

namespace astia::net {
    /// Decode the subscription mask from a netlink bind address.
    ///
    /// AF_NETLINK carries an `astia_sockaddr_nl` in `data` with
    /// `len == sizeof(astia_sockaddr_nl)`; `nl_groups` is the mask of event
    /// groups the socket wants.  An address with `len == 0` subscribes to
    /// nothing - that is the address send()/connect() use, where only the
    /// family is meaningful.  False for a foreign family or a malformed
    /// address.
    inline bool netlink_groups(const astia_sockaddr& address, u32& groups) {
        groups = 0;

        if (address.family != static_cast<u32>(address_family::netlink))
            return false;

        if (address.len == 0)
            return true;

        if (address.len < sizeof(astia_sockaddr_nl) || address.len > sizeof(address.data))
            return false;

        astia_sockaddr_nl value{};

        __builtin_memcpy(&value, address.data, sizeof value);

        if (value.nl_family != static_cast<unsigned short>(address_family::netlink))
            return false;

        groups = value.nl_groups;

        return true;
    }
} // namespace astia::net
