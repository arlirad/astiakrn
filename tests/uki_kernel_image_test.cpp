#include "boot/efi/uki/kernel_image.hpp"
#include "test.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {
    using astia::uki::kernel_address;
    using astia::uki::kernel_image_result;
    using astia::uki::kernel_load_result;
    using astia::uki::kernel_load_target;
    using astia::uki::kernel_size;
    using bytes = std::vector<std::uint8_t>;

    constexpr std::uint64_t payload_offset      = 0x200;
    constexpr std::uint64_t fake_base           = 0x00100000;
    constexpr std::uint64_t fake_size           = 0x00010000;
    constexpr std::uint64_t kernel_address_base = 0xffffffff80000000ull;

    struct segment_spec {
        std::uint32_t type             = 1;
        std::uint64_t offset           = payload_offset;
        std::uint64_t virtual_address  = kernel_address_base;
        std::uint64_t physical_address = fake_base + 0x100;
        std::uint64_t file_size        = 8;
        std::uint64_t memory_size      = 8;
    };

    void put16(bytes& image, std::uint64_t offset, std::uint16_t value) {
        for (unsigned int index = 0; index < 2; ++index) {
            image[offset + index] = static_cast<std::uint8_t>(value >> (8 * index));
        }
    }

    void put32(bytes& image, std::uint64_t offset, std::uint32_t value) {
        for (unsigned int index = 0; index < 4; ++index) {
            image[offset + index] = static_cast<std::uint8_t>(value >> (8 * index));
        }
    }

    void put64(bytes& image, std::uint64_t offset, std::uint64_t value) {
        for (unsigned int index = 0; index < 8; ++index) {
            image[offset + index] = static_cast<std::uint8_t>(value >> (8 * index));
        }
    }

    bytes build_image(std::uint64_t entry, const std::vector<segment_spec>& segments) {
        const std::uint64_t table_bytes = 64 + segments.size() * 56;
        const std::uint64_t needed =
            std::max<std::uint64_t>({table_bytes, payload_offset + 0x100});

        bytes image(static_cast<std::size_t>(needed), 0);

        image[0] = 0x7f;
        image[1] = 'E';
        image[2] = 'L';
        image[3] = 'F';
        image[4] = 2;
        image[5] = 1;
        image[6] = 1;

        put16(image, 16, 2);
        put16(image, 18, 62);
        put32(image, 20, 1);
        put64(image, 24, entry);
        put64(image, 32, 64);
        put16(image, 52, 64);
        put16(image, 54, 56);
        put16(image, 56, static_cast<std::uint16_t>(segments.size()));

        std::uint64_t header_offset = 64;

        for (const segment_spec& segment : segments) {
            put32(image, header_offset, segment.type);
            put64(image, header_offset + 8, segment.offset);
            put64(image, header_offset + 16, segment.virtual_address);
            put64(image, header_offset + 24, segment.physical_address);
            put64(image, header_offset + 32, segment.file_size);
            put64(image, header_offset + 40, segment.memory_size);

            header_offset += 56;
        }

        for (std::uint64_t index = 0; index < 0x100; ++index) {
            image[payload_offset + index] =
                static_cast<std::uint8_t>(0xa0 + (index & 0x1f));
        }

        return image;
    }

    struct fake_memory {
        std::vector<std::uint8_t> data = std::vector<std::uint8_t>(fake_size, 0xcc);
        std::uint64_t             range_calls = 0;
        std::uint64_t             copy_calls  = 0;
        std::uint64_t             zero_calls  = 0;
    };

    bool fake_range_usable(void* context, kernel_address base, kernel_size size) {
        auto& memory = *static_cast<fake_memory*>(context);

        ++memory.range_calls;

        if (base < fake_base)
            return false;

        const kernel_size offset = base - fake_base;
        const kernel_size limit  = memory.data.size();

        return offset <= limit && size <= limit - offset;
    }

    void fake_copy(void* context, kernel_address destination,
                   const astia::uki::kernel_byte* source, kernel_size size) {
        auto& memory = *static_cast<fake_memory*>(context);

        ++memory.copy_calls;
        std::memcpy(memory.data.data() + (destination - fake_base), source,
                    static_cast<std::size_t>(size));
    }

    void fake_zero(void* context, kernel_address destination, kernel_size size) {
        auto& memory = *static_cast<fake_memory*>(context);

        ++memory.zero_calls;
        std::memset(memory.data.data() + (destination - fake_base), 0,
                    static_cast<std::size_t>(size));
    }

    kernel_load_target target_for(fake_memory& memory) {
        kernel_load_target target;

        target.context      = &memory;
        target.range_usable = fake_range_usable;
        target.copy         = fake_copy;
        target.zero         = fake_zero;

        return target;
    }

    kernel_load_result load(const bytes& image, fake_memory& memory) {
        return astia::uki::load_kernel_image(image.data(), image.size(),
                                             target_for(memory));
    }

    // Pre-fix range check: a wrapping end makes the loop body never run and
    // the function reports the range as usable.  Kept to prove the malformed
    // fixtures below would have been accepted by the old arithmetic.
    bool legacy_range_is_usable(std::uint64_t base, std::uint64_t size) {
        constexpr std::uint64_t region_base = 0;
        constexpr std::uint64_t region_size = ~std::uint64_t{0};
        const std::uint64_t     end         = base + size;

        for (std::uint64_t cursor = base; cursor < end;) {
            if (cursor < region_base || cursor >= region_base + region_size)
                return false;

            const std::uint64_t next = region_base + region_size;
            if (next == cursor)
                return false;

            cursor = next;
        }

        return true;
    }
} // namespace

ASTIA_TEST(uki_kernel_image_loads_a_valid_image) {
    fake_memory memory;

    const std::uint64_t entry = kernel_address_base + 3;

    segment_spec segment;

    segment.memory_size = 16;

    const auto image = build_image(entry, {segment});

    const kernel_load_result result = load(image, memory);

    ASTIA_CHECK(result.status == kernel_image_result::ok);
    ASTIA_CHECK(result.entry == fake_base + 0x100 + 3);
    ASTIA_CHECK(memory.range_calls == 1);
    ASTIA_CHECK(memory.copy_calls == 1);
    ASTIA_CHECK(memory.zero_calls == 1);
    ASTIA_CHECK(memory.data[0x100] == 0xa0);
    ASTIA_CHECK(memory.data[0x107] == 0xa7);
    ASTIA_CHECK(memory.data[0x108] == 0);
}

ASTIA_TEST(uki_kernel_image_rejects_wrapping_physical_range) {
    fake_memory memory;

    segment_spec segment;

    segment.physical_address = ~std::uint64_t{0} - 0x1000;
    segment.memory_size      = 0x2000;

    const auto image = build_image(kernel_address_base, {segment});

    // Negative control: the old range check accepted the wrapped range.
    ASTIA_CHECK(legacy_range_is_usable(segment.physical_address, segment.memory_size));

    const kernel_load_result result = load(image, memory);

    ASTIA_CHECK(result.status == kernel_image_result::malformed);
    ASTIA_CHECK(result.rejected_address == segment.physical_address);
    ASTIA_CHECK(result.rejected_size == segment.memory_size);
    ASTIA_CHECK(memory.range_calls == 0);
    ASTIA_CHECK(memory.copy_calls == 0);
}

ASTIA_TEST(uki_kernel_image_rejects_range_ending_exactly_at_2_to_64) {
    fake_memory memory;

    segment_spec segment;

    segment.physical_address = ~std::uint64_t{0} - 0xfff;
    segment.memory_size      = 0x1000;

    const kernel_load_result result =
        load(build_image(kernel_address_base, {segment}), memory);

    ASTIA_CHECK(result.status == kernel_image_result::malformed);
    ASTIA_CHECK(result.rejected_address == segment.physical_address);
    ASTIA_CHECK(result.rejected_size == segment.memory_size);
    ASTIA_CHECK(memory.range_calls == 0);
}

ASTIA_TEST(uki_kernel_image_rejects_segment_at_last_representable_byte) {
    fake_memory memory;

    segment_spec segment;

    segment.physical_address = ~std::uint64_t{0};
    segment.file_size        = 1;
    segment.memory_size      = 1;

    const kernel_load_result result =
        load(build_image(kernel_address_base, {segment}), memory);

    ASTIA_CHECK(result.status == kernel_image_result::malformed);
    ASTIA_CHECK(result.rejected_address == ~std::uint64_t{0});
    ASTIA_CHECK(result.rejected_size == 1);
    ASTIA_CHECK(memory.range_calls == 0);
}

ASTIA_TEST(uki_kernel_image_rejects_file_size_above_memory_size) {
    fake_memory memory;

    segment_spec segment;

    segment.file_size   = 8;
    segment.memory_size = 4;

    const kernel_load_result result =
        load(build_image(kernel_address_base, {segment}), memory);

    ASTIA_CHECK(result.status == kernel_image_result::malformed);
    ASTIA_CHECK(memory.range_calls == 0);
    ASTIA_CHECK(memory.copy_calls == 0);
}

ASTIA_TEST(uki_kernel_image_rejects_unusable_physical_range) {
    fake_memory memory;

    segment_spec segment;

    segment.physical_address = fake_base + fake_size - 4;
    segment.memory_size      = 8;

    const kernel_load_result result =
        load(build_image(kernel_address_base, {segment}), memory);

    ASTIA_CHECK(result.status == kernel_image_result::unusable_range);
    ASTIA_CHECK(result.rejected_address == segment.physical_address);
    ASTIA_CHECK(result.rejected_size == segment.memory_size);
    ASTIA_CHECK(memory.range_calls == 1);
    ASTIA_CHECK(memory.copy_calls == 0);
    ASTIA_CHECK(memory.zero_calls == 0);
}

ASTIA_TEST(uki_kernel_image_rejects_file_offset_overflow) {
    fake_memory memory;

    segment_spec segment;

    segment.offset    = ~std::uint64_t{0};
    segment.file_size = 1;

    const kernel_load_result result =
        load(build_image(kernel_address_base, {segment}), memory);

    ASTIA_CHECK(result.status == kernel_image_result::malformed);
    ASTIA_CHECK(memory.range_calls == 0);

    segment.offset      = payload_offset;
    segment.file_size   = 0x101;
    segment.memory_size = 0x101;

    const auto               image     = build_image(kernel_address_base, {segment});
    const kernel_load_result truncated = load(image, memory);

    ASTIA_CHECK(truncated.status == kernel_image_result::malformed);
    ASTIA_CHECK(memory.range_calls == 0);
}

ASTIA_TEST(uki_kernel_image_zero_size_segment_is_a_noop) {
    fake_memory memory;

    segment_spec empty;

    empty.physical_address = ~std::uint64_t{0};
    empty.file_size        = 0;
    empty.memory_size      = 0;

    segment_spec loaded;

    loaded.physical_address = fake_base + 0x200;
    loaded.memory_size      = 8;

    const kernel_load_result result =
        load(build_image(kernel_address_base + 1, {empty, loaded}), memory);

    ASTIA_CHECK(result.status == kernel_image_result::ok);
    ASTIA_CHECK(result.entry == fake_base + 0x201);
    ASTIA_CHECK(memory.range_calls == 1);
    ASTIA_CHECK(memory.copy_calls == 1);
}
