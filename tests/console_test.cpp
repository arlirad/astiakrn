#include "support/test.hpp"

#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif
#ifdef RENAME_WHITEOUT
#undef RENAME_WHITEOUT
#endif

#include "../src/dev/console.hpp"

#include <cstring>

namespace {
    const char* opened_path = nullptr;
}

namespace astia::fs {
    mm::shptr<open_file> open(const char* path, u32, long*) {
        opened_path = path;

        return mm::shptr<open_file>(new open_file(path, file_mode{}));
    }

    open_file::~open_file() {}

    // This test mocks the filesystem, so it does not link the heap-backed
    // descriptor path implementation.  It captures `path` directly above and
    // never reads open_file::path().
    void open_file::set_path(const char*) {}
}

ASTIA_TEST(console_open_requires_registered_console) {
    ASTIA_CHECK(astia::dev::selected_console_path() == nullptr);
    ASTIA_CHECK(!astia::dev::open_console(0));
}

ASTIA_TEST(console_open_uses_registered_nondefault_console) {
    constexpr char path[] = "/dev/ttyS7";

    ASTIA_CHECK(astia::dev::register_console(path));
    ASTIA_CHECK(std::strcmp(astia::dev::selected_console_path(), path) == 0);

    auto value = astia::dev::open_console(0);

    ASTIA_CHECK(value);
    ASTIA_CHECK(opened_path == astia::dev::selected_console_path());
}

namespace {
    struct counting_backend final : astia::dev::console_backend {
        unsigned bytes = 0;

        bool write_byte(astia::u8) override {
            ++bytes;

            return true;
        }
    };

    // Static so the console keeps valid backends across test cases.
    counting_backend serial_backend;
    counting_backend framebuffer_backend;
}

ASTIA_TEST(console_backend_replacement_keeps_a_diagnostic_mirror) {
    serial_backend.bytes      = 0;
    framebuffer_backend.bytes = 0;

    ASTIA_CHECK(astia::dev::register_console("/dev/ttyS0", &serial_backend));
    ASTIA_CHECK(astia::dev::select_console_backend(&framebuffer_backend));
    ASTIA_CHECK(astia::dev::console_putc('a'));

    ASTIA_CHECK(framebuffer_backend.bytes == 1);
    ASTIA_CHECK(serial_backend.bytes == 1);
}

ASTIA_TEST(console_mirror_putc_skips_the_selected_backend) {
    serial_backend.bytes      = 0;
    framebuffer_backend.bytes = 0;

    ASTIA_CHECK(astia::dev::register_console("/dev/ttyS1", &serial_backend));
    ASTIA_CHECK(astia::dev::select_console_backend(&framebuffer_backend));
    ASTIA_CHECK(astia::dev::console_mirror_putc('b'));

    ASTIA_CHECK(framebuffer_backend.bytes == 0);
    ASTIA_CHECK(serial_backend.bytes == 1);
}

ASTIA_TEST(console_handover_replays_retained_output_without_mirror_duplicates) {
    counting_backend serial;
    counting_backend discarded;
    counting_backend graphical;

    // The console history is shared with the earlier cases in this file;
    // drain it into a throwaway backend so this case starts at a known
    // cursor.
    ASTIA_CHECK(astia::dev::console_handover(&discarded));
    ASTIA_CHECK(astia::dev::register_console("/dev/ttyS0", &serial));

    constexpr char text[] = "boot";

    for (const char* p = text; *p != '\0'; ++p) {
        ASTIA_CHECK(astia::dev::console_putc(static_cast<astia::u8>(*p)));
    }

    ASTIA_CHECK(serial.bytes == sizeof(text) - 1);

    ASTIA_CHECK(astia::dev::console_handover(&graphical));

    ASTIA_CHECK(graphical.bytes == sizeof(text) - 1);
    ASTIA_CHECK(serial.bytes == sizeof(text) - 1);

    ASTIA_CHECK(astia::dev::console_putc('!'));

    ASTIA_CHECK(graphical.bytes == sizeof(text));
    ASTIA_CHECK(serial.bytes == sizeof(text));
}

namespace {
    struct recording_backend final : astia::dev::console_backend {
        std::vector<char> data;

        bool write_byte(astia::u8 byte) override {
            data.push_back(static_cast<char>(byte));

            return true;
        }
    };
} // namespace

ASTIA_TEST(console_handover_keeps_only_the_bounded_tail) {
    counting_backend serial;

    ASTIA_CHECK(astia::dev::register_console("/dev/ttyS0", &serial));

    // Write more than the history can retain, so the replayed window must be
    // a suffix of the pattern rather than the whole run.
    constexpr unsigned total = 20000;

    for (unsigned i = 0; i < total; ++i) {
        ASTIA_CHECK(astia::dev::console_putc(static_cast<astia::u8>('a' + i % 26)));
    }

    recording_backend graphical;

    ASTIA_CHECK(astia::dev::console_handover(&graphical));

    ASTIA_CHECK(!graphical.data.empty());
    ASTIA_CHECK(graphical.data.size() < total);

    const unsigned retained = static_cast<unsigned>(graphical.data.size());

    bool sequential = true;

    for (unsigned i = 0; i < retained; ++i) {
        sequential =
            sequential &&
            graphical.data[i] == static_cast<char>('a' + (total - retained + i) % 26);
    }

    ASTIA_CHECK(sequential);
}
