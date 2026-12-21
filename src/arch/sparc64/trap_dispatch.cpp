#include <astia/common.hpp>

#include "serial.hpp"
#include "timer.hpp"
#include "trap_frame_defs.h"

extern "C" volatile astia::u64 miss_debug[16];
extern "C" volatile astia::u64 spill_depth_max;
extern "C" volatile astia::u64 spill_violation_count;

#ifdef ASTIA_SPARC64_GENERIC
namespace astia::arch {
    bool resolve_user_fault(u64 addr, bool write);
}
#endif

namespace astia::arch::sparc64 {
    // Must match trap_frame_defs.h, which traps.S uses to build the frame.
    struct trap_frame {
        astia::u64 sp;
        astia::u64 o0, o1, o2, o3, o4, o5, o7;
        astia::u64 l0, l1, l2, l3, l4, l5, l6, l7;
        astia::u64 i0, i1, i2, i3, i4, i5, i6, i7;
        astia::u64 tpc, tnpc, tstate, tt;
    };

    static_assert(__builtin_offsetof(trap_frame, sp) == TRAP_FRAME_SP);
    static_assert(__builtin_offsetof(trap_frame, o0) == TRAP_FRAME_O0);
    static_assert(__builtin_offsetof(trap_frame, o7) == TRAP_FRAME_O7);
    static_assert(__builtin_offsetof(trap_frame, l0) == TRAP_FRAME_L0);
    static_assert(__builtin_offsetof(trap_frame, l7) == TRAP_FRAME_L7);
    static_assert(__builtin_offsetof(trap_frame, i0) == TRAP_FRAME_I0);
    static_assert(__builtin_offsetof(trap_frame, i7) == TRAP_FRAME_I7);
    static_assert(__builtin_offsetof(trap_frame, tpc) == TRAP_FRAME_TPC);
    static_assert(__builtin_offsetof(trap_frame, tnpc) == TRAP_FRAME_TNPC);
    static_assert(__builtin_offsetof(trap_frame, tstate) == TRAP_FRAME_TSTATE);
    static_assert(__builtin_offsetof(trap_frame, tt) == TRAP_FRAME_TT);
    static_assert(sizeof(trap_frame) == TRAP_FRAME_SIZE);

    namespace {
        void field(const char* name, astia::u64 value) {
            serial::write("  ");
            serial::write(name);
            serial::write(" = ");
            serial::write_hex(value, 16);
            serial::write_line("");
        }
    } // namespace

    // Common C entry for traps the port cannot handle.  Called from traps.S
    // on the trap stack with the TL=1 frame; it reports and halts.  Returns 1
    // when the fault was repaired and the faulting instruction must be
    // retried, 0 when the trap stays fatal.
    extern "C" int astia_sparc64_trap_dispatch(trap_frame* frame) {
        astia::u64 tag_access = 0x30;
        astia::u64 fault_va   = 0;

        // First access in the dispatcher: Tag Access still names the fault.
        __asm__ volatile("ldxa [%1] 0x58, %0" : "=r"(fault_va) : "r"(tag_access));

#ifdef ASTIA_SPARC64_GENERIC
        // A ring-3 data fault may be a copy-on-write page or a stack page the
        // process layer can grow; offer it before declaring it fatal.  The
        // resolver lives in the generic-only interrupts.cpp.
        {
            const astia::u64 pstate = (frame->tstate >> 8) & 0xf3f;
            const astia::u64 tt     = frame->tt;

            const bool user = (pstate & 0x4) == 0;
            const bool data = tt >= 0x68 && tt <= 0x6b;

            if (user && data && resolve_user_fault(fault_va & ~astia::u64{0x1fff}, true))
                return 1;
        }
#endif

        serial::write_line("ASTIA SPARC64 SUN4U BRINGUP: TRAP");

        field("tt", frame->tt);
        field("tpc", frame->tpc);
        field("fva", fault_va);
        field("miss_way0_pa", miss_debug[0]);
        field("miss_target", miss_debug[1]);
        field("miss_tag0", miss_debug[2]);
        field("miss_tag1", miss_debug[3]);
        field("spill_max", spill_depth_max);
        field("spill_viol", spill_violation_count);
        field("tnpc", frame->tnpc);
        field("tstate", frame->tstate);
        field("sp", frame->sp);
        field("o0", frame->o0);
        field("o1", frame->o1);
        field("o2", frame->o2);
        field("o3", frame->o3);
        field("o4", frame->o4);
        field("o5", frame->o5);
        field("o7", frame->o7);
        field("i0", frame->i0);
        field("i1", frame->i1);
        field("i2", frame->i2);
        field("i3", frame->i3);
        field("i4", frame->i4);
        field("i5", frame->i5);
        field("i6", frame->i6);
        field("i7", frame->i7);
        field("l0", frame->l0);
        field("l1", frame->l1);
        field("l2", frame->l2);
        field("l3", frame->l3);
        field("l4", frame->l4);
        field("l5", frame->l5);
        field("l6", frame->l6);
        field("l7", frame->l7);

        astia::arch::sparc64::timer::halt();

        return 0;
    }
} // namespace astia::arch::sparc64
