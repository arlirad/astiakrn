#include "user.hpp"

#include <astia/common.hpp>

#include "board.hpp"
#include "cpu.hpp"
#include "pl011.hpp"
#include "usermode.hpp"

extern "C" [[noreturn]] void armv7_user_entry();

namespace astia::boot::armv7::virt::user {
    namespace {
        using namespace astia::plat::armv7_virt;

        constexpr u32 stack_words = 1024;

        alignas(8) u32 user_stack[stack_words];

        pl011_uart console{pl011_base};
    } // namespace

    [[noreturn]] void run() {
        console.initialize(static_cast<u32>(pl011_clock));

        console.write_line("ASTIA ARMV7 VIRT BOOT: USER MODE");

        // The proof only exercises SVCs.  Keep maskable interrupts closed
        // across the mode switch (armv7_enter_user inherits the mask), so
        // the still-armed 1 ms tick cannot interleave with the user-mode
        // sequence and make the proof depend on timing.
        astia::arch::armv7::cpu::nointerrupts();

        astia::arch::armv7::armv7_enter_user(
            static_cast<u32>(reinterpret_cast<usz>(&armv7_user_entry)),
            static_cast<u32>(reinterpret_cast<usz>(user_stack + stack_words)));
    }
} // namespace astia::boot::armv7::virt::user

// Runs unprivileged (USR mode).  The SVC handler returns here after each
// syscall; the final one stops the stage.
extern "C" [[noreturn]] void armv7_user_entry() {
    // CPACR must grant unprivileged access to CP10/CP11, and the kernel SVC
    // path must leave the user VFP file alone: pin a value in d0/d8 across
    // the syscalls and check it before exiting.
    constexpr astia::u64 pinned = 0x4008000000000000ull; // 3.0

    astia::u64 d0_readback = 0;
    astia::u64 d8_readback = 0;

    __asm__ volatile(".fpu vfpv4\n\t"
                     "vldr d0, [%0]\n\t"
                     "vldr d8, [%0]"
                     :
                     : "r"(&pinned)
                     : "memory");

    __asm__ volatile("svc #1" ::: "memory");
    __asm__ volatile("svc #2" ::: "memory");
    __asm__ volatile("svc #3" ::: "memory");

    __asm__ volatile(".fpu vfpv4\n\t"
                     "vstr d0, [%0]\n\t"
                     "vstr d8, [%1]"
                     :
                     : "r"(&d0_readback), "r"(&d8_readback)
                     : "memory");

    if (d0_readback != pinned || d8_readback != pinned) {
        // Not the exit SVC: the smoke then misses "user: exit".
        __asm__ volatile("svc #0x5a" ::: "memory");
    }

    __asm__ volatile("svc #4" ::: "memory");

    while (true) {
    }
}
