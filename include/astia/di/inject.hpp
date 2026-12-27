#pragma once

#include <astia/di/context.hpp>

namespace astia::di {
    /// Provides typed service resolution from an installed or explicit context.
    ///
    /// The default constructor uses the context installed by `di::install()`:
    ///
    ///     class driver : public di::inject {
    ///         di::ref<evt::mediator> _mediator{*this};
    ///
    ///         driver() : inject() {}
    ///     };
    class inject {
        public:
        inject() noexcept : _context(active_context) {}

        explicit inject(di::context& context) : _context(&context) {}

        inject(const inject&)            = delete;
        inject& operator=(const inject&) = delete;

        template <typename Dependency>
        decltype(auto) resolve() {
            context& source = _context != nullptr ? *_context : current();

            return source.resolve<Dependency>();
        }

        private:
        di::context* _context;
    };
} // namespace astia::di
