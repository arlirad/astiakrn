#include <astia/boot/fdt.hpp>
#include <astia/core/endian.hpp>

#include "support/test.hpp"

namespace {
    using namespace astia;

    constexpr u32 header_size       = 40;
    constexpr u32 reservation_bytes = 16;
    constexpr u32 fdt_magic         = 0xd00dfeedU;
    constexpr usz blob_capacity     = 16384;
    constexpr usz strings_capacity  = 1024;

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

        void property_u32(const char* name, u32 value) {
            token(0x00000003);
            put32(4);
            put32(name_offset(name));
            put32(value);
        }

        void raw_token(u32 value) {
            token(value);
        }

        void end_structure() {
            token(0x00000009);
        }

        [[nodiscard]] u32 build(u8* destination) const {
            const u32 structure_offset = header_size + reservation_bytes;
            const u32 strings_offset   = structure_offset + structure_length_;
            const u32 total_size       = strings_offset + strings_length_;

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
                destination[strings_offset + index] = static_cast<u8>(strings_[index]);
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

        u8   structure_[4096]{};
        u32  structure_length_ = 0;
        char strings_[strings_capacity]{};
        u32  strings_length_ = 0;
    };

    class null_visitor final : public boot::fdt::visitor {
        public:
        bool begin_node(const boot::fdt::node&) override {
            return true;
        }

        bool property(const boot::fdt::property&) override {
            return true;
        }

        bool end_node(const boot::fdt::node&) override {
            return true;
        }
    };

    [[nodiscard]] bool path_equals(const char* first, const char* second) {
        while (*first != '\0' && *first == *second) {
            ++first;
            ++second;
        }

        return *first == *second;
    }

    class cells_visitor final : public boot::fdt::visitor {
        public:
        bool begin_node(const boot::fdt::node&) override {
            return true;
        }

        bool property(const boot::fdt::property&) override {
            return true;
        }

        bool end_node(const boot::fdt::node& value) override {
            if (path_equals(value.path, "/"))
                root_end_cells = value.address_cells;

            if (path_equals(value.path, "/parent"))
                parent_end_cells = value.address_cells;

            return true;
        }

        u32 root_end_cells   = 0;
        u32 parent_end_cells = 0;
    };

    ASTIA_TEST(fdt_walker_rejects_trailing_structure_bytes) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        builder.end_node();
        builder.end_structure();
        builder.raw_token(0x00000004);

        (void) builder.build(blob);

        null_visitor visitor;

        ASTIA_CHECK(boot::fdt::walk(blob, blob_capacity, visitor) ==
                    boot::fdt::error::bad_structure);
    }

    ASTIA_TEST(fdt_walker_rejects_multiple_roots) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        builder.end_node();
        builder.begin_node("");
        builder.end_node();
        builder.end_structure();

        (void) builder.build(blob);

        null_visitor visitor;

        ASTIA_CHECK(boot::fdt::walk(blob, blob_capacity, visitor) ==
                    boot::fdt::error::bad_structure);
    }

    ASTIA_TEST(fdt_walker_rejects_path_overflow) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        char name[101]{};

        for (usz index = 0; index < sizeof(name) - 1; ++index) {
            name[index] = 'a';
        }

        builder.begin_node("");

        for (u32 index = 0; index < 3; ++index) {
            builder.begin_node(name);
        }

        for (u32 index = 0; index < 3; ++index) {
            builder.end_node();
        }

        builder.end_node();
        builder.end_structure();

        (void) builder.build(blob);

        null_visitor visitor;

        ASTIA_CHECK(boot::fdt::walk(blob, blob_capacity, visitor) ==
                    boot::fdt::error::bad_name);
    }

    ASTIA_TEST(fdt_walker_rejects_malformed_node_name) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        builder.begin_node("bad/name");
        builder.end_node();
        builder.end_node();
        builder.end_structure();

        (void) builder.build(blob);

        null_visitor visitor;

        ASTIA_CHECK(boot::fdt::walk(blob, blob_capacity, visitor) ==
                    boot::fdt::error::bad_name);
    }

    ASTIA_TEST(fdt_walker_rejects_unknown_token) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        builder.raw_token(0xdeadbeefU);
        builder.end_node();
        builder.end_structure();

        (void) builder.build(blob);

        null_visitor visitor;

        ASTIA_CHECK(boot::fdt::walk(blob, blob_capacity, visitor) ==
                    boot::fdt::error::bad_token);
    }

    ASTIA_TEST(fdt_walker_depth_boundary) {
        {
            alignas(8) u8 blob[blob_capacity]{};
            dtb_builder   builder;

            builder.begin_node("");

            for (u32 index = 0; index < 63; ++index) {
                builder.begin_node("n");
            }

            for (u32 index = 0; index < 63; ++index) {
                builder.end_node();
            }

            builder.end_node();
            builder.end_structure();

            (void) builder.build(blob);

            null_visitor visitor;

            ASTIA_CHECK(boot::fdt::walk(blob, blob_capacity, visitor) ==
                        boot::fdt::error::none);
        }

        {
            alignas(8) u8 blob[blob_capacity]{};
            dtb_builder   builder;

            builder.begin_node("");

            for (u32 index = 0; index < 64; ++index) {
                builder.begin_node("n");
            }

            for (u32 index = 0; index < 64; ++index) {
                builder.end_node();
            }

            builder.end_node();
            builder.end_structure();

            (void) builder.build(blob);

            null_visitor visitor;

            ASTIA_CHECK(boot::fdt::walk(blob, blob_capacity, visitor) ==
                        boot::fdt::error::depth_overflow);
        }
    }

    ASTIA_TEST(fdt_walker_restores_inherited_cells) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        builder.property_u32("#address-cells", 1);
        builder.begin_node("parent");
        builder.property_u32("#address-cells", 3);
        builder.begin_node("leaf");
        builder.end_node();
        builder.end_node();
        builder.end_node();
        builder.end_structure();

        (void) builder.build(blob);

        cells_visitor visitor;

        ASTIA_CHECK(boot::fdt::walk(blob, blob_capacity, visitor) ==
                    boot::fdt::error::none);
        ASTIA_CHECK(visitor.root_end_cells == 2);
        ASTIA_CHECK(visitor.parent_end_cells == 1);
    }
} // namespace
