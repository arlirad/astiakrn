#pragma once

#include <astia/common.hpp>

// ARMv7-A kernel context switching.  A context is just the saved stack
// pointer: the callee-saved registers and the return address live in the
// frame it points at, saved by the switch routine.
namespace astia::arch {
    struct context {
        u32 sp = 0;
    };
} // namespace astia::arch

namespace astia::arch::armv7 {
    using context       = astia::arch::context;
    using context_entry = void (*)(void* argument);

    /// Save the current context into `previous` and resume `next`.
    extern "C" void armv7_context_switch(context* previous, context* next);

    /// Entry trampolines restored as the link register of a fresh context.
    extern "C" void armv7_context_bootstrap();
    extern "C" void armv7_context_kernel_bootstrap();
    extern "C" void armv7_context_user_bootstrap();

    /// Stage helper: enter `entry(argument)` on the stack ending at
    /// `stack_top` (8-byte aligned).
    bool context_prepare(context& value, void* stack_top, context_entry entry,
                         void* argument);
} // namespace astia::arch::armv7
