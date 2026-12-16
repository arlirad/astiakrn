#pragma once

#include <astia/common.hpp>

// e500 exception plumbing.  vectors.S owns the assembly frame; this header is
// the C++ view of it plus the handler registration used by the boot stage.
namespace astia::arch::ppc {
    /// Register image built by vectors.S.  Field order and size must match the
    /// offsets in that file.
    struct exception_frame {
        u32 interrupted_stack;
        u32 gpr0;
        u32 exception;
        u32 cr;
        u32 lr;
        u32 xer;
        u32 gpr2;
        u32 gpr3;
        u32 gpr4;
        u32 gpr5;
        u32 gpr6;
        u32 gpr7;
        u32 gpr8;
        u32 gpr9;
        u32 gpr10;
        u32 gpr11;
        u32 gpr12;
        u32 reserved[3];
    };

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
    using fault_reporter    = void (*)(const exception_frame&);

    /// Point IVPR at 0 and IVOR0..15 at the stubs in vectors.S.
    void install_vectors();

    /// Register the handler for one IVOR index.  A null handler restores the
    /// default fault path.
    void set_handler(u32 exception, exception_handler handler);

    /// Called for an exception with no registered handler, before halting.
    void set_fault_reporter(fault_reporter reporter);

    extern "C" void ppc_exception_dispatch(exception_frame* frame);
} // namespace astia::arch::ppc
