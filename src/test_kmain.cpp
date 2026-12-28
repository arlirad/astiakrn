#include <astia/arch/cpu.hpp>
#include <astia/arch/timer.hpp>
#include <astia/boot.hpp>
#include <astia/common.hpp>
#include <astia/fs.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>

using logs = astia::log::context<"test">::child<"lifecycle">;
#include <astia/version.hpp>

#include "debug_exit.hpp"
#include "dev/chr/tty/uart16550_tty.hpp"
#include "dev/console.hpp"
#include "mod/module.hpp"
#include "panic.hpp"
#include "proc.hpp"
#include "scheduler.hpp"
#include "selftest.hpp"

void* operator new(astia::usz size, void* where) noexcept;

#ifndef ASTIA_RUN_SELFTEST
#define ASTIA_RUN_SELFTEST 1
#endif

#ifndef ASTIA_RUN_LIFECYCLE
#define ASTIA_RUN_LIFECYCLE 1
#endif

#ifndef ASTIA_FRAMEBUFFER_CONSOLE
#define ASTIA_FRAMEBUFFER_CONSOLE 0
#endif

namespace {
    /// The lifecycle stage an image reached before it stopped making
    /// progress.  A failure is reported with this name so the message says
    /// whether spawn, exec or reap is the one that lost.
    enum class image_stage : astia::u8 { none, spawn, exec, reap, exit };

    const char* stage_name(image_stage stage) {
        switch (stage) {
        case image_stage::spawn:
            return "spawn";
        case image_stage::exec:
            return "exec";
        case image_stage::reap:
            return "reap";
        case image_stage::exit:
            return "exit";
        case image_stage::none:
            break;
        }

        return "none";
    }

    /// Milliseconds since `start` on the kernel's existing timer source, so a
    /// stage duration is directly comparable with the log timestamps.
    astia::u64 milliseconds_since(astia::u64 start) {
        const astia::u64 hz    = astia::arch::timer_hz();
        const astia::u64 ticks = astia::arch::timer_ticks() - start;

        return hz == 0 ? 0 : ticks * 1000 / hz;
    }

    struct image_outcome {
        bool        ok{false};
        image_stage stage{image_stage::none};
        astia::i32  pid{-1};
        astia::i32  status{-1};
        astia::u64  elapsed_ms{0};
    };

    struct lifecycle_outcome {
        bool        ok{false};
        image_stage stage{image_stage::none};
        astia::i32  pid{-1};
        astia::i32  status{-1};
        const char* path{""};
        astia::u64  elapsed_ms{0};
    };

    astia::core::task<astia::mm::shptr<astia::proc::process>>
    spawn_image(astia::proc::process* parent, const char* path, char* const argv[],
                char* const envp[], image_stage& failed_stage) {
        if (parent == nullptr || path == nullptr)
            co_return astia::error_t::einval;

        failed_stage = image_stage::spawn;

        auto file = astia::fs::open_path_sync(path);
        if (!file) {
            logs::error("spawn failed path=%s stage=spawn", path);

            co_return astia::error_t::enoent;
        }

        const long size = file->size();
        if (size <= 0) {
            logs::error("spawn failed path=%s stage=spawn error=empty", path);

            co_return astia::error_t::einval;
        }

        failed_stage = image_stage::exec;

        logs::info("exec begin path=%s", path);

        const astia::u64 exec_start = astia::arch::timer_ticks();
        auto             result     = co_await astia::proc::spawnve(
            parent, file, static_cast<astia::usz>(size), argv, envp);
        if (!result) {
            logs::error("exec failed path=%s error=%d elapsed_ms=%llu", path,
                        static_cast<int>(result.error), milliseconds_since(exec_start));

            co_return result.error;
        }

        failed_stage = image_stage::none;

        co_return static_cast<astia::mm::shptr<astia::proc::process>&&>(result.value);
    }

    /// Spawn one userspace image and wait for it out.  The outcome says which
    /// stage failed, which pid was involved, and how long that stage took.
    astia::core::task<image_outcome> run_image(const char* path, char* const argv[],
                                               char* const envp[]) {
        astia::arch::cpu::interrupts();

        image_outcome outcome{};

        outcome.stage = image_stage::spawn;

        const astia::u64 spawn_start = astia::arch::timer_ticks();

        logs::info("spawn begin path=%s", path);

        image_stage failed_stage = image_stage::spawn;
        auto loaded = co_await spawn_image(astia::proc::current_process(), path, argv,
                                           envp, failed_stage);

        if (!loaded) {
            outcome.stage      = failed_stage;
            outcome.elapsed_ms = milliseconds_since(spawn_start);

            co_return outcome;
        }

        auto process =
            static_cast<astia::mm::shptr<astia::proc::process>&&>(loaded.value);
        if (!process) {
            outcome.stage      = image_stage::spawn;
            outcome.elapsed_ms = milliseconds_since(spawn_start);

            co_return outcome;
        }

        const astia::i32 child_pid =
            static_cast<astia::i32>(static_cast<astia::u32>(process->pid()));
        const astia::u64 reap_start = astia::arch::timer_ticks();

        outcome.pid        = child_pid;
        outcome.stage      = image_stage::reap;
        outcome.elapsed_ms = milliseconds_since(spawn_start);

        logs::info("spawned pid=%d path=%s elapsed_ms=%llu", child_pid, path,
                   outcome.elapsed_ms);

        astia::i32       status = -1;
        auto             waited = co_await astia::proc::waitpid(child_pid, &status);
        const astia::i64 reaped = waited ? waited.value : -1;

        // Keep process teardown on this lifecycle stack non-preemptible.
        astia::arch::cpu::nointerrupts();

        outcome.status     = status;
        outcome.elapsed_ms = milliseconds_since(reap_start);

        logs::info("spawn reaped pid=%ld status=%d path=%s elapsed_ms=%llu",
                   static_cast<long>(reaped), status, path, outcome.elapsed_ms);

        if (reaped != child_pid) {
            outcome.stage = image_stage::reap;

            co_return outcome;
        }

        if (status != 0) {
            outcome.stage = image_stage::exit;

            co_return outcome;
        }

        outcome.ok    = true;
        outcome.stage = image_stage::none;

        process = {};

        co_return outcome;
    }

    /// Wait out both userspace images on the seed thread.  PID 1's parent is
    /// still the kernel process; only a coroutine sits above the waits.
    astia::core::task<lifecycle_outcome> run_lifecycle(char* const init_argv[],
                                                       char* const init_envp[],
                                                       char* const libc_argv[],
                                                       char* const libc_envp[]) {
        lifecycle_outcome outcome{};

        auto first_result = co_await run_image("/sbin/init", init_argv, init_envp);

        if (!first_result) {
            outcome.stage = image_stage::spawn;
            outcome.path  = "/sbin/init";

            co_return outcome;
        }

        const image_outcome first = first_result.value;

        if (!first.ok) {
            outcome.stage      = first.stage;
            outcome.pid        = first.pid;
            outcome.status     = first.status;
            outcome.path       = "/sbin/init";
            outcome.elapsed_ms = first.elapsed_ms;

            co_return outcome;
        }

        auto second_result = co_await run_image("/bin/init_libc", libc_argv, libc_envp);
        if (!second_result) {
            outcome.stage = image_stage::spawn;
            outcome.path  = "/bin/init_libc";

            co_return outcome;
        }

        const image_outcome second = second_result.value;

        if (!second.ok) {
            outcome.stage      = second.stage;
            outcome.pid        = second.pid;
            outcome.status     = second.status;
            outcome.path       = "/bin/init_libc";
            outcome.elapsed_ms = second.elapsed_ms;

            co_return outcome;
        }

        outcome.ok = true;

        co_return outcome;
    }

    // The dependency context is a boot-lifetime singleton; keep it out of
    // the kmain coroutine frame, which must fit the pool's frame slot.
    alignas(astia::init::context) astia::u8
        boot_context_storage[sizeof(astia::init::context)]{};

    astia::init::context& boot_context() {
        return *::new (static_cast<void*>(boot_context_storage)) astia::init::context{};
    }

    /// The whole test-kernel flow, from early init through the userspace
    /// lifecycle.  Early init and the in-kernel selftests run synchronously
    /// before the first co_await; only the lifecycle images suspend.
    astia::core::task<void> kmain(void* start_info, astia::init::context& ctx) {
        logs::info("version=%s", ASTIA_VERSION_STRING);
        logs::info("kmain seed start_info=%p", start_info);

        astia::dev::set_framebuffer_console(ASTIA_FRAMEBUFFER_CONSOLE != 0);

        ctx.start_info = start_info;

        // Guest fixture suites share /tmp and each leaves a tree behind
        // until its next run; the production node budget is too small for
        // their peak.  Test images ask for the test budget before the
        // filesystem step mounts /tmp; production keeps fs::max_nodes.
        astia::fs::set_default_tmpfs_nodes(256);

        auto init_step = astia::init::run(ctx);

        init_step.resume();

        const bool init_ok = init_step.done() && !init_step.failed();

        logs::info("init result=%s", init_ok ? "ok" : "fail");

        if (init_ok) {
            astia::arch::cpu::interrupts();

            auto late_step = astia::init::run_late(ctx);

            late_step.resume();

            astia::arch::cpu::nointerrupts();

            if (!late_step.done() || late_step.failed())
                astia::core::kpanic("late init failed");
        }

        if (init_ok) {
            auto selftests = co_await astia::mod::run_selftests();

            if (!selftests || !selftests.value)
                astia::core::kpanic("NVMe sector selftest failed");
        }

        if (!init_ok || (ASTIA_RUN_SELFTEST && !astia::test::run()))
            astia::core::kpanic("kernel integration selftest failed");

        if (ASTIA_RUN_LIFECYCLE && ctx.info != nullptr && ctx.info->initrd.paddr != 0) {
            // Two userspace images, each judged by its exit status: the raw-ABI
            // fixture as PID 1, then the same tree's libc as a real C program
            // (CRT0, TLS, stdio over the rings).  The bootstrap thread owns both
            // waits; no intermediate kernel task sits above PID 1.
            char* init_argv[] = {const_cast<char*>("/sbin/init"),
                                 const_cast<char*>("--flag"), nullptr};
            char* init_envp[] = {const_cast<char*>("HOME=/"), nullptr};
            char* libc_argv[] = {const_cast<char*>("/bin/init_libc"), nullptr};
            char* libc_envp[] = {const_cast<char*>("HOME=/"), nullptr};

            astia::arch::cpu::interrupts();

            auto lifecycle_result =
                co_await run_lifecycle(init_argv, init_envp, libc_argv, libc_envp);

            astia::arch::cpu::nointerrupts();

            if (!lifecycle_result)
                astia::core::kpanic("unable to spawn/reap userspace images: "
                                    "stage=unknown elapsed=unavailable");

            const lifecycle_outcome lifecycle = lifecycle_result.value;

            if (!lifecycle.ok)
                astia::core::kpanic(
                    "unable to spawn/reap userspace images: stage=%s pid=%d status=%d "
                    "path=%s elapsed_ms=%llu",
                    stage_name(lifecycle.stage), lifecycle.pid, lifecycle.status,
                    lifecycle.path, lifecycle.elapsed_ms);

            logs::info("init lifecycle ok");
        }

        astia::arch::cpu::nointerrupts();

        if (ASTIA_RUN_SELFTEST)
            astia::dev::uart16550_console_puts("core: selftest ok\n");
        else
            astia::dev::uart16550_console_puts("core: runtime ok\n");

        astia::dev::debug_exit(0);

        co_return astia::error_t::enone;
    }
} // namespace

namespace {
    [[noreturn]] void halt() {
        while (true) {
            astia::arch::cpu::halt();
        }
    }
} // namespace

extern "C" void kmain_entry(void* start_info) {
    (void) astia::proc::run_boot(kmain(start_info, boot_context()));
    astia::arch::cpu::nointerrupts();
    halt();
}
