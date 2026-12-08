#include <astia/core/rcu_runtime.hpp>
#include <astia/core/resume_queue.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>

#include "init_internal.hpp"

namespace astia::core {
    namespace {
        using logs = astia::log::context<"core">;
    }

    core::task<void> step_core(init::context&) {
        const auto status = initialize_resume_queues();

        if (status != init_error::none) {
            logs::error("resume queues: %s", init_error_text(status));

            astia::log::flush();

            co_return astia::error_t::eio;
        }

        // The domain is 1.5 MiB; allocate it while the heap is still empty
        // instead of from a teardown path after an exec has fragmented it.
        (void) system_rcu_domain();

        co_return astia::error_t::enone;
    }
} // namespace astia::core

ASTIA_INIT_STEP(subsystems, core, astia::core::step_core, "frames")
