#pragma once

#include <astia/core/mediator.hpp>

namespace astia::core {
    /// Compile-time dependency bundle for a kernel entry point.
    template <class... Notifications>
    struct context {
        using mediator_type = core::mediator<Notifications...>;
        mediator_type mediator{};
    };
} // namespace astia::core
