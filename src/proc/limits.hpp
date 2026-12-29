#pragma once

#include <astia/common.hpp>

namespace astia::proc {
    bool register_process_limit_sysvars();
    u32  process_admission_limit();
    u32  thread_admission_limit();
    u32  global_thread_admission_limit();
    bool try_admit_global_thread();
    void release_global_thread();
}
