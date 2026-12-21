#pragma once

#include <astia/common.hpp>

// Unprivileged-mode proof: run a USR-mode program that performs SVCs, check
// the handler returns to it, and let its exit SVC stop the stage.
namespace astia::boot::armv7::virt::user {
    [[noreturn]] void run();
} // namespace astia::boot::armv7::virt::user
