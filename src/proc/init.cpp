#include <astia/arch/platform.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>

using logs = astia::log::context<"proc">;
#include <astia/shutdown.hpp>

#include "proc.hpp"
#include "scheduler.hpp"
#include "shutdown_executor.hpp"

namespace astia::proc {
    extern "C" void astia_init_trace(const char*, int) __attribute__((weak));

    bool register_proc_hooks();

    static core::task<void> step_proc(init::context&) {
        if (!proc::init()) {
            logs::error("process registry init failed");

            if (astia_init_trace != nullptr)
                astia_init_trace("proc::init", 0);

            astia::log::flush();

            co_return astia::error_t::eio;
        }

        if (!scheduler::init()) {
            logs::error("scheduler init failed");

            if (astia_init_trace != nullptr)
                astia_init_trace("scheduler::init", 0);

            astia::log::flush();

            co_return astia::error_t::eio;
        }

        if (!shutdown::detail::set_dispatch_executor(&shutdown_executor)) {
            logs::error("shutdown executor rejected");

            if (astia_init_trace != nullptr)
                astia_init_trace("shutdown-executor", 0);

            astia::log::flush();

            co_return astia::error_t::eio;
        }

        if (!register_proc_hooks()) {
            logs::error("hook registration failed");

            if (astia_init_trace != nullptr)
                astia_init_trace("register_proc_hooks", 0);

            astia::log::flush();

            co_return astia::error_t::eio;
        }

        co_return astia::error_t::enone;
    }

    /// Publish the scheduler state of every online CPU.  This stays in the
    /// normal phase: it must run before interrupts are enabled, and it needs
    /// both the scheduler (proc) and the APs (smp) to be up.
    static core::task<void> step_scheduler_arch(init::context&) {
        if (!astia::arch::init_scheduler()) {
            logs::error("SMP scheduler initialization failed");
            astia::log::flush();

            co_return astia::error_t::eio;
        }

        co_return astia::error_t::enone;
    }
} // namespace astia::proc

ASTIA_INIT_STEP(subsystems, proc, astia::proc::step_proc, "uart16550_irq", "core",
                "virtual_tty")
ASTIA_INIT_STEP(subsystems, scheduler_arch, astia::proc::step_scheduler_arch, "proc",
                "smp")
