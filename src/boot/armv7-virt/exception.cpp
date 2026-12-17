#include <astia/arch/exception_frame.hpp>
#include <astia/common.hpp>

#include "../../arch/armv7/fault_dispatch.hpp"
#include "board.hpp"
#include "pl011.hpp"
#include "syscall_entry.hpp"

namespace {
    using namespace astia::plat::armv7_virt;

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

    armv7_exception_report(4, frame->pc + 8);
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
