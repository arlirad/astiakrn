#include "exception.hpp"

#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/common.hpp>

#include "emergency_console.hpp"
#include "irq.hpp"
#include "power.hpp"

// The bring-up stage links neither the generic syscall machinery nor the arch
// contract around it, so every entry point is a weak reference and the trap
// dispatcher falls back to the ring-3 proof when they are absent.
namespace astia::arch {
    void syscall_entry_capture(syscall_return& image, const u64* args, u64 pc, u64 npc,
                               u64 psr, u64 sp, const u64* callee, u64 fp, u64 lr, u64 o7,
                               u64 y) __attribute__((weak));
    void syscall_entry_return(syscall_return& image, u64* args, u64& pc, u64& npc,
                              u64& psr, u64& sp, u64* callee, u64& fp, u64& lr, u64& o7,
                              u64& y, i64 result) __attribute__((weak));
    bool offer_user_fault(u64 addr, bool write) __attribute__((weak));
    bool offer_user_fault_signal(interrupt_frame* frame, u64 addr, u64 error)
        __attribute__((weak));
    bool emulate_v9_branch(interrupt_frame* frame) __attribute__((weak));
} // namespace astia::arch

namespace astia::proc {
    void terminate_current_if_killed() __attribute__((weak));
}

// Deferred-exit boundary, called from trap.S after the ring is re-adopted and
// before the return state is reloaded: a ring-3 fault may have queued a kill,
// and the process must be torn down here - outside the window machinery and
// with a shallow C stack - never from inside the fault dispatch itself.
extern "C" void astia_sparc_pending_exit() {
    if (astia::proc::terminate_current_if_killed != nullptr)
        astia::proc::terminate_current_if_killed();
}

namespace {
    astia::u32 software_traps     = 0;
    astia::u32 last_software_trap = 0;

    astia::u32 read_mmu_register(astia::u32 address) {
        astia::u32 value = 0;

        __asm__ volatile("lda [%1] 0x04, %0" : "=r"(value) : "r"(address) : "memory");

        return value;
    }

    using trap_frame = astia::arch::interrupt_frame;

    extern "C" astia::i64
    astia_syscall_dispatch(astia::u64 nr, astia::u64 a0, astia::u64 a1, astia::u64 a2,
                           astia::u64 a3, astia::u64 a4, astia::u64 a5,
                           astia::arch::syscall_return* image) __attribute__((weak));

    /// Hand a ring-3 TA to the generic syscall graph and fold its return image
    /// back into the trap frame.  The frame carries the final resume state:
    /// the trap return path installs it without advancing the TA itself.
    void run_syscall(astia::u32 number, trap_frame& frame) {
        astia::u64 args[6]    = {frame.o[0], frame.o[1], frame.o[2],
                                 frame.o[3], frame.o[4], frame.o[5]};
        astia::u64 callee[14] = {frame.user_l[0], frame.user_l[1], frame.user_l[2],
                                 frame.user_l[3], frame.user_l[4], frame.user_l[5],
                                 frame.user_l[6], frame.user_l[7], frame.user_i[0],
                                 frame.user_i[1], frame.user_i[2], frame.user_i[3],
                                 frame.user_i[4], frame.user_i[5]};
        astia::u64 fp         = frame.user_i[6];
        astia::u64 lr         = frame.user_i[7];
        astia::u64 o7         = frame.user_o7;
        astia::u64 sp         = frame.sp;

        astia::u64       resume_pc  = frame.pc;
        astia::u64       resume_npc = frame.npc;
        astia::u64       resume_psr = frame.psr;
        astia::u64       resume_y   = frame.y;
        const astia::u64 trap_pc    = frame.pc;

        astia::arch::syscall_return image{};

        astia::arch::syscall_entry_capture(image, args, resume_pc, resume_npc, resume_psr,
                                           sp, callee, fp, lr, o7, resume_y);

        const astia::i64 result = astia_syscall_dispatch(
            number, args[0], args[1], args[2], args[3], args[4], args[5], &image);

        astia::arch::syscall_entry_return(image, args, resume_pc, resume_npc, resume_psr,
                                          sp, callee, fp, lr, o7, resume_y, result);

        // execve's fresh image carries its thread pointer in the image slot
        // that normally holds %y.  %g7 is restored from this frame after the
        // dispatcher returns, so write it there and drop the stale %y value
        // (a newly exec'd image has no use for the old one).
        if (image.resume_point_moved()) {
            frame.g7 = static_cast<astia::u32>(resume_y);
            resume_y = 0;
        }

        // An ordinary return resumes after the TA.  When the saved nPC is not
        // PC+4 the TA sat in a branch delay slot, so the branch target is the
        // resume point.  A resume point moved by the dispatcher (execve) and
        // the signal/sigreturn images already carry the complete position.
        if (image.mode() == astia::arch::return_mode::ordinary &&
            !image.resume_point_moved()) {
            if (resume_npc == trap_pc + 4) {
                resume_pc += 4;
                resume_npc += 4;
            }
            else {
                resume_pc = resume_npc;
                resume_npc += 4;
            }
        }

        for (astia::u32 index = 0; index < 6; ++index) {
            frame.o[index] = static_cast<astia::u32>(args[index]);
        }

        frame.sp  = static_cast<astia::u32>(sp);
        frame.pc  = static_cast<astia::u32>(resume_pc);
        frame.npc = static_cast<astia::u32>(resume_npc);
        frame.psr = static_cast<astia::u32>(resume_psr);
        frame.y   = static_cast<astia::u32>(resume_y);

        frame.user_o7 = static_cast<astia::u32>(o7);

        for (astia::u32 index = 0; index < 8; ++index) {
            frame.user_l[index] = static_cast<astia::u32>(callee[index]);
        }

        for (astia::u32 index = 0; index < 6; ++index) {
            frame.user_i[index] = static_cast<astia::u32>(callee[8 + index]);
        }

        frame.user_i[6] = static_cast<astia::u32>(fp);
        frame.user_i[7] = static_cast<astia::u32>(lr);
    }
} // namespace

namespace astia::boot::sparc::sun4m::exception {
    u32 software_trap_count() {
        return software_traps;
    }

    u32 last_software_trap_type() {
        return last_software_trap;
    }
} // namespace astia::boot::sparc::sun4m::exception

// Called from the common trap entry with the return state of the interrupted
// context.  Interrupt traps and software traps return; every other trap is
// fatal for the stage.  The fatal path is deliberately leaf-only so it fits
// in the remaining register windows.
//
// The generic kernel graph accounts Slavio timer interrupts in its tick
// counter; the bring-up image leaves the weak reference null.
extern "C" void astia_sparc_timer_tick(void) __attribute__((weak));

extern "C" void astia_sparc_trap_dispatch(astia::u32 pc, astia::u32 npc, astia::u32 psr,
                                          astia::u32 tbr, astia::u32 syscall_number,
                                          trap_frame* frame) {
    const astia::u32 type = (tbr >> 4) & 0xff;

    if (type >= 0x11 && type <= 0x1f) {
        astia::boot::sparc::sun4m::irq::dispatch(type - 0x10);

        if (type == 0x1a && astia_sparc_timer_tick != nullptr)
            astia_sparc_timer_tick();

        return;
    }

    if (type == 0x90) {
        // Ring-3 TA: the generic syscall graph owns it when this image links
        // it.  A TA from the kernel (PSR.PS set) has no user window to
        // capture and falls through to the software-trap record.
        if (frame != nullptr && (psr & 0x40) == 0) {
            if (astia_syscall_dispatch != nullptr &&
                astia::arch::syscall_entry_capture != nullptr &&
                astia::arch::syscall_entry_return != nullptr) {
                run_syscall(syscall_number, *frame);

                return;
            }

            // First ring-3 syscall proof: no generic syscall machinery in
            // this image, so report the number and stop.
            namespace emergency = astia::boot::sparc::sun4m::emergency;

            emergency::put_text("\nASTIA SPARC SUN4M BOOT: USER SYSCALL nr=0x");
            emergency::put_hex(syscall_number);
            emergency::put_text("\nASTIA SPARC SUN4M BOOT: USER MODE OK\n");

            astia::plat::sparc_sun4m::power::power_down();
        }
    }

    if (type >= 0x80) {
        // Software trap: record it and resume after the trap instruction.
        software_traps     = software_traps + 1;
        last_software_trap = type;

        return;
    }

    namespace emergency = astia::boot::sparc::sun4m::emergency;

    // FPU disabled: the floating-point file is carried by the context switch,
    // so a ring-3 FP instruction only needs PSR.EF restored and the
    // instruction re-executed.  A kernel-mode FP trap is a kernel bug and
    // falls through to the fatal report below.
    if (type == 0x04 && frame != nullptr && (psr & 0x40) == 0 &&
        (frame->psr & 0x1000) == 0) {
        frame->psr |= 0x1000;

        return;
    }

    // 32-bit user code built for a V9 subtarget may use V9 branch encodings
    // the V8 CPU rejects.  Execute the ones that are just Bicc with a
    // prediction bit; everything else stays a fault.
    if (type == 0x02 && frame != nullptr && (psr & 0x40) == 0 &&
        astia::arch::emulate_v9_branch != nullptr &&
        astia::arch::emulate_v9_branch(frame))
        return;

    // Only the MMU data faults carry SFSR/SFAR state.  Trap 0x07 (memory
    // address not aligned) is raised by the alignment check before the MMU is
    // consulted and leaves both registers stale: classify it by PC/TBR.
    const bool is_data = type == 0x09 || type == 0x29;

    const astia::u32 sfsr = is_data ? read_mmu_register(0x300) : 0;
    const astia::u32 sfar = is_data ? read_mmu_register(0x400) : 0;

    // Ring-3 synchronous fault: give the process layer its repair and
    // signal offers before declaring the fault fatal.  The saved PSR has
    // S=1 and PS=old S, so PS clear means the interrupted context was user.
    // A fatal signal only queues the kill; the exit runs at the boundary in
    // trap.S (astia_sparc_pending_exit).
    if (frame != nullptr && (psr & 0x40) == 0 &&
        astia::arch::offer_user_fault != nullptr &&
        astia::arch::offer_user_fault_signal != nullptr) {
        auto* image = reinterpret_cast<astia::arch::interrupt_frame*>(frame);

        const astia::u32 addr  = is_data ? sfar : pc;
        const astia::u32 error = is_data ? sfsr : tbr;

        // SRMMU fault status: the address-type field is SFSR[7:5]
        // (bit 7 write, bit 6 instruction fetch, bit 5 supervisor), so a
        // write fault is bit 7 - not the fault-type bit below it.
        if (is_data && astia::arch::offer_user_fault(addr, (sfsr & 0x80) != 0))
            return;

        if (astia::arch::offer_user_fault_signal(image, addr, error))
            return;
    }

    emergency::put_text("\nASTIA SPARC SUN4M BOOT: EXCEPTION type=0x");
    emergency::put_hex(type);
    emergency::put_text("\ntrap: pc=0x");
    emergency::put_hex(pc);
    emergency::put_text(" npc=0x");
    emergency::put_hex(npc);
    emergency::put_text(" psr=0x");
    emergency::put_hex(psr);
    emergency::put_text(" tbr=0x");
    emergency::put_hex(tbr);
    emergency::put_text("\nfault: sfsr=0x");
    emergency::put_hex(sfsr);
    emergency::put_text(" sfar=0x");
    emergency::put_hex(sfar);
    emergency::put_text("\nASTIA SPARC SUN4M BOOT: EXCEPTION HALT\n");

    astia::plat::sparc_sun4m::power::power_down();
}
