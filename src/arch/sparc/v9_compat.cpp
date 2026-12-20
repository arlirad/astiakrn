// Execution of SPARC V9 branch encodings from 32-bit user code.
//
// The MVP userspace images were assembled for a V9 subtarget (-mcpu=v9) while
// staying 32-bit: the only V9-only encoding they contain is BPcc, the
// predicted conditional branch (format 2, op2 = 001).  A microSPARC-II is a
// V8 CPU and traps it as an illegal instruction, so the whole userspace would
// stop at its first conditional branch.
//
// The prediction bit has no architectural effect: BPcc is Bicc with a 19-bit
// word displacement, an %icc/%xcc selector and a not-taken/taken hint.  32-bit
// code only uses %icc, so the branch can be executed exactly by evaluating the
// V8 condition codes and moving PC/nPC.  The trap frame carries the aborted
// instruction's PC/nPC; rewriting them resumes user mode at the right place.
#include <astia/arch/interrupt_frame.hpp>
#include <astia/common.hpp>

namespace astia::arch {
    namespace {
        constexpr u32 op_branch = 0;
        constexpr u32 op2_bpcc  = 1;

        bool condition_holds(u32 cond, u32 psr) {
            const bool n = (psr & (1u << 23)) != 0;
            const bool z = (psr & (1u << 22)) != 0;
            const bool v = (psr & (1u << 21)) != 0;
            const bool c = (psr & (1u << 20)) != 0;

            bool holds = false;

            switch (cond & 7u) {
            case 0x0:
                holds = false;

                break;
            case 0x1:
                holds = z;

                break;
            case 0x2:
                holds = z || (n != v);

                break;
            case 0x3:
                holds = n != v;

                break;
            case 0x4:
                holds = z || c;

                break;
            case 0x5:
                holds = c;

                break;
            case 0x6:
                holds = n;

                break;
            default:
                holds = v;

                break;
            }

            return (cond & 8u) != 0 ? !holds : holds;
        }
    } // namespace

    /// Execute a V9 BPcc instruction trapped as illegal in ring 3 by moving
    /// the frame's resume point.  Returns false for anything else, leaving the
    /// ordinary fault path in charge.
    bool emulate_v9_branch(interrupt_frame* frame) {
        if (frame == nullptr)
            return false;

        const u32 word =
            *reinterpret_cast<const volatile u32*>(static_cast<usz>(frame->pc));

        if (((word >> 30) & 3u) != op_branch || ((word >> 22) & 7u) != op2_bpcc)
            return false;

        // %xcc has no meaning in the 32-bit ABI; refuse rather than guess.
        if (((word >> 21) & 1u) != 0)
            return false;

        const u32  cond  = (word >> 25) & 0xfu;
        const bool annul = ((word >> 29) & 1u) != 0;

        i32 displacement = static_cast<i32>(word & 0x7ffffu);

        if ((displacement & 0x40000) != 0)
            displacement -= 0x80000;

        const u32 target =
            static_cast<u32>(static_cast<i32>(frame->pc) + displacement * 4);

        if (condition_holds(cond, frame->psr)) {
            // Taken: the delay slot executes before the transfer.  Resume at
            // the delay slot with nPC already at the branch target - exactly
            // the (PC, nPC) a V8 CPU installs for a taken delayed branch.
            // Moving PC straight to the target drops the delay slot's side
            // effect (a V9 BPcc is only ever trapped, never executed).
            frame->pc  = frame->pc + 4;
            frame->npc = target;
        }
        else if (annul) {
            // Annulled: the delay slot does not execute.
            frame->pc += 8;
            frame->npc += 8;
        }
        else {
            frame->pc += 4;
            frame->npc += 4;
        }

        return true;
    }
} // namespace astia::arch
