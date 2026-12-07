#include <astia/init.hpp>

#include "dl.hpp"

namespace astia::dl {
    static core::task<void> step_dl(init::context&) {
        co_return (init()) ? astia::error_t::enone : astia::error_t::eio;
    }
} // namespace astia::dl

ASTIA_INIT_STEP(subsystems, dl, astia::dl::step_dl, "proc")
