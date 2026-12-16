#pragma once

#include <astia/common.hpp>

#include <astia/arch/x86/io.hpp>
#include <astia/arch/x86/msr.hpp>

// Port I/O primitives used by the i686 drivers (PIC, PIT, serial).  The raw
// instructions and the MSR accessors live once in src/arch/x86-common; this
// header re-exports them under the i686 spelling.

namespace astia::arch::i686 {
    using x86::inb;
    using x86::inl;
    using x86::inw;
    using x86::io_wait;
    using x86::outb;
    using x86::outl;
    using x86::outw;
    using x86::rdmsr;
    using x86::wrmsr;
} // namespace astia::arch::i686
