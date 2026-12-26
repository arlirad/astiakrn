#pragma once

#include <astia/evt/mediator.hpp>

namespace astia::core {
    /// Kernel-wide dependency bundle for a kernel entry point.
    struct context {
        using mediator_type = evt::mediator;
        mediator_type mediator{};
    };
} // namespace astia::core
