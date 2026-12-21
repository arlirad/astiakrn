#pragma once

#include <astia/arch/x86/pic.hpp>

// The shared 8259 implementation lives in src/arch/common/x86.  This alias
// keeps the i686 spelling (i686::pic::...) used by the boot layer while there
// is exactly one implementation.
namespace astia::arch::i686 {
    namespace pic = ::astia::arch::x86::pic;
} // namespace astia::arch::i686
