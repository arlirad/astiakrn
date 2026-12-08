#include <astia/arch/exception_frame.hpp>
#include <astia/arch/platform.hpp>
#include <astia/common.hpp>

extern "C" void kmain_entry(void* start_info);

// AArch64 early entry from arch/aarch64/start.S.  The bring-up stage owns its
// own entry; the production image enters the generic kernel here.  The FDT ->
// astia::boot::boot_info handoff and the arch init steps are the next step.
extern "C" [[noreturn]] void astia_aarch64_early_main(astia::u64) {
    kmain_entry(nullptr);

    while (true) {
        __asm__ volatile("wfi");
    }
}

// First entry of a fresh kernel context (arch/aarch64/context.S calls these).
extern "C" void astia_aarch64_context_start(void (*function)(void*), void* argument) {
    if (function != nullptr)
        function(argument);
}

extern "C" [[noreturn]] void astia_aarch64_context_returned() {
    while (true) {
        __asm__ volatile("wfi");
    }
}

// arch/aarch64/exception.S installs the vector table and calls these C
// continuations.  The generic AArch64 fault/IRQ router is the next step; the
// bring-up stage has its own richer implementation.
extern "C" void
astia_aarch64_exception_entry(const astia::arch::aarch64::exception_frame*, astia::u64) {
    astia::arch::platform::debug_exit(1);

    while (true) {
        __asm__ volatile("wfi");
    }
}

extern "C" void astia_aarch64_irq_entry(const astia::arch::aarch64::exception_frame*) {
    astia::arch::platform::debug_exit(1);

    while (true) {
        __asm__ volatile("wfi");
    }
}
