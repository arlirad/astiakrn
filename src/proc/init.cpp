#include <astia/init.hpp>
#include <astia/shutdown.hpp>

#include "proc.hpp"
#include "scheduler.hpp"
#include "shutdown_executor.hpp"

namespace astia::proc {
    bool register_proc_hooks();

    static core::task<void> step_proc(init::context&) {
        if (!proc::init() || !scheduler::init())
            co_return astia::error_t::eio;

        if (!shutdown::detail::set_dispatch_executor(&shutdown_executor))
            co_return astia::error_t::eio;

        co_return (register_proc_hooks()) ? astia::error_t::enone : astia::error_t::eio;
    }
} // namespace astia::proc

ASTIA_INIT_STEP(subsystems, proc, astia::proc::step_proc, "uart16550_irq", "core",
                "virtual_tty")
