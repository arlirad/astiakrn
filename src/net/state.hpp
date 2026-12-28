#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/di/context.hpp>
#include <astia/mm/shptr.hpp>

#include "net_lock.hpp"

#include <new>

namespace astia::net::detail {
    /// Return the context-owned network state, allocating it on first use.
    ///
    /// Network state is lazy because the boot context is constructed before
    /// the heap exists, while the first network use happens after heap setup.
    template <typename State>
    State& owned_state() {
        auto& context = di::current();

        if (auto* existing = context.get<State>())
            return *existing;

        static core::spinlock init_lock;
        lock_guard            guard(init_lock);

        if (auto* existing = context.get<State>())
            return *existing;

        auto value = mm::shptr<State>(new State());
        if (!value)
            di::fail("network state allocation failed");

        context.adopt(static_cast<mm::shptr<State>&&>(value));

        return *context.resolve<State>();
    }
} // namespace astia::net::detail
