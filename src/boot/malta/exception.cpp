#include <astia/common.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/hw/uart16550.hpp>

// Weak: the self-contained bring-up image links no syscall layer.
extern "C" astia::i64 astia_syscall_dispatch(astia::u64 nr, astia::u64 a0, astia::u64 a1,
                                            astia::u64 a2, astia::u64 a3, astia::u64 a4,
                                            astia::u64 a5,
                                            astia::arch::syscall_return* image)
    __attribute__((weak));

namespace astia::arch {
    void syscall_entry_capture(syscall_return& image, const u64* args, u64 epc,
                               u64 status, u64 sp, const u64* callee, u64 fp, u64 lr);
    void syscall_entry_return(syscall_return& image, u64* args, u64& epc, u64& status,
                              u64& sp, u64* callee, u64& fp, u64& lr, i64 result);
} // namespace astia::arch

#include "board.hpp"
#include "cpu.hpp"
#include "irq.hpp"
#include "kernel_tlb.hpp"
#include "timer.hpp"

namespace astia::arch {
    // Provided by src/arch/mips64/interrupts.cpp: run one legacy IRQ line.
    void dispatch_irq(u8 irq);

    namespace mips {
        // Provided by src/arch/mips64/page_map.cpp: install the TLB entry
        // for a refill fault from the owning software page table.
        bool handle_tlb_refill(u64 fault_address);
    } // namespace mips

    // Provided by src/arch/mips64/port.cpp.
    bool offer_user_fault(u64 address, bool write);
} // namespace astia::arch

namespace {
    using namespace astia;

    /// Mirror of the frame vectors.S saves (FRAME_* offsets there).  Checked
    /// field by field so the C side cannot drift from the assembly.
    struct exception_frame {
        u64 at, v0, v1;
        u64 a0, a1, a2, a3;
        u64 t0, t1, t2, t3, t4, t5, t6, t7;
        u64 s0, s1, s2, s3, s4, s5, s6, s7;
        u64 t8, t9, fp, ra, epc, cause, status, sp, hi, lo, pad;
    };

    static_assert(sizeof(exception_frame) == 272);
    static_assert(__builtin_offsetof(exception_frame, a0) == 24);
    static_assert(__builtin_offsetof(exception_frame, s0) == 120);
    static_assert(__builtin_offsetof(exception_frame, ra) == 208);
    static_assert(__builtin_offsetof(exception_frame, epc) == 216);
    static_assert(__builtin_offsetof(exception_frame, status) == 232);
    static_assert(__builtin_offsetof(exception_frame, sp) == 240);

    using namespace astia;

    [[nodiscard]] const char* exception_name(u32 code) {
        switch (code) {
        case 0:
            return "interrupt";
        case 1:
            return "tlb-modify";
        case 2:
            return "tlb-load";
        case 3:
            return "tlb-store";
        case 4:
            return "address-error-load";
        case 5:
            return "address-error-store";
        case 6:
            return "instruction-bus-error";
        case 7:
            return "data-bus-error";
        case 8:
            return "syscall";
        case 9:
            return "breakpoint";
        case 10:
            return "reserved-instruction";
        case 11:
            return "coprocessor-unusable";
        case 12:
            return "overflow";
        case 13:
            return "trap";
        case 15:
            return "floating-point";
        case 22:
            return "mdmx";
        case 23:
            return "watch";
        case 24:
            return "machine-check";
        case 30:
            return "cache-error";
        }

        return "unknown";
    }
} // namespace

// TLB refill entry.  The assembly stub already saved the full frame, set EXL
// and moved to the exception stack, so this may use the C stack.  It resolves
// the faulting address in the kernel TLB window and installs the entry; an
// unmapped address is fatal here until user address spaces exist.
extern "C" int astia_mips64_tlb_refill() {
    using namespace astia;

    u64 bad = 0;

    __asm__ volatile("dmfc0 %0, $8" : "=r"(bad));

    // The heap/user window is 32-bit compatible space.  Canonicalize to the
    // sign-extended 64-bit form that the mappings are keyed by: bits 63:32
    // must equal bit 31 of the address.
    bad = static_cast<u64>(static_cast<i64>(static_cast<i32>(static_cast<u32>(bad))));

    if (arch::mips::handle_tlb_refill(bad))
        return 1;

    // A user page can be valid in the VMA but not yet backed (lazy stack,
    // demand heap).  Offer the fault to the process layer, then retry.
    {
        u64 cause = 0;

        __asm__ volatile("mfc0 %0, $13" : "=r"(cause));

        const u32  code  = (static_cast<u32>(cause) >> 2) & 0x1fu;
        const bool write = code == 3 || code == 1;

        if (arch::offer_user_fault(bad & ~0xfffull, write) &&
            arch::mips::handle_tlb_refill(bad))
            return 1;
    }

    hw::uart16550 console{plat::malta::uart_base, plat::malta::uart_register_shift,
                          plat::malta::uart_access};

    console.write("refill: unmapped va=0x");
    console.write_hex(bad, 16);
    console.write(" epc=0x");

    {
        u64 epc = 0;

        __asm__ volatile("dmfc0 %0, $14" : "=r"(epc));
        console.write_hex(epc, 16);
    }

    console.write_line("");

    console.write_line("ASTIA MIPS64 MALTA BOOT: REFILL HALT");

    while (true) {
        __asm__ volatile("wait");
    }
}

// Called from the arch vector entry with the saved CP0 state.  Returns non-zero
// when the exception was handled and the interrupted context can resume; zero
// makes the assembly entry halt the CPU.
extern "C" int astia_mips64_exception_entry(astia::u32 cause, astia::u64 epc,
                                            astia::u32 status, astia::u64 sysnum,
                                            astia::u64 argument,
                                            astia::u64 frame_address) {
    using namespace astia;

    (void) sysnum;
    (void) argument;

    constexpr u32 cause_timer_interrupt = 1u << 15; // IP7
    const u32     code                  = (cause >> 2) & 0x1f;
    const bool    code_is_interrupt     = code == 0;

    if (code_is_interrupt && (cause & cause_timer_interrupt) != 0) {
        boot::malta::irq::timer_ticks = boot::malta::irq::timer_ticks + 1;

        arch::mips64::timer::account_tick(false);

        hw::uart16550 console{plat::malta::uart_base, plat::malta::uart_register_shift,
                              plat::malta::uart_access};

        console.write("irq: timer=0x");
        console.write_hex(boot::malta::irq::timer_ticks, 8);
        console.write(" count=0x");
        console.write_hex(arch::mips64::timer::count(), 8);
        console.write_line("");

        arch::mips64::timer::rearm(boot::malta::irq::timer_interval);

        return 1;
    }

    // TLB invalid/modify reach the general vector even though the pair exists
    // (the sibling half had V=0, or D=0 on a write).  Fill it from the software
    // table exactly like a refill.
    if (code == 1 || code == 2 || code == 3)
        return astia_mips64_tlb_refill();

    if (code_is_interrupt) {
        // Device lines other than the timer: dispatch whatever is pending and
        // enabled.  Lines 0-6 are the legacy interrupt inputs.
        const u32 enabled = arch::mips64::cpu::status();

        for (u32 line = 0; line < 7; ++line) {
            if ((cause & (1u << (8 + line))) != 0 && (enabled & (1u << (8 + line))) != 0)
                astia::arch::dispatch_irq(static_cast<u8>(line));
        }

        return 1;
    }

    hw::uart16550 console{plat::malta::uart_base, plat::malta::uart_register_shift,
                          plat::malta::uart_access};

    // Synchronous proof: a syscall returns to the instruction after it.
    // The n64 ABI carries the syscall number in v0; the full frame hand-off
    // to the generic syscall layer comes with M3.
    if (code == 8) {
        auto& frame = *reinterpret_cast<exception_frame*>(frame_address);

        u64 args[6] = {frame.a0, frame.a1, frame.a2,
                       frame.a3, frame.t0, frame.t1};
        u64 callee[8] = {frame.s0, frame.s1, frame.s2, frame.s3,
                         frame.s4, frame.s5, frame.s6, frame.s7};

        // EPC points at the syscall itself on MIPS; the image carries the
        // resume point.  A syscall in a delay slot resumes past the branch.
        const u64 advance = (frame.cause & 0x80000000u) != 0 ? 8u : 4u;

        astia::arch::syscall_return image{};

        console.write("epc in=0x");
        console.write_hex(frame.epc, 16);
        console.write_line("");

        astia::arch::syscall_entry_capture(image, args, frame.epc + advance,
                                          frame.status, frame.sp, callee, frame.fp,
                                          frame.ra);

        const u64 number = frame.v0;
        i64       result = 0;

        if (astia_syscall_dispatch != nullptr) {
            result = astia_syscall_dispatch(number, args[0], args[1], args[2], args[3],
                                            args[4], args[5], &image);
        }

        // Selective trace: which daemons init spawns and what waitpid gets.
        static u32 waitpid_traces = 0;

        if (number == 14) {
            console.write("spawnve path=");
            console.write(reinterpret_cast<const char*>(args[0]));
            console.write(" result=0x");
            console.write_hex(static_cast<u64>(result), 16);
            console.write_line("");
        }
        else if (number == 13 && waitpid_traces < 5) {
            waitpid_traces = waitpid_traces + 1;
            console.write("waitpid pid=0x");
            console.write_hex(args[0], 16);
            console.write(" result=0x");
            console.write_hex(static_cast<u64>(result), 16);
            console.write_line("");
        }
        else {
            static u32 generic_traces = 0;

            if (generic_traces < 8) {
                generic_traces = generic_traces + 1;
                console.write("syscall: epc=0x");
                console.write_hex(frame.epc, 16);
                console.write_line("");
            }
        }

        astia::arch::syscall_entry_return(image, args, frame.epc, frame.status,
                                         frame.sp, callee, frame.fp, frame.ra,
                                         result);

        console.write("epc out=0x");
        console.write_hex(frame.epc, 16);
        console.write(" sp out=0x");
        console.write_hex(frame.sp, 16);
        console.write_line("");

        frame.a0 = args[0];
        frame.a1 = args[1];
        frame.a2 = args[2];
        frame.a3 = args[3];
        frame.t0 = args[4];
        frame.t1 = args[5];

        frame.s0 = callee[0];
        frame.s1 = callee[1];
        frame.s2 = callee[2];
        frame.s3 = callee[3];
        frame.s4 = callee[4];
        frame.s5 = callee[5];
        frame.s6 = callee[6];
        frame.s7 = callee[7];

        frame.v0 = static_cast<u64>(result);

        if (astia_syscall_dispatch != nullptr) {
            // The image owns EPC and Status: a signal-delivery path may have
            // redirected them.
            __asm__ volatile("dmtc0 %0, $14" : : "r"(frame.epc) : "memory");
            __asm__ volatile("mtc0 %0, $12" : : "r"(static_cast<u32>(frame.status))
                                              : "memory");
            __asm__ volatile("ehb");
        }
        else {
            // Self-contained bring-up image: no dispatcher.  The image
            // round trip above already advanced EPC past the syscall.
            arch::mips64::cpu::set_epc(frame.epc);
        }

        return 1;
    }

    console.write("exception: code=0x");
    console.write_hex(code, 2);
    console.write(" cause=0x");
    console.write_hex(cause, 8);
    console.write(" epc=0x");
    console.write_hex(epc, 16);
    console.write(" badvaddr=0x");

    {
        u64 bad = 0;

        __asm__ volatile("dmfc0 %0, $8" : "=r"(bad));

        console.write_hex(bad, 16);
    }

    console.write(" status=0x");
    console.write_hex(status, 8);
    console.write_line("");
    console.write("exception: ");
    console.write(exception_name(code));
    console.write_line("");
    console.write_line("ASTIA MIPS64 MALTA BOOT: EXCEPTION HALT");

    return 0;
}
