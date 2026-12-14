#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::intel8265 {
    /*
     * iwlwifi TLV firmware files.
     *
     * Layout (fw/file.h in the Linux driver):
     *
     *   header:  zero(4) magic(4) human_readable(64) ver(4) build(4) ignore(8)
     *   TLVs:    type(4) length(4) data(length, padded to 4)
     *
     * The runtime (SEC_RT) and init (SEC_INIT) images are lists of sections:
     * each TLV body starts with the destination offset followed by the bytes
     * to place there.
     */

    /// Bytes of one firmware image destined for `offset`.
    struct firmware_section {
        u32            offset = 0;
        span<const u8> data;
    };

    /// One uCode image (init or runtime), as a bounded list of sections.
    struct firmware_image {
        static constexpr usz section_max = 24;

        firmware_section sections[section_max];
        usz              count = 0;
    };

    /// A parsed iwlwifi TLV firmware file.  The spans point into the caller's
    /// buffer, which must outlive this object.
    struct firmware {
        u32 version     = 0;
        u32 build       = 0;
        u32 paging_size = 0;

        firmware_image init;
        firmware_image runtime;
    };

    enum class firmware_error : u8 {
        none = 0,
        too_short,
        bad_magic,
        truncated_tlv,
        invalid_tlv_length,
        section_overflow,
    };

    /// Parse `raw` into `out`.  On failure `out` is left empty-ish: the caller
    /// must not use it.  Unknown TLV types are skipped.
    firmware_error parse_firmware(span<const u8> raw, firmware& out);

    const char* firmware_error_name(firmware_error value);
} // namespace astia::intel8265
