// Host test for the ppc32 kernel-entry stack contract.
//
// A fresh kernel context starts on a heap-allocated 64 KiB kernel stack and
// enters astia_ppc_context_bootstrap with r1 at the stack top.  The bootstrap
// immediately calls the C start hook, so it is a caller: the ppc32 ABI lets
// the callee use the caller's linkage area, and astia_ppc_context_start's
// prologue stores its return address at 4(r1).  With r1 at the exact top that
// store lands in the header of the next heap block, corrupting the free list
// (the Y2038 SSH initrd retest hit it as a fault in resume_task).
//
// The test pins the arithmetic, not the assembly: the entry SP must leave the
// whole linkage area inside the stack, including the LR and CR save slots the
// first callee writes.

#include "context.hpp"
#include "support/test.hpp"

namespace {
    using namespace astia;

    constexpr u32 stack_top = 0x0655a4f0; // 16-byte aligned, as thread.cpp passes it

    // Observed astia_ppc_context_start compiler prologue in the ppc32 image
    // (context.S calls this C function directly):
    //   mflr  r0
    //   stwu  r1, -32(r1)
    //   stw   r31, 28(r1)
    //   stw   r0, 36(r1)   ; LR save = incoming SP + 4
    constexpr u32 start_frame_bytes = 32;
    constexpr u32 start_lr_slot     = 36;

    static_assert(start_frame_bytes >= arch::kernel_linkage_bytes);
    static_assert(start_lr_slot == start_frame_bytes + sizeof(u32));
} // namespace

ASTIA_TEST(ppc_kernel_entry_reserves_the_caller_linkage_area) {
    constexpr u32 sp = arch::kernel_entry_stack_pointer(stack_top);

    ASTIA_CHECK(sp < stack_top);
    ASTIA_CHECK((sp & 15u) == 0);
    ASTIA_CHECK(stack_top - sp >= arch::kernel_linkage_bytes);

    // Back chain, LR and CR save slots stay inside the stack allocation.
    ASTIA_CHECK(sp + 0 < stack_top);
    ASTIA_CHECK(sp + 4 < stack_top);
    ASTIA_CHECK(sp + 8 < stack_top);
    ASTIA_CHECK(sp + 12 < stack_top);

    // The real prologue's LR store is the write that used to corrupt the
    // neighbouring heap block header.
    constexpr u32 start_sp = sp - start_frame_bytes;

    ASTIA_CHECK(start_sp + start_lr_slot < stack_top);
    ASTIA_CHECK(start_sp + start_lr_slot >= sp);
}
