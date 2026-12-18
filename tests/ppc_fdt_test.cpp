// Host test for the PowerPC ppce500 device-tree handoff parser.
//
// The parser consumes real QEMU blobs in the ppc virtual boot path, but a
// host test can build the same shape here: /soc with its ranges and MPIC,
// /pci with both memory and I/O ranges, an interrupt-map, and the serial
// node.  What is checked is exactly the handoff contract: root-physical
// translation, the IEEE 1275 ranges tuple widths, the MPIC parent cells and
// the INTx table (including that a malformed map installs nothing).

#include <astia/boot/ppc/virt.hpp>
#include <astia/core/endian.hpp>

#include "support/test.hpp"

#define ASTIA_CHECK_EQ(actual, expected) ASTIA_CHECK((actual) == (expected))

namespace astia::boot::ppc::fdt {
    virt::error parse(const u8* blob, u32 window_size, virt::boot_info& info);
}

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

    constexpr u32 mpic_phandle = 0x8003;

    struct ppce500_variant {
        const char* mpic_compatible  = "fsl,mpic";
        u32         bad_intx_parent  = 0;     ///< Nonzero: last entry names it.
        bool        decoy_controller = false; ///< Non-MPIC controller first.
    };

    /// The shape QEMU's ppce500 machine hands to -kernel: root at 2/2 cells,
    /// /soc with a 1/1-cell ranges window, the MPIC (no address cells, two
    /// interrupt cells), the NS16550, and /pci with 3/2 cells, two ranges
    /// (memory and I/O) and an interrupt-map for four slots.
    void build_ppce500(dtb_builder& builder, const ppce500_variant& variant = {}) {
        constexpr u32 root_cells[] = {2, 2};
        constexpr u32 pci_cells[]  = {3, 2};
        constexpr u32 soc_cells[]  = {1, 1};
        constexpr u32 one_cell[]   = {1};

        constexpr u32 memory_reg[] = {0, 0, 0, 0x08000000};

        constexpr u32 soc_ranges[] = {0, 0x0f, 0xe0000000, 0x00100000};

        constexpr u32 pic_reg[] = {0x40000, 0x40000};

        constexpr u32 serial_reg[] = {0x4500, 0x100};

        constexpr u32 pci_reg[] = {0x0f, 0xe0008000, 0x00, 0x1000};

        constexpr u32 pci_ranges[] = {
            // Memory: PCI 0xe0000000 -> CPU 0xc0000000, 512 MiB.
            0x02000000,
            0x00,
            0xe0000000,
            0x0c,
            0x00,
            0x00,
            0x20000000,
            // I/O: PCI 0 -> CPU 0xfe010000, 64 KiB.
            0x01000000,
            0x00,
            0x00000000,
            0x0f,
            0xe1000000,
            0x00,
            0x00010000,
        };

        constexpr u32 pci_intx_mask[] = {0xf800, 0, 0, 7};

        u32 pci_intx_map[] = {
            // slot 0 INTA# -> source 2, level active low
            0x0800,
            0,
            0,
            1,
            mpic_phandle,
            2,
            1,
            // slot 0 INTB# -> source 3
            0x0800,
            0,
            0,
            2,
            mpic_phandle,
            3,
            1,
            // slot 1 INTA# -> source 3
            0x1000,
            0,
            0,
            1,
            mpic_phandle,
            3,
            1,
            // slot 1 INTB# -> source 4, edge rising
            0x1000,
            0,
            0,
            2,
            mpic_phandle,
            4,
            0,
        };

        if (variant.bad_intx_parent != 0)
            pci_intx_map[sizeof(pci_intx_map) / sizeof(u32) - 3] =
                variant.bad_intx_parent;

        builder.begin_node("");
        builder.property_string("model", "QEMU ppce500");
        builder.property_cells("#address-cells", root_cells, 1);
        builder.property_cells("#size-cells", root_cells + 1, 1);

        builder.begin_node("memory");
        builder.property_string("device_type", "memory");
        builder.property_cells("reg", memory_reg, 4);
        builder.end_node();

        builder.begin_node("soc@fe0000000");
        builder.property_string("device_type", "soc");
        builder.property_string("compatible", "fsl,mpc8544-immr");
        builder.property_cells("#address-cells", soc_cells, 1);
        builder.property_cells("#size-cells", soc_cells + 1, 1);
        builder.property_cells("ranges", soc_ranges, 4);

        builder.begin_node("serial@4500");
        builder.property_string("device_type", "serial");
        builder.property_string("compatible", "ns16550");
        builder.property_u32("clock-frequency", 0x17d78400);
        builder.property_cells("reg", serial_reg, 2);
        builder.end_node();

        if (variant.decoy_controller) {
            constexpr u32 decoy_reg[] = {0x1000, 0x1000};

            // An interrupt controller without the MPIC compatible string,
            // placed before the real one: the parser must not assume the
            // first one it meets is the MPIC.
            builder.begin_node("decoy-pic@1000");
            builder.property_string("compatible", "some,other-pic");
            builder.property_empty("interrupt-controller");
            builder.property_u32("#address-cells", 0);
            builder.property_u32("#interrupt-cells", 2);
            builder.property_u32("phandle", 0x8006);
            builder.property_cells("reg", decoy_reg, 2);
            builder.end_node();
        }

        builder.begin_node("pic@40000");
        builder.property_string("device_type", "open-pic");
        builder.property_string("compatible", variant.mpic_compatible);
        builder.property_empty("interrupt-controller");
        builder.property_u32("#address-cells", 0);
        builder.property_u32("#interrupt-cells", 2);
        builder.property_u32("phandle", mpic_phandle);
        builder.property_cells("reg", pic_reg, 2);
        builder.end_node();

        builder.end_node();

        builder.begin_node("pci@fe0008000");
        builder.property_string("device_type", "pci");
        builder.property_string("compatible", "fsl,mpc8540-pci");
        builder.property_cells("#address-cells", pci_cells, 1);
        builder.property_cells("#size-cells", pci_cells + 1, 1);
        builder.property_cells("#interrupt-cells", one_cell, 1);
        builder.property_cells("reg", pci_reg, 4);
        builder.property_cells("ranges", pci_ranges,
                               sizeof(pci_ranges) / sizeof(pci_ranges[0]));
        builder.property_cells("interrupt-map-mask", pci_intx_mask, 4);
        builder.property_cells("interrupt-map", pci_intx_map,
                               sizeof(pci_intx_map) / sizeof(pci_intx_map[0]));
        builder.end_node();

        builder.begin_node("chosen");
        builder.property_string("stdout-path", "/soc@fe0000000/serial@4500");
        builder.end_node();

        builder.end_node();
        builder.end_structure();
    }

    ASTIA_TEST(ppc_fdt_parses_ppce500) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        build_ppce500(builder);

        const u32 size = builder.build(blob);

        boot::ppc::virt::boot_info info{};

        ASTIA_CHECK(boot::ppc::fdt::parse(blob, size, info) ==
                    boot::ppc::virt::error::none);

        ASTIA_CHECK_EQ(info.model[0], 'Q');
        ASTIA_CHECK_EQ(info.memory_count, 1u);
        ASTIA_CHECK_EQ(info.memory[0].base, 0x0ull);
        ASTIA_CHECK_EQ(info.memory[0].size, 0x08000000ull);
        ASTIA_CHECK_EQ(info.ccsr.base, 0xfe0000000ull);
        ASTIA_CHECK_EQ(info.ccsr.size, 0x00100000ull);
        ASTIA_CHECK_EQ(info.uart.base, 0xfe0004500ull);
        ASTIA_CHECK_EQ(info.uart.size, 0x100ull);
        ASTIA_CHECK_EQ(info.uart_clock_hz, 0x17d78400u);
        ASTIA_CHECK_EQ(info.timebase_hz, 0u);

        ASTIA_CHECK_EQ(info.pci.present, true);
        ASTIA_CHECK_EQ(info.pci.reg.base, 0xfe0008000ull);
        ASTIA_CHECK_EQ(info.pci.reg.size, 0x1000ull);
        ASTIA_CHECK_EQ(info.pci.mpic.base, 0xfe0040000ull);
        ASTIA_CHECK_EQ(info.pci.mpic.size, 0x40000ull);
        ASTIA_CHECK_EQ(info.pci.mpic_address_cells, 0u);
        ASTIA_CHECK_EQ(info.pci.mpic_interrupt_cells, 2u);

        // The size field of a ranges tuple belongs to the child address
        // space (#size-cells of /pci = 2 here), so both entries decode.
        ASTIA_CHECK_EQ(info.pci.range_count, 2u);
        ASTIA_CHECK_EQ(info.pci.ranges[0].space, 0x02000000u);
        ASTIA_CHECK_EQ(info.pci.ranges[0].child, 0xe0000000ull);
        ASTIA_CHECK_EQ(info.pci.ranges[0].parent, 0xc00000000ull);
        ASTIA_CHECK_EQ(info.pci.ranges[0].size, 0x20000000ull);
        ASTIA_CHECK_EQ(info.pci.ranges[1].space, 0x01000000u);
        ASTIA_CHECK_EQ(info.pci.ranges[1].child, 0x0ull);
        ASTIA_CHECK_EQ(info.pci.ranges[1].parent, 0xfe1000000ull);
        ASTIA_CHECK_EQ(info.pci.ranges[1].size, 0x10000ull);

        // Four interrupt-map entries, each 3 + 1 + 1 + 0 + 2 cells.
        ASTIA_CHECK_EQ(info.pci.intx.count, 4u);
        ASTIA_CHECK_EQ(info.pci.intx.address_mask[0], 0xf800u);
        ASTIA_CHECK_EQ(info.pci.intx.address_mask[1], 0u);
        ASTIA_CHECK_EQ(info.pci.intx.address_mask[2], 0u);
        ASTIA_CHECK_EQ(info.pci.intx.pin_mask, 7u);
        ASTIA_CHECK_EQ(info.pci.intx.entries[0].address[0], 0x0800u);
        ASTIA_CHECK_EQ(info.pci.intx.entries[0].pin, 1u);
        ASTIA_CHECK_EQ(info.pci.intx.entries[0].intid, 2u);
        ASTIA_CHECK_EQ(info.pci.intx.entries[0].trigger, 1u);
        ASTIA_CHECK_EQ(info.pci.intx.entries[3].address[0], 0x1000u);
        ASTIA_CHECK_EQ(info.pci.intx.entries[3].pin, 2u);
        ASTIA_CHECK_EQ(info.pci.intx.entries[3].intid, 4u);
        ASTIA_CHECK_EQ(info.pci.intx.entries[3].trigger, 0u);
    }

    ASTIA_TEST(ppc_fdt_ranges_size_uses_child_size_cells) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        constexpr u32 root_cells[] = {2, 2};
        constexpr u32 pci_cells[]  = {3, 1};
        constexpr u32 one_cell[]   = {1};
        constexpr u32 memory_reg[] = {0, 0, 0, 0x08000000};
        constexpr u32 uart_reg[]   = {0x4500, 0x100};
        constexpr u32 pic_reg[]    = {0x40000, 0x40000};
        constexpr u32 pci_reg[]    = {0x0f, 0xe0008000, 0x1000};
        constexpr u32 pci_ranges[] = {0x02000000, 0x00,       0xa0000000,
                                      0x00,       0xa0000000, 0x00100000};

        builder.begin_node("");
        builder.property_cells("#address-cells", root_cells, 1);
        builder.property_cells("#size-cells", root_cells + 1, 1);

        builder.begin_node("memory");
        builder.property_string("device_type", "memory");
        builder.property_cells("reg", memory_reg, 4);
        builder.end_node();

        builder.begin_node("soc");
        builder.property_cells("#address-cells", one_cell, 1);
        builder.property_cells("#size-cells", one_cell, 1);
        builder.property_cells("ranges", memory_reg, 4); // child 0 -> parent 0
        builder.begin_node("serial");
        builder.property_string("compatible", "ns16550");
        builder.property_cells("reg", uart_reg, 2);
        builder.end_node();
        builder.begin_node("pic");
        builder.property_string("compatible", "fsl,mpic");
        builder.property_empty("interrupt-controller");
        builder.property_u32("#address-cells", 0);
        builder.property_u32("#interrupt-cells", 2);
        builder.property_u32("phandle", mpic_phandle);
        builder.property_cells("reg", pic_reg, 2);
        builder.end_node();
        builder.end_node();

        builder.begin_node("pci");
        builder.property_string("device_type", "pci");
        builder.property_cells("#address-cells", pci_cells, 1);
        builder.property_cells("#size-cells", pci_cells + 1, 1);
        builder.property_cells("#interrupt-cells", one_cell, 1);
        builder.property_cells("reg", pci_reg, 3);
        builder.property_cells("ranges", pci_ranges, 6);
        builder.end_node();

        builder.end_node();
        builder.end_structure();

        const u32 size = builder.build(blob);

        boot::ppc::virt::boot_info info{};

        ASTIA_CHECK(boot::ppc::fdt::parse(blob, size, info) ==
                    boot::ppc::virt::error::none);
        ASTIA_CHECK_EQ(info.pci.range_count, 1u);
        ASTIA_CHECK_EQ(info.pci.ranges[0].child, 0xa0000000ull);
        ASTIA_CHECK_EQ(info.pci.ranges[0].parent, 0xa0000000ull);
        ASTIA_CHECK_EQ(info.pci.ranges[0].size, 0x00100000ull);
    }

    ASTIA_TEST(ppc_fdt_skips_non_mpic_controller) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        ppce500_variant variant;

        variant.decoy_controller = true;

        build_ppce500(builder, variant);

        const u32 size = builder.build(blob);

        boot::ppc::virt::boot_info info{};

        ASTIA_CHECK(boot::ppc::fdt::parse(blob, size, info) ==
                    boot::ppc::virt::error::none);

        // The decoy is at 0xfe001000; the real MPIC at 0xfe004000.
        ASTIA_CHECK_EQ(info.pci.mpic.base, 0xfe0040000ull);
    }

    ASTIA_TEST(ppc_fdt_memory_range_accepts_prefetchable) {
        boot::ppc::virt::pci_host host{};

        host.range_count = 2;
        host.ranges[0]   = {0x01000000, 0, 0xfe010000, 0x10000};
        host.ranges[1]   = {0x42000000, 0xe0000000, 0xc0000000, 0x10000000};

        const boot::ppc::virt::pci_range* range = boot::ppc::virt::memory_range(host);

        ASTIA_CHECK(range == &host.ranges[1]);
        ASTIA_CHECK_EQ(range->space, 0x42000000u);
    }

    ASTIA_TEST(ppc_fdt_requires_mpic_compatible) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        ppce500_variant variant;

        variant.mpic_compatible = "some,other-pic";

        build_ppce500(builder, variant);

        const u32 size = builder.build(blob);

        boot::ppc::virt::boot_info info{};

        // The /pci node has an interrupt-map but no MPIC was recognized, so
        // the handoff is rejected instead of assuming the first controller.
        ASTIA_CHECK(boot::ppc::fdt::parse(blob, size, info) ==
                    boot::ppc::virt::error::bad_pci);
        ASTIA_CHECK_EQ(info.pci.mpic.size, 0ull);
    }

    ASTIA_TEST(ppc_fdt_installs_no_partial_intx_table) {
        alignas(8) u8 blob[blob_capacity]{};
        dtb_builder   builder;

        ppce500_variant variant;

        variant.bad_intx_parent = 0x9999;

        build_ppce500(builder, variant);

        const u32 size = builder.build(blob);

        boot::ppc::virt::boot_info info{};

        ASTIA_CHECK(boot::ppc::fdt::parse(blob, size, info) ==
                    boot::ppc::virt::error::bad_pci);
        // Three entries parsed before the bad one; none may be published.
        ASTIA_CHECK_EQ(info.pci.intx.count, 0u);
    }
} // namespace
