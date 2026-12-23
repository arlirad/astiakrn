#include "usb_acm.hpp"

#include <astia/log.hpp>

#include "../../../sys/aio.hpp"
#include "../../device_file.hpp"

namespace astia::dev {
    namespace {
        // Function-local: a namespace-scope usb_acm would register its
        // destructor in .init_array, and the x86_64 entry runs no static
        // constructors (astiakrn#419/#1255).  The terminal lives as long as
        // the machine does.  First use is single-threaded (boot), and the
        // kernel builds with -fno-threadsafe-statics, so the .bss guard needs
        // no lock.
        usb_acm& acm_terminal() {
            static usb_acm value{"acm"};

            return value;
        }

        /// The file object is function-local: a namespace-scope device_file
        /// would register its destructor from a boot-time initializer, and
        /// the kernel keeps its constructor allowlist for objects that
        /// genuinely need one.
        device_file& acm_file() {
            static device_file file{&acm_terminal()};

            return file;
        }

        bool register_acm_node(const char* name) {
            fs::device_node_descriptor descriptor{};

            descriptor.name        = name;
            descriptor.node        = mm::shptr<fs::file>::borrowed(&acm_file());
            descriptor.type        = fs::file_type::character;
            descriptor.permissions = fs::default_character_device_permissions;
            descriptor.capabilities =
                static_cast<u32>(fs::device_node_capability::readable) |
                static_cast<u32>(fs::device_node_capability::writable) |
                static_cast<u32>(fs::device_node_capability::pollable) |
                static_cast<u32>(fs::device_node_capability::ioctlable);

            fs::device_node_handle handle{};

            return fs::register_device_node(descriptor, handle) == 0;
        }
    } // namespace

    usb_acm& usb_acm_terminal() {
        return acm_terminal();
    }

    u32 usb_acm::input_space() {
        arch::interrupt_spinlock_guard guard(_state_lock);

        const u32 head = _rx_head;
        const u32 tail = _rx_tail;

        return (tail - head - 1) & (rx_capacity_bytes - 1);
    }

    u32 usb_acm::input(const u8* data, u32 length) {
        u32 taken = 0;

        while (taken < length) {
            const tty_input_result result = tty_receive(data[taken]);

            if (result == tty_input_result::blocked)
                break;

            ++taken;

            if (result == tty_input_result::ready)
                tty_input_ready();
        }

        return taken;
    }

    u32 usb_acm::output(u8* data, u32 capacity) {
        arch::interrupt_spinlock_guard guard(_tx_lock);

        u32 count = 0;

        while (count < capacity && _tx_tail != _tx_head) {
            data[count++] = _tx[_tx_tail];
            _tx_tail      = (_tx_tail + 1) & tx_mask;
        }

        return count;
    }

    bool usb_acm::output_pending() {
        arch::interrupt_spinlock_guard guard(_tx_lock);

        return _tx_tail != _tx_head;
    }

    void usb_acm::output_done() {
        tty_ready();
    }

    void usb_acm::bind_ready_file(fs::file* file) {
        _ready_file = file;
    }

    void usb_acm::bind_wake(usb_acm_wake wake, void* context) {
        _wake         = wake;
        _wake_context = context;
    }

    void usb_acm_set_wake(usb_acm_wake wake, void* context) {
        acm_terminal().bind_wake(wake, context);
    }

    void usb_acm::tty_ready() {
        if (_ready_file != nullptr)
            sys::io_device_ready_context(_ready_file);
    }

    void usb_acm::tty_input_space() {
        if (_wake != nullptr)
            _wake(_wake_context);
    }

    void usb_acm::tty_flush_output() {
        if (_wake != nullptr)
            _wake(_wake_context);
    }

    bool usb_acm::tty_putc(u8 byte) {
        arch::interrupt_spinlock_guard guard(_tx_lock);

        const u32 next = (_tx_head + 1) & tx_mask;

        if (next == _tx_tail)
            return false;

        _tx[_tx_head] = byte;
        _tx_head      = next;

        return true;
    }

    bool usb_acm::tty_output_ready() const {
        arch::interrupt_spinlock_guard guard(_tx_lock);

        return ((_tx_head + 1) & tx_mask) != _tx_tail;
    }

    long usb_acm::tty_speed(speed_t speed) {
        // No line rate on a USB link: every speed index is accepted.
        (void) speed;

        return 0;
    }

    bool usb_acm_init(const char* name) {
        if (name == nullptr || !register_acm_node(name))
            return false;

        acm_terminal().bind_ready_file(&acm_file());

        return true;
    }

    u32 usb_acm_input_space() {
        return acm_terminal().input_space();
    }

    u32 usb_acm_input(const u8* data, u32 length) {
        return acm_terminal().input(data, length);
    }

    u32 usb_acm_output(u8* data, u32 capacity) {
        return acm_terminal().output(data, capacity);
    }

    bool usb_acm_output_pending() {
        return acm_terminal().output_pending();
    }

    void usb_acm_output_done() {
        acm_terminal().output_done();
    }
} // namespace astia::dev
