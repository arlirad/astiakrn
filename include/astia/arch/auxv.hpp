#pragma once

#include <astia/common.hpp>

// Astia extensions to the ELF auxiliary vector the kernel builds on the user
// startup stack.  The dynamic interpreter (ld.astia.so) reads them to place
// the static TLS blocks of the payload and of the shared objects it loads.
//
// The TLS contract, confirmed for all ports:
//
//   user_tls_base = user_layout_policy::tls_base, the fixed address of the
//                   payload's static TLS image.
//   lead          = arch::tls_thread_pointer_offset(): bytes from the thread
//                   pointer to the image start on Variant I ports, 0 on
//                   Variant II ports.
//   delta         = arch::tls_thread_pointer_delta(lead, tls_span): the
//                   remaining distance from the image start to the thread
//                   pointer.  The weak default is -lead for Variant I and
//                   tls_span for Variant II; ppc64 overrides it because the
//                   PowerPC ABI puts TP a fixed 0x7000 bytes into the block.
//   tp_out        = user_tls_base + lead + delta, published as
//                   AT_ASTIA_TLS_TP.
//
// AT_ASTIA_TLS_TP names the ARCHITECTURAL thread pointer: the value the port
// programs into its hardware TLS register (CP0 UserLocal, TPIDR_EL0, tp, r13,
// %fs/%gs).  The process's stored _tls_tcb remains the TCB base used for clone
// and context conversion, so a port whose conversion adds the lead to reach
// the architectural register (RISC-V) publishes the converted value, not the
// stored one.  AT_ASTIA_TLS_BASE is the payload image start - not necessarily
// the thread pointer - and AT_ASTIA_TLS_LIMIT is the lowest address the
// interpreter may lay shared-object blocks out in; it grows down from the
// base.
namespace astia::arch {
    inline constexpr usz at_astia_tls_base     = 0x41;
    inline constexpr usz at_astia_tls_tp       = 0x42;
    inline constexpr usz at_astia_tls_limit    = 0x43;
    inline constexpr usz at_astia_payload_base = 0x44;

    /// Nonzero when the exec loader already applied the payload's RELATIVE
    /// dynamic relocations at map time.  The userspace interpreter skips its
    /// own RELATIVE pass only when this says so: the kernel's behaviour
    /// depends on its version, so the loader cannot assume it.
    inline constexpr usz at_astia_exec_relocated = 0x45;
} // namespace astia::arch
