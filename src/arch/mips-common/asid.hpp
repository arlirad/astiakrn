#pragma once

#include <astia/common.hpp>

// ASID allocator shared by the MIPS ports.  ASID 0 is reserved for the kernel;
// each user page_map root gets its own ASID and the owner table is what the
// refill handler uses to find the root for a faulting ASID.
namespace astia::arch::mips {
    class asid_allocator {
        public:
        static constexpr u32 count = 256;

        /// Allocate an ASID for `owner`.  Returns 0 when every ASID is taken;
        /// the caller purges the TLB, calls reset() and retries.
        u32 allocate(void* owner);

        void release(u32 asid);

        [[nodiscard]] void* owner(u32 asid) const;

        [[nodiscard]] bool in_use(u32 asid) const;

        /// Forget every allocation (after a global TLB purge).  ASID 0 stays
        /// reserved for the kernel.
        void reset();

        private:
        u64   used_[count / 64]{1}; // ASID 0 reserved.
        void* owners_[count]{};
    };
} // namespace astia::arch::mips
