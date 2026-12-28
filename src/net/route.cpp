#include <astia/di/context.hpp>
#include <astia/net/address_helper.hpp>
#include <astia/net/control.hpp>
#include <astia/net/link.hpp>
#include <astia/net/registry.hpp>
#include <astia/net/route.hpp>
#include <astia/rcu/vector.hpp>

namespace astia::net {
    namespace {
        // Readers (packet paths) never take a lock: the vector publishes
        // complete snapshots, so a lookup pins the current table and walks it
        // while writers clone-and-swap.  Writers hold the vector's writer lock
        // for the whole read-modify-publish sequence, so concurrent control
        // plane updates cannot lose each other.
        rcu::vector<route, 8>& routes() {
            // Boot-time net initialization is single-threaded.  Keep this
            // first use before concurrent packet-path access because port
            // builds disable thread-safe static guards.
            static rcu::vector<route, 8> value;

            return value;
        }

        bool same_identity(const route& left, const route& right) {
            return left.destination == right.destination &&
                   left.destination_length == right.destination_length &&
                   left.table == right.table && left.metric == right.metric &&
                   left.index == right.index;
        }

        bool prefix_matches(const u8* destination, const u8* candidate, u8 bits) {
            const u8 whole = static_cast<u8>(bits / 8);
            const u8 rest  = static_cast<u8>(bits % 8);

            for (u8 i = 0; i < whole; ++i) {
                if (destination[i] != candidate[i])
                    return false;
            }

            if (rest != 0) {
                const u8 mask = static_cast<u8>(0xffu << (8 - rest));

                if ((destination[whole] & mask) != (candidate[whole] & mask))
                    return false;
            }

            return true;
        }

        /// Copy a pinned snapshot into the writer's staging buffer.  Callers
        /// hold the writer lock, so no other writer can change it meanwhile.
        u32 snapshot_routes(route* out) {
            const rcu::vector<route, 8>::reader view{routes()};

            u32 count = view.size();
            if (count > route_capacity)
                count = route_capacity;

            for (u32 i = 0; i < count; ++i) {
                out[i] = view[i];
            }

            return count;
        }
    } // namespace

    namespace {
        protocol_id family_protocol(address_family family) {
            const mm::shptr<address_helper> helper = address_helper_for(family);

            return helper ? helper->protocol() : protocol_id::none;
        }

        /// Source selection: prefer an address whose prefix covers the next
        /// hop, then any address of the same family.  One address per link is
        /// the common case, so this stays a linear walk.
        const protocol_address* choose_source(const link& egress, protocol_id protocol,
                                              const address& next_hop) {
            const protocol_address* fallback = nullptr;

            for (u32 i = 0; i < egress.address_count(); ++i) {
                const protocol_address* value = egress.address_at(i);

                if (value == nullptr || value->protocol != protocol || value->length == 0)
                    continue;

                if (fallback == nullptr)
                    fallback = value;

                if (next_hop.length >= value->length &&
                    prefix_matches(next_hop.bytes, value->bytes, value->prefix))
                    return value;
            }

            return fallback;
        }
    } // namespace

    u8 route_address_bytes(address_family family) {
        const mm::shptr<address_helper> helper = address_helper_for(family);

        return helper ? helper->width() : 0;
    }

    bool add_route(const route& value) {
        const u8 width = route_address_bytes(value.destination.family);

        if (width == 0 || !value.destination.valid() ||
            value.destination.length != width ||
            value.destination_length > static_cast<u8>(width * 8) || value.table == 0 ||
            value.table > route_table_local)
            return false;

        if (value.gateway.valid()) {
            if (value.gateway.family != value.destination.family ||
                value.gateway.length != width)
                return false;
        }
        else if (value.gateway.length != 0) {
            return false;
        }

        const bool drops = (value.flags & (route_reject | route_blackhole)) != 0;

        if (!drops && value.index == 0)
            return false;

        rcu::vector<route, 8>::writer writer{routes()};

        route staging[route_capacity];

        u32 count = snapshot_routes(staging);

        for (u32 i = 0; i < count; ++i) {
            if (!same_identity(staging[i], value))
                continue;

            staging[i].gateway = value.gateway;
            staging[i].flags   = value.flags;

            return writer.assign(span<const route>(staging, count));
        }

        if (count >= route_capacity)
            return false;

        staging[count++] = value;

        return writer.assign(span<const route>(staging, count));
    }

    bool remove_route(const route& value) {
        rcu::vector<route, 8>::writer writer{routes()};

        route staging[route_capacity];

        u32  count  = snapshot_routes(staging);
        u32  output = 0;
        bool found  = false;

        for (u32 i = 0; i < count; ++i) {
            if (!found && same_identity(staging[i], value)) {
                found = true;

                continue;
            }

            staging[output++] = staging[i];
        }

        if (!found)
            return false;

        return writer.assign(span<const route>(staging, output));
    }

    optional<resolved_route> lookup_route(address_family family,
                                          span<const u8> destination, u32 table) {
        const u8 width = route_address_bytes(family);

        if (width == 0 || destination.size() < width)
            return {};

        const rcu::vector<route, 8>::reader view{routes()};

        const route* best = nullptr;

        u8  best_prefix = 0;
        u32 best_metric = 0;
        u32 best_index  = 0;

        for (u32 i = 0; i < view.size(); ++i) {
            const route& candidate = view[i];

            if (candidate.destination.family != family || candidate.table != table ||
                candidate.destination_length > static_cast<u8>(width * 8))
                continue;

            if (!prefix_matches(destination.data(), candidate.destination.bytes,
                                candidate.destination_length))
                continue;

            const bool better =
                best == nullptr || candidate.destination_length > best_prefix ||
                (candidate.destination_length == best_prefix &&
                 (candidate.metric < best_metric ||
                  (candidate.metric == best_metric && candidate.index < best_index)));
            if (!better)
                continue;

            best        = &candidate;
            best_prefix = candidate.destination_length;
            best_metric = candidate.metric;
            best_index  = candidate.index;
        }

        if (best == nullptr)
            return {};

        resolved_route value{};

        value.gateway = best->gateway;
        value.flags   = best->flags;
        value.index   = best->index;
        value.table   = best->table;
        value.metric  = best->metric;

        return value;
    }

    optional<route_decision> select_route(const address& destination) {
        const u8 width = route_address_bytes(destination.family);

        if (width == 0 || !destination.valid() || destination.length != width)
            return {};

        const protocol_id protocol = family_protocol(destination.family);

        if (protocol == protocol_id::none)
            return {};

        const registry::reader view{*di::current().resolve<registry>()};

        // Local delivery: an address owned by any interface, or a prefix
        // assigned to loopback, never leaves the host.
        link* loopback_egress = nullptr;

        for (u32 i = 0; i < view.count(); ++i) {
            netdev* device = view.at(i);

            if (device != nullptr && device->kind() == link_kind::loopback &&
                device->attached() != nullptr) {
                loopback_egress = device->attached();

                break;
            }
        }

        if (loopback_egress != nullptr) {
            const span<const u8> target(destination.bytes, width);

            for (u32 i = 0; i < view.count(); ++i) {
                netdev* device = view.at(i);
                link*   value  = device == nullptr ? nullptr : device->attached();

                if (value == nullptr || value == loopback_egress)
                    continue;

                if (!value->contains_address(protocol, target))
                    continue;

                route_decision decision{};

                decision.egress   = link_ref::of(*loopback_egress);
                decision.next_hop = destination;
                decision.source   = destination;

                return decision;
            }

            for (u32 i = 0; i < loopback_egress->address_count(); ++i) {
                const protocol_address* value = loopback_egress->address_at(i);

                if (value == nullptr || value->protocol != protocol ||
                    value->length != width)
                    continue;

                if (!prefix_matches(target.data(), value->bytes, value->prefix))
                    continue;

                const protocol_address* source =
                    choose_source(*loopback_egress, protocol, destination);
                if (source == nullptr)
                    return {};

                route_decision decision{};

                decision.egress   = link_ref::of(*loopback_egress);
                decision.next_hop = destination;
                decision.source = address::from_address(destination.family, source->bytes,
                                                        source->length);

                if (!decision.source.valid())
                    return {};

                return decision;
            }
        }

        if (is_limited_broadcast(destination)) {
            const mm::shptr<address_helper> helper =
                address_helper_for(destination.family);
            if (!helper)
                return {};

            link* egress   = nullptr;
            link* fallback = nullptr;

            for (u32 i = 0; i < view.count(); ++i) {
                netdev* device = view.at(i);

                if (device == nullptr || device->attached() == nullptr)
                    continue;

                if (device->kind() == link_kind::loopback)
                    continue;

                if (fallback == nullptr)
                    fallback = device->attached();

                // Prefer an interface that already owns an address of this
                // family: an unconfigured one has nothing to send from.
                if (choose_source(*device->attached(),
                                  family_protocol(destination.family),
                                  destination) != nullptr) {
                    egress = device->attached();

                    break;
                }
            }

            if (egress == nullptr)
                egress = fallback;

            if (egress == nullptr)
                return {};

            route_decision decision{};

            decision.egress   = link_ref::of(*egress);
            decision.next_hop = destination;

            if (const protocol_address* local = choose_source(
                    *egress, family_protocol(destination.family), destination))
                decision.source = address::from_address(destination.family, local->bytes,
                                                        local->length);
            else
                decision.source = helper->wildcard();

            if (!decision.source.valid())
                return {};

            return decision;
        }

        const auto best =
            lookup_route(destination.family, span<const u8>(destination.bytes, width));
        link*   egress   = nullptr;
        address next_hop = destination;

        if (best) {
            if ((best.value.flags & (route_reject | route_blackhole)) != 0)
                return route_decision{{}, {}, {}, true};

            netdev* device = find_device(best.value.index);
            if (device == nullptr)
                return {};

            egress = device->attached();
            if (egress == nullptr)
                return {};

            if (best.value.gateway.valid())
                next_hop = best.value.gateway;
        }
        else {
            for (u32 i = 0; i < view.count() && egress == nullptr; ++i) {
                netdev* device    = view.at(i);
                link*   candidate = device == nullptr ? nullptr : device->attached();

                if (candidate == nullptr ||
                    candidate->protocol_address_count(protocol) == 0 ||
                    candidate->kind() == link_kind::loopback)
                    continue;

                egress = candidate;
            }

            if (egress == nullptr)
                return {};
        }

        const protocol_address* local = choose_source(*egress, protocol, next_hop);
        if (local == nullptr)
            return {};

        route_decision decision{};

        decision.egress   = link_ref::of(*egress);
        decision.next_hop = next_hop;
        decision.source =
            address::from_address(destination.family, local->bytes, local->length);

        if (!decision.source.valid())
            return {};

        return decision;
    }

    void forget_routes(u32 index) {
        if (index == 0)
            return;

        rcu::vector<route, 8>::writer writer{routes()};

        route staging[route_capacity];

        const u32 count = snapshot_routes(staging);

        u32 kept = 0;

        for (u32 i = 0; i < count; ++i) {
            if (staging[i].index == index)
                continue;

            staging[kept++] = staging[i];
        }

        if (kept != count)
            (void) writer.assign(span<const route>(staging, kept));
    }

    bool route_at(u32 index, route& out) {
        const rcu::vector<route, 8>::reader view{routes()};

        if (index >= view.size())
            return false;

        out = view[index];

        return true;
    }

    u32 route_count() {
        const rcu::vector<route, 8>::reader view{routes()};

        return view.size();
    }

    void clear_routes() {
        rcu::vector<route, 8>::writer writer{routes()};

        (void) writer.assign(span<const route>());
    }
} // namespace astia::net
