#pragma once

#include <astia/atomic.hpp>
#include <astia/core/task.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/net/driver.hpp>

#include "link.hpp"

namespace astia::eth {
    /// Creates Ethernet links for Ethernet netdevs.  The links are statically
    /// owned by the driver; the bus holds borrowed shared pointers.
    class driver final : public net::driver {
        public:
        bool match(const net::netdev& device) const override;
        core::task<mm::shptr<net::link>>
        create(net::netdev& device, const mm::shptr<net::netdev>& reference) override;
        core::task<void> destroy(net::link& value) override;
        void             destroy_now(net::link& value) override;

        private:
        static constexpr u32 max_links = 4;

        enum class slot_state : u32 {
            free,
            claiming,
            bound,
            releasing,
        };

        static bool transition(atomic<u32>& state, slot_state from, slot_state to);

        link        _links[max_links];
        atomic<u32> _state[max_links]{};
    };
} // namespace astia::eth
