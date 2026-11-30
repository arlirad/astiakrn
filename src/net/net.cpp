#include <astia/core/spinlock.hpp>
#include <astia/net.hpp>
#include <astia/net/link.hpp>
#include <astia/net/netdev.hpp>
#include <astia/net/registry.hpp>

namespace astia::net {
    namespace {
        constexpr u32 max_live_links = 128;

        /// Registry of links that currently hold an attach generation.  It
        /// only ever stores live objects; detach removes the entry before the
        /// driver destroys the link, so a stale handle resolves to nullptr
        /// without touching freed memory.
        struct link_slot {
            link*         value    = nullptr;
            link_identity identity = no_link_identity;
        };

        struct link_registry {
            link_slot      slots[max_live_links]{};
            core::spinlock lock;
            atomic<u64>    next{1};
        };

        link_registry& live_links() {
            static link_registry value;

            return value;
        }

        link_identity publish_locked(link_registry& registry, link& value) {
            for (link_slot& slot : registry.slots) {
                if (slot.value != nullptr)
                    continue;

                const link_identity identity =
                    registry.next.fetch_add(1, memory_order::relaxed);

                slot = {&value, identity};

                return identity;
            }

            return no_link_identity;
        }

        void withdraw_locked(link_registry& registry, const link& value,
                             link_identity identity) {
            for (link_slot& slot : registry.slots) {
                if (slot.value == &value && slot.identity == identity) {
                    slot = {};

                    return;
                }
            }
        }
    } // namespace

    registry& devices() {
        static registry value;

        return value;
    }

    link::link() {
        link_registry& registry = live_links();

        core::spinlock_guard guard(registry.lock);

        _identity = publish_locked(registry, *this);
    }

    link::~link() {
        invalidate_identity();
    }

    bool link::reidentify() {
        link_registry& registry = live_links();

        core::spinlock_guard guard(registry.lock);

        withdraw_locked(registry, *this, _identity);

        _identity = publish_locked(registry, *this);

        return _identity != no_link_identity;
    }

    void link::invalidate_identity() {
        if (_identity == no_link_identity)
            return;

        link_registry& registry = live_links();

        core::spinlock_guard guard(registry.lock);

        withdraw_locked(registry, *this, _identity);

        _identity = no_link_identity;
    }

    link_ref link_ref::of(const link& value) {
        return link_ref{value.identity()};
    }

    link* resolve_link(const link_ref& value) {
        if (!value)
            return nullptr;

        link_registry& registry = live_links();

        core::spinlock_guard guard(registry.lock);

        for (const link_slot& slot : registry.slots) {
            if (slot.identity == value.identity)
                return slot.value;
        }

        return nullptr;
    }

    void netdev::dispatch_rx(packet_view packet) {
        if (_link)
            _link->rx(packet);
    }
} // namespace astia::net
