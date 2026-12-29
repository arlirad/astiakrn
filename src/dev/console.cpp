#include "console.hpp"

#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>

namespace astia::dev {
    namespace {
        char             selected_path[fs::path_max]{};
        bool             selected            = false;
        bool             framebuffer_console = false;
        console_backend* selected_backend    = nullptr;
        console_backend* mirror_backend      = nullptr;
        bool             mirror_enabled      = true;

        /// Bytes the diagnostic console accepted, retained so a graphical
        /// terminal that takes over later can be shown the boot log it
        /// missed.  Every access holds `history_lock` with interrupts
        /// masked, which both publishes a byte before its index becomes
        /// visible and keeps the handover from interleaving with live
        /// output.
        inline constexpr u32 history_capacity = 16384;
        char                 history[history_capacity];
        u32                  history_head  = 0;
        u32                  history_count = 0;
        /// A handover found the new backend refusing bytes: the retained
        /// suffix is a backlog, and new output queues behind it instead of
        /// overtaking it.
        bool           history_backlog = false;
        core::spinlock history_lock;
        /// A display handoff owns the surface: writers may still update
        /// renderer cells, but nothing may flush to the scanout.
        bool handoff_active = false;

        u32 history_index(u32 offset) {
            return (history_head + offset) & (history_capacity - 1);
        }

        /// Append one byte, dropping the oldest when the ring is full: the
        /// history is bounded by design and only ever a diagnostic aid.
        void history_append_locked(u8 byte) {
            if (history_count == history_capacity) {
                history_head = (history_head + 1) & (history_capacity - 1);

                --history_count;
            }

            history[history_index(history_count)] = static_cast<char>(byte);

            ++history_count;
        }

        /// Deliver the retained bytes to `backend` in order.  Accepted bytes
        /// leave the ring; the first refused byte and everything behind it
        /// stay for a later retry.
        bool history_drain_locked(console_backend& backend) {
            while (history_count != 0) {
                const u8 byte = static_cast<u8>(history[history_head]);

                if (!backend.write_byte(byte))
                    return false;

                history_head = (history_head + 1) & (history_capacity - 1);

                --history_count;
            }

            return true;
        }

        void select_backend_locked(console_backend* backend) {
            if (selected_backend != nullptr && selected_backend != backend)
                mirror_backend = selected_backend;

            selected_backend = backend;
        }

        bool mirror_putc_locked(u8 byte) {
            if (!mirror_enabled || mirror_backend == nullptr ||
                mirror_backend == selected_backend)
                return false;

            return mirror_backend->write_byte(byte);
        }
    } // namespace

    void set_framebuffer_console(bool enabled) {
        framebuffer_console = enabled;
    }

    bool framebuffer_console_enabled() {
        return framebuffer_console;
    }

    bool select_console_path(const char* canonical_path) {
        if (canonical_path == nullptr || canonical_path[0] == '\0')
            return false;

        u32 index = 0;

        for (; index + 1 < fs::path_max && canonical_path[index] != '\0'; ++index) {
            selected_path[index] = canonical_path[index];
        }

        if (canonical_path[index] != '\0')
            return false;

        selected_path[index] = '\0';
        selected             = true;

        return true;
    }

    bool register_console(const char* canonical_path) {
        return register_console(canonical_path, nullptr);
    }

    bool register_console(const char* canonical_path, console_backend* backend) {
        if (!select_console_path(canonical_path))
            return false;

        arch::interrupt_spinlock_guard guard(history_lock);

        selected_backend = backend;
        mirror_backend   = nullptr;

        return true;
    }

    bool select_console_backend(console_backend* backend) {
        if (backend == nullptr)
            return false;

        arch::interrupt_spinlock_guard guard(history_lock);

        select_backend_locked(backend);

        return true;
    }

    const char* selected_console_path() {
        return selected ? selected_path : nullptr;
    }

    bool console_backend_available() {
        arch::interrupt_spinlock_guard guard(history_lock);

        return selected && selected_backend != nullptr;
    }

    bool console_putc(u8 byte) {
        arch::interrupt_spinlock_guard guard(history_lock);

        if (history_backlog && selected_backend != nullptr &&
            history_drain_locked(*selected_backend))
            history_backlog = false;

        bool written = false;

        if (selected_backend != nullptr) {
            if (history_backlog) {
                // The backend still refuses older output: queue this byte
                // behind it so the replay keeps its order.
                history_append_locked(byte);

                written = true;
            }
            else {
                written = selected_backend->write_byte(byte);
                if (written)
                    history_append_locked(byte);
            }
        }

        (void) mirror_putc_locked(byte);

        return written;
    }

    bool console_handover(console_backend* backend) {
        if (backend == nullptr)
            return false;

        {
            arch::interrupt_spinlock_guard guard(history_lock);

            if (backend != selected_backend) {
                history_backlog = !history_drain_locked(*backend);

                select_backend_locked(backend);
            }
            else if (history_backlog && history_drain_locked(*backend)) {
                history_backlog = false;
            }
        }

        backend->flush();

        return true;
    }

    bool console_mirror_putc(u8 byte) {
        arch::interrupt_spinlock_guard guard(history_lock);

        return mirror_putc_locked(byte);
    }

    void console_mirror_set_enabled(bool enabled) {
        arch::interrupt_spinlock_guard guard(history_lock);

        mirror_enabled = enabled;
    }

    void console_flush() {
        console_backend* backend = nullptr;

        {
            arch::interrupt_spinlock_guard guard(history_lock);

            if (handoff_active)
                return;

            if (history_backlog && selected_backend != nullptr &&
                history_drain_locked(*selected_backend))
                history_backlog = false;

            backend = selected_backend;
        }

        if (backend != nullptr)
            backend->flush();
    }

    bool console_handoff_suspend(bool (*operation)(void* context), void* context) {
        {
            arch::interrupt_spinlock_guard guard(history_lock);

            if (handoff_active)
                return false;

            handoff_active = true;
        }

        if (operation != nullptr && !operation(context)) {
            arch::interrupt_spinlock_guard guard(history_lock);

            handoff_active = false;

            return false;
        }

        return true;
    }

    void console_handoff_resume(bool (*operation)(void* context), void* context) {
        if (operation != nullptr)
            (void) operation(context);

        arch::interrupt_spinlock_guard guard(history_lock);

        handoff_active = false;
    }

    mm::shptr<fs::open_file> open_console(u32 flags) {
        return !selected ? mm::shptr<fs::open_file>{} : fs::open(selected_path, flags);
    }
} // namespace astia::dev
