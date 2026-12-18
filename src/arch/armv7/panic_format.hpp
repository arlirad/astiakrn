#pragma once

#include <astia/arch/exception_frame.hpp>
#include <astia/dbg/panic_report.hpp>

namespace astia::arch::armv7 {
    /// Pure register/fault formatter for a saved exception frame.
    void format_panic_registers(const exception_frame& frame, u32 interrupted_sp,
                                u32 ttbr0, u32 vector_kind, dbg::sink_fn sink,
                                void* context);
} // namespace astia::arch::armv7
