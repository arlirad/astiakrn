#include "hooks.hpp"

namespace astia::exec {
    namespace {
        hooks g_hooks{};
    } // namespace

    bool register_hooks(const hooks& value) {
        if (value.interpreter == nullptr || value.adopt_bindings == nullptr)
            return false;

        g_hooks = value;

        return true;
    }

    core::task<interpreter_info> load_interpreter(proc::process& target,
                                                  const char*    path) {
        if (g_hooks.interpreter == nullptr)
            co_return error_t::enosys;

        auto result = co_await g_hooks.interpreter(target, path);
        if (!result)
            co_return result.error;

        co_return result.value;
    }

    bool adopt_bindings(proc::process& target, proc::process& staging) {
        if (g_hooks.adopt_bindings == nullptr)
            return true;

        return g_hooks.adopt_bindings(target, staging);
    }
} // namespace astia::exec
