#pragma once

#include <astia/common.hpp>
#include <astia/core/task.hpp>
#include <astia/optional.hpp>

namespace astia::proc {
    class process;
} // namespace astia::proc

namespace astia::exec {
    /// What the interpreter loader reports back to exec.
    struct interpreter_info {
        u64 base  = 0; ///< AT_BASE
        u64 entry = 0; ///< where exec enters
    };

    /// The pieces of exec that belong to the dynamic-linking subsystem.
    /// Kept as registered callbacks so `proc` and `dl` stay acyclic: `dl`
    /// depends on `proc`, never the other way round.
    struct hooks {
        /// Resolve `path` and map it into `target` as its interpreter.
        core::task<interpreter_info> (*interpreter)(proc::process& target,
                                                    const char*    path) = nullptr;
        /// Drop the target's old library bindings when it is torn down
        /// without being replaced.
        void (*release_bindings)(proc::process& target) = nullptr;
        /// Move the staging process's bindings onto the process that
        /// replaces it.  The target's old bindings are released only as
        /// part of a successful handoff; on false the target is unchanged
        /// and the staging bindings remain owned by `staging`.
        bool (*adopt_bindings)(proc::process& target, proc::process& staging) = nullptr;
    };

    bool register_hooks(const hooks& value);

    core::task<interpreter_info> load_interpreter(proc::process& target,
                                                  const char*    path);
    void                         release_bindings(proc::process& target);
    bool adopt_bindings(proc::process& target, proc::process& staging);
} // namespace astia::exec
