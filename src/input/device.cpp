#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/timer.hpp>
#include <astia/dev/tty_input.hpp>
#include <astia/input/device.hpp>

#include "../dev/state.hpp"
#include "event_publisher.hpp"
#include "keymap.hpp"
#include "repeat.hpp"

namespace astia::input {
    struct input_device_state {
        static constexpr u32 max_devices = 4;

        enum class slot_state : u8 {
            free,
            active,
            closing,
        };

        struct device_state {
            slot_state lifecycle   = slot_state::free;
            u32        generation  = 0;
            bool       timer_armed = false;
            modifiers  mods{};
            typematic  repeat{};
            bool       held[key_count]{};
        };

        device_state   devices[max_devices]{};
        core::spinlock registry_lock;

        // A VT switch refused by the display handoff is retried on the next
        // key event instead of being dropped.  Guarded by registry_lock.
        u32 pending_terminal = ~u32{0};

        // Installed by the userspace event device (or a host test).
        event_publisher   publisher_hook         = nullptr;
        pointer_publisher pointer_publisher_hook = nullptr;
    };

    namespace {
        using device_state = input_device_state::device_state;
        using slot_state   = input_device_state::slot_state;

        constexpr u32 max_devices = input_device_state::max_devices;
        constexpr u32 no_terminal = ~u32{0};

        /// Ctrl+Alt+F1..F12 switches virtual terminals; F1 is ttv0.
        bool terminal_hotkey(key code, u32& index) {
            if (code < key::f1 || code > key::f12)
                return false;

            const u32 candidate = static_cast<u32>(code) - static_cast<u32>(key::f1);

            if (candidate >= astia::dev::tty_terminal_count())
                return false;

            index = candidate;

            return true;
        }

        input_device_state& input_devices() {
            return astia::dev::detail::field(astia::dev::detail::state().input_devices);
        }

        device_state* find_active(input_device_state& state, device_handle handle) {
            if (!handle.valid() || handle.slot >= max_devices)
                return nullptr;

            device_state& device = state.devices[handle.slot];

            if (device.lifecycle != slot_state::active ||
                device.generation != handle.generation)
                return nullptr;

            return &device;
        }

        bool emit(const byte_sequence& sequence) {
            bool accepted = true;

            for (u8 i = 0; i < sequence.length; ++i) {
                accepted = astia::dev::tty_input_write(sequence.bytes[i]) && accepted;
            }

            return accepted;
        }

        void repeat_entry(void* owner);

        /// Arms the next repeat callback. Caller holds registry_lock and the
        /// typematic deadline has already been advanced. At most one timer is
        /// queued per device: the callback clears the flag before re-arming.
        bool arm_repeat(device_state& device, u64 delay_ns) {
            if (device.timer_armed)
                return true;

            if (delay_ns == 0)
                delay_ns = 1;

            if (core::detail::arm_timer_callback(&device, &repeat_entry, delay_ns)) {
                device.timer_armed = true;

                return true;
            }

            // No timer slot: stop repeating rather than leaving the state
            // armed with nothing behind it.
            device.repeat.reset();

            return false;
        }

        void repeat_entry(void* owner) {
            auto& device = *static_cast<device_state*>(owner);
            auto& state  = input_devices();

            byte_sequence output{};

            {
                arch::interrupt_spinlock_guard guard(state.registry_lock);

                device.timer_armed = false;

                if (device.lifecycle != slot_state::active)
                    return;

                const u64 now = arch::timer_ns();

                const key repeated = device.repeat.tick(now);

                if (repeated == key::none) {
                    if (!device.repeat.armed)
                        return;

                    const u64 remaining = device.repeat.deadline_ns > now
                                              ? device.repeat.deadline_ns - now
                                              : 1;

                    (void) arm_repeat(device, remaining);

                    return;
                }

                output = translate(repeated, device.mods);

                (void) arm_repeat(device, typematic::period_ns);
            }

            (void) emit(output);
        }
    } // namespace

    void set_event_publisher(event_publisher publisher) {
        input_devices().publisher_hook = publisher;
    }

    void set_pointer_publisher(pointer_publisher publisher) {
        input_devices().pointer_publisher_hook = publisher;
    }

    device_handle open_device() {
        auto& state = input_devices();

        arch::interrupt_spinlock_guard guard(state.registry_lock);

        for (u32 slot = 0; slot < max_devices; ++slot) {
            device_state& device = state.devices[slot];

            if (device.lifecycle != slot_state::free)
                continue;

            u32 generation = device.generation + 1;
            if (generation == 0)
                generation = 1;

            device            = {};
            device.generation = generation;
            device.lifecycle  = slot_state::active;

            return {slot, generation};
        }

        return {};
    }

    void close_device(device_handle handle) {
        if (!handle.valid() || handle.slot >= max_devices)
            return;

        auto&         state  = input_devices();
        device_state& device = state.devices[handle.slot];

        {
            arch::interrupt_spinlock_guard guard(state.registry_lock);

            if (device.lifecycle != slot_state::active ||
                device.generation != handle.generation)
                return;

            device.lifecycle = slot_state::closing;

            device.repeat.reset();
        }

        // Outside the registry lock: a running callback may be waiting for it.
        (void) core::detail::quiesce_timer(&device);

        arch::interrupt_spinlock_guard guard(state.registry_lock);

        if (device.lifecycle != slot_state::closing ||
            device.generation != handle.generation)
            return;

        u32 generation = device.generation + 1;
        if (generation == 0)
            generation = 1;

        device            = {};
        device.generation = generation;
    }

    bool submit(device_handle handle, key_event event) {
        if (!event.valid())
            return false;

        auto& state = input_devices();

        byte_sequence output{};

        u32 switch_to = no_terminal;
        u32 retry     = no_terminal;

        key published_key = key::none;

        bool published_pressed = false;
        bool publish           = false;

        modifiers published_mods{};

        {
            arch::interrupt_spinlock_guard guard(state.registry_lock);

            device_state* device = find_active(state, handle);

            if (device == nullptr)
                return false;

            retry                  = state.pending_terminal;
            state.pending_terminal = no_terminal;

            const usz index = static_cast<usz>(event.code);

            if (is_modifier(event.code)) {
                apply_modifier(event.code, event.pressed, device->mods);

                published_key     = event.code;
                published_pressed = event.pressed;
                published_mods    = device->mods;
                publish           = true;
            }
            else if (is_lock(event.code)) {
                if (event.pressed && !device->held[index])
                    toggle_lock(event.code, device->mods);

                device->held[index] = event.pressed;

                published_key     = event.code;
                published_pressed = event.pressed;
                published_mods    = device->mods;
                publish           = true;
            }
            else if (!event.pressed) {
                device->held[index] = false;

                device->repeat.release(event.code);

                published_key     = event.code;
                published_pressed = false;
                published_mods    = device->mods;
                publish           = true;
            }
            else if (!device->held[index]) {
                device->held[index] = true;

                published_key     = event.code;
                published_pressed = true;
                published_mods    = device->mods;
                publish           = true;

                if (device->mods.ctrl() && device->mods.alt())
                    (void) terminal_hotkey(event.code, switch_to);

                if (switch_to == no_terminal) {
                    output = translate(event.code, device->mods);

                    device->repeat.press(event.code, arch::timer_ns());

                    (void) arm_repeat(*device, typematic::delay_ns);
                }
            }
        }

        if (publish && state.publisher_hook != nullptr)
            state.publisher_hook(published_key, published_pressed, published_mods);

        if (retry != no_terminal && !astia::dev::tty_switch_terminal(retry)) {
            arch::interrupt_spinlock_guard guard(state.registry_lock);

            state.pending_terminal = retry;
        }

        if (switch_to != no_terminal) {
            const bool switched = astia::dev::tty_switch_terminal(switch_to);

            arch::interrupt_spinlock_guard guard(state.registry_lock);

            state.pending_terminal = switched ? no_terminal : switch_to;

            return true;
        }

        return emit(output);
    }

    bool submit(device_handle handle, pointer_event event) {
        auto& state = input_devices();

        pointer_publisher publish = nullptr;

        {
            arch::interrupt_spinlock_guard guard(state.registry_lock);

            if (find_active(state, handle) == nullptr)
                return false;

            publish = state.pointer_publisher_hook;
        }

        if (publish != nullptr)
            publish(event);

        return true;
    }

    void reset_device(device_handle handle) {
        auto& state = input_devices();

        arch::interrupt_spinlock_guard guard(state.registry_lock);

        device_state* device = find_active(state, handle);

        if (device == nullptr)
            return;

        for (usz i = 0; i < key_count; ++i) {
            device->held[i] = false;
        }

        device->repeat.reset();

        if (device->timer_armed)
            (void) core::detail::disarm_timer(device);

        device->timer_armed = false;
    }
} // namespace astia::input
