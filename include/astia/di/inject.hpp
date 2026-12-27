#pragma once

#include <astia/di/context.hpp>

#include <type_traits>

#include <tuple>
#include <utility>

namespace astia::di {
    /// Selects typed services from the kernel context for direct construction.
    ///
    /// A class declares the services it needs in its base list.  The default
    /// constructor uses the context installed by `di::install()`:
    ///
    ///     class driver : public di::inject<evt::mediator> {
    ///         driver() : inject() {}
    ///     };
    ///
    /// Dependencies are accessed with `dependency<T>()`.
    template <typename... Dependencies>
    class inject {
        public:
        inject() : inject(di::current()) {}

        explicit inject(di::context& context)
            : _dependencies(context.resolve<Dependencies>()...) {}

        inject(const inject&)            = delete;
        inject& operator=(const inject&) = delete;

        template <typename Dependency>
        decltype(auto) resolve() {
            return dependency<Dependency>();
        }

        protected:
        template <typename Dependency>
        decltype(auto) dependency() {
            using resolved = resolved_type<Dependency>;

            if constexpr (std::is_pointer_v<resolved>)
                return *std::get<resolved>(_dependencies);
            else
                return std::get<resolved>(_dependencies);
        }

        template <typename Dependency>
        decltype(auto) dependency() const {
            using resolved = resolved_type<Dependency>;

            if constexpr (std::is_pointer_v<resolved>)
                return *std::get<resolved>(_dependencies);
            else
                return std::get<resolved>(_dependencies);
        }

        private:
        template <typename Dependency>
        using resolved_type =
            decltype(std::declval<di::context&>().template resolve<Dependency>());

        std::tuple<resolved_type<Dependencies>...> _dependencies;
    };
} // namespace astia::di
