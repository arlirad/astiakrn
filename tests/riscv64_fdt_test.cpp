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

    struct tree_config {
        u64  memory_base  = 0x80000000ULL;
        u64  memory_size  = 0x10000000ULL;
        u64  console_base = trusted_console.base;
        u64  console_size = trusted_console.minimum_size;
        u64  plic_base    = trusted_plic.base;
        u64  plic_size    = trusted_plic.minimum_size;
        bool include_plic = true;
    };

    u32 build_tree(u8* blob, const tree_config& config) {
        dtb_builder builder;

        builder.begin_node("");
        builder.property_u32("#address-cells", 2);
        builder.property_u32("#size-cells", 2);

        builder.begin_node("memory@80000000");
        builder.property_string("device_type", "memory");
        builder.property_cells("reg", 2, 2, config.memory_base, config.memory_size);
        builder.end_node();

        builder.begin_node("soc");
        builder.begin_node("serial@10000000");
        builder.property_string("compatible", "ns16550a");
        builder.property_cells("reg", 2, 2, config.console_base, config.console_size);
        builder.end_node();

        if (config.include_plic) {
            builder.begin_node("plic@c000000");
            builder.property_string("compatible", "riscv,plic0");
            builder.property_cells("reg", 2, 2, config.plic_base, config.plic_size);
            builder.property_u32("#interrupt-cells", 1);
            builder.end_node();
        }

        builder.end_node();

        builder.begin_node("chosen");
        builder.property_string("stdout-path", "/soc/serial@10000000");
        builder.end_node();

        builder.end_node();
        builder.end_structure();

        return builder.build(blob);
    }

    ASTIA_TEST(riscv64_fdt_valid_tree) {
        alignas(8) u8 blob[blob_capacity]{};

        const u32 size = build_tree(blob, tree_config{});

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::none);
        ASTIA_CHECK(info.dtb_size == size);
        ASTIA_CHECK(info.memory_count == 1);
        ASTIA_CHECK(info.memory[0].base == 0x80000000ULL);
        ASTIA_CHECK(info.memory[0].size == 0x10000000ULL);
        ASTIA_CHECK(info.console.base == trusted_console.base);
        ASTIA_CHECK(info.console.size == trusted_console.minimum_size);
        ASTIA_CHECK(info.plic.base == trusted_plic.base);
        ASTIA_CHECK(info.plic.size == trusted_plic.minimum_size);
        ASTIA_CHECK(info.console_path[0] == '/');
    }

    ASTIA_TEST(riscv64_fdt_hostile_plic_base_is_not_trusted) {
        alignas(8) u8 blob[blob_capacity]{};

        tree_config config;

        // Point the PLIC at mapped RAM: without a trusted base the stage
        // would program MMIO registers there.
        config.plic_base = 0x80000000ULL;

        (void) build_tree(blob, config);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::bad_plic);
    }

    ASTIA_TEST(riscv64_fdt_short_plic_range_is_rejected) {
        alignas(8) u8 blob[blob_capacity]{};

        tree_config config;

        config.plic_size = trusted_plic.minimum_size / 2;

        (void) build_tree(blob, config);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::bad_plic);
    }

    ASTIA_TEST(riscv64_fdt_larger_plic_range_is_accepted) {
        alignas(8) u8 blob[blob_capacity]{};

        tree_config config;

        config.plic_size = trusted_plic.minimum_size * 2;

        (void) build_tree(blob, config);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::none);
        ASTIA_CHECK(info.plic.size == trusted_plic.minimum_size * 2);
    }

    ASTIA_TEST(riscv64_fdt_missing_plic_is_rejected) {
        alignas(8) u8 blob[blob_capacity]{};

        tree_config config;

        config.include_plic = false;

        (void) build_tree(blob, config);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::no_plic);
    }

    ASTIA_TEST(riscv64_fdt_memory_outside_ram_window_is_rejected) {
        alignas(8) u8 blob[blob_capacity]{};

        tree_config config;

        // Claim the PLIC MMIO window as ordinary memory.
        config.memory_base = trusted_plic.base;
        config.memory_size = trusted_plic.minimum_size;

        (void) build_tree(blob, config);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::bad_memory);
    }

    ASTIA_TEST(riscv64_fdt_hostile_console_base_is_not_trusted) {
        alignas(8) u8 blob[blob_capacity]{};

        tree_config config;

        config.console_base = 0x09000000ULL;

        (void) build_tree(blob, config);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::bad_console);
    }

    void add_root_cells(dtb_builder& builder) {
        builder.property_u32("#address-cells", 2);
        builder.property_u32("#size-cells", 2);
    }

    void add_memory_node(dtb_builder& builder, const char* name, u64 base, u64 size) {
        builder.begin_node(name);
        builder.property_string("device_type", "memory");
        builder.property_cells("reg", 2, 2, base, size);
        builder.end_node();
    }

    void add_serial_node(dtb_builder& builder, const char* name, u64 base, u32 size,
                         const char* status = nullptr) {
        builder.begin_node(name);
        builder.property_string("compatible", "ns16550a");
        builder.property_cells("reg", 2, 2, base, size);

        if (status != nullptr)
            builder.property_string("status", status);

        builder.end_node();
    }

    void add_plic_node(dtb_builder& builder) {
        builder.begin_node("plic@c000000");
        builder.property_string("compatible", "riscv,plic0");
        builder.property_cells("reg", 2, 2, trusted_plic.base, trusted_plic.minimum_size);
        builder.property_u32("#interrupt-cells", 1);
        builder.end_node();
    }

    bool text_is(const char* first, const char* second) {
        while (*first != '\0' && *first == *second) {
            ++first;
            ++second;
        }

        return *first == *second;
    }

    ASTIA_TEST(riscv64_fdt_stdout_path_only_from_chosen) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size);
        // A stdout-path outside /chosen must not steer console selection.
        builder.property_string("stdout-path", "/soc/serial@deadbeef");
        builder.end_node();
        add_plic_node(builder);
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::none);
        ASTIA_CHECK(info.console.base == trusted_console.base);
        ASTIA_CHECK(text_is(info.console_path, "/soc/serial@10000000"));
    }

    ASTIA_TEST(riscv64_fdt_nested_chosen_is_ignored) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size);
        builder.begin_node("chosen");
        builder.property_string("stdout-path", "/soc/serial@deadbeef");
        builder.property_u32("initrd-start", 0x90000000U);
        builder.property_u32("initrd-end", 0x91000000U);
        builder.end_node();
        builder.end_node();
        add_plic_node(builder);
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::none);
        ASTIA_CHECK(info.console.base == trusted_console.base);
        ASTIA_CHECK(info.initrd_start == 0);
        ASTIA_CHECK(info.initrd_end == 0);
    }

    ASTIA_TEST(riscv64_fdt_alias_stdout_path) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size);
        add_plic_node(builder);
        builder.end_node();
        builder.begin_node("aliases");
        builder.property_string("serial0", "/soc/serial@10000000");
        builder.end_node();
        builder.begin_node("chosen");
        builder.property_string("stdout-path", "serial0:115200n8");
        builder.end_node();
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::none);
        ASTIA_CHECK(info.console.base == trusted_console.base);
        ASTIA_CHECK(text_is(info.console_path, "/soc/serial@10000000"));
    }

    ASTIA_TEST(riscv64_fdt_alias_stdout_selects_wrong_uart) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size);
        add_serial_node(builder, "serial@10001000", trusted_console.base + 0x1000,
                        trusted_console.minimum_size);
        add_plic_node(builder);
        builder.end_node();
        builder.begin_node("aliases");
        builder.property_string("serial0", "/soc/serial@10001000");
        builder.end_node();
        builder.begin_node("chosen");
        builder.property_string("stdout-path", "serial0");
        builder.end_node();
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::bad_console);
    }

    ASTIA_TEST(riscv64_fdt_alias_to_unknown_path) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size);
        add_plic_node(builder);
        builder.end_node();
        builder.begin_node("aliases");
        builder.property_string("serial0", "/soc/serial@deadbeef");
        builder.end_node();
        builder.begin_node("chosen");
        builder.property_string("stdout-path", "serial0");
        builder.end_node();
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::bad_console);
    }

    ASTIA_TEST(riscv64_fdt_extra_uart_does_not_fail) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size);
        add_serial_node(builder, "serial@10001000", trusted_console.base + 0x1000,
                        trusted_console.minimum_size);
        add_plic_node(builder);
        builder.end_node();
        builder.begin_node("chosen");
        builder.property_string("stdout-path", "/soc/serial@10000000");
        builder.end_node();
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::none);
        ASTIA_CHECK(info.console.base == trusted_console.base);
    }

    ASTIA_TEST(riscv64_fdt_disabled_uart_is_not_a_console) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size, "disabled");
        add_plic_node(builder);
        builder.end_node();
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::no_console);
    }

    ASTIA_TEST(riscv64_fdt_disabled_extra_uart_does_not_fail) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size);
        add_serial_node(builder, "serial@10001000", trusted_console.base + 0x1000,
                        trusted_console.minimum_size, "disabled");
        add_plic_node(builder);
        builder.end_node();
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::none);
        ASTIA_CHECK(info.console.base == trusted_console.base);
    }

    ASTIA_TEST(riscv64_fdt_memory_must_be_root_child) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_memory_node(builder, "memory@90000000", 0x90000000ULL, 0x1000ULL);
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size);
        add_plic_node(builder);
        builder.end_node();
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::none);
        ASTIA_CHECK(info.memory_count == 1);
        ASTIA_CHECK(info.memory[0].base == 0x80000000ULL);
    }

    ASTIA_TEST(riscv64_fdt_stdout_selects_wrong_uart) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size);
        add_serial_node(builder, "serial@10001000", trusted_console.base + 0x1000,
                        trusted_console.minimum_size);
        add_plic_node(builder);
        builder.end_node();
        builder.begin_node("chosen");
        builder.property_string("stdout-path", "/soc/serial@10001000");
        builder.end_node();
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::bad_console);
    }

    ASTIA_TEST(riscv64_fdt_mismatching_uart_without_match) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10001000", trusted_console.base + 0x1000,
                        trusted_console.minimum_size);
        add_plic_node(builder);
        builder.end_node();
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::bad_console);
    }

    ASTIA_TEST(riscv64_fdt_missing_console) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        add_plic_node(builder);
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::no_console);
    }

    ASTIA_TEST(riscv64_fdt_chosen_initrd) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size);
        add_plic_node(builder);
        builder.end_node();
        builder.begin_node("chosen");
        builder.property_string("stdout-path", "/soc/serial@10000000");
        builder.property_u32("initrd-start", 0x90000000U);
        builder.property_u32("initrd-end", 0x91000000U);
        builder.end_node();
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::none);
        ASTIA_CHECK(info.initrd_start == 0x90000000ULL);
        ASTIA_CHECK(info.initrd_end == 0x91000000ULL);
    }

    ASTIA_TEST(riscv64_fdt_disabled_plic_is_not_a_plic) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        builder.begin_node("");
        add_root_cells(builder);
        add_memory_node(builder, "memory@80000000", 0x80000000ULL, 0x10000000ULL);
        builder.begin_node("soc");
        add_serial_node(builder, "serial@10000000", trusted_console.base,
                        trusted_console.minimum_size);
        builder.begin_node("plic@c000000");
        builder.property_string("compatible", "riscv,plic0");
        builder.property_cells("reg", 2, 2, trusted_plic.base, trusted_plic.minimum_size);
        builder.property_string("status", "disabled");
        builder.end_node();
        builder.end_node();
        builder.end_node();
        builder.end_structure();
        (void) builder.build(blob);

        virt::boot_info info{};

        ASTIA_CHECK(fdt::parse(blob, blob_capacity, trusted_console, trusted_plic,
                               info) == fdt::error::no_plic);
    }
} // namespace
