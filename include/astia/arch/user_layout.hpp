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
#elif defined(__sparc64__)
#include <astia/arch/sparc64/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = sparc64::user_layout_policy;
}
#elif defined(__sparc__)
#include <astia/arch/sparc/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = sparc::user_layout_policy;
}
#elif defined(__i386__)
#include <astia/arch/i686/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = i686::user_layout_policy;
}
#elif defined(__arm__)
#include <astia/arch/armv7/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = armv7::user_layout_policy;
}
#elif defined(__powerpc64__)
#include <astia/arch/ppc64/user_layout.hpp>
namespace astia::arch {
    using user_layout_policy = ppc64::user_layout_policy;
}
#else
#error "Unsupported architecture: no user-layout policy is available"
#endif

#include <astia/arch/user_layout_policy.hpp>
