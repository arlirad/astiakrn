#pragma once

#include <astia/arch/ppc/exception_frame.hpp>
#include <astia/common.hpp>

// e500 exception plumbing.  vectors.S owns the assembly frame; this header is
// the C++ view of it plus the handler registration used by the boot stage.
namespace astia::arch::ppc {
    /// IVOR indices used by this port.
    enum class exception_number : u32 {
        critical_input      = 0,
        machine_check       = 1,
        data_storage        = 2,
        instruction_storage = 3,
        external_input      = 4,
        alignment           = 5,
        program             = 6,
        floating_point      = 7,
        system_call         = 8,
        apu_unavailable     = 9,
        decrementer         = 10,
        fixed_interval      = 11,
        watchdog            = 12,
        data_tlb            = 13,
        instruction_tlb     = 14,
        debug               = 15,
    };

    using exception_handler = void (*)(exception_frame&);

    /// Why the fault reporter was called.  A nested fault reports twice -
    /// the exception that was already in flight, then the one that faulted
    /// inside it - so a reporter can label the two and knows that live
    /// fault registers (DEAR/ESR) only describe the inner one.
    enum class fault_kind : u32 {
        unhandled,
        nested_outer,
        nested_inner,
    };

    using fault_reporter = void (*)(fault_kind kind, const exception_frame& frame);

    /// Point IVPR at 0 and IVOR0..15 at the stubs in vectors.S.
    void install_vectors();

    /// Probe whether the CPU implements rfmci (the machine-check return)
    /// and publish the answer for the vector restore path.  Call once after
    /// the vectors are installed; it briefly installs an IVOR6 handler.
    void detect_rfmci();

    /// The probed answer: true when rfmci is available.
    bool rfmci_available();

    /// Register the handler for one IVOR index.  A null handler restores the
    /// default fault path.
    void set_handler(u32 exception, exception_handler handler);

    /// Called for an exception with no registered handler, before halting,
    /// and twice when a guarded exception nests: once with the outer frame
    /// and once with the frame that faulted inside it.
    void set_fault_reporter(fault_reporter reporter);

    extern "C" void ppc_exception_dispatch(exception_frame* frame);
} // namespace astia::arch::ppc
