#pragma once

// ELF64 kernel reader for the loaded UKI image.  The embedded kernel is
// linked at fixed physical addresses, so nothing here relocates it; the
// reader validates every PT_LOAD segment and copies it to its physical
// destination through the caller's target.
//
// Invariant: a physical range used by the loader is representable and fully
// inside usable RAM.  A PT_LOAD segment is copied only when
// physical_address + memory_size <= 2^64 (so a range ending exactly at 2^64
// is rejected) and the target reports the whole range as usable.  Every
// PT_LOAD segment is validated before the first byte is copied.

namespace astia::uki {
    using kernel_byte    = unsigned char;
    using kernel_size    = unsigned long long;
    using kernel_address = unsigned long long;

    enum class kernel_image_result {
        ok,
        malformed,
        unusable_range,
    };

    struct kernel_load_target {
        void* context                          = nullptr;
        bool (*range_usable)(void* context, kernel_address base,
                             kernel_size size) = nullptr;
        void (*copy)(void* context, kernel_address destination, const kernel_byte* source,
                     kernel_size size)         = nullptr;
        void (*zero)(void* context, kernel_address destination,
                     kernel_size size)         = nullptr;
    };

    struct kernel_load_result {
        kernel_image_result status           = kernel_image_result::malformed;
        kernel_address      entry            = 0;
        kernel_address      rejected_address = 0;
        kernel_size         rejected_size    = 0;
    };

    /// Validate `image` and copy its PT_LOAD segments through `target`.
    /// Returns ok with the kernel entry address when the image is loadable.
    kernel_load_result load_kernel_image(const void* image, kernel_size image_size,
                                         const kernel_load_target& target);
} // namespace astia::uki
