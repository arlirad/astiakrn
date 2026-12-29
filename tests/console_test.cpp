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

#include <astia/arch/cpu.hpp>

#include "../src/dev/console.hpp"

#include <cstring>
#include <thread>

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

namespace {
    struct recording_backend final : astia::dev::console_backend {
        std::vector<char> data;

        bool write_byte(astia::u8 byte) override {
            data.push_back(static_cast<char>(byte));

            return true;
        }
    };

    struct refusing_backend final : astia::dev::console_backend {
        std::vector<char> data;
        unsigned          refusals = 0;

        bool write_byte(astia::u8 byte) override {
            if (refusals != 0) {
                --refusals;

                return false;
            }

            data.push_back(static_cast<char>(byte));

            return true;
        }
    };

    // Static so the console keeps valid backends across test cases.
    counting_backend  discard_backend;
    recording_backend graphical_backend;
    refusing_backend  backlog_backend;
    recording_backend threaded_backend;
} // namespace

ASTIA_TEST(console_handover_replays_retained_output_without_mirror_duplicates) {
    serial_backend.bytes      = 0;
    framebuffer_backend.bytes = 0;

    // The console history is shared with the earlier cases in this file;
    // drain it into a throwaway backend so this case starts at a known
    // point.
    ASTIA_CHECK(astia::dev::console_handover(&discard_backend));
    ASTIA_CHECK(astia::dev::register_console("/dev/ttyS0", &serial_backend));

    constexpr char text[] = "boot";

    for (const char* p = text; *p != '\0'; ++p) {
        ASTIA_CHECK(astia::dev::console_putc(static_cast<astia::u8>(*p)));
    }

    ASTIA_CHECK(serial_backend.bytes == sizeof(text) - 1);

    ASTIA_CHECK(astia::dev::console_handover(&framebuffer_backend));

    ASTIA_CHECK(framebuffer_backend.bytes == sizeof(text) - 1);
    ASTIA_CHECK(serial_backend.bytes == sizeof(text) - 1);

    ASTIA_CHECK(astia::dev::console_putc('!'));

    ASTIA_CHECK(framebuffer_backend.bytes == sizeof(text));
    ASTIA_CHECK(serial_backend.bytes == sizeof(text));
}

ASTIA_TEST(console_handover_keeps_only_the_bounded_tail) {
    serial_backend.bytes = 0;

    graphical_backend.data.clear();

    ASTIA_CHECK(astia::dev::register_console("/dev/ttyS0", &serial_backend));

    // Write more than the history can retain, so the replayed window must be
    // a suffix of the pattern rather than the whole run.
    constexpr unsigned total = 20000;

    for (unsigned i = 0; i < total; ++i) {
        ASTIA_CHECK(astia::dev::console_putc(static_cast<astia::u8>('a' + i % 26)));
    }

    ASTIA_CHECK(astia::dev::console_handover(&graphical_backend));

    ASTIA_CHECK(!graphical_backend.data.empty());
    ASTIA_CHECK(graphical_backend.data.size() < total);

    const unsigned retained = static_cast<unsigned>(graphical_backend.data.size());

    bool sequential = true;

    for (unsigned i = 0; i < retained; ++i) {
        sequential =
            sequential && graphical_backend.data[i] ==
                              static_cast<char>('a' + (total - retained + i) % 26);
    }

    ASTIA_CHECK(sequential);
}

ASTIA_TEST(console_handover_retries_a_refused_backlog_in_order) {
    serial_backend.bytes = 0;

    backlog_backend.data.clear();

    backlog_backend.refusals = 1;

    ASTIA_CHECK(astia::dev::console_handover(&discard_backend));
    ASTIA_CHECK(astia::dev::register_console("/dev/ttyS0", &serial_backend));

    ASTIA_CHECK(astia::dev::console_putc('a'));
    ASTIA_CHECK(astia::dev::console_putc('b'));

    // The first byte is refused, so the whole suffix stays in the ring.
    ASTIA_CHECK(astia::dev::console_handover(&backlog_backend));
    ASTIA_CHECK(backlog_backend.data.empty());

    // New output retries the backlog first and stays behind it.
    ASTIA_CHECK(astia::dev::console_putc('c'));

    ASTIA_CHECK(backlog_backend.data == std::vector<char>({'a', 'b', 'c'}));
}

ASTIA_TEST(console_handover_serializes_with_live_output) {
    serial_backend.bytes = 0;

    threaded_backend.data.clear();

    ASTIA_CHECK(astia::dev::console_handover(&discard_backend));
    ASTIA_CHECK(astia::dev::register_console("/dev/ttyS0", &serial_backend));

    constexpr unsigned writer_count = 4;
    constexpr unsigned per_writer   = 500;

    astia::atomic<bool>     start{false};
    astia::atomic<unsigned> produced{0};

    std::vector<std::thread> writers;

    for (unsigned writer = 0; writer < writer_count; ++writer) {
        writers.emplace_back([writer, &start, &produced] {
            while (!start.load(astia::memory_order::acquire)) {
                std::this_thread::yield();
            }

            for (unsigned i = 0; i < per_writer; ++i) {
                (void) astia::dev::console_putc(static_cast<astia::u8>('A' + writer));
                (void) produced.fetch_add(1, astia::memory_order::relaxed);
            }
        });
    }

    start.store(true, astia::memory_order::release);

    // Hand over while the writers are still producing, so the replay races
    // live output on both sides of the switch.
    while (produced.load(astia::memory_order::acquire) < per_writer) {
        std::this_thread::yield();
    }

    ASTIA_CHECK(astia::dev::console_handover(&threaded_backend));

    for (auto& writer : writers) {
        writer.join();
    }

    ASTIA_CHECK(astia::dev::console_putc('!'));

    // Every byte reaches the new backend exactly once: the pre-handover ones
    // through the replay, the later ones live.
    unsigned counts[writer_count]{};
    unsigned exclamations = 0;

    for (const char byte : threaded_backend.data) {
        if (byte == '!') {
            ++exclamations;

            continue;
        }

        const unsigned index =
            static_cast<unsigned>(static_cast<unsigned char>(byte)) - 'A';

        ASTIA_CHECK(index < writer_count);

        if (index < writer_count)
            ++counts[index];
    }

    ASTIA_CHECK(exclamations == 1);

    for (unsigned writer = 0; writer < writer_count; ++writer) {
        ASTIA_CHECK(counts[writer] == per_writer);
    }
}

namespace {
    struct handoff_flush_backend final : astia::dev::console_backend {
        bool write_byte(astia::u8) override {
            return true;
        }

        void flush() override {
            ++flushes;
        }

        astia::u32 flushes = 0;
    };

    struct handoff_probe {
        handoff_flush_backend* backend                 = nullptr;
        bool                   invoked                 = false;
        bool                   irqs_open               = false;
        bool                   flush_gated             = false;
        bool                   nested_suspend_accepted = false;
    };

    handoff_flush_backend handoff_backend;

    bool probe_during_suspend(void* context) {
        auto* probe = static_cast<handoff_probe*>(context);

        probe->invoked   = true;
        probe->irqs_open = astia::arch::cpu::check_interrupts();

        if (probe->irqs_open) {
            // Re-entering console code proves history_lock is not held.
            probe->nested_suspend_accepted =
                astia::dev::console_handoff_suspend(nullptr, nullptr);

            const astia::u32 before = probe->backend->flushes;

            astia::dev::console_flush();

            probe->flush_gated = probe->backend->flushes == before;
        }

        return true;
    }

    bool probe_during_resume(void* context) {
        auto* probe = static_cast<handoff_probe*>(context);

        probe->invoked   = true;
        probe->irqs_open = astia::arch::cpu::check_interrupts();

        if (probe->irqs_open) {
            probe->nested_suspend_accepted =
                astia::dev::console_handoff_suspend(nullptr, nullptr);

            const astia::u32 before = probe->backend->flushes;

            astia::dev::console_flush();

            probe->flush_gated = probe->backend->flushes == before;
        }

        return true;
    }

    bool refuse_during_suspend(void* context) {
        auto* probe = static_cast<handoff_probe*>(context);

        probe->invoked   = true;
        probe->irqs_open = astia::arch::cpu::check_interrupts();

        return false;
    }
} // namespace

ASTIA_TEST(console_handoff_callbacks_run_outside_lock_and_irq_gate) {
    handoff_backend.flushes = 0;

    ASTIA_CHECK(astia::dev::register_console("/dev/ttyS0", &handoff_backend));

    handoff_probe probe{};

    probe.backend = &handoff_backend;

    ASTIA_CHECK(astia::dev::console_handoff_suspend(&probe_during_suspend, &probe));
    ASTIA_CHECK(probe.invoked);
    ASTIA_CHECK(probe.irqs_open);
    ASTIA_CHECK(!probe.nested_suspend_accepted);
    ASTIA_CHECK(probe.flush_gated);

    const astia::u32 before = handoff_backend.flushes;

    astia::dev::console_flush();
    ASTIA_CHECK(handoff_backend.flushes == before);

    handoff_probe resume_probe{};

    resume_probe.backend = &handoff_backend;

    astia::dev::console_handoff_resume(&probe_during_resume, &resume_probe);
    ASTIA_CHECK(resume_probe.invoked);
    ASTIA_CHECK(resume_probe.irqs_open);
    ASTIA_CHECK(!resume_probe.nested_suspend_accepted);
    ASTIA_CHECK(resume_probe.flush_gated);

    astia::dev::console_flush();
    ASTIA_CHECK(handoff_backend.flushes == before + 1);
}

ASTIA_TEST(console_handoff_refused_operation_releases_gate) {
    handoff_backend.flushes = 0;

    ASTIA_CHECK(astia::dev::register_console("/dev/ttyS0", &handoff_backend));

    handoff_probe probe{};

    probe.backend = &handoff_backend;

    ASTIA_CHECK(!astia::dev::console_handoff_suspend(&refuse_during_suspend, &probe));
    ASTIA_CHECK(probe.invoked);
    ASTIA_CHECK(probe.irqs_open);

    astia::dev::console_flush();
    ASTIA_CHECK(handoff_backend.flushes == 1);
}
