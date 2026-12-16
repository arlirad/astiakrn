#include "raw_table.hpp"

#include <astia/core/spinlock.hpp>

namespace astia::ip {
    namespace {
        constexpr u32 max_raw_endpoints = 8;

        raw_endpoint*  endpoints[max_raw_endpoints]{};
        core::spinlock table_lock;
    } // namespace

    bool register_raw_endpoint(raw_endpoint& value) {
        core::spinlock_guard guard(table_lock);

        for (raw_endpoint*& slot : endpoints) {
            if (slot != nullptr)
                continue;

            slot = &value;

            return true;
        }

        return false;
    }

    void unregister_raw_endpoint(raw_endpoint& value) {
        core::spinlock_guard guard(table_lock);

        for (raw_endpoint*& slot : endpoints) {
            if (slot == &value)
                slot = nullptr;
        }
    }

    void raw_deliver(const ipv4_header& header, const net::packet_view& payload) {
        core::spinlock_guard guard(table_lock);

        const u8 protocol = static_cast<u8>(header.protocol.get());

        for (raw_endpoint* endpoint : endpoints) {
            if (endpoint != nullptr && endpoint->matches(protocol))
                endpoint->enqueue(header, payload);
        }
    }
} // namespace astia::ip
