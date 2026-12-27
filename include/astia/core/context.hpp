#pragma once

#include <astia/evt/mediator.hpp>

namespace astia::dev::blk {
    class partitioner;
}

namespace astia::core {
    /// Kernel-wide dependency bundle for a kernel entry point.
    struct context {
        using mediator_type = evt::mediator;
        mediator_type                 mediator{};
        astia::dev::blk::partitioner* blk_partitioner = nullptr;

        template <typename Service>
        Service* get() noexcept = delete;
    };

    template <>
    inline evt::mediator* context::get<evt::mediator>() noexcept {
        return &mediator;
    }

    template <>
    inline astia::dev::blk::partitioner*
    context::get<astia::dev::blk::partitioner>() noexcept {
        return blk_partitioner;
    }

    template <>
    inline context* context::get<context>() noexcept {
        return this;
    }
} // namespace astia::core
