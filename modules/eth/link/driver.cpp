#include "driver.hpp"

#include <astia/error.hpp>

namespace astia::eth {
    bool driver::match(const net::netdev& device) const {
        return device.kind() == net::link_kind::ethernet;
    }

    bool driver::transition(atomic<u32>& state, slot_state from, slot_state to) {
        u32 expected = static_cast<u32>(from);

        return state.compare_exchange_strong(
            expected, static_cast<u32>(to), memory_order::acq_rel, memory_order::acquire);
    }

    core::task<mm::shptr<net::link>>
    driver::create(net::netdev& device, const mm::shptr<net::netdev>& reference) {
        for (u32 i = 0; i < max_links; ++i) {
            if (!transition(_state[i], slot_state::free, slot_state::claiming))
                continue;

            if (!_links[i].attach(device, reference)) {
                _state[i].store(static_cast<u32>(slot_state::free),
                                memory_order::release);

                continue;
            }

            _state[i].store(static_cast<u32>(slot_state::bound), memory_order::release);

            co_return mm::shptr<net::link>::borrowed(&_links[i]);
        }

        co_return mm::shptr<net::link>{};
    }

    void driver::destroy_now(net::link& value) {
        for (u32 i = 0; i < max_links; ++i) {
            if (&_links[i] != &value)
                continue;

            if (!transition(_state[i], slot_state::bound, slot_state::releasing))
                return;

            _links[i].invalidate_identity();
            _links[i].detach();

            _state[i].store(static_cast<u32>(slot_state::free), memory_order::release);

            return;
        }
    }

    core::task<void> driver::destroy(net::link& value) {
        destroy_now(value);

        co_return error_t::enone;
    }
} // namespace astia::eth
