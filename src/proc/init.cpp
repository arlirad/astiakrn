#include <astia/arch/platform.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/sysvars.hpp>

using logs = astia::log::context<"proc">;
#include <astia/shutdown.hpp>

#include "limits.hpp"
#include "proc.hpp"
#include "scheduler.hpp"
#include "shutdown_executor.hpp"
#include "utsname.hpp"

extern "C" astia::u32 astia_proc_init_stage;

namespace astia::proc {
    bool register_proc_hooks();

    static core::task<void> step_proc(init::context&) {
        if (!proc::init()) {
            logs::error("process registry init failed stage=%u",
                        static_cast<unsigned>(astia_proc_init_stage));
            astia::log::flush();

            co_return astia::error_t::eio;
        }

        if (!scheduler::init()) {
            logs::error("scheduler init failed");

            astia::log::flush();

            co_return astia::error_t::eio;
        }

        if (!shutdown::detail::set_dispatch_executor(&shutdown_executor)) {
            logs::error("shutdown executor rejected");

            astia::log::flush();

            co_return astia::error_t::eio;
        }

        if (!register_proc_hooks()) {
            logs::error("hook registration failed");

            astia::log::flush();

            co_return astia::error_t::eio;
        }

        // The hostname tunable backs uname()'s nodename; userspace reaches it
        // through sysctl("proc.hostname", ...).
        if (!hostname_cell().write("astia") ||
            !sysvars::register_string("proc.hostname", &hostname_cell(), 0644)) {
            logs::error("hostname registration failed");

            astia::log::flush();

            co_return astia::error_t::eio;
        }

        if (!register_process_limit_sysvars()) {
            logs::error("process limit sysvar registration failed");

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
