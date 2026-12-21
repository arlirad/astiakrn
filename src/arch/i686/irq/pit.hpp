#pragma once

#include <astia/arch/x86/pit.hpp>

// The shared 8254 implementation lives in src/arch/common/x86.  This alias
// keeps the i686 spelling (i686::pit::...) used by the boot layer while there
// is exactly one implementation.
namespace astia::arch::i686 {
    namespace pit = ::astia::arch::x86::pit;
} // namespace astia::arch::i686
