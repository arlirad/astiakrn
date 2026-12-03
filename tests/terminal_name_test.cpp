#include <astia/fs/open_file.hpp>

#include "../src/proc/terminal_name.hpp"
#include "mm_arena.hpp"
#include "test.hpp"

#include <cstring>

namespace astia::fs {
    // The test only owns a path, never a backing file.  The empty body still
    // runs the member destructors, so the heap-backed path buffer is released.
    open_file::~open_file() {}
} // namespace astia::fs

namespace {
    void initialize() {
        (void) astia_test::init_mm_world();
    }
} // namespace

ASTIA_TEST(terminal_name_copies_the_path) {
    initialize();

    astia::fs::open_file terminal("/dev/tty0", astia::fs::file_mode{});

    char out[32]{};

    ASTIA_CHECK(astia::proc::terminal_name(terminal, out, sizeof out));
    ASTIA_CHECK(std::strcmp(out, "/dev/tty0") == 0);
}

ASTIA_TEST(terminal_name_is_bounded_and_terminated) {
    initialize();

    astia::fs::open_file terminal("/dev/tty0", astia::fs::file_mode{});

    char out[6]{};

    ASTIA_CHECK(astia::proc::terminal_name(terminal, out, sizeof out));
    ASTIA_CHECK(std::strcmp(out, "/dev/") == 0);
}

ASTIA_TEST(terminal_name_rejects_missing_path_or_buffer) {
    initialize();

    astia::fs::open_file missing("", astia::fs::file_mode{});
    astia::fs::open_file tty("/dev/tty0", astia::fs::file_mode{});

    char out[32]{};

    ASTIA_CHECK(!astia::proc::terminal_name(missing, out, sizeof out));
    ASTIA_CHECK(out[0] == '\0');
    ASTIA_CHECK(!astia::proc::terminal_name(tty, out, 0));
    ASTIA_CHECK(!astia::proc::terminal_name(tty, nullptr, sizeof out));
}
