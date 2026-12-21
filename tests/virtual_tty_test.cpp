#include <astia/api/vt.h>
#include <astia/arch/cpu.hpp>

#include "../src/proc/proc.hpp"
#include "../src/sys/aio.hpp"
#include "chr/tty/virtual_tty.hpp"
#include "support/test.hpp"

#include <errno.h>
#include <poll.h>
#include <string>

namespace astia::arch {
    namespace {
        bool interrupts_open = true;
    }

    void cpu::interrupts() {
        interrupts_open = true;
    }

    void cpu::nointerrupts() {
        interrupts_open = false;
    }

    bool cpu::check_interrupts() {
        return interrupts_open;
    }
}

namespace astia::proc {
    terminal_access_result terminal_read_allowed(const io::submitter&, pgrp_t) {
        return terminal_access_result::allowed;
    }

    terminal_access_result terminal_write_allowed(const io::submitter&, pgrp_t, bool) {
        return terminal_access_result::allowed;
    }

    terminal_access_result terminal_set_foreground_allowed(pgrp_t, pgrp_t) {
        return terminal_access_result::allowed;
    }
}

namespace astia::sys {
    void io_device_ready_context(const io_device*) {}
}

namespace astia::dev {
    astia::u64 last_vt_request = 0;

    long virtual_terminal_ioctl(astia::u64 request, void*, astia::usz) {
        last_vt_request = request;

        return request == VT_ACTIVATE ? 0 : -ENOTTY;
    }
}

namespace astia::fs {
    mm::shptr<open_file> open(const char*, u32, long*) {
        return {};
    }
}

namespace {
    class test_console final : public astia::dev::console_backend {
        public:
        bool write_byte(astia::u8 byte) override {
            output.push_back(static_cast<char>(byte));
            return true;
        }

        std::string output;
    };

    void set_raw(astia::dev::virtual_tty& tty) {
        struct termios value {};

        ASTIA_CHECK(tty.ioctl(TCGETS, &value, sizeof(value)) == 0);

        value.c_iflag     = 0;
        value.c_oflag     = 0;
        value.c_lflag     = 0;
        value.c_cc[VMIN]  = 1;
        value.c_cc[VTIME] = 0;

        ASTIA_CHECK(tty.ioctl(TCSETS, &value, sizeof(value)) == 0);
    }
}

ASTIA_TEST(virtual_tty_rejects_output_without_console) {
    astia::dev::virtual_tty tty{"test-ttv"};

    const char value[] = "x";

    ASTIA_CHECK(tty.write(value, 1, 0) == -ENODEV);
    ASTIA_CHECK(tty.poll(POLLOUT, 0) == 0);
}

ASTIA_TEST(virtual_tty_has_independent_state_and_console_output) {
    test_console sink;

    ASTIA_CHECK(astia::dev::register_console("/dev/console", &sink));

    astia::dev::virtual_tty tty{"test-ttv"};

    astia::dev::virtual_tty& first_open  = tty;
    astia::dev::virtual_tty& second_open = tty;

    set_raw(first_open);

    const char text[] = "x\n";

    ASTIA_CHECK(first_open.write(text, 2, 0) == 2);
    ASTIA_CHECK(sink.output == "x\n");

    ASTIA_CHECK(second_open.inject_input('a'));
    ASTIA_CHECK((first_open.poll(POLLIN, 0) & POLLIN) != 0);

    char result[2]{};

    ASTIA_CHECK(first_open.read(result, sizeof(result), 0) == 1);
    ASTIA_CHECK(result[0] == 'a');
    ASTIA_CHECK(second_open.poll(POLLIN, 0) == 0);
}

ASTIA_TEST(virtual_tty_forwards_vt_ioctls) {
    astia::dev::virtual_tty tty{"test-ttv"};

    int number = 2;

    ASTIA_CHECK(tty.ioctl(VT_ACTIVATE, &number, sizeof number) == 0);
    ASTIA_CHECK(astia::dev::last_vt_request == VT_ACTIVATE);
}

ASTIA_TEST(virtual_tty_ioctl_owns_foreground_group) {
    astia::dev::virtual_tty tty{"test-ttv"};
    astia::i32              group = 23;

    ASTIA_CHECK(tty.ioctl(TIOCSPGRP, &group, sizeof(group)) == 0);

    group = 0;

    ASTIA_CHECK(tty.ioctl(TIOCGPGRP, &group, sizeof(group)) == 0);
    ASTIA_CHECK(group == 23);
}

ASTIA_TEST(console_handoff_gates_backend_flushes) {
    // Process-lifetime backend: selecting it changes global console state
    // for the rest of this test binary, so it must not be a stack object.
    struct counting_backend final : astia::dev::console_backend {
        bool write_byte(astia::u8) override {
            return true;
        }

        void flush() override {
            ++flushes;
        }

        astia::u32 flushes = 0;
    };

    static counting_backend backend;

    ASTIA_CHECK(astia::dev::select_console_backend(&backend));

    const astia::u32 before = backend.flushes;

    astia::dev::console_flush();
    ASTIA_CHECK(backend.flushes == before + 1);

    ASTIA_CHECK(astia::dev::console_handoff_suspend(nullptr, nullptr));
    ASTIA_CHECK(!astia::dev::console_handoff_suspend(nullptr, nullptr));
    astia::dev::console_flush();
    ASTIA_CHECK(backend.flushes == before + 1);

    astia::dev::console_handoff_resume(nullptr, nullptr);
    astia::dev::console_flush();
    ASTIA_CHECK(backend.flushes == before + 2);
}
