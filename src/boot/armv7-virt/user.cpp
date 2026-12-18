#include "user.hpp"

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
    __asm__ volatile("svc #1" ::: "memory");
    __asm__ volatile("svc #2" ::: "memory");
    __asm__ volatile("svc #3" ::: "memory");
    __asm__ volatile("svc #4" ::: "memory");

    while (true) {
    }
}
