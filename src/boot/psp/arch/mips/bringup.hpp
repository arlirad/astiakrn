#pragma once

#include <astia/common.hpp>

// Shared between early_main.cpp and exception.cpp.
namespace astia::boot::psp {
    struct exception_frame {
        u32 gpr[31]; // $1..$31; gpr[28] is $29 (sp) at the time of the exception
        u32 hi;
        u32 lo;
        u32 epc;
        u32 status;
        u32 cause;
    };

    static_assert(sizeof(exception_frame) == 36 * 4, "vectors.S frame layout");

    /// Writes to both the UART and the framebuffer console.
    void say(const char* text);
    void say_line(const char* text);
    void say_hex(u32 value);
} // namespace astia::boot::psp

extern "C" volatile astia::u32 astia_psp_timer_ticks;
extern "C" volatile astia::u32 astia_psp_syscall_epc;
extern "C" volatile astia::u32 astia_psp_syscall_code;
