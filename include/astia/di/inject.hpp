#pragma once

#include <astia/core/context.hpp>

#include <tuple>

namespace astia::di {
    /// Selects typed services from the kernel context for direct construction.
    ///
    /// A class declares the services it needs in its base list and receives the
    /// context once in its constructor:
    ///
    ///     class driver : public di::inject<evt::mediator> {
    ///         explicit driver(core::context& context) : inject(context) {}
    ///     };
    ///
    /// Dependencies are accessed with `dependency<T>()`.
    template <typename... Dependencies>
    class inject {
        public:
        explicit inject(core::context& context)
            : _dependencies(context.get<Dependencies>()...) {}

        inject(const inject&)            = delete;
        inject& operator=(const inject&) = delete;

        protected:
        template <typename Dependency>
        Dependency& dependency() {
            return *std::get<Dependency*>(_dependencies);
        }

        template <typename Dependency>
        const Dependency& dependency() const {
            return *std::get<Dependency*>(_dependencies);
        }

        private:
        std::tuple<Dependencies*...> _dependencies;
    };
} // namespace astia::di
