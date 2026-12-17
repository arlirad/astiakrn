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
        return entry != 0 && stack_top != 0 && stack_top >= stack_alignment_bytes &&
               is_user_address_range(entry) &&
               is_user_address_range(stack_top - stack_alignment_bytes,
                                     stack_alignment_bytes) &&
               (stack_top & stack_alignment_mask) == 0 &&
               sys::user_ptr<u8>(entry).validate() &&
               sys::user_ptr<u8>(stack_top - stack_alignment_bytes)
                   .validate(stack_alignment_bytes);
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
