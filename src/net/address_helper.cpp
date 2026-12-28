#include <astia/arch/cpu.hpp>
#include <astia/net/address_helper.hpp>
#include <astia/rcu/vector.hpp>

#include "net_lock.hpp"
#include "state.hpp"

namespace astia::net {
    struct address_helper_state {
        struct slot {
            address_family            family{};
            mm::shptr<address_helper> value{};
        };

        using vector = rcu::vector<slot>;

        vector         registry{};
        core::spinlock publisher_lock;
    };

    namespace {
        using helper_slot   = address_helper_state::slot;
        using helper_vector = address_helper_state::vector;

        helper_vector& helper_registry() {
            return detail::owned_state<address_helper_state>().registry;
        }

        /// Writers only: serializes check-then-push/erase; readers stay
        /// lock-free on the RCU snapshot.
        core::spinlock& publisher_lock() {
            return detail::owned_state<address_helper_state>().publisher_lock;
        }

        const helper_slot* find_family(const helper_vector::reader& view,
                                       address_family               family) {
            return view.find(
                [family](const helper_slot& slot) { return slot.family == family; });
        }

        const helper_slot* find_value(const helper_vector::reader& view,
                                      const address_helper&        value) {
            return view.find(
                [&value](const helper_slot& slot) { return slot.value.get() == &value; });
        }
    } // namespace

    bool register_address_helper(address_helper& value) {
        const address_family family = value.family();

        if (family == address_family::unspecified || value.width() == 0)
            return false;

        detail::lock_guard guard(publisher_lock());

        {
            const helper_vector::reader view{helper_registry()};

            if (const helper_slot* found = find_family(view, family); found != nullptr)
                return found->value.get() == &value;
        }

        helper_slot slot{};

        slot.family = family;
        slot.value  = mm::shptr<address_helper>::borrowed(&value);

        helper_vector::writer writer{helper_registry()};

        return writer.push_back(slot);
    }

    void unregister_address_helper(address_helper& value) {
        mm::shptr<address_helper> retiring{};

        {
            detail::lock_guard guard(publisher_lock());

            {
                const helper_vector::reader view{helper_registry()};
                const helper_slot*          found = find_value(view, value);

                if (found == nullptr)
                    return;

                retiring = found->value;
            }

            helper_vector::writer writer{helper_registry()};

            (void) writer.erase(
                [&value](const helper_slot& slot) { return slot.value.get() == &value; });
        }

        // The retired snapshot and every in-flight lookup hold a reference;
        // wait for both before the caller unmaps the module.
        mm::shweak<address_helper> watch = retiring.weak();

        retiring = {};

        while (!watch.expired()) {
            arch::cpu::relax();
        }
    }

    mm::shptr<address_helper> address_helper_for(address_family family) {
        const helper_vector::reader view{helper_registry()};

        if (const helper_slot* found = find_family(view, family); found != nullptr)
            return found->value;

        return {};
    }

    mm::shptr<address_helper> address_helper_for_protocol(protocol_id protocol) {
        if (protocol == protocol_id::none)
            return {};

        const helper_vector::reader view{helper_registry()};

        if (const helper_slot* found = view.find([protocol](const helper_slot& slot) {
                return slot.value && slot.value->protocol() == protocol;
            });
            found != nullptr)
            return found->value;

        return {};
    }

    bool is_limited_broadcast(const address& value) {
        const mm::shptr<address_helper> helper = address_helper_for(value.family);

        return helper && helper->is_limited_broadcast(value);
    }

    bool is_unspecified(const address& value) {
        const mm::shptr<address_helper> helper = address_helper_for(value.family);

        return helper && helper->is_unspecified(value);
    }
} // namespace astia::net
