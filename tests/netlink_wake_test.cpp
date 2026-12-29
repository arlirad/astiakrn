#include <astia/api/netlink.h>
#include <astia/core/resume_queue.hpp>
#include <astia/net/netlink.hpp>
#include <astia/net/netlink_abi.hpp>

#include "../src/net/netlink.cpp"
#include "support/test.hpp"

#include <cstdlib>

namespace astia::core {
    bool schedule_resume(std::coroutine_handle<>, u64) {
        return false;
    }

    void cancel_resume(std::coroutine_handle<>, u64) {}
} // namespace astia::core

namespace astia::hw {
    owner_id current_owner() {
        return kernel_owner;
    }
} // namespace astia::hw

namespace astia::proc {
    process* current_process() {
        return nullptr;
    }
} // namespace astia::proc

namespace astia::mm::heap {
    optional<u8*> alloc(usz size) {
        void* memory = std::malloc(size == 0 ? 1 : size);
        if (memory == nullptr)
            return {};

        return static_cast<u8*>(memory);
    }

    void free(void* memory) {
        std::free(memory);
    }
} // namespace astia::mm::heap

namespace astia::fs {
    bool register_socketer(socketer&) {
        return true;
    }
} // namespace astia::fs

namespace astia::net {
    namespace {
        extern "C" {
        const netlink_descriptor* const __start_astia_netlink_handlers[1] = {nullptr};
        const netlink_descriptor* const __stop_astia_netlink_handlers[1]  = {nullptr};
        }
    } // namespace
} // namespace astia::net

namespace {
    using astia::u32;
    using astia::u8;

    astia::net::queued_reply make_reply(u8 value, u32 length) {
        astia::net::queued_reply reply{};

        reply.length = length;

        for (u32 index = 0; index < length; ++index) {
            reply.data[index] = static_cast<u8>(value + index);
        }

        return reply;
    }

    astia::fs::message receive_once(astia::net::netlink_socket& socket,
                                    astia::span<u8>             buffer) {
        auto task = socket.recvfrom(buffer, {});

        while (!task.done()) {
            ASTIA_CHECK(task.resume());
        }

        ASTIA_CHECK(!task.failed());
        ASTIA_CHECK(task.value() != nullptr);

        return *task.value();
    }

    astia::usz serialize_event_byte(const void* value, astia::span<u8> payload) {
        if (payload.empty())
            return 0;

        payload[0] = *static_cast<const u8*>(value);

        return 1;
    }
} // namespace

ASTIA_TEST(netlink_wake_reenters_recv_without_socket_lock_deadlock) {
    astia::net::netlink_socket socket;

    u8 buffer[16]{};

    auto receive = socket.recvfrom(astia::span<u8>(buffer, sizeof buffer), {});

    ASTIA_CHECK(receive.resume());
    ASTIA_CHECK(!receive.done());

    const auto reply = make_reply(0x20, 4);

    ASTIA_CHECK(socket.enqueue(reply));
    ASTIA_CHECK(receive.done());
    ASTIA_CHECK(!receive.failed());
    ASTIA_CHECK(receive.value() != nullptr);
    ASTIA_CHECK(receive.value()->length == 4);
    ASTIA_CHECK(buffer[0] == 0x20);
    ASTIA_CHECK(buffer[3] == 0x23);
    ASTIA_CHECK(socket.poll(POLLIN, 0) == 0);
}

ASTIA_TEST(netlink_enqueue_preserves_fifo_order_and_depth_limit) {
    astia::net::netlink_socket socket;

    for (u32 index = 0; index < astia::net::reply_depth; ++index) {
        ASTIA_CHECK(socket.enqueue(make_reply(static_cast<u8>(index), 1)));
    }

    ASTIA_CHECK(!socket.enqueue(make_reply(0xff, 1)));

    u8        buffer[16]{};
    const u32 expected = astia::net::reply_depth;

    for (u32 index = 0; index < expected; ++index) {
        const auto message = receive_once(socket, astia::span<u8>(buffer, sizeof buffer));

        ASTIA_CHECK(message.length == 1);
        ASTIA_CHECK(buffer[0] == index);
    }

    ASTIA_CHECK(socket.poll(POLLIN, 0) == 0);
}

ASTIA_TEST(netlink_sendto_wakes_blocked_recvfrom_with_error_reply) {
    astia::net::netlink_socket socket;

    u8 buffer[64]{};

    auto receive = socket.recvfrom(astia::span<u8>(buffer, sizeof buffer), {});

    ASTIA_CHECK(receive.resume());
    ASTIA_CHECK(!receive.done());

    astia_nlmsghdr request{};

    request.length = sizeof request;
    request.type   = 0x7E02;
    request.seq    = 7;

    u8 payload[sizeof(astia_nlmsghdr)]{};

    __builtin_memcpy(payload, &request, sizeof request);

    astia_sockaddr destination{};

    destination.family = static_cast<u32>(astia::net::address_family::netlink);

    auto sent = socket.sendto(astia::span<const u8>(payload, sizeof payload), destination,
                              {}, false);

    while (!sent.done()) {
        (void) sent.resume();
    }

    ASTIA_CHECK(!sent.failed());
    ASTIA_CHECK(sent.value() != nullptr);
    ASTIA_CHECK(*sent.value() == static_cast<astia::i64>(sizeof payload));
    ASTIA_CHECK(receive.done());
    ASTIA_CHECK(!receive.failed());
    ASTIA_CHECK(receive.value() != nullptr);
    ASTIA_CHECK(receive.value()->length ==
                static_cast<astia::i64>(sizeof(astia_nlmsghdr) + sizeof(astia_nlmsgerr)));

    astia_nlmsghdr reply{};

    __builtin_memcpy(&reply, buffer, sizeof reply);

    ASTIA_CHECK(reply.type == ASTIA_NLMSG_ERROR);
    ASTIA_CHECK(reply.seq == 7);

    astia_nlmsgerr error{};

    __builtin_memcpy(&error, buffer + sizeof(astia_nlmsghdr), sizeof error);

    ASTIA_CHECK(error.error == -EOPNOTSUPP);
}

ASTIA_TEST(netlink_broadcast_wakes_subscribed_recvfrom) {
    constexpr astia::u16 event_type = 0x7E01;

    const astia::net::netlink_entry entry{astia::net::message_kind::event, nullptr,
                                          nullptr, &serialize_event_byte, 0};

    const astia::net::netlink_descriptor descriptor{event_type, entry};

    ASTIA_CHECK(astia::net::handlers.install(descriptor));

    auto socket = astia::mm::share<astia::net::netlink_socket>();

    ASTIA_CHECK(socket.get() != nullptr);

    socket->bind_self(socket);

    astia_sockaddr address{};

    address.family = static_cast<u32>(astia::net::address_family::netlink);

    astia_sockaddr_nl value{};

    value.nl_family = static_cast<unsigned short>(astia::net::address_family::netlink);
    value.nl_groups = 1;

    __builtin_memcpy(address.data, reinterpret_cast<const u8*>(&value) + 2,
                     sizeof value - 2);

    address.len = sizeof value;

    ASTIA_CHECK(socket->bind(address, nullptr) == 0);

    u8 buffer[32]{};

    auto receive = socket->recvfrom(astia::span<u8>(buffer, sizeof buffer), {});

    ASTIA_CHECK(receive.resume());
    ASTIA_CHECK(!receive.done());

    const u8 event_value = 0x5A;

    ASTIA_CHECK(astia::net::broadcast_netlink_event(event_type, &event_value));
    ASTIA_CHECK(receive.done());
    ASTIA_CHECK(!receive.failed());
    ASTIA_CHECK(receive.value() != nullptr);
    ASTIA_CHECK(receive.value()->length ==
                static_cast<astia::i64>(sizeof(astia_nlmsghdr) + 1));

    astia_nlmsghdr header{};

    __builtin_memcpy(&header, buffer, sizeof header);

    ASTIA_CHECK(header.type == event_type);
    ASTIA_CHECK(buffer[sizeof(astia_nlmsghdr)] == 0x5A);
    ASTIA_CHECK(socket->poll(POLLIN, 0) == 0);
    ASTIA_CHECK(astia::net::handlers.uninstall(event_type));
}
