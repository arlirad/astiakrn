#pragma once

#include <astia/arch/x86/pic.hpp>

// The shared 8259 implementation lives in src/arch/common/x86.  This alias
// keeps the x86_64 spelling (x86_64::pic::...) used by the interrupt and
// platform code while there is exactly one implementation.
namespace astia::arch::x86_64 {
    namespace pic = ::astia::arch::x86::pic;
} // namespace astia::arch::x86_64
