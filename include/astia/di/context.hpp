#pragma once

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

    /// Kernel-wide dependency bundle for a kernel entry point.
    struct context : context_base<deferred<singleton<evt::mediator>>,
                                  deferred<singleton<astia::dev::blk::partitioner>>> {
        using base = context_base<deferred<singleton<evt::mediator>>,
                                  deferred<singleton<astia::dev::blk::partitioner>>>;

        using base::provide;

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
