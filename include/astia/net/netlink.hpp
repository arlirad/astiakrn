#pragma once

#include <astia/api/errno.h>
#include <astia/common.hpp>
#include <astia/core/handler.hpp>
#include <astia/span.hpp>

namespace astia::net {
    /*
     * Extension point for subsystem-owned netlink message types.
     *
     * The core keeps the framing (header, bounded payload, dump termination,
     * ERROR replies) and a bounded registry of handlers.  A subsystem derives
     * one handler per message type: a dump filler, a request mutator, or an
     * event serializer.  Registration is a value, not an object, so a handler
     * has no instance state of its own and the registry can be validated.
     */

    /// Largest payload the core hands to a dump filler or event serializer.
    inline constexpr usz netlink_payload_max = 320;

    /// What the core does with one message type.
    enum class message_kind : u8 {
        request, ///< One mutate() call carrying the request body.
        dump,    ///< fill() rows until it returns 0, then DONE.
        event,   ///< Kernel-pushed message; never a request type.
    };

    /// Event group indexes a socket can subscribe to.  A handler's `group`
    /// is one bit of the `nl_groups` mask passed to bind().
    inline constexpr u8 netlink_group_count = 32;

    /// Entry points of one message type.  Exactly the callback named by
    /// `kind` is set; the others are null.  `group` selects the subscription
    /// bit of an event and is zero for request and dump types.
    struct netlink_entry {
        message_kind kind = message_kind::request;

        /// Largest dump request body carried to a fill callback.
        static constexpr usz dump_request_max = 64;

        i32 (*fill)(usz index, span<const u8> request, span<u8> payload) = nullptr;
        i32 (*mutate)(span<const u8> body)                               = nullptr;
        usz (*event)(const void* value, span<u8> payload)                = nullptr;
        u8 group                                                         = 0;
    };

    /// Handler domain of netlink message types.  Open: modules may add their
    /// own types at runtime, so validity is per entry and uniqueness is
    /// enforced by the registry.
    struct netlink_domain {
        using id_type    = u16;
        using entry_type = netlink_entry;

        static constexpr bool valid_id(id_type value) {
            return value != 0;
        }

        static constexpr bool valid_entry(const entry_type& value) {
            switch (value.kind) {
            case message_kind::request:
                return value.mutate != nullptr && value.fill == nullptr &&
                       value.event == nullptr;
            case message_kind::dump:
                return value.fill != nullptr && value.mutate == nullptr &&
                       value.event == nullptr;
            case message_kind::event:
                return value.event != nullptr && value.fill == nullptr &&
                       value.mutate == nullptr && value.group < netlink_group_count;
            }

            return false;
        }
    };

    using netlink_descriptor = core::handler_descriptor<netlink_domain>;

    /// CRTP base for one message type.  `Kind` selects which callback the
    /// entry publishes; `Derived` provides it:
    ///
    ///     struct device_list : handler<device_list, ASTIA_NL_WIFI_GET_DEVICES,
    ///                                  message_kind::dump> {
    ///         static i32 fill(usz index, span<u8> payload) { ... }
    ///     };
    ///
    /// A callback the kind does not use may be omitted.
    template <typename Derived, u16 Type, message_kind Kind, u8 Group = 0>
    struct handler {
        static constexpr u16          type_value = Type;
        static constexpr message_kind kind       = Kind;
        static constexpr u8           group      = Group;

        static i32 fill_thunk(usz index, span<const u8> request,
                              span<u8> payload) noexcept {
            if constexpr (requires { Derived::fill(index, request, payload); })
                return Derived::fill(index, request, payload);
            else if constexpr (requires { Derived::fill(index, payload); })
                return Derived::fill(index, payload);
            else
                return 0;
        }

        static i32 mutate_thunk(span<const u8> body) noexcept {
            if constexpr (requires { Derived::mutate(body); })
                return Derived::mutate(body);
            else
                return -EOPNOTSUPP;
        }

        static usz event_thunk(const void* value, span<u8> payload) noexcept {
            if constexpr (requires { Derived::event(value, payload); })
                return Derived::event(value, payload);
            else
                return 0;
        }

        static constexpr netlink_entry entry{
            Kind, Kind == message_kind::dump ? &fill_thunk : nullptr,
            Kind == message_kind::request ? &mutate_thunk : nullptr,
            Kind == message_kind::event ? &event_thunk : nullptr, Group};

        static constexpr netlink_descriptor descriptor{Type, entry};

        [[gnu::used, gnu::section("astia_netlink_handlers")]]
        inline static const netlink_descriptor* const registration{&descriptor};

        [[gnu::used]] static void keep_registration() {
            (void) registration;
        }
    };

    /// Register one message type.  False when the type is zero, already
    /// registered, or the table is full.  Registration normally happens while
    /// a module initializes, before any socket can race with it.
    bool register_netlink_handler(const netlink_descriptor& value);

    /// Serialize `value` through the event handler registered for `type` and
    /// deliver it to every socket subscribed to that handler's group.  False
    /// when `type` is not an event handler or nobody was subscribed.
    ///
    /// May run from interrupt context: the socket queues are guarded by
    /// interrupt-safe locks and the waiters are woken through the resume
    /// queue.
    bool broadcast_netlink_event(u16 type, const void* value);

    /// Drop the registration for `type`, if any.
    void unregister_netlink_handler(u16 type);

    /// Push an event of `type` to every open netlink socket.  The type must be
    /// registered with message_kind::event; `value` is handed to its
    /// serializer.  Returns how many sockets the message was queued on.
    usz emit_netlink_event(u16 type, const void* value);
} // namespace astia::net
