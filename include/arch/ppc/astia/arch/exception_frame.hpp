#pragma once

#include <astia/arch/ppc/exception_frame.hpp>

// Generic name for the Book E exception frame.  The ppc overlay is selected by
// the build (include/arch/ppc before include/), so generic TUs never see the
// port-specific namespace.
namespace astia::arch {
    using exception_frame = ppc::exception_frame;
} // namespace astia::arch
