#pragma once

#include <astia/common.hpp>
#include <astia/mm/heap.hpp>

namespace astia_test {
    /// Hold every free heap payload for a scoped allocation-failure test.
    /// Large runs are taken first, then every slab class is drained, so a
    /// fragmented heap cannot leave a small hole that lets a later allocation
    /// succeed.  Freeing the blocks restores the heap.
    class heap_exhaustion {
        public:
        heap_exhaustion()                                  = default;
        heap_exhaustion(const heap_exhaustion&)            = delete;
        heap_exhaustion& operator=(const heap_exhaustion&) = delete;

        ~heap_exhaustion() {
            while (_head != nullptr) {
                void* next = *static_cast<void**>(_head);

                astia::mm::heap::free(_head);

                _head = next;
            }
        }

        bool acquire() {
            bool any = false;

            // Large runs first: keep taking the largest request that fits
            // until only sub-slab tails remain.
            while (true) {
                astia::usz wanted = astia::mm::heap::capacity() - astia::mm::heap::used();

                bool got = false;

                while (wanted > 384) {
                    auto block = astia::mm::heap::alloc(wanted);
                    if (block) {
                        link(block.value);

                        any = true;
                        got = true;

                        break;
                    }

                    wanted -= 16;
                }

                if (!got)
                    break;
            }

            // Then drain every slab class.  The size list covers all classes
            // because the classes are 16-byte multiples up to 384.
            bool progress = false;

            do {
                progress = false;

                for (astia::usz size = 16; size <= 384; size += 16) {
                    auto block = astia::mm::heap::alloc(size);
                    if (block) {
                        link(block.value);

                        any      = true;
                        progress = true;
                    }
                }
            } while (progress);

            return any;
        }

        private:
        void link(void* block) {
            // Every allocation is at least 16 bytes, so the payload can hold
            // the next pointer while the block is withheld from the heap.
            *static_cast<void**>(block) = _head;
            _head                       = block;
        }

        void* _head = nullptr;
    };
} // namespace astia_test
