#include <astia/common.hpp>

#include "board.hpp"
#include "handoff.hpp"
#include "support/test.hpp"

// Host-side checks for the sun4i u-boot handoff parser: the ATAGS chain and
// the flattened device tree are exercised as untrusted blobs, exactly as
// parse_blob() sees them on the target.

namespace {
    astia::u8  captured_rng_seed[16]{};
    astia::usz captured_rng_seed_length = 0;
} // namespace

namespace astia::arch::armv7 {
    void install_boot_random_seed(const astia::u8* bytes, astia::usz length) {
        captured_rng_seed_length =
            length < sizeof captured_rng_seed ? length : sizeof captured_rng_seed;

        for (astia::usz index = 0; index < captured_rng_seed_length; ++index) {
            captured_rng_seed[index] = bytes[index];
        }
    }
} // namespace astia::arch::armv7

namespace {
    using namespace astia;
    using namespace astia::boot::armv7::sun4i;

    constexpr usz blob_capacity = 8192;
    constexpr u32 fdt_magic     = 0xd00dfeedU;
    constexpr u32 header_size   = 40;

    void store_be32(u8* destination, u32 value) {
        destination[0] = static_cast<u8>(value >> 24);
        destination[1] = static_cast<u8>(value >> 16);
        destination[2] = static_cast<u8>(value >> 8);
        destination[3] = static_cast<u8>(value);
    }

    void store_le32(u8* destination, u32 value) {
        destination[0] = static_cast<u8>(value);
        destination[1] = static_cast<u8>(value >> 8);
        destination[2] = static_cast<u8>(value >> 16);
        destination[3] = static_cast<u8>(value >> 24);
    }

    [[nodiscard]] bool text_equals(const char* first, const char* second) {
        while (*first != '\0' && *first == *second) {
            ++first;
            ++second;
        }

        return *first == *second;
    }

    class atags_builder {
        public:
        // ATAG sizes count 32-bit words, including the size and tag words.
        void core() {
            put32(5);
            put32(0x54410001);
            put32(1);
            put32(0x1000);
            put32(0);
        }

        void mem(u32 size, u32 start) {
            put32(4);
            put32(0x54410002);
            put32(size);
            put32(start);
        }

        void cmdline(const char* text) {
            u32 length = 0;

            while (text[length] != '\0') {
                ++length;
            }

            const u32 payload = length + 1;
            const u32 words   = 2 + (payload + 3) / 4;

            put32(words);
            put32(0x54410009);

            for (u32 index = 0; index < payload; ++index) {
                bytes_[length_++] = static_cast<u8>(text[index]);
            }

            while ((length_ & 3u) != 0) {
                bytes_[length_++] = 0;
            }
        }

        void initrd2(u32 start, u32 size) {
            put32(4);
            put32(0x54420005);
            put32(start);
            put32(size);
        }

        void none() {
            put32(0);
            put32(0);
        }

        [[nodiscard]] const u8* data() const {
            return bytes_;
        }

        [[nodiscard]] u32 length() const {
            return length_;
        }

        private:
        void put32(u32 value) {
            store_le32(bytes_ + length_, value);

            length_ += 4;
        }

        u8  bytes_[blob_capacity]{};
        u32 length_ = 0;
    };

    class dtb_builder {
        public:
        void begin_node(const char* name) {
            token(0x00000001);
            name_bytes(name);
        }

        void end_node() {
            token(0x00000002);
        }

        void end_structure() {
            token(0x00000009);
        }

        void property_u32(const char* name, u32 value) {
            u8 bytes[4]{};

            store_be32(bytes, value);
            property(name, bytes, sizeof(bytes));
        }

        void property_text(const char* name, const char* text) {
            u32 length = 0;

            while (text[length] != '\0') {
                ++length;
            }

            property(name, reinterpret_cast<const u8*>(text), length + 1);
        }

        void property_reg(u32 address, u32 size) {
            u8 bytes[8]{};

            store_be32(bytes, address);
            store_be32(bytes + 4, size);
            property("reg", bytes, sizeof(bytes));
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

        [[nodiscard]] u32 build(u8* destination) const {
            const u32 structure_offset = header_size + 16;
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
            while ((structure_length_ & 3u) != 0) {
                structure_[structure_length_++] = 0;
            }
        }

        [[nodiscard]] u32 name_offset(const char* name) {
            const u32 offset = strings_length_;

            while (*name != '\0') {
                strings_[strings_length_++] = *name++;
            }

            strings_[strings_length_++] = '\0';

            return offset;
        }

        u8   structure_[blob_capacity]{};
        u32  structure_length_ = 0;
        char strings_[1024]{};
        u32  strings_length_ = 0;
    };

    ASTIA_TEST(sun4i_handoff_atags) {
        atags_builder builder;

        builder.core();
        builder.mem(0x20000000, 0x40000000);
        builder.cmdline("console=ttyS0 root=/dev/ram0");
        builder.initrd2(0x41000000, 0x00100000);
        builder.none();

        boot_info info{};

        parse_blob(builder.data(), builder.length(), info);

        ASTIA_CHECK(info.kind == handoff_kind::atags);
        ASTIA_CHECK(info.memory_count == 1);
        ASTIA_CHECK(info.memory[0].base == 0x40000000);
        ASTIA_CHECK(info.memory[0].size == 0x20000000);
        ASTIA_CHECK(info.ram_limit == 0x60000000);
        ASTIA_CHECK(info.initrd.base == 0x41000000);
        ASTIA_CHECK(info.initrd.size == 0x00100000);
        ASTIA_CHECK(text_equals(info.cmdline, "console=ttyS0 root=/dev/ram0"));
    }

    ASTIA_TEST(sun4i_handoff_atags_ignores_memory_outside_dram) {
        atags_builder builder;

        builder.core();
        builder.mem(0x10000000, 0x10000000); // below the A10 DRAM window
        builder.none();

        boot_info info{};

        parse_blob(builder.data(), builder.length(), info);

        ASTIA_CHECK(info.kind == handoff_kind::atags);
        ASTIA_CHECK(info.memory_count == 0);
        ASTIA_CHECK(info.ram_limit ==
                    astia::plat::sun4i::ram_base + astia::plat::sun4i::qemu_default_ram);
    }

    ASTIA_TEST(sun4i_handoff_fdt) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        builder.property_u32("#address-cells", 1);
        builder.property_u32("#size-cells", 1);
        builder.begin_node("memory@40000000");
        builder.property_text("device_type", "memory");
        builder.property_reg(0x40000000, 0x20000000);
        builder.end_node();
        builder.begin_node("uart@1c28000");
        builder.property_text("compatible", "snps,dw-apb-uart");
        builder.property_reg(0x01c28000, 0x400);
        builder.end_node();
        builder.begin_node("chosen");
        builder.property_text("bootargs", "console=ttyS0");
        builder.property_u32("linux,initrd-start", 0x41000000);
        builder.property_u32("linux,initrd-end", 0x41100000);

        const u8 rng_seed[] = {0x12, 0x34, 0x56, 0x78};

        builder.property("rng-seed", rng_seed, sizeof rng_seed);
        builder.end_node();
        builder.end_node();
        builder.end_structure();

        const u32 total = builder.build(blob);

        boot_info info{};

        parse_blob(blob, blob_capacity, info);

        ASTIA_CHECK(info.kind == handoff_kind::fdt);
        ASTIA_CHECK(info.dtb_size == total);
        ASTIA_CHECK(info.dtb_base ==
                    static_cast<astia::u64>(reinterpret_cast<astia::usz>(blob)));
        ASTIA_CHECK(info.memory_count == 1);
        ASTIA_CHECK(info.memory[0].base == 0x40000000);
        ASTIA_CHECK(info.memory[0].size == 0x20000000);
        ASTIA_CHECK(info.ram_limit == 0x60000000);
        ASTIA_CHECK(info.console.base == 0x01c28000);
        ASTIA_CHECK(info.console.size == 0x400);
        ASTIA_CHECK(info.initrd.base == 0x41000000);
        ASTIA_CHECK(info.initrd.size == 0x00100000);
        ASTIA_CHECK(text_equals(info.cmdline, "console=ttyS0"));
        ASTIA_CHECK(captured_rng_seed_length == sizeof rng_seed);

        for (usz index = 0; index < sizeof rng_seed; ++index) {
            ASTIA_CHECK(captured_rng_seed[index] == rng_seed[index]);
        }
    }

    ASTIA_TEST(sun4i_handoff_rejects_garbage) {
        alignas(8) u8 blob[64]{};

        store_be32(blob, 0xdeadbeefU);

        boot_info info{};

        parse_blob(blob, sizeof(blob), info);

        ASTIA_CHECK(info.kind == handoff_kind::none);
        ASTIA_CHECK(info.memory_count == 0);
        ASTIA_CHECK(info.ram_limit ==
                    astia::plat::sun4i::ram_base + astia::plat::sun4i::qemu_default_ram);
    }

    ASTIA_TEST(sun4i_handoff_pointer_validation) {
        boot_info info{};

        parse(0, info); // no handoff pointer at all
        ASTIA_CHECK(info.kind == handoff_kind::none);

        parse(0x40000001u, info); // unaligned: never dereferenced
        ASTIA_CHECK(info.kind == handoff_kind::none);

        parse(0x30000000u, info); // outside the DRAM window: never dereferenced
        ASTIA_CHECK(info.kind == handoff_kind::none);
    }
} // namespace
