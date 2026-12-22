#include <astia/boot/riscv64/fdt.hpp>
#include <astia/core/endian.hpp>

#include "support/test.hpp"

namespace {
    using namespace astia;
    using namespace astia::boot::riscv64;

    constexpr fdt::console_policy trusted_console{0x10000000ULL, 0x100U};
    constexpr fdt::plic_policy    trusted_plic{0x0c000000ULL, 0x400000U};

    constexpr usz blob_capacity    = 4096;
    constexpr u32 header_size      = 40;
    constexpr u32 fdt_magic        = 0xd00dfeedU;
    constexpr usz strings_capacity = 512;

    void store_be32(u8* destination, u32 value) {
        core::be<u32> encoded{value};

        encoded.store(destination);
    }

    class dtb_builder {
        public:
        void begin_node(const char* name) {
            token(0x00000001);
            name_bytes(name);
        }

        void end_node() {
            token(0x00000002);
        }

        void property(const char* name, const u8* value, u32 length) {
            token(0x00000003);
            put32(length);
            put32(name_offset(name));

            for (u32 index = 0; index < length; ++index) {
                structure_[structure_length_++] = value[index];
            }

            pad_structure();
        }

        void property_u32(const char* name, u32 value) {
            u8 bytes[4]{};

            store_be32(bytes, value);
            property(name, bytes, sizeof(bytes));
        }

        void property_string(const char* name, const char* value) {
            u32 length = 0;

            while (value[length] != '\0') {
                ++length;
            }

            property(name, reinterpret_cast<const u8*>(value), length + 1);
        }

        void property_cells(const char* name, u32 address_cells, u32 size_cells,
                            u64 address, u64 size) {
            u8 bytes[(2 + 2) * 4]{};

            u32 offset = 0;

            for (u32 index = 0; index < address_cells; ++index) {
                store_be32(
                    bytes + offset,
                    static_cast<u32>(address >> (32 * (address_cells - 1 - index))));

                offset += 4;
            }

            for (u32 index = 0; index < size_cells; ++index) {
                store_be32(bytes + offset,
                           static_cast<u32>(size >> (32 * (size_cells - 1 - index))));

                offset += 4;
            }

            property(name, bytes, offset);
        }

        /// A `reg` whose length is not a whole number of address/size cells.
        void property_truncated_reg(const char* name) {
            u8 bytes[8]{};

            store_be32(bytes + 0, 0);
            store_be32(bytes + 4, 0x80000000U);
            property(name, bytes, sizeof(bytes));
        }

        void end_structure() {
            token(0x00000009);
        }

        [[nodiscard]] u32 build(u8* destination) const {
            const u32 reservation_bytes = 16;
            const u32 structure_offset  = header_size + reservation_bytes;
            const u32 strings_offset    = structure_offset + structure_length_;
            const u32 total_size        = strings_offset + strings_length_;

            for (usz index = 0; index < blob_capacity; ++index) {
                destination[index] = 0;
            }

            store_be32(destination + 0, fdt_magic);
            store_be32(destination + 4, total_size);
            store_be32(destination + 8, structure_offset);
            store_be32(destination + 12, strings_offset);
            store_be32(destination + 16, header_size);
            store_be32(destination + 20, 17);
            store_be32(destination + 24, 16);
            store_be32(destination + 28, 0);
            store_be32(destination + 32, strings_length_);
            store_be32(destination + 36, structure_length_);

            for (u32 index = 0; index < structure_length_; ++index) {
                destination[structure_offset + index] = structure_[index];
            }

            for (u32 index = 0; index < strings_length_; ++index) {
                destination[strings_offset + index] = strings_[index];
            }

            return total_size;
        }

        private:
        void token(u32 value) {
            put32(value);
        }

        void put32(u32 value) {
            store_be32(structure_ + structure_length_, value);

            structure_length_ += 4;
        }

        void name_bytes(const char* name) {
            while (*name != '\0') {
                structure_[structure_length_++] = static_cast<u8>(*name++);
            }

            structure_[structure_length_++] = 0;

            pad_structure();
        }

        void pad_structure() {
            while ((structure_length_ & 3U) != 0) {
                structure_[structure_length_++] = 0;
            }
        }

        [[nodiscard]] u32 name_offset(const char* name) {
            const u32 offset = strings_length_;

            while (*name != '\0') {
                strings_[strings_length_++] = static_cast<char>(*name++);
            }

            strings_[strings_length_++] = '\0';

            return offset;
        }

        u8   structure_[2048]{};
        u32  structure_length_ = 0;
        char strings_[strings_capacity]{};
        u32  strings_length_ = 0;
    };

    enum class broken_node {
        none,
        memory,
        serial,
        plic,
    };

    u32 build_tree(u8* blob, broken_node broken) {
        dtb_builder builder;

        builder.begin_node("");
        builder.property_u32("#address-cells", 2);
        builder.property_u32("#size-cells", 2);

        builder.begin_node("memory@80000000");
        builder.property_string("device_type", "memory");

        if (broken == broken_node::memory)
            builder.property_truncated_reg("reg");
        else
            builder.property_cells("reg", 2, 2, 0x80000000ULL, 0x10000000ULL);

        builder.end_node();

        builder.begin_node("soc");
        builder.begin_node("serial@10000000");
        builder.property_string("compatible", "ns16550a");

        if (broken == broken_node::serial)
            builder.property_truncated_reg("reg");
        else
            builder.property_cells("reg", 2, 2, 0x10000000ULL, 0x100ULL);

        builder.end_node();

        builder.begin_node("plic@c000000");
        builder.property_string("compatible", "riscv,plic0");

        if (broken == broken_node::plic)
            builder.property_truncated_reg("reg");
        else
            builder.property_cells("reg", 2, 2, 0x0c000000ULL, 0x400000ULL);

        builder.end_node();
        builder.end_node();

        builder.begin_node("chosen");
        builder.property_string("stdout-path", "/soc/serial@10000000");
        builder.end_node();

        builder.end_node();
        builder.end_structure();

        return builder.build(blob);
    }

    ASTIA_TEST(riscv64_fdt_error_test_valid_tree) {
        alignas(8) u8 blob[blob_capacity]{};

        (void) build_tree(blob, broken_node::none);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::none);
        ASTIA_CHECK(info.memory_count == 1);
    }

    ASTIA_TEST(riscv64_fdt_error_test_broken_memory_reg) {
        alignas(8) u8 blob[blob_capacity]{};

        (void) build_tree(blob, broken_node::memory);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::bad_cells);
    }

    ASTIA_TEST(riscv64_fdt_error_test_broken_serial_reg) {
        alignas(8) u8 blob[blob_capacity]{};

        (void) build_tree(blob, broken_node::serial);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::bad_cells);
    }

    ASTIA_TEST(riscv64_fdt_error_test_broken_plic_reg) {
        alignas(8) u8 blob[blob_capacity]{};

        (void) build_tree(blob, broken_node::plic);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::bad_cells);
    }
} // namespace
