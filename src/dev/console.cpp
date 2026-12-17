#include "console.hpp"

namespace astia::dev {
    namespace {
        char             selected_path[fs::path_max]{};
        bool             selected            = false;
        bool             framebuffer_console = false;
        console_backend* selected_backend    = nullptr;
        console_backend* mirror_backend      = nullptr;
    }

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

        if (selected_backend != nullptr)
            written = selected_backend->write_byte(byte);

        (void) console_mirror_putc(byte);

        return written;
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

    extern "C" void astia_init_trace(const char*, int) __attribute__((weak));

    mm::shptr<fs::open_file> open_console(u32 flags) {
        if (!selected)
            return {};

        long error = 0;

        auto file = fs::open(selected_path, flags, &error);

        if (!file && astia_init_trace != nullptr)
            astia_init_trace(selected_path, static_cast<int>(error));

        return file;
    }
} // namespace astia::dev
