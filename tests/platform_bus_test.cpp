#include <astia/di/context.hpp>
#include <astia/hw/platform.hpp>

#include "support/task_host.hpp"
#include "support/test.hpp"

namespace {
    using namespace astia;

    constexpr u32 header_size       = 40;
    constexpr u32 reservation_bytes = 16;
    constexpr u32 fdt_magic         = 0xd00dfeedU;
    constexpr usz blob_capacity     = 16384;
    constexpr usz strings_capacity  = 1024;

    void store_be32(u8* destination, u32 value) {
        destination[0] = static_cast<u8>(value >> 24);
        destination[1] = static_cast<u8>(value >> 16);
        destination[2] = static_cast<u8>(value >> 8);
        destination[3] = static_cast<u8>(value);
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

        void end_structure() {
            token(0x00000009);
        }

        void property_u32(const char* name, u32 value) {
            u8 bytes[4]{};

            store_be32(bytes, value);
            property(name, bytes, sizeof(bytes));
        }

        void property_cells(const char* name, const u32* values, u32 count) {
            u8 bytes[16]{};

            for (u32 index = 0; index < count && index < 4; ++index) {
                store_be32(bytes + index * 4, values[index]);
            }

            property(name, bytes, count * 4);
        }

        void property_text(const char* name, const char* text) {
            u32 length = 0;

            while (text[length] != '\0') {
                ++length;
            }

            property(name, reinterpret_cast<const u8*>(text), length + 1);
        }

        void property_empty(const char* name) {
            property(name, nullptr, 0);
        }

        void property_reg(u32 address, u32 size) {
            const u32 values[] = {address, size};

            property_cells("reg", values, 2);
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
        char strings_[strings_capacity]{};
        u32  strings_length_ = 0;
    };

    /// The interrupt controller every synthetic tree declares: phandle 1,
    /// one cell per interrupt (the A10 INTC shape).
    void add_intc(dtb_builder& builder) {
        builder.begin_node("interrupt-controller@1c20400");
        // The string the real A10 device tree uses.
        builder.property_text("compatible", "allwinner,sun4i-a10-ic");
        builder.property_empty("interrupt-controller");
        builder.property_u32("#interrupt-cells", 1);
        builder.property_u32("phandle", 1);
        builder.end_node();
    }

    void add_ehci(dtb_builder& builder, const char* name, u32 base, u32 irq) {
        const u32 interrupts[] = {irq};

        builder.begin_node(name);
        builder.property_text("compatible", "allwinner,sun4i-a10-ehci");
        builder.property_reg(base, 0x1000);
        builder.property_cells("interrupts", interrupts, 1);
        builder.end_node();
    }

    bool run_enumerate(const u8* blob, u32 window, u32& count) {
        return astia_test::run_task(astia::hw::platform_enumerate(blob, window), count);
    }

    bool text_equals(const char* first, const char* second) {
        while (*first != '\0' && *first == *second) {
            ++first;
            ++second;
        }

        return *first == *second;
    }
} // namespace

ASTIA_TEST(platform_enumerates_fdt_devices) {
    alignas(8) u8 blob[blob_capacity]{};
    dtb_builder   builder;

    builder.begin_node("");
    builder.property_u32("#address-cells", 1);
    builder.property_u32("#size-cells", 1);
    builder.property_u32("interrupt-parent", 1);

    builder.begin_node("soc");
    add_intc(builder);
    add_ehci(builder, "usb@1c14000", 0x01c14000, 39);
    add_ehci(builder, "usb@1c1c000", 0x01c1c000, 40);

    // Disabled nodes are not published.
    builder.begin_node("usb@1c1c400");
    builder.property_text("compatible", "allwinner,sun4i-a10-ehci");
    builder.property_reg(0x01c1c400, 0x400);
    builder.property_text("status", "disabled");
    builder.end_node();

    // A compatible outside the platform whitelist stays invisible.
    builder.begin_node("uart@1c28000");
    builder.property_text("compatible", "snps,dw-apb-uart");
    builder.property_reg(0x01c28000, 0x400);
    builder.end_node();

    builder.end_node(); // soc
    builder.end_node(); // root
    builder.end_structure();

    (void) builder.build(blob);

    u32 count = 0;

    ASTIA_CHECK(run_enumerate(blob, blob_capacity, count));
    ASTIA_CHECK(count == 2);
    ASTIA_CHECK(astia::di::current().resolve<astia::hw::platform_registry>()->count() ==
                2);
    ASTIA_CHECK(astia::di::current()
                    .resolve<astia::hw::bus_topology>()
                    ->platform_bus()
                    .child_count() == 2);
    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::bus_topology>()->platform_bus().kind() ==
        astia::hw::bus_kind::platform);

    const astia::hw::platform_device_info* first =
        astia::di::current().resolve<astia::hw::platform_registry>()->at_info(0);

    ASTIA_CHECK(first != nullptr);
    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::bus_topology>()->platform_bus().child(
            0) == first);
    ASTIA_CHECK(first->parent() ==
                &astia::di::current().resolve<astia::hw::bus_topology>()->platform_bus());
    ASTIA_CHECK(first->bus() == astia::hw::bus_kind::platform);
    ASTIA_CHECK(first->compatible_is("allwinner,sun4i-a10-ehci"));
    ASTIA_CHECK(astia::hw::platform_device_info::get(*first) == first);

    ASTIA_CHECK(astia::di::current().resolve<astia::hw::platform_registry>()->at_info(
                    1) != nullptr);
    ASTIA_CHECK(
        astia::hw::platform_device_info::get(
            *astia::di::current().resolve<astia::hw::platform_registry>()->at_info(1)) !=
        first);

    // Path and node name come from the tree, reg from the inherited cells.
    ASTIA_CHECK(text_equals(first->path(), "/soc/usb@1c14000"));
    ASTIA_CHECK(text_equals(first->name(), "usb@1c14000"));
    ASTIA_CHECK(first->range_count() == 1);
    ASTIA_CHECK(first->range(0).base == 0x01c14000);
    ASTIA_CHECK(first->range(0).size == 0x1000);
    ASTIA_CHECK(first->has_interrupt());
    ASTIA_CHECK(first->interrupt() == 39);
    ASTIA_CHECK(first->range(1).base == 0);

    const astia::hw::platform_device_info* second =
        astia::di::current().resolve<astia::hw::platform_registry>()->at_info(1);

    ASTIA_CHECK(second->range(0).base == 0x01c1c000);
    ASTIA_CHECK(second->interrupt() == 40);
}

ASTIA_TEST(platform_assumes_intc_without_interrupt_parent) {
    alignas(8) u8 blob[blob_capacity]{};
    dtb_builder   builder;

    builder.begin_node("");
    builder.property_u32("#address-cells", 1);
    builder.property_u32("#size-cells", 1);
    add_intc(builder);
    add_ehci(builder, "usb@1c14000", 0x01c14000, 42);
    builder.end_node();
    builder.end_structure();

    (void) builder.build(blob);

    u32 count = 0;

    ASTIA_CHECK(run_enumerate(blob, blob_capacity, count));
    ASTIA_CHECK(count == 1);

    const astia::hw::platform_device_info* device =
        astia::di::current().resolve<astia::hw::platform_registry>()->at_info(0);

    ASTIA_CHECK(device != nullptr);
    ASTIA_CHECK(device->has_interrupt());
    ASTIA_CHECK(device->interrupt() == 42);
}

ASTIA_TEST(platform_ignores_foreign_interrupt_parent) {
    alignas(8) u8 blob[blob_capacity]{};
    dtb_builder   builder;

    builder.begin_node("");
    builder.property_u32("#address-cells", 1);
    builder.property_u32("#size-cells", 1);
    add_intc(builder);

    // phandle 2 is not an interrupt controller: the device is still published
    // with its reg, but the line is not decoded from an unknown cell layout.
    builder.begin_node("usb@1c14000");
    builder.property_text("compatible", "allwinner,sun4i-a10-ehci");
    builder.property_reg(0x01c14000, 0x1000);
    builder.property_u32("interrupt-parent", 2);

    const u32 interrupts[] = {39};

    builder.property_cells("interrupts", interrupts, 1);
    builder.end_node();

    builder.end_node();
    builder.end_structure();

    (void) builder.build(blob);

    u32 count = 0;

    ASTIA_CHECK(run_enumerate(blob, blob_capacity, count));
    ASTIA_CHECK(count == 1);

    const astia::hw::platform_device_info* device =
        astia::di::current().resolve<astia::hw::platform_registry>()->at_info(0);

    ASTIA_CHECK(device != nullptr);
    ASTIA_CHECK(!device->has_interrupt());
    ASTIA_CHECK(device->range(0).base == 0x01c14000);
}

ASTIA_TEST(platform_null_fdt_clears_devices) {
    alignas(8) u8 blob[blob_capacity]{};
    dtb_builder   builder;

    builder.begin_node("");
    builder.property_u32("#address-cells", 1);
    builder.property_u32("#size-cells", 1);
    add_intc(builder);
    add_ehci(builder, "usb@1c14000", 0x01c14000, 39);
    builder.end_node();
    builder.end_structure();

    (void) builder.build(blob);

    u32 count = 0;

    ASTIA_CHECK(run_enumerate(blob, blob_capacity, count));
    ASTIA_CHECK(count == 1);
    ASTIA_CHECK(astia::di::current()
                    .resolve<astia::hw::bus_topology>()
                    ->platform_bus()
                    .child_count() == 1);

    ASTIA_CHECK(run_enumerate(nullptr, 0, count));
    ASTIA_CHECK(count == 0);
    ASTIA_CHECK(astia::di::current().resolve<astia::hw::platform_registry>()->count() ==
                0);
    ASTIA_CHECK(astia::di::current()
                    .resolve<astia::hw::bus_topology>()
                    ->platform_bus()
                    .child_count() == 0);
}
