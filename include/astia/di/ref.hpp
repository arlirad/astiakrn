#pragma once

#include <astia/di/inject.hpp>

namespace astia::di {
    /// A typed, non-owning reference to a DI service.
    template <typename Service>
    class ref {
        public:
        ref() : ref(current()) {}

        explicit ref(context& value) : _value(value.resolve<Service>()) {}

        explicit ref(inject& source) : _value(source.resolve<Service>()) {}

        Service& get() const noexcept {
            return *_value;
        }

        Service* operator->() const noexcept {
            return _value;
        }

        Service& operator*() const noexcept {
            return *_value;
        }

        private:
        Service* _value;
    };
} // namespace astia::di
