#include <astia/arch/cpu.hpp>
#include <astia/arch/exception_frame.hpp>
#include <astia/arch/platform.hpp>
#include <astia/common.hpp>
#include <astia/log.hpp>

using logs = astia::log::context<"boot">::child<"aarch64">;

#include "early_boot.hpp"
#include "gic.hpp"
#include "irq.hpp"

extern "C" void kmain_entry(void* start_info);

// Provided when the scheduler is linked in; the IRQ boundary asks it whether
// dispatch left a reschedule pending.
extern "C" void astia_reschedule_if_needed() __attribute__((weak));

namespace astia::proc {
    void terminate_current_if_killed() __attribute__((weak));
}

// AArch64 early entry from arch/aarch64/start.S.  The bring-up stage owns its
// own entry; the production image prepares the identity map and boot info,
// then enters the generic kernel.
extern "C" [[noreturn]] void astia_aarch64_early_main(astia::u64 dtb_hint) {
    if (astia::boot::aarch64::virt::early::prepare(dtb_hint))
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
astia_aarch64_exception_entry(const astia::arch::aarch64::exception_frame* frame,
                              astia::u64                                   kind) {
    logs::error("aarch64 fault kind=%llu elr=%llx esr=%llx far=%llx",
                static_cast<unsigned long long>(kind),
                static_cast<unsigned long long>(frame->elr_el1),
                static_cast<unsigned long long>(frame->esr_el1),
                static_cast<unsigned long long>(frame->far_el1));
    astia::log::flush();

    astia::arch::platform::debug_exit(1);

    while (true) {
        __asm__ volatile("wfi");
    }
}

extern "C" void astia_aarch64_irq_entry(const astia::arch::aarch64::exception_frame* frame) {
    namespace aarch64 = astia::arch::aarch64;

    astia::arch::cpu::interrupt_enter();

    const aarch64::irq::dispatch_result result =
        aarch64::gicv3::acknowledge_and_complete();

    if (result.action == aarch64::irq::dispatch_action::fatal) {
        logs::error("aarch64 irq: no route for intid=%u",
                    static_cast<unsigned>(result.intid));
        astia::log::flush();

        astia::arch::platform::debug_exit(1);
    }

    astia::arch::cpu::interrupt_exit();

    (void) aarch64::irq::run_handoff();

    // SPSR.M[3:0] == 0 is EL0t.  A kill sent to a thread spinning in user
    // code (no syscalls) is only noticed here.
    if (frame != nullptr && (frame->spsr_el1 & 0xf) == 0 &&
        astia::proc::terminate_current_if_killed != nullptr)
        astia::proc::terminate_current_if_killed();

    // The ISR boundary is the only place a reschedule requested during
    // dispatch (timer tick, IPI, wake) may switch stacks.
    if (astia_reschedule_if_needed != nullptr)
        astia_reschedule_if_needed();
}
