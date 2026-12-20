#pragma once

#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>

namespace astia::mm::heap::detail {
    inline constexpr usz slab_bytes        = 64_kib;
    inline constexpr usz slab_object_align = 16_b;
    // Keep the arena small enough that the large window can still hold the
    // AIO ring slots (16 x ~950 KiB) and other boot-time large allocations.
    inline constexpr usz slab_arena_target = 4_mib;

    inline constexpr usz slab_bits_per_word = sizeof(usz) * 8;
    inline constexpr u32 slab_bitmap_words =
        slab_bytes / (slab_object_align * slab_bits_per_word);
    inline constexpr u64 slab_magic_value    = 0x5341425f41535431ull;
    inline constexpr u16 small_class_sizes[] = {
        16_b, 32_b, 48_b, 96_b, 176_b, 192_b, 256_b, 272_b, 288_b, 320_b, 384_b,
    };
    inline constexpr u32 small_class_count = sizeof(small_class_sizes) / sizeof(u16);
    inline constexpr u32 max_small_bytes   = small_class_sizes[small_class_count - 1];

    inline constexpr u32 class_bucket_count = max_small_bytes / slab_object_align;

    struct class_lookup {
        u8 values[class_bucket_count];
    };

    /// Compile-time map from a 16-byte size bucket to its class index.  The
    /// runtime path is then one division and one byte load, not a linear scan.
    consteval class_lookup make_class_lookup() {
        class_lookup result{};

        for (u32 bucket = 0; bucket < class_bucket_count; ++bucket) {
            const usz upper = static_cast<usz>(bucket + 1) * slab_object_align;
            u8        cls   = small_class_count;

            for (u32 i = 0; i < small_class_count; ++i) {
                if (upper <= small_class_sizes[i]) {
                    cls = static_cast<u8>(i);

                    break;
                }
            }

            result.values[bucket] = cls;
        }

        return result;
    }

    inline constexpr class_lookup class_by_bucket = make_class_lookup();

    /// One 64 KiB slab.  The bitmap has one bit per object (1 = in use), so a
    /// slab object needs no per-allocation header.  `free_count` is the exact
    /// number of free objects; `cursor` rotates the starting bitmap word so
    /// concurrent allocators do not all probe the same word.
    struct slab {
        u32   free_count;
        u32   cursor;
        usz   bitmap[slab_bitmap_words];
        u16   capacity;
        u16   bitmap_words;
        u8    class_index;
        u8    on_partial;
        slab* next_partial;
        slab* next_all;
        u64   magic;
    };

    static_assert((slab_bytes - sizeof(slab)) / small_class_sizes[0] <=
                      static_cast<usz>(slab_bitmap_words) * slab_bits_per_word,
                  "slab bitmap covers the smallest class");

    /// Per-size-class slab state.  Slabs are never returned to the large
    /// allocator; peak memory, not churn, bounds the footprint.
    struct class_state {
        u16            object_size   = 0;
        u16            object_count  = 0;
        u32            object_offset = 0;
        slab*          current       = nullptr;
        slab*          partial       = nullptr;
        slab*          all           = nullptr;
        core::spinlock lock;
    };
} // namespace astia::mm::heap::detail
