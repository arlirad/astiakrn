#pragma once

#include <astia/common.hpp>
#include <astia/di/failure.hpp>
#include <astia/mm/shptr.hpp>

#include <type_traits>

namespace astia::di {
    template <typename T>
    struct singleton {
        using service_type = T;

        T value{};

        T* resolve() noexcept {
            return &value;
        }

        T* get() noexcept {
            return &value;
        }
    };

    template <typename T>
    struct transient {
        using service_type = T;

        T resolve() {
            return T{};
        }
    };

    template <typename Scope>
    struct deferred;

    template <typename T>
    struct deferred<singleton<T>> {
        using service_type = T;

        service_type* value = nullptr;

        void bind(service_type& service) noexcept {
            value = &service;
        }

        service_type* resolve() const noexcept {
            if (value == nullptr)
                fail("deferred service is not bound");

            return value;
        }

        service_type* get() const noexcept {
            return value;
        }
    };

    template <typename Scope>
    struct owned;

    template <typename T>
    struct owned<singleton<T>> {
        using service_type = T;

        mm::shptr<T> value{};

        void adopt(mm::shptr<T> service) noexcept {
            value = static_cast<mm::shptr<T>&&>(service);
        }

        service_type* resolve() const noexcept {
            if (!value)
                fail("owned service is not bound");

            return value.get();
        }

        service_type* get() const noexcept {
            return value.get();
        }
    };

    template <typename Service, typename... Bindings>
    struct binding_match;

    template <typename Service, typename Binding, typename... Rest>
    struct binding_match<Service, Binding, Rest...> {
        static constexpr bool value =
            std::is_same_v<Service, typename Binding::service_type> ||
            binding_match<Service, Rest...>::value;
    };

    template <typename Service>
    struct binding_match<Service> {
        static constexpr bool value = false;
    };

    template <typename... Bindings>
    class context_base : public Bindings... {
        public:
        template <typename Service>
        decltype(auto) resolve() {
            static_assert(binding_match<Service, Bindings...>::value,
                          "service is not registered in di::context");

            return binding<Service, Bindings...>().resolve();
        }

        template <typename Service>
        auto* get() noexcept {
            static_assert(binding_match<Service, Bindings...>::value,
                          "service is not registered in di::context");

            return binding<Service, Bindings...>().get();
        }

        template <typename Service>
        void provide(Service& service) noexcept {
            binding<Service, Bindings...>().bind(service);
        }

        template <typename Service>
        void adopt(mm::shptr<Service> service) noexcept {
            binding<Service, Bindings...>().adopt(
                static_cast<mm::shptr<Service>&&>(service));
        }

        private:
        template <typename Service, typename Binding, typename... Rest>
        auto& binding() noexcept {
            if constexpr (std::is_same_v<Service, typename Binding::service_type>)
                return static_cast<Binding&>(*this);
            else
                return binding<Service, Rest...>();
        }

        template <typename Service>
        auto& binding() noexcept {
            static_assert(binding_match<Service, Bindings...>::value,
                          "service is not registered in di::context");

            return static_cast<singleton<Service>&>(*this);
        }
    };
} // namespace astia::di
