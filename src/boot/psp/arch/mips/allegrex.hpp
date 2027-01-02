#pragma once

#include <astia/common.hpp>

// Allegrex CP0 access for the PSP bring-up stage. Allegrex is MIPS II based:
// there is no `sel` field on mfc0/mtc0 (jpcsp ignores it, so `$15, 1` would
// hit PRId), EBase is CP0 register 25, and the syscall code is reported in
// CP0 register 21.
namespace astia::boot::psp::cp0 {
#define ASTIA_PSP_MFC0(reg)                                             \
    [] {                                                                \
        u32 value;                                                      \
        __asm__ volatile("mfc0 %0, $" #reg : "=r"(value) : : "memory"); \
        return value;                                                   \
    }()
#define ASTIA_PSP_MTC0(reg, value) \
    __asm__ volatile("mtc0 %0, $" #reg "\n\tnop\n\tnop" : : "r"(value) : "memory")

    inline u32 status() {
        return ASTIA_PSP_MFC0(12);
    }

    inline void set_status(u32 value) {
        ASTIA_PSP_MTC0(12, value);
    }

    inline u32 cause() {
        return ASTIA_PSP_MFC0(13);
    }

    inline u32 epc() {
        return ASTIA_PSP_MFC0(14);
    }

    inline u32 prid() {
        return ASTIA_PSP_MFC0(15);
    }

    inline u32 syscall_code() {
        return ASTIA_PSP_MFC0(21);
    }

    inline u32 ebase() {
        return ASTIA_PSP_MFC0(25);
    }

    inline void set_ebase(u32 value) {
        ASTIA_PSP_MTC0(25, value);
    }

#undef ASTIA_PSP_MFC0
#undef ASTIA_PSP_MTC0

    inline constexpr u32 status_ie  = 1u << 0;
    inline constexpr u32 status_exl = 1u << 1;
    inline constexpr u32 status_erl = 1u << 2;
    inline constexpr u32 status_bev = 1u << 22;

    inline constexpr u32 exc_interrupt = 0;
    inline constexpr u32 exc_syscall   = 8;

    inline u32 exception_code(u32 cause) {
        return (cause >> 2) & 0x1F;
    }

    inline bool in_delay_slot(u32 cause) {
        return (cause & 0x80000000u) != 0;
    }
} // namespace astia::boot::psp::cp0
