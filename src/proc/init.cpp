#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/shutdown.hpp>

#include "proc.hpp"
#include "scheduler.hpp"
#include "shutdown_executor.hpp"

namespace astia::proc {
    bool register_proc_hooks();

    static core::task<void> step_proc(init::context&) {
        if (!proc::init()) {
            astia::log::error("proc: process registry init failed");
            astia::log::flush();

            co_return astia::error_t::eio;
        }

        if (!scheduler::init()) {
            astia::log::error("proc: scheduler init failed");
            astia::log::flush();

            co_return astia::error_t::eio;
        }

        if (!shutdown::detail::set_dispatch_executor(&shutdown_executor)) {
            astia::log::error("proc: shutdown executor rejected");
            astia::log::flush();

            co_return astia::error_t::eio;
        }

        if (!register_proc_hooks()) {
            astia::log::error("proc: hook registration failed");
            astia::log::flush();

            co_return astia::error_t::eio;
        }

        co_return astia::error_t::enone;
    }
} // namespace astia::proc

ASTIA_INIT_STEP(subsystems, proc, astia::proc::step_proc, "uart16550_irq", "core",
                "virtual_tty")
