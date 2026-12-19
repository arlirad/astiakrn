#include <astia/arch/exception_frame.hpp>
#include <astia/common.hpp>

#include "../../arch/armv7/context.hpp"
#include "../../arch/armv7/fault_dispatch.hpp"
#include "board.hpp"
#include "pl011.hpp"
#include "syscall_entry.hpp"

namespace astia::proc {
    /// src/proc/proc.cpp: exits the current thread once a fatal signal or a
    /// process exit marked it.  Weak: the bring-up image links this boot
    /// library without the process layer.
    void terminate_current_if_killed() __attribute__((weak));
}

namespace {
    using namespace astia::plat::armv7_virt;

    constexpr astia::u32 user_mode = 0x10;

    [[nodiscard]] bool from_user(astia::u32 cpsr) {
        return (cpsr & 0x1fu) == user_mode;
    }

    /// Exception return boundary for a fault the process layer took.  A
    /// fatal delivery only marks the thread for kill (the signal hook never
    /// unwinds), so the exit has to happen here before RFEIA would resume
    /// the faulting instruction.  A handler delivery leaves no kill pending
    /// and returns to the stub, which enters the handler.
    void user_fault_epilogue() {
        if (astia::proc::terminate_current_if_killed != nullptr)
            astia::proc::terminate_current_if_killed();
    }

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
} // namespace

// Called from the arch vector stubs with the exception kind and the banked
// link register.  The stub has already switched to supervisor mode; there is
// no return path.
extern "C" void armv7_exception_report(astia::u32 kind, astia::u32 address) {
    astia::plat::armv7_virt::pl011_uart console{astia::plat::armv7_virt::pl011_base};

    console.initialize(static_cast<astia::u32>(astia::plat::armv7_virt::pl011_clock));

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

    console.write_line("ASTIA ARMV7 VIRT BOOT: EXCEPTION HALT");

    while (true) {
        __asm__ volatile("wfi");
    }
}

// Runs on the supervisor stack with the interrupted context saved at
// `frame`: r0-r12, the banked lr, then the retry pc and cpsr.  A user fault
// the process layer can repair (lazy stack growth, copy-on-write) returns
// through RFEIA and retries the faulting instruction; an unrepairable one
// goes to the signal path, which either installs a handler frame or kills
// the thread.  Kernel faults stay fatal.
extern "C" void armv7_data_abort_dispatch(astia::arch::armv7::exception_frame* frame) {
    if (frame == nullptr)
        return;

    astia::u32 fault_status  = 0;
    astia::u32 fault_address = 0;

    __asm__ volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(fault_status));
    __asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(fault_address));

    const bool user  = from_user(frame->cpsr);
    const bool write = (fault_status & (1u << 11)) != 0;

    if (user) {
        if (astia::arch::repair_user_fault(fault_address, write))
            return;

        if (astia::arch::deliver_user_fault(*frame, fault_address, fault_status)) {
            user_fault_epilogue();

            return;
        }
    }

    // The generic report below prints the CPSR of *this* handler, so a fault
    // taken from user mode reads as a supervisor-mode fault.  Name the
    // interrupted context first: the mode and pc/lr identify the faulting
    // code, the banked user sp catches a corrupted stack, and r7 is the call
    // number when the fault interrupted an SVC.
    {
        astia::plat::armv7_virt::pl011_uart console{astia::plat::armv7_virt::pl011_base};

        console.write("abort: mode=0x");
        console.write_hex(frame->cpsr & 0x1fu, 2);
        console.write(" pc=0x");
        console.write_hex(frame->pc, 8);
        // The frame's lr is the return address the abort handler retries,
        // not the interrupted user lr (which stays in the USR bank).
        console.write(" retry=0x");
        console.write_hex(frame->lr, 8);

        if (user) {
            // Read the banked USR sp/lr through the SYS window.  The output
            // registers are pinned: a compiler-chosen register could be r14,
            // and writing it in SYS mode would destroy the user lr.
            astia::u32 user_sp = 0;
            astia::u32 user_lr = 0;

            {
                register astia::u32 bank_sp asm("r0");
                register astia::u32 bank_lr asm("r1");

                __asm__ volatile("cps #0x1f\n\tmov %0, sp\n\tmov %1, lr\n\tcps #0x13"
                                 : "=r"(bank_sp), "=r"(bank_lr)
                                 :
                                 : "memory");

                user_sp = bank_sp;
                user_lr = bank_lr;
            }

            console.write(" usp=0x");
            console.write_hex(user_sp, 8);
            console.write(" ulr=0x");
            console.write_hex(user_lr, 8);
        }

        console.write(" r7=0x");
        console.write_hex(frame->r[7], 8);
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

    if (from_user(frame->cpsr) &&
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

    const bool user         = from_user(frame->cpsr);
    const bool fp_exception = user && astia::arch::armv7::armv7_vfp_take_exception();

    if (user && astia::arch::deliver_user_undefined(*frame, frame->pc, fp_exception)) {
        user_fault_epilogue();

        return;
    }

    armv7_exception_report(1, frame->pc + 4);
}

// Runs on the supervisor stack with the interrupted context saved at `frame`:
// r0-r12, the banked lr, then the SRSDB pair (the interrupted pc and cpsr).
// The vector stub returns through RFEIA after this function returns.
extern "C" void armv7_svc_dispatch(astia::arch::armv7::exception_frame* frame) {
    // The console is already initialized by the boot entry; re-initializing
    // here disables the UART mid-stream and drops pending output.
    astia::plat::armv7_virt::pl011_uart console{astia::plat::armv7_virt::pl011_base};

    const astia::u32 return_address = frame->pc;
    const astia::u32 saved_spsr     = frame->cpsr;

    // The SVC immediate lives in the low 24 bits of the calling instruction.
    const auto* instruction    = reinterpret_cast<const astia::u32*>(return_address - 4);
    const astia::u32 immediate = *instruction & 0xffffffu;

    // USR mode CPSR: an unprivileged caller.  Its SVCs are syscalls and the
    // stub returns to it through RFEIA unless the handler stops the stage.
    // The generic kernel dispatches them through the astia::sys path; the
    // bring-up image has no sys graph and keeps the proof below.
    if ((saved_spsr & 0x1fu) == 0x10u) {
        if (astia::arch::armv7::handle_user_svc(*frame))
            return;

        if (immediate == 4) {
            console.write_line("user: exit");
            console.write_line("ASTIA ARMV7 VIRT BOOT: USER MODE OK");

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

    console.write("diag: cr=0x");
    console.write_hex(*reinterpret_cast<volatile astia::u32*>(0x09000030), 8);
    console.write(" fr=0x");
    console.write_hex(*reinterpret_cast<volatile astia::u32*>(0x09000018), 8);
    console.write_line("");
}
