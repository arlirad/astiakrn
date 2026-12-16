#pragma once

#include <astia/api/aio.h>
#include <astia/api/netlink.h>
#include <astia/common.hpp>
#include <astia/net/address.hpp>

#include <stddef.h>

namespace astia::net {
    /// Decode the subscription mask from a netlink bind address.
    ///
    /// Like every address family, AF_NETLINK carries its `sockaddr_nl`
    /// payload without the two family bytes: `data` starts at `nl_pad` and
    /// `len == sizeof(astia_sockaddr_nl)`.  `nl_groups` is the mask of event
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

        if (address.len < sizeof(astia_sockaddr_nl) ||
            address.len > sizeof(address.data) + 2)
            return false;

        constexpr usz groups_offset = offsetof(astia_sockaddr_nl, nl_groups) - 2;

        __builtin_memcpy(&groups, address.data + groups_offset, sizeof groups);

        return true;
    }
} // namespace astia::net
