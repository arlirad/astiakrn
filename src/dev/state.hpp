#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/di/context.hpp>
#include <astia/di/failure.hpp>
#include <astia/mm/shptr.hpp>

#include <new>

namespace astia::dev {
    struct framebuffer_console_state;
    struct pty_state;
    struct usb_acm_state;
} // namespace astia::dev

namespace astia::input {
    struct input_device_state;
    struct input_event_state;
} // namespace astia::input

namespace astia::dev {
    /// Device and input subsystem state.  Each module's state object is
    /// allocated lazily on first use because the boot context exists before
    /// the heap and these devices come up in later init steps.
    struct dev_state {
        mm::shptr<framebuffer_console_state> framebuffer{};
        mm::shptr<pty_state>                 pty{};
        mm::shptr<usb_acm_state>             usb_acm{};
        mm::shptr<input::input_device_state> input_devices{};
        mm::shptr<input::input_event_state>  input_event{};
        core::spinlock                       lock;
    };

    namespace detail {
        inline dev_state& state() {
            auto& context = di::current();

            if (auto* existing = context.get<dev_state>())
                return *existing;

            static core::spinlock init_lock;
            core::spinlock_guard  guard(init_lock);

            if (auto* existing = context.get<dev_state>())
                return *existing;

            auto value = mm::shptr<dev_state>(new dev_state());
            if (!value)
                di::fail("device state allocation failed");

            context.adopt(static_cast<mm::shptr<dev_state>&&>(value));

            return *context.resolve<dev_state>();
        }

        template <typename T>
        T& field(mm::shptr<T>& slot) {
            dev_state& state_ref = state();

            if (!slot) {
                core::spinlock_guard guard(state_ref.lock);

                if (!slot) {
                    slot = mm::shptr<T>(new T());
                    if (!slot)
                        di::fail("device module state allocation failed");
                }
            }

            return *slot;
        }
    } // namespace detail
} // namespace astia::dev
