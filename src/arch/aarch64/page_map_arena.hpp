#pragma once

#include <astia/common.hpp>

namespace astia::arch::aarch64 {
    /// Page-table frames the static arena can still hand out: never allocated,
    /// plus tables returned after their last entry was removed.
    usz page_table_arena_available();
} // namespace astia::arch::aarch64
