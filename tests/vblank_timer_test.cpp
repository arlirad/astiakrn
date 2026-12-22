#include <astia/core/timer.hpp>

#include "test.hpp"
#include "vblank_timer.hpp"

namespace {
    void (*timer_callback)(void*) = nullptr;
    void*      timer_owner        = nullptr;
    astia::u32 timer_arms         = 0;
    astia::u32 handler_calls      = 0;

    void handler(void*) {
        ++handler_calls;
    }
} // namespace

namespace astia::core::detail {
    bool arm_timer_callback(void* owner, void (*callback)(void*), u64) {
        timer_owner    = owner;
        timer_callback = callback;

        ++timer_arms;

        return true;
    }

    bool disarm_timer(void* owner) {
        if (timer_owner != owner)
            return false;

        timer_callback = nullptr;
        timer_owner    = nullptr;

        return true;
    }
} // namespace astia::core::detail

ASTIA_TEST(vblank_timer_fires_and_rearms) {
    handler_calls = 0;
    timer_arms    = 0;

    astia::gfx::detail::vblank_timer timer;

    ASTIA_CHECK(timer.set(handler, nullptr));
    ASTIA_CHECK(timer_arms == 1);
    ASTIA_CHECK(timer_callback != nullptr);

    timer_callback(timer_owner);

    ASTIA_CHECK(handler_calls == 1);
    ASTIA_CHECK(timer_arms == 2);

    timer.clear();

    ASTIA_CHECK(timer_callback == nullptr);
}

ASTIA_TEST(vblank_timer_does_not_rearm_after_clear) {
    handler_calls = 0;

    astia::gfx::detail::vblank_timer timer;

    ASTIA_CHECK(timer.set(handler, nullptr));

    void (*callback)(void*) = timer_callback;
    void* owner             = timer_owner;

    timer.clear();
    callback(owner);

    ASTIA_CHECK(handler_calls == 0);
    ASTIA_CHECK(timer_callback == nullptr);
}
