#pragma once

#include <astia/arch/cpu.hpp>
#include <astia/arch/platform.hpp>
#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>

namespace astia::arch {
    /// Fixed-size atomic CPU bitset.  A bit is the authority for "this CPU is
    /// a legal IPI target"; an index is never inferred from a count, so a
    /// non-contiguous or shrinking set stays correct.
    class cpu_mask {
        public:
        static constexpr u32 capacity   = platform::max_cpu_count;
        static constexpr u32 word_bits  = sizeof(usz) * 8;
        static constexpr u32 word_count = (capacity + word_bits - 1) / word_bits;

        void set(u32 cpu) {
            if (cpu >= capacity)
                return;

            _words[cpu / word_bits].fetch_or(usz{1} << (cpu % word_bits),
                                             astia::memory_order::release);
        }

        void clear(u32 cpu) {
            if (cpu >= capacity)
                return;

            _words[cpu / word_bits].fetch_and(~(usz{1} << (cpu % word_bits)),
                                              astia::memory_order::release);
        }

        bool test(u32 cpu) const {
            if (cpu >= capacity)
                return false;

            return (_words[cpu / word_bits].load(astia::memory_order::acquire) &
                    (usz{1} << (cpu % word_bits))) != 0;
        }

        u32 count() const {
            u32 total = 0;

            for (u32 word = 0; word < word_count; ++word) {
                usz bits = _words[word].load(astia::memory_order::acquire);

                while (bits != 0) {
                    bits &= bits - 1;

                    ++total;
                }
            }

            return total;
        }

        /// Visit every set bit.  The callback runs against one acquire-loaded
        /// snapshot word at a time, so it observes the publication that set
        /// the bit; bits cleared after the load may still be visited.
        template <typename Fn>
        void for_each(Fn&& fn) const {
            for (u32 word = 0; word < word_count; ++word) {
                usz bits = _words[word].load(astia::memory_order::acquire);

                while (bits != 0) {
                    const u32 bit = static_cast<u32>(__builtin_ctzll(bits));
                    const u32 cpu = word * word_bits + bit;

                    bits &= bits - 1;

                    if (cpu < capacity)
                        fn(cpu);
                }
            }
        }

        private:
        astia::atomic<usz> _words[word_count]{};
    };

    /// The CPUs a scheduler IPI may target, with the online/offline transition
    /// serialised against the send that reads the set.
    ///
    /// Invariant: a broadcast observes and sends under `_lock`, and
    /// `mark_offline()` clears the bit under the same lock, so a sender never
    /// addresses a CPU after `mark_offline()` returns.  The mask is published
    /// (release) before the CPU is allowed to stop taking interrupts, so a
    /// send that raced in before the clear is still delivered.
    class ipi_targets {
        public:
        void mark_online(u32 cpu) {
            interrupt_guard      gate;
            core::spinlock_guard guard(_lock);

            _mask.set(cpu);
        }

        void mark_offline(u32 cpu) {
            interrupt_guard      gate;
            core::spinlock_guard guard(_lock);

            _mask.clear(cpu);
        }

        bool is_online(u32 cpu) const {
            return _mask.test(cpu);
        }

        u32 count() const {
            return _mask.count();
        }

        template <typename Fn>
        void broadcast(u32 self, Fn&& fn) {
            interrupt_guard      gate;
            core::spinlock_guard guard(_lock);

            _mask.for_each([&](u32 cpu) {
                if (cpu != self)
                    fn(cpu);
            });
        }

        private:
        cpu_mask       _mask;
        core::spinlock _lock;
    };
} // namespace astia::arch
