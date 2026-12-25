#pragma once

#include <astia/core/mediator.hpp>

namespace astia::core {
    /// Kernel-wide dependency bundle for a kernel entry point.
    struct context {
        using mediator_type = core::mediator;
        mediator_type mediator{};
    };
} // namespace astia::core
