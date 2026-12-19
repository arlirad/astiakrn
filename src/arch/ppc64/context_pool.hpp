#pragma once

#include <astia/atomic.hpp>
#include <astia/common.hpp>

// Fixed-slot allocator for ppc64 execution contexts.
//
// The original pool did a non-atomic check-then-claim over an array of
// `used` flags, so two concurrent spawns could be handed the same context
// and then overwrite each other's continuation (r14 vs LR).
//
// Each slot now has one atomic state word: generation << 2 | phase, with
// phases free -> claimed -> releasing -> free.  create() claims with a
// compare-exchange that bumps the generation; destroy() must present the
// token create() returned, and validate-and-release is another
// compare-exchange, so two destroys (or a destroy racing a create) cannot
// both win.  A stale pointer from a recycled slot carries an old generation
// and is refused.
//
// Kept header-only and independent of the ppc64 register layout so the host
// concurrency test can hammer the same code the kernel runs.

namespace astia::arch::ppc64 {
    template <typename Context, u32 Capacity>
    class context_pool {
        static_assert(Capacity > 0, "a pool needs at least one slot");

        public:
        /// One successful claim: the slot and the token that identifies this
        /// generation of it.  destroy() only accepts the pair.
        struct claim {
            Context* value = nullptr;
            u64      token = 0;
        };

        /// Claim and initialize a free slot.  Returns a null claim when every
        /// slot is owned; the caller decides whether that is fatal.
        claim create() {
            for (u32 index = 0; index < Capacity; ++index) {
                u64 state = _states[index].load(memory_order::acquire);

                while (phase_of(state) == phase_free) {
                    const u64 generation = generation_of(state) + 1;
                    const u64 desired    = encode(generation, phase_claimed);

                    if (_states[index].compare_exchange_strong(state, desired,
                                                               memory_order::acq_rel,
                                                               memory_order::acquire)) {
                        Context& slot = _slots[index];

                        slot = Context{};

                        slot.used       = true;
                        slot.magic      = Context::live_magic;
                        slot.generation = generation;

                        return {&slot, generation};
                    }
                }
            }

            return {};
        }

        /// Release the claim identified by `token`.  False for a pointer the
        /// pool never handed out, a token from an earlier generation, and a
        /// second destroy of the same claim (including one racing the first).
        bool destroy(Context* value, u64 token) {
            if (value == nullptr || token == 0)
                return false;

            for (u32 index = 0; index < Capacity; ++index) {
                if (&_slots[index] != value)
                    continue;

                u64 state = _states[index].load(memory_order::acquire);

                if (phase_of(state) != phase_claimed || generation_of(state) != token)
                    return false;

                const u64 releasing = encode(token, phase_releasing);

                // Exactly one destroy can move claimed -> releasing.
                if (!_states[index].compare_exchange_strong(
                        state, releasing, memory_order::acq_rel, memory_order::acquire))
                    return false;

                Context&   slot       = _slots[index];
                const bool consistent = slot.used && slot.magic == Context::live_magic &&
                                        slot.generation == token;

                // We own the transition: no create can touch the slot until
                // it is published free again.
                slot.magic      = 0;
                slot.used       = false;
                slot.generation = 0;

                _states[index].store(encode(token, phase_free), memory_order::release);

                return consistent;
            }

            return false;
        }

        u32 live_count() const {
            u32 count = 0;

            for (u32 index = 0; index < Capacity; ++index) {
                if (phase_of(_states[index].load(memory_order::acquire)) != phase_free)
                    ++count;
            }

            return count;
        }

        private:
        static constexpr u64 phase_bits      = 2;
        static constexpr u64 phase_mask      = (u64{1} << phase_bits) - 1;
        static constexpr u64 phase_free      = 0;
        static constexpr u64 phase_claimed   = 1;
        static constexpr u64 phase_releasing = 2;

        static constexpr u64 encode(u64 generation, u64 phase) {
            return (generation << phase_bits) | phase;
        }

        static constexpr u64 generation_of(u64 state) {
            return state >> phase_bits;
        }

        static constexpr u64 phase_of(u64 state) {
            return state & phase_mask;
        }

        Context            _slots[Capacity]{};
        astia::atomic<u64> _states[Capacity]{};
    };
} // namespace astia::arch::ppc64
