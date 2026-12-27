#pragma once

#include <astia/dev/blk/cache.hpp>
#include <astia/di/failure.hpp>
#include <astia/di/scope.hpp>
#include <astia/evt/mediator.hpp>

#include <type_traits>

namespace astia::dev::blk {
    class partitioner;
}

namespace astia::di {
    struct context;
    inline context* active_context = nullptr;

    using kernel_context_base =
        context_base<singleton<astia::dev::blk::cache>,
                     deferred<singleton<evt::mediator>>,
                     deferred<singleton<astia::dev::blk::partitioner>>>;

    /// Kernel-wide dependency bundle for a kernel entry point.
    struct context : kernel_context_base {
        using base = kernel_context_base;

        template <typename Service>
        decltype(auto) resolve() {
            if constexpr (std::is_same_v<Service, context>)
                return this;
            else
                return base::template resolve<Service>();
        }
    };

    inline void install(context& value) noexcept {
        active_context = &value;
    }

    inline context& current() noexcept {
        if (active_context == nullptr)
            fail("context is not installed");

        return *active_context;
    }
} // namespace astia::di
