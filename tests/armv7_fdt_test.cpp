// Host test for the ARMv7 `virt` device-tree handoff parser.
//
// The parser runs on real QEMU blobs at boot, but the console interrupt
// rules are pure tree interpretation and can be pinned here with a crafted
// DTB: the PL011 only becomes routable when its effective interrupt-parent
// is the GIC's phandle and its specifier is a shared SPI (type 0).  A PPI
// (type 1) would collide with the timer's PPI 30, and a foreign or missing
// parent leaves the console write-only.

#include <astia/boot/armv7/fdt.hpp>
#include <astia/boot/armv7/virt.hpp>
#include <astia/core/endian.hpp>

#include "board.hpp"
#include "support/test.hpp"

#define ASTIA_CHECK_EQ(actual, expected) ASTIA_CHECK((actual) == (expected))

namespace {
    using namespace astia;

    constexpr u32 header_size       = 40;
    constexpr u32 reservation_bytes = 16;
    constexpr u32 fdt_magic         = 0xd00dfeedU;
    constexpr usz blob_capacity     = 16384;
    constexpr usz strings_capacity  = 1024;

    constexpr u32 gic_phandle     = 1;
    constexpr u32 foreign_phandle = 2;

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
            property_header(name, 4);
            put32(value);
        }

        void property_empty(const char* name) {
            property_header(name, 0);
        }

        void property_string(const char* name, const char* value) {
            u32 length = 0;

            while (value[length] != '\0') {
                ++length;
            }

            property_header(name, length + 1);

            for (u32 index = 0; index <= length; ++index) {
                structure_[structure_length_++] = static_cast<u8>(value[index]);
            }

            pad_structure();
        }

        void property_cells(const char* name, const u32* values, u32 count) {
            property_header(name, count * sizeof(u32));

            for (u32 index = 0; index < count; ++index) {
                put32(values[index]);
            }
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
        void property_header(const char* name, u32 length) {
            token(0x00000003);
            put32(length);
            put32(name_offset(name));
        }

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
                strings_[strings_length_++] = *name++;
            }

            strings_[strings_length_++] = '\0';

            return offset;
        }

        u8   structure_[8192]{};
        u32  structure_length_ = 0;
        char strings_[strings_capacity]{};
        u32  strings_length_ = 0;
    };

    struct virt_variant {
        bool root_has_interrupt_parent    = false;
        u32  root_interrupt_parent        = gic_phandle;
        bool console_has_interrupt_parent = false;
        u32  console_interrupt_parent     = gic_phandle;
        u32  interrupt_type               = 0;
        u32  interrupt_number             = 1;
    };

    /// Minimal QEMU-virt shape: root 1/1 cells, RAM, the GICv2 with three
    /// interrupt cells, the PL011 at its fixed address and /chosen naming it.
    void build_virt(dtb_builder& builder, const virt_variant& variant = {}) {
        constexpr u32 root_cells[]  = {1, 1};
        constexpr u32 gic_cells[]   = {0};
        constexpr u32 three_cells[] = {3};
        constexpr u32 memory_reg[]  = {0x40000000, 0x40000000};
        constexpr u32 gic_reg[]     = {0x08000000, 0x10000, 0x08010000, 0x2000};
        constexpr u32 uart_reg[]    = {0x09000000, 0x1000};

        const u32 interrupts[] = {variant.interrupt_type, variant.interrupt_number, 4};

        builder.begin_node("");
        builder.property_cells("#address-cells", root_cells, 1);
        builder.property_cells("#size-cells", root_cells + 1, 1);

        if (variant.root_has_interrupt_parent)
            builder.property_u32("interrupt-parent", variant.root_interrupt_parent);

        builder.begin_node("memory@40000000");
        builder.property_string("device_type", "memory");
        builder.property_cells("reg", memory_reg, 2);
        builder.end_node();

        builder.begin_node("interrupt-controller@8000000");
        builder.property_string("compatible", "arm,cortex-a15-gic");
        builder.property_empty("interrupt-controller");
        builder.property_cells("#address-cells", gic_cells, 1);
        builder.property_cells("#interrupt-cells", three_cells, 1);
        builder.property_u32("phandle", gic_phandle);
        builder.property_cells("reg", gic_reg, 4);
        builder.end_node();

        builder.begin_node("serial@9000000");
        builder.property_string("compatible", "arm,pl011");
        builder.property_cells("reg", uart_reg, 2);
        builder.property_cells("interrupts", interrupts, 3);

        if (variant.console_has_interrupt_parent)
            builder.property_u32("interrupt-parent", variant.console_interrupt_parent);

        builder.end_node();

        builder.begin_node("chosen");
        builder.property_string("stdout-path", "/serial@9000000");
        builder.end_node();

        builder.end_node();
        builder.end_structure();
    }

    boot::armv7::virt::boot_info parse_variant(const virt_variant& variant) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        build_virt(builder, variant);

        const u32 size = builder.build(blob);

        boot::armv7::virt::boot_info info{};

        const boot::armv7::fdt::error result =
            boot::armv7::fdt::parse(blob, size,
                                    boot::armv7::fdt::console_policy{
                                        plat::armv7_virt::pl011_base,
                                        static_cast<u32>(plat::armv7_virt::pl011_size)},
                                    info);

        ASTIA_CHECK(result == boot::armv7::fdt::error::none);

        return info;
    }
} // namespace

ASTIA_TEST(armv7_fdt_console_spi_resolves_from_inherited_gic_parent) {
    virt_variant variant;

    variant.root_has_interrupt_parent = true;
    variant.interrupt_type            = 0;
    variant.interrupt_number          = 1;

    const boot::armv7::virt::boot_info info = parse_variant(variant);

    ASTIA_CHECK_EQ(info.console.base, 0x09000000ull);
    ASTIA_CHECK_EQ(info.console_irq, 33u);
}

ASTIA_TEST(armv7_fdt_console_own_interrupt_parent_overrides_the_inherited_one) {
    virt_variant variant;

    // Root names a foreign controller, the console itself names the GIC:
    // the nearest interrupt-parent wins.
    variant.root_has_interrupt_parent    = true;
    variant.root_interrupt_parent        = foreign_phandle;
    variant.console_has_interrupt_parent = true;
    variant.console_interrupt_parent     = gic_phandle;

    ASTIA_CHECK_EQ(parse_variant(variant).console_irq, 33u);
}

ASTIA_TEST(armv7_fdt_console_foreign_interrupt_parent_stays_write_only) {
    virt_variant variant;

    variant.root_has_interrupt_parent = true;
    variant.root_interrupt_parent     = foreign_phandle;

    ASTIA_CHECK_EQ(parse_variant(variant).console_irq, 0u);
}

ASTIA_TEST(armv7_fdt_console_without_interrupt_parent_stays_write_only) {
    ASTIA_CHECK_EQ(parse_variant(virt_variant{}).console_irq, 0u);
}

ASTIA_TEST(armv7_fdt_console_ppi_is_not_routable) {
    virt_variant variant;

    variant.root_has_interrupt_parent = true;
    // Type 1 is a PPI; number 14 would be INTID 30, the timer's line.
    variant.interrupt_type   = 1;
    variant.interrupt_number = 14;

    ASTIA_CHECK_EQ(parse_variant(variant).console_irq, 0u);
}

ASTIA_TEST(armv7_fdt_console_spi_zero_is_intid_32) {
    virt_variant variant;

    variant.root_has_interrupt_parent = true;
    variant.interrupt_type            = 0;
    variant.interrupt_number          = 0;

    ASTIA_CHECK_EQ(parse_variant(variant).console_irq, 32u);
}
