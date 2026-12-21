#include "asid.hpp"

namespace astia::arch::mips {
    u32 asid_allocator::allocate(void* owner) {
        for (u32 asid = 1; asid < count; ++asid) {
            const u32 word = asid / 64;
            const u64 bit  = 1ull << (asid % 64);

            if ((used_[word] & bit) != 0)
                continue;

            used_[word] |= bit;
            owners_[asid] = owner;

            return asid;
        }

        return 0;
    }

    void asid_allocator::release(u32 asid) {
        if (asid == 0 || asid >= count)
            return;

        used_[asid / 64] &= ~(1ull << (asid % 64));
        owners_[asid] = nullptr;
    }

    void* asid_allocator::owner(u32 asid) const {
        return asid < count ? owners_[asid] : nullptr;
    }

    bool asid_allocator::in_use(u32 asid) const {
        if (asid >= count)
            return false;

        return (used_[asid / 64] & (1ull << (asid % 64))) != 0;
    }

    void asid_allocator::reset() {
        for (u32 word = 0; word < count / 64; ++word) {
            used_[word] = 0;
        }

        used_[0] = 1; // Kernel ASID stays reserved.

        for (u32 asid = 0; asid < count; ++asid) {
            owners_[asid] = nullptr;
        }
    }
} // namespace astia::arch::mips
