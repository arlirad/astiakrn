#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>

#include "context.hpp"

// Debug canary for the syscall save area, enabled by the
// ASTIA_MIPS64_SYSCALL_CANARY CMake option: vectors.S paints the exception
// frame before saving registers and this file verifies it after every stage
// that could write it.  An anomaly is printed on the polled UART and halts.
#ifndef ASTIA_MIPS64_SYSCALL_CANARY
#define ASTIA_MIPS64_SYSCALL_CANARY 0
#endif

#if ASTIA_MIPS64_SYSCALL_CANARY
#include "syscall_canary.h"
#endif

// Weak: the self-contained bring-up image links no syscall layer.
// Weak: the self-contained bring-up image links no scheduler.
// Both hooks below are weak: the bring-up links neither the process layer
// nor the scheduler.
namespace astia::proc {
    void terminate_current_if_killed() __attribute__((weak));
} // namespace astia::proc

extern "C" void astia_reschedule_if_needed() __attribute__((weak));

extern "C" astia::i64 astia_syscall_dispatch(astia::u64 nr, astia::u64 a0, astia::u64 a1,
                                             astia::u64 a2, astia::u64 a3, astia::u64 a4,
                                             astia::u64                   a5,
                                             astia::arch::syscall_return* image)
    __attribute__((weak));

namespace astia::arch {
    void syscall_entry_capture(syscall_return& image, const u64* args, u64 epc,
                               u64 status, u64 sp, const u64* callee, u64 fp, u64 lr,
                               u64 t9, u64 userlocal);
    void syscall_entry_return(syscall_return& image, u64* args, u64& epc, u64& status,
                              u64& sp, u64* callee, u64& fp, u64& lr, u64& t9,
                              u64& userlocal, i64 result);
} // namespace astia::arch

#include "board.hpp"
#include "cpu.hpp"
#include "irq.hpp"
#include "timer.hpp"

namespace astia::arch {
    // Provided by src/arch/mips64/interrupts.cpp: run one legacy IRQ line.
    void dispatch_irq(u8 irq);

    namespace mips {
        // Provided by src/arch/mips64/page_map.cpp: install the TLB entry
        // for a refill fault from the owning software page table.
        bool handle_tlb_refill(u64 fault_address, bool write);
    } // namespace mips

    // Provided by src/arch/mips64/port.cpp.
    bool offer_user_fault(u64 address, bool write);
    bool offer_user_fault_signal(interrupt_frame* frame, u64 address, u64 error);
} // namespace astia::arch

namespace {
    using namespace astia;

    /// Mirror of the frame vectors.S saves (FRAME_* offsets there).  Checked
    /// field by field so the C side cannot drift from the assembly.
    /// Keeps the per-CPU interrupt depth truthful for the whole C dispatch:
    /// handlers see in_interrupt() == true and the depth returns to zero at
    /// the outermost exit.  The halt paths never return, which is fine.
    struct interrupt_scope {
        interrupt_scope() {
            astia::arch::cpu::interrupt_enter();
        }

        ~interrupt_scope() {
            astia::arch::cpu::interrupt_exit();
        }
    };

    struct exception_frame {
        u64 at, v0, v1;
        u64 a0, a1, a2, a3;
        u64 t0, t1, t2, t3, t4, t5, t6, t7;
        u64 s0, s1, s2, s3, s4, s5, s6, s7;
        u64 t8, t9, fp, ra, epc, cause, status, sp, hi, lo, userlocal;
        u64 gp;
        u32 fcsr;
        u32 fcsr_pad;
        u64 f[32];
    };

    // The mirror is exactly the FRAME_SIZE block vectors.S reserves at
    // [sp..sp+FRAME_SIZE); every field must sit where the assembly stores it,
    // or the C entry reads some other register's slot.  The first 0x90 bytes
    // are the GPR save area, so the mirror must cover all of it.
    static_assert(sizeof(exception_frame) == 544);
    static_assert(__builtin_offsetof(exception_frame, at) == 0);
    static_assert(__builtin_offsetof(exception_frame, v0) == 8);
    static_assert(__builtin_offsetof(exception_frame, v1) == 16);
    static_assert(__builtin_offsetof(exception_frame, a0) == 24);
    static_assert(__builtin_offsetof(exception_frame, a1) == 32);
    static_assert(__builtin_offsetof(exception_frame, a2) == 40);
    static_assert(__builtin_offsetof(exception_frame, a3) == 48);
    static_assert(__builtin_offsetof(exception_frame, t0) == 56);
    static_assert(__builtin_offsetof(exception_frame, t1) == 64);
    static_assert(__builtin_offsetof(exception_frame, t2) == 72);
    static_assert(__builtin_offsetof(exception_frame, t3) == 80);
    static_assert(__builtin_offsetof(exception_frame, t4) == 88);
    static_assert(__builtin_offsetof(exception_frame, t5) == 96);
    static_assert(__builtin_offsetof(exception_frame, t6) == 104);
    static_assert(__builtin_offsetof(exception_frame, t7) == 112);
    static_assert(__builtin_offsetof(exception_frame, s0) == 120);
    static_assert(__builtin_offsetof(exception_frame, s1) == 128);
    static_assert(__builtin_offsetof(exception_frame, s2) == 136);
    static_assert(__builtin_offsetof(exception_frame, s3) == 144);
    static_assert(__builtin_offsetof(exception_frame, s4) == 152);
    static_assert(__builtin_offsetof(exception_frame, s5) == 160);
    static_assert(__builtin_offsetof(exception_frame, s6) == 168);
    static_assert(__builtin_offsetof(exception_frame, s7) == 176);
    static_assert(__builtin_offsetof(exception_frame, t8) == 184);
    static_assert(__builtin_offsetof(exception_frame, t9) == 192);
    static_assert(__builtin_offsetof(exception_frame, fp) == 200);
    static_assert(__builtin_offsetof(exception_frame, ra) == 208);
    static_assert(__builtin_offsetof(exception_frame, epc) == 216);
    static_assert(__builtin_offsetof(exception_frame, cause) == 224);
    static_assert(__builtin_offsetof(exception_frame, status) == 232);
    static_assert(__builtin_offsetof(exception_frame, sp) == 240);

    /// A fault is a user fault only when the saved mode is user AND the
    /// faulting address is in the user half: the syscall return path and the
    /// bootstrap windows carry KSU=user while still executing kernel code, and
    /// a kernel fault there must not be delivered as a user signal.
    bool user_mode(const exception_frame& frame) {
        // KSU records the interrupted mode; the faulting address does not -
        // a user fault can carry a kernel-half badvaddr (a wild pointer) and
        // must still reach the signal path instead of halting the machine.
        return (frame.status & astia::arch::mips::cp0::status_ksu_mask) ==
               astia::arch::mips::cp0::status_ksu_user;
    }

    /// Offer an unrepairable user fault to the process layer, which may
    /// redirect the frame at a signal handler.  True when it did.
    bool deliver_user_fault(exception_frame& frame, u64 address, u64 error) {
        astia::arch::interrupt_frame signal_frame{};

        signal_frame.v0       = frame.v0;
        signal_frame.v1       = frame.v1;
        signal_frame.a0       = frame.a0;
        signal_frame.a1       = frame.a1;
        signal_frame.a2       = frame.a2;
        signal_frame.a3       = frame.a3;
        signal_frame.s0       = frame.s0;
        signal_frame.s1       = frame.s1;
        signal_frame.s2       = frame.s2;
        signal_frame.s3       = frame.s3;
        signal_frame.s4       = frame.s4;
        signal_frame.s5       = frame.s5;
        signal_frame.s6       = frame.s6;
        signal_frame.s7       = frame.s7;
        signal_frame.fp       = frame.fp;
        signal_frame.ra       = frame.ra;
        signal_frame.hi       = frame.hi;
        signal_frame.lo       = frame.lo;
        signal_frame.epc      = frame.epc;
        signal_frame.status   = frame.status;
        signal_frame.badvaddr = address;
        signal_frame.sp       = frame.sp;
        signal_frame.t9       = frame.t9;

        if (!astia::arch::offer_user_fault_signal(&signal_frame, address, error))
            return false;

        // The handler may have marked this thread for termination: act on the
        // kill request at the trap-exit boundary, otherwise a fatal fault
        // would retry its instruction forever.
        if (astia::proc::terminate_current_if_killed != nullptr)
            astia::proc::terminate_current_if_killed();

        if (astia_reschedule_if_needed != nullptr)
            astia_reschedule_if_needed();

        frame.v0     = signal_frame.v0;
        frame.v1     = signal_frame.v1;
        frame.a0     = signal_frame.a0;
        frame.a1     = signal_frame.a1;
        frame.a2     = signal_frame.a2;
        frame.a3     = signal_frame.a3;
        frame.s0     = signal_frame.s0;
        frame.s1     = signal_frame.s1;
        frame.s2     = signal_frame.s2;
        frame.s3     = signal_frame.s3;
        frame.s4     = signal_frame.s4;
        frame.s5     = signal_frame.s5;
        frame.s6     = signal_frame.s6;
        frame.s7     = signal_frame.s7;
        frame.fp     = signal_frame.fp;
        frame.ra     = signal_frame.ra;
        frame.hi     = signal_frame.hi;
        frame.lo     = signal_frame.lo;
        frame.epc    = signal_frame.epc;
        frame.status = signal_frame.status;
        frame.sp     = signal_frame.sp;
        // A handler is being entered: MIPS PIC code takes its GOT anchor
        // from t9 = entry, which ERET does not otherwise establish.  The
        // interrupted t9 was captured into the signal context above.
        frame.t9 = frame.epc;

        return true;
    }

    static_assert(__builtin_offsetof(exception_frame, hi) == 248);
    static_assert(__builtin_offsetof(exception_frame, lo) == 256);
    static_assert(__builtin_offsetof(exception_frame, userlocal) == 264);
    // The frame extension: $gp, then the CP1 register file and FCSR.
    static_assert(__builtin_offsetof(exception_frame, gp) == 272);
    static_assert(__builtin_offsetof(exception_frame, fcsr) == 280);
    static_assert(__builtin_offsetof(exception_frame, f) == 288);
    // [sp..sp+0x90) is the GPR save area: it ends right after s2.
    static_assert(__builtin_offsetof(exception_frame, s2) + sizeof(u64) == 0x90);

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

#if ASTIA_MIPS64_SYSCALL_CANARY
    // Stage ids reported with a canary failure:
    //   0 - assembly save: a frame word still holds the paint pattern
    //   1 - mirror build (args/callee/image): the frame changed
    //   2 - C dispatch entry/exit: the frame changed
    //   3 - return copy: a word outside the return image's write set changed
    constexpr u64 canary_pattern = ASTIA_MIPS64_CANARY_PATTERN;

    struct canary_snapshot {
        u64 words[ASTIA_MIPS64_CANARY_WORDS];
    };

    hw::uart16550 canary_console() {
        return hw::uart16550{plat::malta::uart_base, plat::malta::uart_register_shift,
                             plat::malta::uart_access};
    }

    [[noreturn]] void canary_halt() {
        canary_console().write_line("ASTIA MIPS64 MALTA BOOT: SYSCALL CANARY HALT");

        while (true) {
            arch::mips64::cpu::wait();
        }
    }

    // Raw polled UART only: the canary runs inside the exception path, where
    // the buffered console and its lock are not safe to touch.
    [[noreturn]] void canary_fail(u32 stage, u32 offset, u64 old_value, u64 new_value) {
        auto console = canary_console();

        console.write("canary: stage=");
        console.write_hex(stage, 1);
        console.write(" offset=0x");
        console.write_hex(offset, 3);
        console.write(" old=0x");
        console.write_hex(old_value, 16);
        console.write(" new=0x");
        console.write_hex(new_value, 16);
        console.write_line("");

        canary_halt();
    }

    canary_snapshot canary_take(const exception_frame& frame) {
        canary_snapshot snapshot{};

        const auto* words = reinterpret_cast<const u64*>(&frame);

        for (u32 index = 0; index < ASTIA_MIPS64_CANARY_WORDS; ++index) {
            snapshot.words[index] = words[index];
        }

        return snapshot;
    }

    // Stage 0: every word the save sequence owns must differ from the paint.
    // A word still holding it is a slot enter_frame never wrote.
    void canary_require_complete(const exception_frame& frame) {
        const auto* words = reinterpret_cast<const u64*>(&frame);

        for (u32 index = 0; index < ASTIA_MIPS64_CANARY_WORDS; ++index) {
            if (words[index] == canary_pattern)
                canary_fail(0, index * 8, canary_pattern, words[index]);
        }
    }

    void canary_require_unchanged(u32 stage, const exception_frame& frame,
                                  const canary_snapshot& snapshot) {
        const auto* words = reinterpret_cast<const u64*>(&frame);

        for (u32 index = 0; index < ASTIA_MIPS64_CANARY_WORDS; ++index) {
            if (words[index] != snapshot.words[index])
                canary_fail(stage, index * 8, snapshot.words[index], words[index]);
        }
    }

    // The return copy may only rewrite the slots the n64 image owns.
    constexpr bool canary_return_owned(u32 offset) {
        switch (offset) {
        case 8:   // v0
        case 24:  // a0
        case 32:  // a1
        case 40:  // a2
        case 48:  // a3
        case 56:  // t0 (a4)
        case 64:  // t1 (a5)
        case 120: // s0
        case 128: // s1
        case 136: // s2
        case 144: // s3
        case 152: // s4
        case 160: // s5
        case 168: // s6
        case 176: // s7
        case 200: // fp
        case 208: // ra
        case 216: // epc
        case 232: // status
        case 240: // sp
        case 264: // userlocal
            return true;
        }

        return false;
    }

    void canary_check_return(const exception_frame& frame,
                             const canary_snapshot& snapshot) {
        const auto* words = reinterpret_cast<const u64*>(&frame);

        for (u32 index = 0; index < ASTIA_MIPS64_CANARY_WORDS; ++index) {
            const u32 offset = index * 8;

            if (words[index] != snapshot.words[index] && !canary_return_owned(offset))
                canary_fail(3, offset, snapshot.words[index], words[index]);
        }
    }
#endif
} // namespace

// TLB refill entry.  The assembly stub already saved the full frame, set EXL
// and moved to the exception stack, so this may use the C stack.  It resolves
// the faulting address in the kernel TLB window and installs the entry; an
// unmapped address is fatal here until user address spaces exist.
extern "C" int astia_mips64_tlb_refill(astia::u64 frame_address) {
    using namespace astia;

    const interrupt_scope scope;

    u64 bad = 0;

    __asm__ volatile("dmfc0 %0, $8" : "=r"(bad));

    // The heap/user window is 32-bit compatible space.  Canonicalize to the
    // sign-extended 64-bit form that the mappings are keyed by: bits 63:32
    // must equal bit 31 of the address.
    bad = static_cast<u64>(static_cast<i64>(static_cast<i32>(static_cast<u32>(bad))));

    u64 cause = 0;

    __asm__ volatile("mfc0 %0, $13" : "=r"(cause));

    const u32  code  = (static_cast<u32>(cause) >> 2) & 0x1fu;
    const bool write = code == 3 || code == 1;

    if (arch::mips::handle_tlb_refill(bad, write))
        return 1;

    // A user page can be valid in the VMA but not yet backed (lazy stack,
    // demand heap), or present read-only because it is copy-on-write.  Offer
    // the fault to the process layer, then retry: only it can break the CoW
    // or materialize the page.
    if (arch::offer_user_fault(bad & ~0xfffull, write) &&
        arch::mips::handle_tlb_refill(bad, write))
        return 1;

    auto& fault_frame = *reinterpret_cast<exception_frame*>(frame_address);

    if (user_mode(fault_frame)) {
        u64 cause = 0;

        __asm__ volatile("mfc0 %0, $13" : "=r"(cause));

        const u64 error = (static_cast<u32>(cause) >> 2) & 0x1fu;

        if (deliver_user_fault(fault_frame, bad, error))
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

    const interrupt_scope scope;

    (void) sysnum;
    (void) argument;

    constexpr u32 cause_timer_interrupt = 1u << 15; // IP7
    const u32     code                  = (cause >> 2) & 0x1f;
    const bool    code_is_interrupt     = code == 0;

    if (code_is_interrupt && (cause & cause_timer_interrupt) != 0) {
        boot::malta::irq::timer_ticks = boot::malta::irq::timer_ticks + 1;

        arch::mips64::timer::account_tick(false);

        // Bounded: a tick trace on every interrupt floods the serial line
        // (megabytes per boot).  The first ticks are the useful ones.
        constexpr u32 traced_ticks = 16;

        if (boot::malta::irq::timer_ticks <= traced_ticks) {
            hw::uart16550 console{plat::malta::uart_base,
                                  plat::malta::uart_register_shift,
                                  plat::malta::uart_access};

            console.write("irq: timer=0x");
            console.write_hex(boot::malta::irq::timer_ticks, 8);
            console.write(" count=0x");
            console.write_hex(arch::mips64::timer::count(), 8);
            console.write_line("");
        }

        arch::mips64::timer::rearm(boot::malta::irq::timer_interval);

        return 1;
    }

    // TLB invalid/modify reach the general vector even though the pair exists
    // (the sibling half had V=0, or D=0 on a write).  Fill it from the software
    // table exactly like a refill.
    if (code == 1 || code == 2 || code == 3)
        return astia_mips64_tlb_refill(frame_address);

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

#if ASTIA_MIPS64_SYSCALL_CANARY
        // The mirror must sit exactly on the saved frame and be complete, or
        // every later stage reads some other slot than it names.
        canary_require_complete(frame);

        const canary_snapshot canary_after_save = canary_take(frame);
#endif

        u64 args[6]   = {frame.a0, frame.a1, frame.a2, frame.a3, frame.t0, frame.t1};
        u64 callee[8] = {frame.s0, frame.s1, frame.s2, frame.s3,
                         frame.s4, frame.s5, frame.s6, frame.s7};

        // EPC points at the syscall itself on MIPS; the image carries the
        // resume point.  A syscall in a delay slot resumes past the branch.
        const u64 advance = (frame.cause & 0x80000000u) != 0 ? 8u : 4u;

        astia::arch::syscall_return image{};

#if ASTIA_MIPS64_SYSCALL_CANARY
        canary_require_unchanged(1, frame, canary_after_save);
#endif

        astia::arch::syscall_entry_capture(image, args, frame.epc + advance, frame.status,
                                           frame.sp, callee, frame.fp, frame.ra, frame.t9,
                                           frame.userlocal);

        const u64 number = frame.v0;
        i64       result = 0;

        if (astia_syscall_dispatch != nullptr) {
#if ASTIA_MIPS64_SYSCALL_CANARY
            canary_require_unchanged(2, frame, canary_after_save);
#endif
            result = astia_syscall_dispatch(number, args[0], args[1], args[2], args[3],
                                            args[4], args[5], &image);
#if ASTIA_MIPS64_SYSCALL_CANARY
            canary_require_unchanged(2, frame, canary_after_save);
#endif
        }

        // Selective trace: which daemons init spawns and what waitpid gets.
        static u32 waitpid_traces = 0;

        if (number == 14) {
            // The argument is a user pointer: never dereference it from the
            // EXL handler, only report the result.
            console.write("spawnve result=0x");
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

#if ASTIA_MIPS64_SYSCALL_CANARY
        const canary_snapshot canary_before_return = canary_take(frame);
#endif

        astia::arch::syscall_entry_return(image, args, frame.epc, frame.status, frame.sp,
                                          callee, frame.fp, frame.ra, frame.t9,
                                          frame.userlocal, result);

        // leave_frame restores CP1 from the frame, so a sigreturn that
        // deliberately installed a different user FP context must write it
        // back there: the signal restore has already loaded the live CP1.
        if (image.mode() == arch::return_mode::sigreturn) {
            arch::context live{};

            arch::context_save_fp(&live);

            for (u32 index = 0; index < 32; ++index) {
                frame.f[index] = live.f[index];
            }

            frame.fcsr = live.fcsr;
        }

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

#if ASTIA_MIPS64_SYSCALL_CANARY
        canary_check_return(frame, canary_before_return);
#endif

        if (astia_syscall_dispatch != nullptr) {
            // The image owns EPC and Status: a signal-delivery path may have
            // redirected them.
            __asm__ volatile("dmtc0 %0, $14" : : "r"(frame.epc) : "memory");
            __asm__ volatile("mtc0 %0, $12"
                             :
                             : "r"(static_cast<u32>(frame.status))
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

    {
        auto& fault_frame = *reinterpret_cast<exception_frame*>(frame_address);

        u64 address = 0;

        __asm__ volatile("dmfc0 %0, $8" : "=r"(address));

        if (user_mode(fault_frame)) {
            if (deliver_user_fault(fault_frame, address, code))
                return 1;
        }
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
