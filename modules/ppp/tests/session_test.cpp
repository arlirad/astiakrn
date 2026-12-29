#include <astia/api/ppp.h>
#include <astia/core/cancellation.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/net/netdev.hpp>
#include <astia/net/route.hpp>

#include "../device.hpp"
#include "../link.hpp"
#include "../serial.hpp"
#include "../tty.hpp"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wkeyword-macro"
#endif
#define private public
#include "../session.hpp"
#undef private
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include <astia/core/task.hpp>
#include <astia/crypto/random.hpp>
#include <astia/proc/thread.hpp>

#include <cassert>
#include <coroutine>
#include <cstring>

namespace astia::core {
    bool schedule_resume(std::coroutine_handle<>, astia::u64) {
        return false;
    }

    void cancel_resume(std::coroutine_handle<>, astia::u64) {}
} // namespace astia::core

namespace astia::crypto {
    bool random_bytes(void* buffer, usz length) {
        for (usz index = 0; index < length; ++index) {
            static_cast<u8*>(buffer)[index] = 0;
        }

        return true;
    }
} // namespace astia::crypto

namespace astia::fs {
    long open_device_node(const char*, mm::shptr<file>& node,
                          mm::shptr<device_node_lease>& lease, device_node_info* info) {
        node  = {};
        lease = {};

        if (info != nullptr)
            *info = {};

        return 0;
    }
} // namespace astia::fs

namespace astia::net {
    bool add_route(const route&) {
        return false;
    }

    void forget_routes(u32) {}

    bool broadcast_netlink_event(u16, const void*) {
        return false;
    }

    void rx(protocol_id, const protocol_packet&) {}

    void rx(protocol_id, link&, const address&, packet_view) {}
} // namespace astia::net

namespace astia::proc {
    bool spawn_thread(void (*)(void*), void*) {
        return true;
    }

    i64 run_task(core::task<i64>, bool) {
        return 0;
    }
} // namespace astia::proc

namespace {
    using astia::u8;
    using astia::core::completion;
    using astia::core::task;
    using astia::core::wake_registration;
    using astia::ppp::session;

    struct reentrant_probe {
        session*               owner  = nullptr;
        astia::core::clsource* source = nullptr;
        astia_ppp_up           request{};
        wake_registration      registration{};
        completion<u8>         done{};
        bool                   reentered    = false;
        bool                   running      = false;
        long                   start_result = 0;

        task<void> wait() {
            registration.signal = &done;

            source->attach_wake(registration);

            (void) co_await done;

            source->detach_wake(registration);

            reentered = true;
            running   = owner->running();

            owner->publish_state(ASTIA_PPP_STATE_DOWN);

            start_result = owner->start(request);

            co_return astia::error_t::enone;
        }
    };
} // namespace

int main() {
    session& s = session::instance();

    astia_ppp_down down{};

    assert(s.stop(down) == -ENODEV);

    astia_ppp_up up{};

    std::strcpy(up.tty, "tts0");
    assert(s.start(up) == 0);
    assert(s.running());

    reentrant_probe probe;

    probe.owner   = &s;
    probe.source  = &s._source;
    probe.request = up;

    auto waiter = probe.wait();

    waiter.resume();

    assert(!waiter.done());
    assert(!s._source.token().canceled());

    // Cancellation wakes the continuation inline; it re-enters the session
    // lock through running().  stop() must not hold that lock while cancelling.
    assert(s.stop(down) == 0);
    assert(waiter.done());
    assert(!waiter.failed());
    assert(probe.reentered);
    assert(probe.running);
    // A start attempted while stop() is still cancelling is rejected, even
    // after the old session reports DOWN.
    assert(probe.start_result == -EALREADY);
    assert(s._source.token().canceled());
    assert(!s.running());

    // Once stop() completes, a fresh session starts with a clean source.
    assert(s.start(up) == 0);
    assert(s.running());
    assert(!s._source.token().canceled());
    assert(s.start(up) == -EALREADY);

    assert(s.stop(down) == 0);

    return 0;
}
