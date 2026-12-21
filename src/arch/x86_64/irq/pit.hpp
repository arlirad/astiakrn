#pragma once

#include <astia/arch/x86/pit.hpp>

// The shared 8254 implementation lives in src/arch/common/x86.  This alias
// keeps the x86_64 spelling (x86_64::pit::...) used by the timer calibration
// code while there is exactly one implementation.
namespace astia::arch::x86_64 {
    namespace pit = ::astia::arch::x86::pit;
} // namespace astia::arch::x86_64
