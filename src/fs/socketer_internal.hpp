#pragma once

namespace astia::fs {
    /// Touch the socketer registry and its publisher lock while boot-time fs
    /// init is still single-threaded.  The kernel builds with
    /// -fno-threadsafe-statics, so the function-local statics behind them have
    /// no initialization guard: priming them here is what makes the
    /// documented pre-lock first-use contract true (astiakrn#479).
    void prime_socketer_registry();
} // namespace astia::fs
