#pragma once

namespace astia::di {
    using failure_handler = void (*)(const char*);

    extern failure_handler on_failure;

    inline void install_failure_handler(failure_handler handler) noexcept {
        on_failure = handler;
    }

    [[noreturn]] inline void fail(const char* message) {
        if (on_failure != nullptr)
            on_failure(message);

        __builtin_trap();
    }
} // namespace astia::di
