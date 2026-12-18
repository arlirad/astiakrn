#pragma once

#include <astia/proc/user_layout.hpp>

#include "../../process.hpp"
#include "user_mem.hpp"

namespace astia::proc::syscalls::detail {
    inline bool valid_thread_start(u64 entry, u64 stack_top) {
        constexpr u64 stack_alignment_bytes = thread_stack_alignment_bytes;
        constexpr u64 stack_alignment_mask  = thread_stack_alignment_mask;

        // The user range is described by the layout policy, not by
        // kernel_base: ports with a unified address space (ppc32, riscv32)
        // place the kernel at effective address 0 and have no split to
        // compare against.
        if (entry == 0 || stack_top == 0 || stack_top < stack_alignment_bytes ||
            !is_user_address_range(entry) ||
            !is_user_address_range(stack_top - stack_alignment_bytes,
                                   stack_alignment_bytes) ||
            (stack_top & stack_alignment_mask) != 0 ||
            !sys::user_code_ptr_ok_for(proc::current_process(), entry))
            return false;

        // The 16 bytes below the top are the entry linkage area, and the
        // kernel itself writes them in the entry bootstrap before it rfi's
        // to user mode (ppc32 astia_ppc_user_bootstrap terminates the back
        // chain and LR slot there).  A read-only top page - CoW from the
        // image, or a lazy page never touched by the creator - made that
        // kernel-mode store a fault with no user fault handler behind it,
        // halting the kernel in the entry path.  Asking for write access
        // both rejects a stack no thread could run on and performs the CoW
        // break / materialisation the bootstrap store needs.
        return sys::user_span_writable_ok_for(
            proc::current_process(), sys::user_ptr<u8>(stack_top - stack_alignment_bytes)
                                         .bytes(stack_alignment_bytes));
    }

    /* A thread stack is normally a lazy VMA: the entry reserves the whole
     * range while only the top page is resident, so validating page-table
     * residency would reject every stack that has not been touched yet.
     * Check that the range is a mapped VMA of the caller instead; the pages
     * materialise on demand under the same entry. */
    inline bool valid_thread_stack_metadata(process& target, u64 stack_base,
                                            u64 stack_size, u64 stack_top) {
        if (stack_base == 0 || stack_size == 0 ||
            stack_size > static_cast<u64>(~usz{0}) || stack_base > ~u64{0} - stack_size ||
            stack_base + stack_size != stack_top ||
            (stack_base & thread_stack_alignment_mask) != 0)
            return false;

        return target.covers(stack_base, static_cast<usz>(stack_size));
    }
} // namespace astia::proc::syscalls::detail
