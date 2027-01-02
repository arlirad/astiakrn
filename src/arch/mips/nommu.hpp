#pragma once

// Boundary hooks of the Allegrex swap-window pager (page_map_nommu.cpp). The
// exception path calls user_entry() first thing for an exception taken in
// user mode and user_exit() last thing before returning to user mode; the
// first entry to a new user context calls user_exit() too.
#include <astia/common.hpp>

namespace astia::arch::mips {
    void nommu_user_entry();
    void nommu_user_exit();

    /// Where the bytes of a user backing frame currently live: the window
    /// page if some process has it resident, else the frame itself.
    u64 nommu_live_physical(u64 physical);
} // namespace astia::arch::mips
