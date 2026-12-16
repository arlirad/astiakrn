#pragma once

#include <astia/common.hpp>

// Cooperative two-context scheduler proof for the ARMv7 stage: context A and
// context B ping-pong on their own stacks, then return to the boot context.
namespace astia::boot::armv7::virt::sched {
    /// Run the proof.  Returns after the contexts have switched back.
    void run();

    /// Completed runs of each context, for the caller's diagnostic.
    u32 runs_a();
    u32 runs_b();
} // namespace astia::boot::armv7::virt::sched
