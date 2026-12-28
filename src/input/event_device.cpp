#include <astia/api/errno.h>
#include <astia/api/input.h>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/wait_queue.hpp>
#include <astia/fs.hpp>
#include <astia/fs/ready.hpp>
#include <astia/init.hpp>
#include <astia/mm/shptr.hpp>

#include "../dev/state.hpp"
#include "event_publisher.hpp"
#include "event_queue.hpp"

namespace astia::input {
    void publish_key(key code, bool pressed, const modifiers& state);
    void publish_pointer(pointer_event event);

    namespace {
        constexpr u32 poll_in = 0x001;

        u32 modifier_mask(const modifiers& state) {
            u32 mask = 0;

            if (state.shift())
                mask |= ASTIA_INPUT_SHIFT;

            if (state.ctrl())
                mask |= ASTIA_INPUT_CTRL;

            if (state.alt())
                mask |= ASTIA_INPUT_ALT;

            if (state.gui())
                mask |= ASTIA_INPUT_GUI;

            if (state.caps_lock)
                mask |= ASTIA_INPUT_CAPS;

            if (state.num_lock)
                mask |= ASTIA_INPUT_NUM;

            if (state.scroll_lock)
                mask |= ASTIA_INPUT_SCROLL;

            return mask;
        }
    } // namespace

    namespace {
        /// /dev/input0: the kernel input core's event stream.  One
        /// instance is registered on the device node; every open shares it.
        class event_file final : public fs::file,
                                 public fs::readable,
                                 public fs::pollable {
            public:
            optional<fs::readable&> as_readable() override {
                return *this;
            }

            optional<fs::pollable&> as_pollable() override {
                return *this;
            }

            core::task<i64> readv(span<const fs::buffer> buffers, u64 offset,
                                  core::cltoken token, bool nonblock) override;
            u32             poll(u32 events, u32 flags) override;
            fs::file_mode   mode() const override;

            void push(astia_input_event event);

            private:
            event_queue      _queue{};
            core::wait_queue _waiters{};
            core::spinlock   _lock{};
        };
    } // namespace

    struct input_event_state {
        event_file file{};
    };

    namespace {
        event_file& event() {
            return astia::dev::detail::field(astia::dev::detail::state().input_event)
                .file;
        }

        core::task<i64> event_file::readv(span<const fs::buffer> buffers, u64,
                                          core::cltoken token, bool nonblock) {
            for (usz index = 0; index < buffers.size(); ++index) {
                if (buffers[index].length != 0 &&
                    buffers[index].length < sizeof(astia_input_event))
                    co_return -EINVAL;
            }

            while (true) {
                const u64 generation = _waiters.generation();

                {
                    arch::interrupt_spinlock_guard guard(_lock);

                    if (_queue.count() != 0 || _queue.dropped() != 0) {
                        usz total = 0;

                        for (usz index = 0; index < buffers.size(); ++index) {
                            auto* out = static_cast<u8*>(buffers[index].data);

                            usz room = buffers[index].length;

                            while (room >= sizeof(astia_input_event)) {
                                astia_input_event event{};

                                if (!_queue.pop(event))
                                    break;

                                __builtin_memcpy(out, &event, sizeof event);

                                out += sizeof event;
                                room -= sizeof event;
                                total += sizeof event;
                            }
                        }

                        co_return static_cast<i64>(total);
                    }
                }

                if (nonblock)
                    co_return error_t::eagain;

                if (token.canceled())
                    co_return error_t::ecanceled;

                const auto woke = co_await _waiters.wait(poll_in, generation, token);
                if (!woke)
                    co_return error_t::ecanceled;
            }
        }

        u32 event_file::poll(u32 events, u32) {
            arch::interrupt_spinlock_guard guard(_lock);

            u32 ready = 0;

            if (_queue.count() != 0 || _queue.dropped() != 0)
                ready |= poll_in;

            return ready & events;
        }

        fs::file_mode event_file::mode() const {
            return fs::file_mode(fs::file_type::character,
                                 fs::default_character_device_permissions);
        }

        void event_file::push(astia_input_event event) {
            {
                arch::interrupt_spinlock_guard guard(_lock);

                _queue.push(event);
            }

            _waiters.wake(poll_in);
            fs::notify_ready(this);
        }

        core::task<void> step_input_event(init::context&) {
            event_file& instance = event();

            fs::device_node_descriptor descriptor{};

            descriptor.name        = "input0";
            descriptor.node        = mm::shptr<fs::file>::borrowed(&instance);
            descriptor.type        = fs::file_type::character;
            descriptor.permissions = fs::file_permissions{0600};
            descriptor.capabilities =
                static_cast<u32>(fs::device_node_capability::readable) |
                static_cast<u32>(fs::device_node_capability::pollable);

            fs::device_node_handle handle{};

            if (fs::register_device_node(descriptor, handle) < 0)
                co_return error_t::eio;

            set_event_publisher(&publish_key);
            set_pointer_publisher(&publish_pointer);

            co_return error_t::enone;
        }
    } // namespace

    void publish_key(key code, bool pressed, const modifiers& state) {
        astia_input_event record{};

        record.type      = ASTIA_INPUT_KEY;
        record.code      = static_cast<u32>(code);
        record.value     = pressed ? 1 : 0;
        record.modifiers = modifier_mask(state);

        event().push(record);
    }

    void publish_pointer(pointer_event sample) {
        // One sample is four records naming one field each: consumers group
        // them by the documented X, Y, WHEEL, BUTTONS order.
        astia_input_event record{};

        record.type  = ASTIA_INPUT_POINTER;
        record.code  = ASTIA_INPUT_POINTER_X;
        record.value = static_cast<u32>(static_cast<i32>(sample.dx));

        event().push(record);

        record.code  = ASTIA_INPUT_POINTER_Y;
        record.value = static_cast<u32>(static_cast<i32>(sample.dy));

        event().push(record);

        record.code  = ASTIA_INPUT_POINTER_WHEEL;
        record.value = static_cast<u32>(static_cast<i32>(sample.wheel));

        event().push(record);

        record.code  = ASTIA_INPUT_POINTER_BUTTONS;
        record.value = sample.buttons;

        event().push(record);
    }
} // namespace astia::input

ASTIA_INIT_STEP(devices, input_event, astia::input::step_input_event, "fs")
