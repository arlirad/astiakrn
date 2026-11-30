#pragma once

#include <astia/common.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/net/address.hpp>
#include <astia/net/link.hpp>

namespace astia::net {
    /// Address-family policy supplied by the module that owns the family.
    ///
    /// The kernel routes addresses generically: it only asks for the width,
    /// the protocol that carries the family, and the meaning of the all-ones
    /// and all-zero forms.  IPv4 lives in `ip::inet_address_helper`, IPv6 (when
    /// it lands) in its own module; the core names no family.
    class address_helper {
        public:
        virtual ~address_helper() = default;

        virtual address_family family() const = 0;

        virtual protocol_id protocol() const = 0;

        /// Address width in bytes.
        virtual u8 width() const = 0;

        /// 255.255.255.255 for IPv4; false for families without a broadcast.
        virtual bool is_limited_broadcast(const address& value) const = 0;

        /// 0.0.0.0 / :: — the wildcard a client uses before it owns an address.
        virtual bool is_unspecified(const address& value) const = 0;

        /// The all-zero address itself, for paths that must emit it.
        virtual address wildcard() const = 0;
    };

    /// Publish a helper.  Load-time only: a duplicate or malformed entry is
    /// refused instead of replacing the live one.
    bool register_address_helper(address_helper& value);

    void unregister_address_helper(address_helper& value);

    /// Pins the helper for `family` for the caller's lifetime.
    mm::shptr<address_helper> address_helper_for(address_family family);

    /// Reverse lookup, for layers that map a protocol id back to its ABI
    /// family (netlink, ioctl).
    mm::shptr<address_helper> address_helper_for_protocol(protocol_id protocol);

    /// Delegates to the helper of `value.family`; false when none is loaded.
    bool is_limited_broadcast(const address& value);

    bool is_unspecified(const address& value);
} // namespace astia::net
