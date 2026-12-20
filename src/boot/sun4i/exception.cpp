#include <astia/arch/exception_frame.hpp>
#include <astia/common.hpp>

#include "../../arch/armv7/context.hpp"
#include "../../arch/armv7/fault_dispatch.hpp"
#include "board.hpp"
#include "sun4i_uart.hpp"
#include "syscall_entry.hpp"

namespace astia::proc {
    /// src/proc/proc.cpp: exits the current thread once a fatal signal or a
    /// process exit marked it.  Weak: the bring-up image links this boot
    /// library without the process layer.
    void terminate_current_if_killed() __attribute__((weak));
}

namespace {
    using namespace astia::plat::sun4i;

    [[nodiscard]] const char* exception_name(astia::u32 kind) {
        switch (kind) {
        case 0:
            return "reset";
        case 1:
            return "undefined";
        case 2:
            return "svc";
        case 3:
            return "prefetch-abort";
        case 4:
            return "data-abort";
        case 5:
            return "reserved";
        case 6:
            return "irq";
        case 7:
            return "fiq";
        }

        return "unknown";
    }

    [[nodiscard]] astia::u32 read_cpsr() {
        astia::u32 value = 0;

        __asm__ volatile("mrs %0, cpsr" : "=r"(value));

        return value;
    }

    /// Exception return boundary for a fault the process layer took: a
    /// fatal delivery only marks the thread for kill, so the exit happens
    /// before RFEIA would resume the faulting instruction.
    void user_fault_epilogue() {
        if (astia::proc::terminate_current_if_killed != nullptr)
            astia::proc::terminate_current_if_killed();
    }

    [[noreturn]] void halt() {
        while (true) {
            __asm__ volatile("wfi");
        }
    }
} // namespace

// Called from the arch vector stubs with the exception kind and the banked
// link register.  The stub has already switched to supervisor mode; there is
// no return path.
extern "C" void armv7_exception_report(astia::u32 kind, astia::u32 address) {
    astia::plat::sun4i::sun4i_uart console{astia::plat::sun4i::uart0_base};

    console.initialize(astia::plat::sun4i::uart_clock_hz);

    console.write("exception: kind=");
    console.write(exception_name(kind));
    console.write(" lr=0x");
    console.write_hex(address, 8);
    console.write(" cpsr=0x");
    console.write_hex(read_cpsr(), 8);

    if (kind == 4) {
        astia::u32 fault_status  = 0;
        astia::u32 fault_address = 0;

        __asm__ volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(fault_status));
        __asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(fault_address));

        console.write(" dfsr=0x");
        console.write_hex(fault_status, 8);
        console.write(" dfar=0x");
        console.write_hex(fault_address, 8);
    }

    console.write_line("");

    console.write_line("ASTIA SUN4I A10 BOOT: EXCEPTION HALT");

    halt();
}

// Runs on the supervisor stack with the interrupted context saved at
// `frame`: r0-r12, the banked lr, then the retry pc and cpsr.  A user fault
// the process layer can repair (lazy stack growth, copy-on-write) returns
// through RFEIA and retries the faulting instruction; everything else is
// fatal until the signal path gets the same entry.
extern "C" void armv7_data_abort_dispatch(astia::arch::armv7::exception_frame* frame) {
    if (frame == nullptr)
        return;

    astia::u32 fault_status  = 0;
    astia::u32 fault_address = 0;

    __asm__ volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(fault_status));
    __asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(fault_address));

    const bool from_user = (frame->cpsr & 0x1fu) == 0x10u;
    const bool write     = (fault_status & (1u << 11)) != 0;

    if (from_user && astia::arch::repair_user_fault(fault_address, write))
        return;

    if (from_user &&
        astia::arch::deliver_user_fault(*frame, fault_address, fault_status)) {
        user_fault_epilogue();

        return;
    }

    if (from_user) {
        // Diagnostic: the banked USR sp/lr are not in the exception frame,
        // and reading them by switching to USR would fault on the next
        // instruction fetch (kernel text is privileged-only), so report
        // only what the frame carries.
        astia::plat::sun4i::sun4i_uart console{astia::plat::sun4i::uart0_base};

        console.write("user-abort: pc=0x");
        console.write_hex(frame->pc, 8);
        console.write(" spsr=0x");
        console.write_hex(frame->cpsr, 8);
        console.write(" dfsr=0x");
        console.write_hex(fault_status, 8);
        console.write(" dfar=0x");
        console.write_hex(fault_address, 8);
        console.write_line("");
    }

    armv7_exception_report(4, frame->pc + 8);
}

// Prefetch abort: IFAR/IFSR carry the address and cause.  The stub already
// rewound lr to the aborted instruction, so a delivered signal resumes or
// terminates from the same frame shape as a data abort.
extern "C" void
armv7_prefetch_abort_dispatch(astia::arch::armv7::exception_frame* frame) {
    if (frame == nullptr)
        return;

    astia::u32 fault_status  = 0;
    astia::u32 fault_address = 0;

    __asm__ volatile("mrc p15, 0, %0, c5, c0, 1" : "=r"(fault_status));
    __asm__ volatile("mrc p15, 0, %0, c6, c0, 2" : "=r"(fault_address));

    const bool from_user = (frame->cpsr & 0x1fu) == 0x10u;

    if (from_user &&
        astia::arch::deliver_user_fault(*frame, fault_address, fault_status)) {
        user_fault_epilogue();

        return;
    }

    armv7_exception_report(3, frame->pc + 4);
}

// Undefined instruction: there is no fault address register.  A VFP
// instruction that traps lands here too:
//
//  - FPEXC.EX set means a VFP exception (FPSCR trap enable, or an exception
//    the hardware could not complete).  POSIX delivers it as SIGFPE.  EX
//    stays set until software clears it, so take it before the handler can
//    resume; the FPSCR exception flags stay for the handler.
//  - Otherwise it is a plain undefined instruction - including a VFP
//    instruction on a core where the unit is unavailable or disabled - and
//    the thread gets SIGILL.
extern "C" void armv7_undefined_dispatch(astia::arch::armv7::exception_frame* frame) {
    if (frame == nullptr)
        return;

    const bool from_user    = (frame->cpsr & 0x1fu) == 0x10u;
    const bool fp_exception = from_user && astia::arch::armv7::armv7_vfp_take_exception();

    if (from_user &&
        astia::arch::deliver_user_undefined(*frame, frame->pc, fp_exception)) {
        user_fault_epilogue();

        return;
    }

    armv7_exception_report(1, frame->pc + 4);
}

// Runs on the supervisor stack with the interrupted context saved at
// `frame`.  A user SVC is a syscall: the frozen ABI dispatches it and
// RFEIA returns to the caller unless the handler stops the stage.  A
// supervisor SVC is a diagnostic probe.
extern "C" void armv7_svc_dispatch(astia::arch::armv7::exception_frame* frame) {
    if (frame == nullptr)
        return;

    astia::plat::sun4i::sun4i_uart console{astia::plat::sun4i::uart0_base};

    const astia::u32 return_address = frame->pc;
    const astia::u32 saved_spsr     = frame->cpsr;

    // The SVC immediate lives in the low 24 bits of the calling instruction.
    const auto* instruction    = reinterpret_cast<const astia::u32*>(return_address - 4);
    const astia::u32 immediate = *instruction & 0xffffffu;

    if ((saved_spsr & 0x1fu) == 0x10u) {
        if (astia::arch::armv7::handle_user_svc(*frame))
            return;

        if (immediate == 4) {
            console.write_line("user: exit");

            while (true) {
                __asm__ volatile("wfi");
            }
        }

        console.write("user: syscall=0x");
        console.write_hex(immediate, 8);
        console.write_line("");

        return;
    }

    console.write("svc: imm=0x");
    console.write_hex(immediate, 8);
    console.write(" lr=0x");
    console.write_hex(return_address, 8);
    console.write(" spsr=0x");
    console.write_hex(saved_spsr, 8);
    console.write_line("");
}
