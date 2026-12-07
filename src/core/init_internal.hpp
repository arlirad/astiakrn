#pragma once

#include <astia/init.hpp>

namespace astia::core {
    core::task<void> step_core(init::context& ctx);
}
