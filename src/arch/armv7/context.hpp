#pragma once

#include <astia/common.hpp>

// ARMv7-A kernel context switching.  A context is just the saved stack
// pointer: the callee-saved registers and the return address live in the
// frame it points at, saved by the switch routine.
namespace astia::arch::armv7 {
    struct context {
        u32 sp = 0;
    };

    using context_entry = void (*)(void* argument);

    /// Prepare `value` so the first switch into it enters `entry(argument)`
    /// on the stack ending at `stack_top` (which must be 8-byte aligned).
    bool context_prepare(context& value, void* stack_top, context_entry entry,
                         void* argument);

    /// Save the current context into `previous` and resume `next`.
    extern "C" void armv7_context_switch(context* previous, context* next);

    /// Entry trampoline restored as the link register of a fresh context.
    extern "C" void armv7_context_bootstrap();
} // namespace astia::arch::armv7
