#include "virtual_terminal.hpp"

#include <astia/api/errno.h>
#include <astia/api/vt.h>
#include <astia/atomic.hpp>
#include <astia/core/name.hpp>
#include <astia/dev/chr/chrdev.hpp>
#include <astia/fs.hpp>
#include <astia/mm/shptr.hpp>

#include "../../console.hpp"
#include "../../device_file.hpp"
#include "framebuffer_console.hpp"
#include "virtual_tty.hpp"

#include <new>

namespace astia::dev {
    namespace {
        class active_tty_device;
        class vt_backend;

        struct vt_slot {
            virtual_tty* tty     = nullptr;
            device_file* file    = nullptr;
            vt_backend*  backend = nullptr;
            char         name[16]{};
        };

        struct vt_manager {
            vt_slot            slots[virtual_terminal_limit]{};
            u32                count        = 0;
            u32                active       = 0;
            bool               initialized  = false;
            active_tty_device* control      = nullptr;
            device_file*       control_file = nullptr;
        };

        constinit vt_manager manager;

        virtual_tty* active_tty() {
            const u32 active =
                astia::atomic_ref<u32>(manager.active).load(astia::memory_order::acquire);

            return active < manager.count ? manager.slots[active].tty : nullptr;
        }

        /// The backend of the VT that owns the visible screen: kernel
        /// diagnostics and the tty write path both end up here.
        class vt_backend final : public console_backend {
            public:
            explicit vt_backend(framebuffer_console& display) : _display(display) {}

            bool initialize() {
                if (!_display.attach(_renderer))
                    return false;

                // Every VT starts hidden; the manager shows the active one.
                _renderer.set_visible(false);

                return true;
            }

            bool write_byte(u8 byte) override {
                return _renderer.write_byte(byte);
            }

            void flush() override {
                if (_renderer.visible())
                    _display.flush();
            }

            bool window_size(u32& columns, u32& rows) const override {
                if (!_renderer.ready())
                    return false;

                columns = _renderer.columns();
                rows    = _renderer.rows();

                return true;
            }

            void set_visible(bool visible) {
                _renderer.set_visible(visible);
            }

            private:
            framebuffer_console& _display;
            framebuffer_renderer _renderer;
        };

        vt_backend* active_backend() {
            const u32 active =
                astia::atomic_ref<u32>(manager.active).load(astia::memory_order::acquire);

            return active < manager.count ? manager.slots[active].backend : nullptr;
        }

        class active_console final : public console_backend {
            public:
            bool write_byte(u8 byte) override {
                vt_backend* backend = active_backend();

                return backend != nullptr && backend->write_byte(byte);
            }

            void flush() override {
                vt_backend* backend = active_backend();

                if (backend != nullptr)
                    backend->flush();
            }

            bool window_size(u32& columns, u32& rows) const override {
                vt_backend* backend = active_backend();

                return backend != nullptr && backend->window_size(columns, rows);
            }
        };

        constinit active_console console_router;

        /// `/dev/tty0`: reads and writes follow the active VT, and the VT
        /// ioctls switch it.
        class active_tty_device final : public chrdev {
            public:
            active_tty_device() : chrdev("tty0", dv_char | dv_tty | dv_sync) {}

            long read(void* buffer, u32 length, u64 offset) override {
                virtual_tty* tty = active_tty();

                return tty != nullptr ? tty->read(buffer, length, offset) : -ENODEV;
            }

            long write(const void* buffer, u32 length, u64 offset) override {
                virtual_tty* tty = active_tty();

                return tty != nullptr ? tty->write(buffer, length, offset) : -ENODEV;
            }

            long submit(io::request& request) override {
                virtual_tty* tty = active_tty();

                return tty != nullptr ? tty->submit(request) : -ENODEV;
            }

            u32 poll(u32 events, u32 flags) override {
                virtual_tty* tty = active_tty();

                return tty != nullptr ? tty->poll(events, flags) : 0;
            }

            long ioctl(u64 request, void* argument, usz size) override {
                if (request == VT_ACTIVATE || request == VT_WAITACTIVE) {
                    if (argument == nullptr || size < sizeof(int))
                        return -EINVAL;

                    int number = *static_cast<int*>(argument);
                    if (number == 0)
                        number = static_cast<int>(virtual_terminal_active()) + 1;

                    if (number < 1 || static_cast<u32>(number - 1) >= manager.count)
                        return -EINVAL;

                    return virtual_terminal_switch(static_cast<u32>(number - 1))
                               ? 0
                               : -EINVAL;
                }

                if (request == VT_GETSTATE) {
                    if (argument == nullptr || size < sizeof(struct vt_stat))
                        return -EINVAL;

                    auto* state = static_cast<struct vt_stat*>(argument);

                    state->v_active =
                        static_cast<unsigned short>(virtual_terminal_active() + 1);
                    state->v_signal = 0;
                    state->v_state  = static_cast<unsigned short>(
                        manager.count >= 16 ? 0xffff : (1u << manager.count) - 1);

                    return 0;
                }

                virtual_tty* tty = active_tty();

                return tty != nullptr ? tty->ioctl(request, argument, size) : -ENODEV;
            }

            long acquire_controlling_terminal(i32 group) override {
                virtual_tty* tty = active_tty();

                return tty != nullptr ? tty->acquire_controlling_terminal(group)
                                      : -ENODEV;
            }

            long flush() override {
                virtual_tty* tty = active_tty();

                return tty != nullptr ? tty->flush() : -ENODEV;
            }
        };

        bool register_node(const char* name, fs::file* file) {
            fs::device_node_descriptor descriptor{};

            descriptor.name        = name;
            descriptor.node        = mm::shptr<fs::file>::borrowed(file);
            descriptor.type        = fs::file_type::character;
            descriptor.permissions = fs::default_character_device_permissions;
            descriptor.capabilities =
                static_cast<u32>(fs::device_node_capability::readable) |
                static_cast<u32>(fs::device_node_capability::writable) |
                static_cast<u32>(fs::device_node_capability::pollable) |
                static_cast<u32>(fs::device_node_capability::ioctlable);

            fs::device_node_handle handle{};

            return fs::register_device_node(descriptor, handle) >= 0;
        }
    } // namespace

    u32 virtual_terminal_count() {
        return manager.count;
    }

    u32 virtual_terminal_active() {
        return astia::atomic_ref<u32>(manager.active).load(astia::memory_order::acquire);
    }

    virtual_tty* virtual_terminal_active_tty() {
        return active_tty();
    }

    bool virtual_terminal_switch(u32 index) {
        if (index >= manager.count)
            return false;

        const u32 previous =
            astia::atomic_ref<u32>(manager.active).load(astia::memory_order::acquire);

        if (index == previous)
            return true;

        if (manager.slots[previous].backend != nullptr)
            manager.slots[previous].backend->set_visible(false);

        astia::atomic_ref<u32>(manager.active).store(index, astia::memory_order::release);

        if (manager.slots[index].backend != nullptr)
            manager.slots[index].backend->set_visible(true);

        return true;
    }

    bool virtual_terminal_input(u8 byte) {
        virtual_tty* tty = active_tty();

        return tty != nullptr && tty->inject_input(byte);
    }

    bool virtual_terminal_usb_input(const void* buffer, u32 length) {
        if (buffer == nullptr && length != 0)
            return false;

        const auto* bytes = static_cast<const u8*>(buffer);

        bool accepted = true;

        for (u32 index = 0; index < length; ++index) {
            accepted = virtual_terminal_input(bytes[index]) && accepted;
        }

        return accepted;
    }

    bool virtual_terminal_init(framebuffer_console* display) {
        if (manager.initialized)
            return true;

        const u32 wanted = display != nullptr ? virtual_terminal_limit : 1;

        for (u32 index = 0; index < wanted; ++index) {
            const auto allocated =
                core::name::get_terminal<core::name::terminal::virtual_tty>();
            if (!allocated)
                return false;

            vt_slot& slot = manager.slots[index];

            u32 used = 0;

            while (used + 1 < sizeof slot.name && allocated.text[used] != '\0') {
                slot.name[used] = allocated.text[used];

                ++used;
            }

            slot.name[used] = '\0';

            slot.tty = new (std::nothrow) virtual_tty(slot.name);

            if (slot.tty == nullptr)
                return false;

            slot.file = new (std::nothrow) device_file(slot.tty);

            if (slot.file == nullptr)
                return false;

            if (display != nullptr) {
                slot.backend = new (std::nothrow) vt_backend(*display);

                if (slot.backend == nullptr || !slot.backend->initialize())
                    return false;

                slot.tty->bind_backend(slot.backend);
            }

            if (!register_node(slot.name, slot.file))
                return false;

            slot.tty->bind_ready_file(slot.file);
        }

        manager.count       = wanted;
        manager.initialized = true;

        if (display != nullptr) {
            manager.control = new (std::nothrow) active_tty_device;

            if (manager.control == nullptr)
                return false;

            manager.control_file = new (std::nothrow) device_file(manager.control);

            if (manager.control_file == nullptr)
                return false;

            if (!register_node("tty0", manager.control_file))
                return false;
        }

        if (manager.slots[0].backend != nullptr)
            manager.slots[0].backend->set_visible(true);

        return true;
    }

    bool virtual_terminal_register_console() {
        if (!manager.initialized)
            return false;

        if (!framebuffer_console_enabled())
            return true;

        if (manager.control == nullptr)
            return false;

        if (!select_console_backend(&console_router))
            return false;

        return select_console_path("/dev/tty0");
    }

    bool virtual_terminal_bind_serial(console_backend* backend) {
        if (backend == nullptr)
            return false;

        if (!virtual_terminal_init(nullptr))
            return false;

        manager.slots[0].tty->bind_backend(backend);

        if (!register_node("console", manager.slots[0].file))
            return false;

        return select_console_path("/dev/console");
    }
} // namespace astia::dev
