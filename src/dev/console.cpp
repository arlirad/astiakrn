#include "console.hpp"

#include <astia/atomic.hpp>

namespace astia::dev {
    namespace {
        char             selected_path[fs::path_max]{};
        bool             selected            = false;
        bool             framebuffer_console = false;
        console_backend* selected_backend    = nullptr;
        console_backend* mirror_backend      = nullptr;

        /// Bytes the diagnostic console accepted, retained so a graphical
        /// terminal that takes over later can be shown the boot log it
        /// missed.  Writers claim a slot with an atomic increment and only
        /// ever touch that slot, so the ring needs no lock; a reader keeps
        /// the window bounded by never trailing the newest entry by more
        /// than the capacity.
        inline constexpr u32 history_capacity = 16384;
        char                 history[history_capacity];
        u32                  history_written  = 0;
        u32                  history_replayed = 0;

        void history_append(u8 byte) {
            const u32 sequence = astia::atomic_ref<u32>(history_written)
                                     .fetch_add(1, astia::memory_order::relaxed);

            history[sequence & (history_capacity - 1)] = static_cast<char>(byte);
        }

        /// Feed every retained byte the backend has not been given yet into
        /// it.  The diagnostic mirror is deliberately left out: the serial
        /// line already received these bytes when they happened, and
        /// replaying them into it would duplicate the log.
        void history_replay(console_backend& backend) {
            const u32 written = astia::atomic_ref<u32>(history_written)
                                    .load(astia::memory_order::acquire);

            u32 replayed = history_replayed;

            if (written - replayed > history_capacity)
                replayed = written - history_capacity;

            while (replayed != written &&
                   backend.write_byte(
                       static_cast<u8>(history[replayed & (history_capacity - 1)]))) {
                ++replayed;
            }

            history_replayed = replayed;

            backend.flush();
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

        selected_backend = backend;
        mirror_backend   = nullptr;

        return true;
    }

    bool select_console_backend(console_backend* backend) {
        if (backend == nullptr)
            return false;

        if (selected_backend != nullptr && selected_backend != backend)
            mirror_backend = selected_backend;

        selected_backend = backend;

        return true;
    }

    const char* selected_console_path() {
        return selected ? selected_path : nullptr;
    }

    bool console_backend_available() {
        return selected && selected_backend != nullptr;
    }

    bool console_putc(u8 byte) {
        bool written = false;

        if (selected_backend != nullptr) {
            written = selected_backend->write_byte(byte);
            if (written)
                history_append(byte);
        }

        (void) console_mirror_putc(byte);

        return written;
    }

    bool console_handover(console_backend* backend) {
        if (backend == nullptr)
            return false;

        if (backend != selected_backend)
            history_replay(*backend);

        return select_console_backend(backend);
    }

    bool console_mirror_putc(u8 byte) {
        if (mirror_backend == nullptr || mirror_backend == selected_backend)
            return false;

        return mirror_backend->write_byte(byte);
    }

    void console_flush() {
        if (selected_backend != nullptr)
            selected_backend->flush();
    }

    mm::shptr<fs::open_file> open_console(u32 flags) {
        return !selected ? mm::shptr<fs::open_file>{} : fs::open(selected_path, flags);
    }
} // namespace astia::dev
