#pragma once

#include <astia/evt/mediator.hpp>

#include <type_traits>

namespace astia::dev::blk {
    class partitioner;
}

namespace astia::di {
    template <typename>
    inline constexpr bool unsupported_service = false;

    struct context;
    inline context* active_context = nullptr;

    /// Kernel-wide dependency bundle for a kernel entry point.
    struct context {
        evt::mediator                 mediator{};
        astia::dev::blk::partitioner* blk_partitioner = nullptr;

        template <typename Service>
        Service* get() noexcept {
            if constexpr (std::is_same_v<Service, evt::mediator>)
                return &mediator;
            else if constexpr (std::is_same_v<Service, astia::dev::blk::partitioner>)
                return blk_partitioner;
            else if constexpr (std::is_same_v<Service, context>)
                return this;
            else {
                static_assert(unsupported_service<Service>,
                              "service is not registered in di::context");
                return nullptr;
            }
        }
    };

    inline void install(context& value) noexcept {
        active_context = &value;
    }

    inline context& current() noexcept {
        if (active_context == nullptr)
            __builtin_trap();

        return *active_context;
    }
} // namespace astia::di
