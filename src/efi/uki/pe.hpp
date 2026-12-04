#pragma once

// PE32+ section reader for the loaded UKI image.  Bounds are established
// once by validate_pe_image(); find_pe_section() only indexes the validated
// image.
//
// Invariant: after validate_pe_image() returns true, every byte the reader
// touches lies in [image, image + mapped_size).  SizeOfImage is non-zero and
// no larger than mapped_size, SizeOfHeaders is non-zero and no larger than
// SizeOfImage, the section table ends within SizeOfHeaders, and every section
// range [VirtualAddress, VirtualAddress + max(VirtualSize, SizeOfRawData))
// ends within SizeOfImage.

namespace astia::uki {
    using pe_byte = unsigned char;
    using pe_size = unsigned long long;

    struct pe_section {
        const void* data = nullptr;
        pe_size     size = 0;
    };

    struct pe_image {
        const pe_byte* base          = nullptr;
        pe_size        mapped_size   = 0;
        const pe_byte* section_table = nullptr;
        unsigned int   section_count = 0;
        pe_size        image_size    = 0;
        pe_size        headers_size  = 0;
    };

    /// Validate the PE32+ headers of `image` against its loaded size.
    /// Returns false for any malformed image; `result` is unspecified then.
    bool validate_pe_image(const void* image, pe_size image_size, pe_image& result);

    /// Find a section by its 8-byte name in a validated image.
    bool find_pe_section(const pe_image& image, const char* name, pe_section& section);
} // namespace astia::uki
