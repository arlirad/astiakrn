#pragma once

#if defined(__x86_64__)
#include <astia/arch/x86_64/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = x86_64::user_layout_policy;
}
#elif defined(__aarch64__)
#include <astia/arch/aarch64/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = aarch64::user_layout_policy;
}
#elif defined(__sparc__)
#include <astia/arch/sparc/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = sparc::user_layout_policy;
}
#else
#error "Unsupported architecture: no user-layout policy is available"
#endif
