#include <astia/arch/cpu.hpp>
#include <astia/boot.hpp>
#include <astia/boot/init.hpp>
#include <astia/common.hpp>
#include <astia/fs.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>

using logs = astia::log::context<"core">;
#include <astia/version.hpp>

#include "dev/chr/tty/uart16550_tty.hpp"
#include "dev/console.hpp"
#include "panic.hpp"
#include "proc/proc.hpp"
#include "proc/scheduler.hpp"
#include "sys/syscall.hpp"

void* operator new(astia::usz size, void* where) noexcept;

namespace {
    // The dependency context is a boot-lifetime singleton; keep it out of
    // the kmain coroutine frame, which must fit the pool's frame slot.
    alignas(astia::init::context) astia::u8
        boot_context_storage[sizeof(astia::init::context)]{};

    astia::init::context& boot_context() {
        return *::new (static_cast<void*>(boot_context_storage)) astia::init::context{};
    }

    [[noreturn]] void launch_failed(const char* path, astia::error_t error) {
        astia::arch::cpu::nointerrupts();
        logs::error("unable to launch init path=%s", path);
        logs::error("init launch error=%u", static_cast<unsigned>(error));
        astia::core::kpanic("init launch failed");
    }

    [[noreturn]] void di_failed(const char* message) {
        astia::core::kpanic("DI failure: %s", message);
    }

    /// The whole kernel boot flow, from early init through init's reap.
    /// Early init runs synchronously before the first co_await; the first
    /// suspension only happens once the scheduler is up.
    astia::core::task<void> kmain(void* start_info, astia::init::context& ctx) {
        logs::info("version=%s", ASTIA_VERSION_STRING);
        logs::info("kmain seed start_info=%p", start_info);

        astia::dev::set_framebuffer_console(true);

        astia::di::install_failure_handler(di_failed);

        ctx.start_info = start_info;

        const auto init_error = co_await astia::init::run(ctx);

        const bool ok = init_error == astia::error_t::enone;

        logs::info("init result=%s", ok ? "ok" : "fail");

        if (!ok)
            astia::core::kpanic("init failed");

        if (!astia::sys::validate_registry())
            astia::core::kpanic("syscall registry invalid");

        const astia::boot::init_selection selected =
            astia::boot::select_init(ctx.info == nullptr ? nullptr : ctx.info->cmdline);

        if (selected.error != astia::boot::init_option_error::none)
            astia::core::kpanic("invalid --init command-line option");

        astia::arch::cpu::interrupts();

        // The late phase runs after the scheduler and interrupts are up:
        // PCI enumeration binds drivers, whose probes may wait on a
        // completion.
        const auto late_error = co_await astia::init::run_late(ctx);

        astia::arch::cpu::nointerrupts();

        if (late_error != astia::error_t::enone)
            astia::core::kpanic("late init failed");

        const char* path = selected.path;

        long open_error = 0;

        auto opened = co_await astia::fs::open_path(path, 0, &open_error);

        if (!opened || !opened.value) {
            logs::error("unable to open init path=%s error=%ld", path, open_error);
            launch_failed(path, opened ? astia::error_t::enoent : opened.error);
        }

        auto file = opened.value;

        const long size = file->size();
        if (size <= 0) {
            logs::error("init image is empty path=%s size=%ld", path, size);
            launch_failed(path, astia::error_t::einval);
        }

        char* argv[] = {const_cast<char*>(path), nullptr};
        char* envp[] = {const_cast<char*>("HOME=/"), nullptr};

        astia::arch::cpu::interrupts();

        auto result =
            co_await astia::proc::spawnve(astia::proc::kernel_process(), file,
                                          static_cast<astia::usz>(size), argv, envp);
        if (!result) {
            logs::error("spawnve failed path=%s error=%d", path,
                        static_cast<int>(result.error));
            launch_failed(path, result.error);
        }

        astia::mm::shptr<astia::proc::process> init_process =
            static_cast<astia::mm::shptr<astia::proc::process>&&>(result.value);
        const astia::i32 init_pid =
            static_cast<astia::i32>(static_cast<astia::u32>(init_process->pid()));

        logs::info("init launched pid=%d", init_pid);

        astia::i32       exit_status = -1;
        auto             waited = co_await astia::proc::waitpid(init_pid, &exit_status);
        const astia::i64 reaped = waited ? waited.value : -1;

        astia::arch::cpu::nointerrupts();
        logs::error("init exited pid=%d status=%d wait=%ld", init_pid, exit_status,
                    static_cast<long>(reaped));

        init_process = {};

        astia::core::kpanic("init terminated");

        co_return astia::error_t::enone;
    }
} // namespace

extern "C" void kmain_entry(void* start_info) {
    (void) astia::proc::run_boot(kmain(start_info, boot_context()));
    astia::arch::cpu::nointerrupts();
    astia::core::kpanic("init terminated");
}
