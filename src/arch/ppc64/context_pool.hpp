#pragma once

#include <astia/atomic.hpp>
#include <astia/common.hpp>

// Fixed-slot allocator for ppc64 execution contexts.
//
// The original pool did a non-atomic check-then-claim over an array of
// `used` flags, so two concurrent spawns could be handed the same context
// and then overwrite each other's continuation (r14 vs LR).  Claiming is
// now one atomic fetch_or of a bitmask: a slot is owned by exactly one
// caller, and destroy has to present the generation it was handed before
// it may clear the bit.  No lock is needed, so the pool is safe from
// interrupt context too.
//
// Kept header-only and independent of the ppc64 register layout so the
// host concurrency test can hammer the same code the kernel runs.

namespace astia::arch::ppc64 {
    template <typename Context, u32 Capacity>
    class context_pool {
        static_assert(Capacity > 0 && Capacity <= 64,
                      "the claim bitmask is one 64-bit word");

        public:
        /// Claim and initialize a free slot.  Returns nullptr when every
        /// slot is owned; the caller decides whether that is fatal.
        Context* create() {
            u64 observed = _claimed.load(memory_order::acquire);

            while (true) {
                if ((observed & all_bits) == all_bits)
                    return nullptr;

                const u64 free     = ~observed & all_bits;
                const u64 bit      = free & (~free + 1);
                const u64 previous = _claimed.fetch_or(bit, memory_order::acq_rel);

                if ((previous & bit) == 0) {
                    const u32 index = slot_of(bit);
                    Context&  slot  = _slots[index];

                    slot = Context{};

                    slot.used       = true;
                    slot.magic      = Context::live_magic;
                    slot.generation = ++_generations[index];

                    return &slot;
                }

                // Someone else won the race for this bit; retry with the
                // mask they published.
                observed = previous;
            }
        }

        /// Release a slot.  False for a pointer the pool never handed out
        /// and for a slot that is already free (a second destroy of the same
        /// claim).  Once a slot has been recycled its old pointer aliases the
        /// new owner, so the pool cannot tell the two apart: a context is
        /// single-owner and is destroyed exactly once.
        bool destroy(Context* value) {
            if (value == nullptr)
                return false;

            for (u32 index = 0; index < Capacity; ++index) {
                Context& slot = _slots[index];

                if (&slot != value)
                    continue;

                if (!slot.used || slot.magic != Context::live_magic ||
                    slot.generation != _generations[index])
                    return false;

                const u64 bit = u64{1} << index;

                // Clear the identity before publishing the slot as free:
                // a stale pointer then fails the checks above even if it
                // races the next claim.
                slot.magic      = 0;
                slot.used       = false;
                slot.generation = 0;

                _claimed.fetch_and(~bit, memory_order::release);

                return true;
            }

            return false;
        }

        u32 live_count() const {
            return static_cast<u32>(
                __builtin_popcountll(_claimed.load(memory_order::acquire)));
        }

        private:
        static constexpr u64 all_bits =
            Capacity == 64 ? ~u64{0} : ((u64{1} << Capacity) - 1);

        static u32 slot_of(u64 bit) {
            return static_cast<u32>(__builtin_ctzll(bit));
        }

        Context            _slots[Capacity]{};
        astia::atomic<u64> _claimed{0};
        u64                _generations[Capacity]{};
    };
} // namespace astia::arch::ppc64
