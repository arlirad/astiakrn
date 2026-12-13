#pragma once

#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/task.hpp>
#include <astia/net.hpp>
#include <astia/net/address.hpp>
#include <astia/net/hardware.hpp>
#include <astia/net/types.hpp>
#include <astia/span.hpp>

namespace astia::net {
    /// Canonical protocol identifiers.  The same value is used wherever a
    /// protocol appears (L2 EtherType/LLC/PPP key, IPv4/IPv6 next-header, ...),
    /// so a stack registers once and receives that protocol from any layer
    /// that dispatches it (including IPv4-in-IPv4 recursion).
    enum class protocol_id : u16 {
        none = 0,
        arp,
        rarp,
        ipv4,
        ipv6,
        ppp,
        pppoe_discovery,
        pppoe_session,
        vlan,
        qinq,
        mpls,
        lldp,
        eapol,
        ipx,
        appletalk,
        decnet,
        wake_on_lan,
        aarp,
        snmp,
        flow_control,
        slow_protocols,
        cobranet,
        mpls_multicast,
        profinet,
        hyperscsi,
        aoe,
        ethercat,
        powerlink,
        goose,
        gse,
        sv,
        sercos,
        homeplug,
        mrp,
        macsec,
        pbb,
        ptp,
        ncsi,
        prp,
        cfm,
        fcoe,
        fcoe_init,
        roce,
        ttethernet,
        hsr,
        loopback,
        avtp,
        trill,
        l2_is_is,
        hopopt,
        icmp,
        igmp,
        tcp,
        udp,
        dccp,
        gre,
        esp,
        ah,
        icmpv6,
        sctp,
        unknown = 0xffff,
    };

    class link;

    /// Stable handle for a live link.  A handle is captured from a link while
    /// it is attached and re-resolved through the link registry at use time,
    /// so state that outlives a device never dereferences the old object.
    /// Zero is the invalid handle.
    using link_identity = u64;

    inline constexpr link_identity no_link_identity = 0;

    struct link_ref {
        link_identity identity = no_link_identity;

        static link_ref of(const link& value);

        explicit operator bool() const {
            return identity != no_link_identity;
        }

        bool operator==(const link_ref&) const = default;
    };

    /// A re-resolving lease on a link.  It stores the handle, never the
    /// object: every access resolves through the registry again, so a detach
    /// between acquisition and use yields nullptr instead of freed memory.
    /// Use the result immediately; do not cache a pointer from `get()`.
    class link_lease {
        public:
        link_lease() = default;

        explicit link_lease(const link_ref& value) : _ref(value) {}

        link* get() const;

        link* operator->() const {
            return get();
        }

        link& operator*() const {
            return *get();
        }

        explicit operator bool() const {
            return get() != nullptr;
        }

        const link_ref& ref() const {
            return _ref;
        }

        private:
        link_ref _ref{};
    };

    /// Resolves `value` to a lease on the live link, or an empty lease once
    /// the device detached or the link object went away.  Never dereferences a
    /// stale pointer.
    link_lease resolve_link(const link_ref& value);

    /// One protocol address assigned to a link (IPv4, IPv6, ...).  Bounded so
    /// a link never allocates; bytes stay in protocol order.  `prefix` is the
    /// on-link prefix length in bits and is zero when the layer has no mask.
    struct protocol_address {
        static constexpr u32 max_length = 16;

        protocol_id protocol = protocol_id::none;
        u8          prefix   = 0;
        u8          length   = 0;
        u8          bytes[max_length]{};
    };

    /// Generic L2 egress/ingress path.  netdev owns the device and queues; a
    /// link owns the medium-specific framing and protocol demux.
    class link {
        public:
        link();
        virtual ~link();

        link(const link&)            = delete;
        link& operator=(const link&) = delete;

        /// Identity of the current attach generation; zero when detached.
        link_identity identity() const {
            return _identity;
        }

        /// Starts a fresh attach generation.  Called by the bus before a link
        /// is published, so a recycled link object never answers an old
        /// handle.  False when the registry has no free slot.
        bool reidentify();

        /// Drops the current generation; later lookups of its handle fail.
        void invalidate_identity();

        virtual link_kind kind() const = 0;

        /// Medium identity used by address-resolution protocols (ARP HTYPE).
        virtual hardware_type hardware() const = 0;

        virtual const address& local_address() const = 0;

        /// Link-layer address for an IPv4 multicast group, when the medium
        /// carries multicast (Ethernet maps to 01:00:5e and the low 23
        /// bits).  An empty address means the medium has none, so the IP
        /// layer must not send the datagram there.
        virtual address multicast_address(u32 group) const {
            (void) group;

            return {};
        }

        /// Largest payload the medium carries in one frame.  Layers that
        /// size datagrams to the path (IPv4 fragmentation) read it here; a
        /// link backed by a device reports that device's MTU, and the
        /// default matches Ethernet.
        virtual mtu maximum_transfer_unit() const {
            return mtu{default_mtu};
        }

        /// `protocol` is canonical; the link maps it to its medium encoding.
        virtual core::task<void> send(const address& dst, protocol_id protocol,
                                      span<const u8> payload,
                                      core::cltoken  token = {}) = 0;

        /// Called by netdev::dispatch_rx() with a borrowed packet_view.
        virtual void rx(packet_view packet) = 0;

        /// Records a protocol address (e.g. an IPv4 address) assigned to this
        /// link.  Re-assigning the same address updates its prefix.  Returns
        /// false for a malformed address, an out-of-range prefix, or a full
        /// table.
        bool assign_address(protocol_id protocol, span<const u8> address, u8 prefix = 0) {
            if (protocol == protocol_id::none || address.empty() ||
                address.size() > protocol_address::max_length ||
                prefix > address.size() * 8)
                return false;

            for (protocol_address& value : _addresses) {
                if (value.length == 0 || !same_address(value, protocol, address))
                    continue;

                value.prefix = prefix;

                return true;
            }

            for (protocol_address& value : _addresses) {
                if (value.length != 0)
                    continue;

                value.protocol = protocol;
                value.prefix   = prefix;
                value.length   = static_cast<u8>(address.size());

                for (u32 index = 0; index < value.length; ++index) {
                    value.bytes[index] = address[index];
                }

                return true;
            }

            return false;
        }

        /// Removes one exact address from this link.
        bool remove_address(protocol_id protocol, span<const u8> address) {
            if (address.empty() || address.size() > protocol_address::max_length)
                return false;

            for (protocol_address& value : _addresses) {
                if (value.length == 0 || !same_address(value, protocol, address))
                    continue;

                value = {};

                return true;
            }

            return false;
        }

        u32 protocol_address_count(protocol_id protocol) const {
            u32 count = 0;

            for (const protocol_address& value : _addresses) {
                if (value.length != 0 && value.protocol == protocol)
                    ++count;
            }

            return count;
        }

        /// Reads the nth address assigned for `protocol`; false when there
        /// is no such address.
        bool protocol_address_at(protocol_id protocol, u32 index,
                                 protocol_address& out) const {
            for (const protocol_address& value : _addresses) {
                if (value.length == 0 || value.protocol != protocol)
                    continue;

                if (index-- == 0) {
                    out = value;

                    return true;
                }
            }

            return false;
        }

        bool set_address_prefix(protocol_id protocol, u8 prefix) {
            bool changed = false;

            for (protocol_address& value : _addresses) {
                if (value.length == 0 || value.protocol != protocol)
                    continue;

                if (prefix > value.length * 8)
                    return false;

                value.prefix = prefix;
                changed      = true;
            }

            return changed;
        }

        /// Records the default gateway for `protocol`.  There is one gateway
        /// per protocol, so assigning again replaces the previous value.
        bool set_gateway(protocol_id protocol, span<const u8> address) {
            if (protocol == protocol_id::none || address.empty() ||
                address.size() > protocol_address::max_length)
                return false;

            for (protocol_gateway& value : _gateways) {
                if (value.length != 0 && value.protocol != protocol)
                    continue;

                value.protocol = protocol;
                value.length   = static_cast<u8>(address.size());

                for (u32 index = 0; index < value.length; ++index) {
                    value.bytes[index] = address[index];
                }

                return true;
            }

            return false;
        }

        bool clear_gateway(protocol_id protocol) {
            for (protocol_gateway& value : _gateways) {
                if (value.length != 0 && value.protocol == protocol) {
                    value = {};

                    return true;
                }
            }

            return false;
        }

        /// Reads the default gateway for `protocol`; false when none is set.
        bool gateway(protocol_id protocol, u8* bytes, u8* length) const {
            if (protocol == protocol_id::none || bytes == nullptr || length == nullptr)
                return false;

            for (const protocol_gateway& value : _gateways) {
                if (value.length == 0 || value.protocol != protocol)
                    continue;

                for (u32 index = 0; index < value.length; ++index) {
                    bytes[index] = value.bytes[index];
                }

                *length = value.length;

                return true;
            }

            return false;
        }

        void clear_protocol_addresses(protocol_id protocol) {
            for (protocol_address& value : _addresses) {
                if (value.length != 0 && value.protocol == protocol)
                    value = {};
            }
        }

        bool contains_address(protocol_id protocol, span<const u8> address) const {
            if (address.empty() || address.size() > protocol_address::max_length)
                return false;

            return matches_address(protocol, address);
        }

        u32 address_count() const {
            u32 count = 0;

            for (const protocol_address& value : _addresses) {
                if (value.length != 0)
                    ++count;
            }

            return count;
        }

        void clear_addresses() {
            for (protocol_address& value : _addresses) {
                value = {};
            }
        }

        const protocol_address* address_at(u32 index) const {
            u32 seen = 0;

            for (const protocol_address& value : _addresses) {
                if (value.length == 0)
                    continue;

                if (seen == index)
                    return &value;

                ++seen;
            }

            return nullptr;
        }

        private:
        struct protocol_gateway {
            protocol_id protocol = protocol_id::none;
            u8          length   = 0;
            u8          bytes[protocol_address::max_length]{};
        };

        static constexpr u32 max_addresses = 8;
        static constexpr u32 max_gateways  = 4;

        static bool same_address(const protocol_address& value, protocol_id protocol,
                                 span<const u8> address) {
            if (value.protocol != protocol || value.length != address.size())
                return false;

            for (u32 index = 0; index < value.length; ++index) {
                if (value.bytes[index] != address[index])
                    return false;
            }

            return true;
        }

        bool matches_address(protocol_id protocol, span<const u8> address) const {
            for (const protocol_address& value : _addresses) {
                if (value.length != 0 && same_address(value, protocol, address))
                    return true;
            }

            return false;
        }

        protocol_address _addresses[max_addresses]{};
        protocol_gateway _gateways[max_gateways]{};
        link_identity    _identity = no_link_identity;
    };
} // namespace astia::net
