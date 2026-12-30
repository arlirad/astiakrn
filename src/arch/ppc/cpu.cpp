// CPU primitives that the shared arch core depends on.
//
// cpu::relax() is the spin-wait hint every core::spinlock takes, so page_map
// (linked into the bring-up image) references it.  Keeping it out of port.cpp
// means that reference resolves without pulling in the full kernel port --
// context switching, logging and the heap -- which the bring-up image does
// not provide.  The rest of the CPU surface stays in port.cpp.
#include "cpu.hpp"

#include <astia/arch/cpu.hpp>

#include "timer.hpp"

namespace astia::arch {
    void cpu::relax() noexcept {
        asm volatile("nop");
    }

    void cpu::interrupts() {
        ppc::timer::enable_external_interrupt();
    }

    void cpu::nointerrupts() {
        ppc::timer::disable_external_interrupt();
    }

    bool cpu::check_interrupts() {
        return (ppc::read_msr() & ppc::msr_external_interrupt) != 0;
    }
} // namespace astia::arch
