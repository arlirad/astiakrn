#include <astia/net/events.hpp>

namespace astia::net::events {
    namespace {
        struct link_bound_tag;
        using bound_registry = core::hook::event<link_bound_tag, link&>;

        struct link_unbound_tag;
        using unbound_registry = core::hook::event<link_unbound_tag, link_ref>;
    } // namespace

    bool link_bound::add(const char* id, core::hook::priority_t priority, handler call) {
        return bound_registry::add(id, priority, call);
    }

    bool link_bound::remove(const char* id) {
        return bound_registry::remove(id);
    }

    bool link_bound::remove_quiesced(const char* id) {
        return bound_registry::remove_quiesced(id);
    }

    void link_bound::emit(link& value) {
        bound_registry::emit(value);
    }

    bool link_unbound::add(const char* id, core::hook::priority_t priority,
                           handler call) {
        return unbound_registry::add(id, priority, call);
    }

    bool link_unbound::remove(const char* id) {
        return unbound_registry::remove(id);
    }

    bool link_unbound::remove_quiesced(const char* id) {
        return unbound_registry::remove_quiesced(id);
    }

    void link_unbound::emit(const link_ref& value) {
        unbound_registry::emit(value);
    }
} // namespace astia::net::events
