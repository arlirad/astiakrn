#include <astia/acpi.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/mm/memory_map.hpp>
#include <astia/shutdown.hpp>

#include "acpi/aml.hpp"
#include "acpi/limits.hpp"
#include "acpi/madt.hpp"
#include "acpi/mcfg.hpp"
#include "acpi/power.hpp"
#include "acpi/prt.hpp"
#include "acpi/reader.hpp"
#include "acpi/resources.hpp"
#include "acpi/tables.hpp"
#include "test.hpp"

#include <cstdlib>

namespace astia::log::detail {
    void emit(level, const char*, astia::u32) {}

    void prefix(record_builder&, level, const char*, astia::u32) {}
} // namespace astia::log::detail

namespace {
    using astia::operator""_kib;

    void* host_allocate(void*, astia::usz bytes) {
        return std::malloc(bytes);
    }

    void host_release(void*, void* pointer) {
        std::free(pointer);
    }

    const astia::acpi::detail::table_allocator host_allocator{
        nullptr,
        host_allocate,
        host_release,
    };

    using astia::u16;
    using astia::u32;
    using astia::u64;
    using astia::u8;
    using astia::usz;

    constexpr u64 image_base     = 0x100000;
    constexpr usz image_size     = 64_kib;
    constexpr u64 direct_map_cap = 1ull << 39;
    constexpr usz rsdp_offset    = 0x000;
    constexpr usz root_offset    = 0x040;
    constexpr usz fadt_offset    = 0x100;
    constexpr usz dsdt_offset    = 0x200;
    constexpr usz madt_offset    = 0x800;

    struct image {
        u8  bytes[image_size]{};
        usz used = 0;
    };

    void store_u32(u8* bytes, u32 value) {
        for (usz i = 0; i < 4; ++i) {
            bytes[i] = static_cast<u8>(value >> (i * 8));
        }
    }

    void store_u16(u8* bytes, u16 value) {
        bytes[0] = static_cast<u8>(value);
        bytes[1] = static_cast<u8>(value >> 8);
    }

    void store_u64(u8* bytes, u64 value) {
        for (usz i = 0; i < 8; ++i) {
            bytes[i] = static_cast<u8>(value >> (i * 8));
        }
    }

    void store_word_bus_descriptor(u8* bytes, u8 general_flags, u8 type_flags,
                                   u16 granularity, u16 minimum, u16 maximum, u16 length,
                                   u8 resource_type = 2) {
        bytes[0] = 0x88;
        bytes[1] = 0x0d;
        bytes[2] = 0x00;
        bytes[3] = resource_type;
        bytes[4] = general_flags;
        bytes[5] = type_flags;

        store_u16(bytes + 6, granularity);
        store_u16(bytes + 8, minimum);
        store_u16(bytes + 10, maximum);
        store_u16(bytes + 12, 0);
        store_u16(bytes + 14, length);
    }

    struct aml_blob {
        u8  bytes[512]{};
        usz length = 0;
    };

    void aml_put(aml_blob& blob, u8 value) {
        blob.bytes[blob.length++] = value;
    }

    void aml_put(aml_blob& blob, const u8* data, usz length) {
        for (usz i = 0; i < length; ++i) {
            aml_put(blob, data[i]);
        }
    }

    void aml_put_name(aml_blob& blob, const char (&name)[5]) {
        for (usz i = 0; i < 4; ++i) {
            aml_put(blob, static_cast<u8>(name[i]));
        }
    }

    void aml_put_pkg_length(aml_blob& blob, usz body_length) {
        usz size = 1;

        while (size < 4) {
            const usz limit = size == 1   ? 0x3F
                              : size == 2 ? 0x0FFF
                              : size == 3 ? 0xFFFFF
                                          : 0xFFFFFFF;

            if (body_length + size <= limit)
                break;

            ++size;
        }

        const usz total = body_length + size;
        const usz mask  = size == 1 ? 0x3F : 0x0F;

        aml_put(blob, static_cast<u8>(((size - 1) << 6) | (total & mask)));

        usz remaining = total >> (size == 1 ? 6 : 4);

        for (usz i = 1; i < size; ++i) {
            aml_put(blob, static_cast<u8>(remaining));

            remaining >>= 8;
        }
    }

    void aml_append(aml_blob& out, const aml_blob& body) {
        aml_put(out, body.bytes, body.length);
    }

    aml_blob aml_buffer(const u8* data, usz length) {
        aml_blob out{};

        aml_put(out, 0x11);
        aml_put_pkg_length(out, 2 + length);
        aml_put(out, 0x0A);
        aml_put(out, static_cast<u8>(length));
        aml_put(out, data, length);

        return out;
    }

    aml_blob aml_zero() {
        aml_blob out{};

        aml_put(out, 0x00);

        return out;
    }

    aml_blob aml_return_zero() {
        aml_blob out{};

        aml_put(out, 0xA4);
        aml_put(out, 0x00);

        return out;
    }

    aml_blob aml_integer(u32 value) {
        aml_blob out{};

        aml_put(out, 0x0C);

        for (usz i = 0; i < 4; ++i) {
            aml_put(out, static_cast<u8>(value >> (i * 8)));
        }

        return out;
    }

    aml_blob aml_package(const aml_blob& elements, u8 count) {
        aml_blob body{};

        aml_put(body, count);
        aml_append(body, elements);

        aml_blob out{};

        aml_put(out, 0x12);
        aml_put_pkg_length(out, body.length);
        aml_append(out, body);

        return out;
    }

    aml_blob aml_name(const char (&name)[5], const aml_blob& object) {
        aml_blob out{};

        aml_put(out, 0x08);
        aml_put_name(out, name);
        aml_append(out, object);

        return out;
    }

    aml_blob aml_method(const char (&name)[5], u8 arguments, const aml_blob& body) {
        aml_blob payload{};

        aml_put_name(payload, name);
        aml_put(payload, arguments);
        aml_append(payload, body);

        aml_blob out{};

        aml_put(out, 0x14);
        aml_put_pkg_length(out, payload.length);
        aml_append(out, payload);

        return out;
    }

    aml_blob aml_device(const char (&name)[5], const aml_blob& body) {
        aml_blob payload{};

        aml_put_name(payload, name);
        aml_append(payload, body);

        aml_blob out{};

        aml_put(out, 0x5B);
        aml_put(out, 0x82);
        aml_put_pkg_length(out, payload.length);
        aml_append(out, payload);

        return out;
    }

    aml_blob aml_scope(const char (&name)[5], const aml_blob& body) {
        aml_blob payload{};

        aml_put_name(payload, name);
        aml_append(payload, body);

        aml_blob out{};

        aml_put(out, 0x10);
        aml_put_pkg_length(out, payload.length);
        aml_append(out, payload);

        return out;
    }

    aml_blob make_prt_link_fixture(bool without_crs) {
        const u8 root_crs[] = {
            0x88, 0x0D, 0x00, 0x02, 0x0C, 0x00, 0x00, 0x00, 0x00,
            0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x01, 0x79, 0x00,
        };
        const u8 valid_crs[] = {
            0x89, 0x06, 0x00, 0x09, 0x01, 0x00, 0x00, 0x00, 0x00, 0x79, 0x00,
        };
        const u8 crs_missing[] = {
            0x89, 0x06, 0x00, 0x09, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        };
        const u8 valid_prs[]   = {0x23, 0x20, 0x0C, 0x18, 0x79, 0x00};
        const u8 prs_missing[] = {0x23, 0x20, 0x0C, 0x18, 0x00};

        aml_blob prt_entry{};

        aml_append(prt_entry, aml_integer(0x0002FFFF));
        aml_append(prt_entry, aml_zero());
        aml_put(prt_entry, reinterpret_cast<const u8*>("LNKA"), 4);
        aml_append(prt_entry, aml_zero());

        aml_blob prt_elements{};

        aml_append(prt_elements, aml_package(prt_entry, 4));

        aml_blob pci_body{};

        aml_append(pci_body, aml_name("_HID", aml_integer(0x080AD041)));
        aml_append(pci_body, aml_name("_CRS", aml_buffer(root_crs, sizeof(root_crs))));
        aml_append(pci_body, aml_name("_PRT", aml_package(prt_elements, 1)));

        const u8* crs = without_crs ? crs_missing : valid_crs;

        const usz crs_length = without_crs ? sizeof(crs_missing) : sizeof(valid_crs);

        const u8* prs = without_crs ? valid_prs : prs_missing;

        const usz prs_length = without_crs ? sizeof(valid_prs) : sizeof(prs_missing);

        aml_blob link_body{};

        aml_append(link_body, aml_name("_CRS", aml_buffer(crs, crs_length)));
        aml_append(link_body, aml_name("_PRS", aml_buffer(prs, prs_length)));
        aml_append(link_body, aml_method("_SRS", 1, aml_return_zero()));

        aml_blob scope_body{};

        aml_append(scope_body, aml_device("PCI0", pci_body));
        aml_append(scope_body, aml_device("LNKA", link_body));

        return aml_scope("_SB_", scope_body);
    }

    u8 sum(const u8* bytes, usz length) {
        u8 value = 0;

        for (usz i = 0; i < length; ++i) {
            value = static_cast<u8>(value + bytes[i]);
        }

        return value;
    }

    void checksum_table(u8* table, usz length) {
        table[9] = 0;
        table[9] = static_cast<u8>(0x100 - sum(table, length));
    }

    usz add_table(image& target, usz offset, const char (&signature)[5], u8 revision,
                  const u8* body, usz body_length) {
        u8* const table = target.bytes + offset;

        const usz length = 36 + body_length;

        for (usz i = 0; i < 4; ++i) {
            table[i] = static_cast<u8>(signature[i]);
        }

        store_u32(table + 4, static_cast<u32>(length));

        table[8]  = revision;
        table[9]  = 0;
        table[10] = 'A';
        table[11] = 'S';
        table[12] = 'T';
        table[13] = 'I';
        table[14] = 'A';

        for (usz i = 0; i < body_length; ++i) {
            table[36 + i] = body != nullptr ? body[i] : 0;
        }

        checksum_table(table, length);

        if (offset + length > target.used)
            target.used = offset + length;

        return length;
    }

    struct raw_reader {
        const image* target = nullptr;
        u64          base   = 0;
    };

    bool read_image(void* context, u64 address, u8* destination, usz length) {
        const auto* reader = static_cast<const raw_reader*>(context);

        if (reader == nullptr || reader->target == nullptr || address < reader->base)
            return false;

        const u64 offset = address - reader->base;

        if (offset > image_size || length > image_size - offset)
            return false;

        __builtin_memcpy(destination, reader->target->bytes + offset, length);

        return true;
    }

    astia::acpi::detail::memory_reader reader_for(raw_reader& context) {
        return {
            &context,
            read_image,
        };
    }

    void write_rsdp(u8* rsdp, u64 rsdt, u64 xsdt, bool extended) {
        for (usz i = 0; i < 8; ++i) {
            rsdp[i] = static_cast<u8>("RSD PTR "[i]);
        }

        rsdp[8]  = 0;
        rsdp[15] = extended ? 2 : 0;

        store_u32(rsdp + 16, static_cast<u32>(rsdt));

        rsdp[8] = static_cast<u8>(0x100 - sum(rsdp, 20));

        if (extended) {
            store_u32(rsdp + 20, 36);
            store_u64(rsdp + 24, xsdt);

            rsdp[32] = 0;
            rsdp[32] = static_cast<u8>(0x100 - sum(rsdp, 36));
        }
    }

    struct table_image {
        image                            data{};
        astia::acpi::detail::table_set   tables{};
        astia::acpi::detail::interpreter interpreter{};
    };

    void build_standard_tables(table_image& target, bool extended_rsdp,
                               bool include_dsdt_in_root, const u8* aml, usz aml_length) {
        const u64 root_address = image_base + root_offset;
        const u64 fadt_address = image_base + fadt_offset;
        const u64 dsdt_address = image_base + dsdt_offset;

        const usz dsdt_length =
            add_table(target.data, dsdt_offset, "DSDT", 2, aml, aml_length);

        u8 fadt_body[80]{};

        store_u32(fadt_body + 4, static_cast<u32>(dsdt_address));
        store_u32(fadt_body + 28, 0x604);

        fadt_body[53] = 2;

        add_table(target.data, fadt_offset, "FACP", 3, fadt_body, sizeof(fadt_body));

        if (include_dsdt_in_root) {
            u8 root_body[8]{};

            store_u32(root_body + 0, static_cast<u32>(fadt_address));
            store_u32(root_body + 4, static_cast<u32>(dsdt_address));

            if (extended_rsdp) {
                const usz length =
                    add_table(target.data, root_offset, "XSDT", 1, nullptr, 0);

                u8* root = target.data.bytes + root_offset;

                store_u64(root + 36, fadt_address);
                store_u64(root + 44, dsdt_address);
                store_u32(root + 4, static_cast<u32>(length + 16));

                target.data.used = root_offset + length + 16;

                checksum_table(root, length + 16);
            }
            else {
                add_table(target.data, root_offset, "RSDT", 1, root_body,
                          sizeof(root_body));
            }
        }
        else {
            if (extended_rsdp)
                add_table(target.data, root_offset, "XSDT", 1, nullptr, 0);
            else
                add_table(target.data, root_offset, "RSDT", 1, nullptr, 0);

            u8* root = target.data.bytes + root_offset;

            const usz length = extended_rsdp ? 44 : 40;

            store_u32(root + 4, static_cast<u32>(length));

            if (extended_rsdp)
                store_u64(root + 36, fadt_address);
            else
                store_u32(root + 36, static_cast<u32>(fadt_address));

            target.data.used = root_offset + length;

            checksum_table(root, length);
        }

        write_rsdp(target.data.bytes + rsdp_offset, root_address,
                   extended_rsdp ? root_address : 0, extended_rsdp);

        (void) dsdt_length;
    }

    raw_reader context_for(const image& source) {
        return {
            &source,
            image_base,
        };
    }

    void build_madt_tables(table_image& target, bool extended, const u8* entries,
                           usz entry_bytes) {
        u8 body[256]{};

        store_u32(body, 0xFEE00000);
        store_u32(body + 4, 1);

        for (usz i = 0; i < entry_bytes; ++i) {
            body[8 + i] = entries != nullptr ? entries[i] : 0;
        }

        add_table(target.data, madt_offset, "APIC", 5, body, 8 + entry_bytes);

        u8 root_body[8]{};

        if (extended) {
            store_u64(root_body, image_base + madt_offset);
            add_table(target.data, root_offset, "XSDT", 1, root_body, 8);
        }
        else {
            store_u32(root_body, static_cast<u32>(image_base + madt_offset));
            add_table(target.data, root_offset, "RSDT", 1, root_body, 4);
        }

        write_rsdp(target.data.bytes + rsdp_offset, image_base + root_offset,
                   extended ? image_base + root_offset : 0, extended);
    }

    constexpr u8 name_s5_package[] = {
        0x08, 0x5F, 0x53, 0x35, 0x5F, 0x12, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00,
    };

    constexpr u8 name_s5_nonzero_package[] = {
        0x08, 0x5F, 0x53, 0x35, 0x5F, 0x12, 0x05, 0x02, 0x0A, 0x05, 0x00,
    };

    constexpr u8 name_s5_invalid[] = {
        0x08, 0x5F, 0x53, 0x35, 0x5F, 0x12, 0x07, 0x04, 0x0A, 0x08, 0x00, 0x00, 0x00,
    };

    constexpr u8 method_s5_package[] = {
        0x14, 0x0E, 0x5F, 0x53, 0x35, 0x5F, 0x00, 0xA4,
        0x12, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00,
    };

    constexpr u8 alias_sibling_aml[] = {
        0x08, 0x54, 0x41, 0x52, 0x47, 0x12, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00, 0x08,
        0x53, 0x49, 0x42, 0x4C, 0x12, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00, 0x06, 0x54,
        0x41, 0x52, 0x47, 0x41, 0x4C, 0x49, 0x41, 0x14, 0x11, 0x5F, 0x53, 0x35, 0x5F,
        0x00, 0x70, 0x41, 0x4C, 0x49, 0x41, 0x60, 0xA4, 0x53, 0x49, 0x42, 0x4C,
    };

    constexpr u8 s5_alias_aml[] = {
        0x08, 0x53, 0x35, 0x50, 0x4B, 0x12, 0x06, 0x04, 0x00, 0x00, 0x00,
        0x00, 0x06, 0x53, 0x35, 0x50, 0x4B, 0x5F, 0x53, 0x35, 0x5F,
    };

    constexpr u8 s5_alias_scope_reopen_aml[] = {
        0x10, 0x11, 0x53, 0x43, 0x4F, 0x50, 0x08, 0x53, 0x35, 0x50, 0x4B, 0x12, 0x06,
        0x04, 0x00, 0x00, 0x00, 0x00, 0x10, 0x11, 0x53, 0x43, 0x4F, 0x50, 0x08, 0x53,
        0x49, 0x42, 0x4C, 0x12, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00, 0x06, 0x5C, 0x2E,
        0x53, 0x43, 0x4F, 0x50, 0x53, 0x35, 0x50, 0x4B, 0x5F, 0x53, 0x35, 0x5F,
    };

    constexpr u8 truncated_if_package_aml[] = {
        0x14, 0x08, 0x5F, 0x53, 0x35, 0x5F, 0x00, 0xA0, 0x7F,
    };

    constexpr u8 truncated_aml[] = {0x5B};

    constexpr u8 unsupported_aml[] = {0x5B, 0x2A};

    constexpr u8 prt_aml[] = {
        0x10, 0x40, 0x18, 0x5f, 0x53, 0x42, 0x5f, 0x5b, 0x80, 0x50, 0x49, 0x52, 0x51,
        0x01, 0x0a, 0x60, 0x0a, 0x10, 0x5b, 0x81, 0x30, 0x50, 0x49, 0x52, 0x51, 0x01,
        0x50, 0x52, 0x51, 0x41, 0x08, 0x50, 0x52, 0x51, 0x42, 0x08, 0x50, 0x52, 0x51,
        0x43, 0x08, 0x50, 0x52, 0x51, 0x44, 0x08, 0x00, 0x20, 0x50, 0x52, 0x51, 0x45,
        0x08, 0x50, 0x52, 0x51, 0x46, 0x08, 0x50, 0x52, 0x51, 0x47, 0x08, 0x50, 0x52,
        0x51, 0x48, 0x08, 0x14, 0x34, 0x49, 0x51, 0x43, 0x52, 0x09, 0x08, 0x50, 0x52,
        0x52, 0x30, 0x11, 0x0e, 0x0a, 0x0b, 0x89, 0x06, 0x00, 0x09, 0x01, 0x00, 0x00,
        0x00, 0x00, 0x79, 0x00, 0x8a, 0x50, 0x52, 0x52, 0x30, 0x0a, 0x05, 0x50, 0x52,
        0x52, 0x49, 0x70, 0x7b, 0x68, 0x0a, 0x0f, 0x00, 0x50, 0x52, 0x52, 0x49, 0xa4,
        0x50, 0x52, 0x52, 0x30, 0x5b, 0x82, 0x4d, 0x04, 0x4c, 0x4e, 0x4b, 0x41, 0x08,
        0x5f, 0x48, 0x49, 0x44, 0x0c, 0x41, 0xd0, 0x0c, 0x0f, 0x08, 0x5f, 0x55, 0x49,
        0x44, 0x01, 0x08, 0x5f, 0x50, 0x52, 0x53, 0x11, 0x09, 0x0a, 0x06, 0x23, 0x20,
        0x0c, 0x18, 0x79, 0x00, 0x14, 0x0f, 0x5f, 0x43, 0x52, 0x53, 0x08, 0xa4, 0x49,
        0x51, 0x43, 0x52, 0x50, 0x52, 0x51, 0x41, 0x14, 0x17, 0x5f, 0x53, 0x52, 0x53,
        0x09, 0x8a, 0x68, 0x0a, 0x05, 0x50, 0x52, 0x52, 0x49, 0x70, 0x50, 0x52, 0x52,
        0x49, 0x50, 0x52, 0x51, 0x41, 0x5b, 0x82, 0x47, 0x0b, 0x50, 0x43, 0x49, 0x30,
        0x08, 0x5f, 0x48, 0x49, 0x44, 0x0c, 0x41, 0xd0, 0x0a, 0x08, 0x08, 0x5f, 0x41,
        0x44, 0x52, 0x00, 0x08, 0x5f, 0x43, 0x52, 0x53, 0x11, 0x15, 0x0a, 0x12, 0x88,
        0x0d, 0x00, 0x02, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00,
        0x00, 0x01, 0x79, 0x00, 0x08, 0x50, 0x52, 0x54, 0x50, 0x12, 0x44, 0x07, 0x09,
        0x12, 0x0d, 0x04, 0x0c, 0xff, 0xff, 0x02, 0x00, 0x00, 0x4c, 0x4e, 0x4b, 0x41,
        0x00, 0x12, 0x0b, 0x04, 0x0c, 0xff, 0xff, 0x02, 0x00, 0x01, 0x00, 0x0a, 0x0b,
        0x12, 0x0b, 0x04, 0x0c, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x0a, 0x0b, 0x12,
        0x0b, 0x04, 0x0c, 0xff, 0xff, 0x03, 0x00, 0x00, 0x00, 0x0a, 0x10, 0x12, 0x0e,
        0x04, 0x0c, 0xff, 0xff, 0x04, 0x00, 0x0a, 0x02, 0x4c, 0x4e, 0x4b, 0x41, 0x01,
        0x12, 0x0b, 0x04, 0x0c, 0xff, 0xff, 0x05, 0x00, 0x00, 0x00, 0x0a, 0x09, 0x12,
        0x0c, 0x04, 0x0c, 0xff, 0xff, 0xff, 0xff, 0x0a, 0x03, 0x00, 0x0a, 0x08, 0x12,
        0x0a, 0x04, 0x0c, 0xff, 0xff, 0x06, 0x00, 0x00, 0x00, 0x00, 0x12, 0x0b, 0x04,
        0x0c, 0xff, 0xff, 0x07, 0x00, 0x00, 0x00, 0x0a, 0x0c, 0x14, 0x0b, 0x5f, 0x50,
        0x52, 0x54, 0x00, 0xa4, 0x50, 0x52, 0x54, 0x50};

    constexpr u8 prt_string_hid_aml[] = {
        0x10, 0x44, 0x18, 0x5f, 0x53, 0x42, 0x5f, 0x5b, 0x80, 0x50, 0x49, 0x52, 0x51,
        0x01, 0x0a, 0x60, 0x0a, 0x10, 0x5b, 0x81, 0x30, 0x50, 0x49, 0x52, 0x51, 0x01,
        0x50, 0x52, 0x51, 0x41, 0x08, 0x50, 0x52, 0x51, 0x42, 0x08, 0x50, 0x52, 0x51,
        0x43, 0x08, 0x50, 0x52, 0x51, 0x44, 0x08, 0x00, 0x20, 0x50, 0x52, 0x51, 0x45,
        0x08, 0x50, 0x52, 0x51, 0x46, 0x08, 0x50, 0x52, 0x51, 0x47, 0x08, 0x50, 0x52,
        0x51, 0x48, 0x08, 0x14, 0x34, 0x49, 0x51, 0x43, 0x52, 0x09, 0x08, 0x50, 0x52,
        0x52, 0x30, 0x11, 0x0e, 0x0a, 0x0b, 0x89, 0x06, 0x00, 0x09, 0x01, 0x00, 0x00,
        0x00, 0x00, 0x79, 0x00, 0x8a, 0x50, 0x52, 0x52, 0x30, 0x0a, 0x05, 0x50, 0x52,
        0x52, 0x49, 0x70, 0x7b, 0x68, 0x0a, 0x0f, 0x00, 0x50, 0x52, 0x52, 0x49, 0xa4,
        0x50, 0x52, 0x52, 0x30, 0x5b, 0x82, 0x4d, 0x04, 0x4c, 0x4e, 0x4b, 0x41, 0x08,
        0x5f, 0x48, 0x49, 0x44, 0x0c, 0x41, 0xd0, 0x0c, 0x0f, 0x08, 0x5f, 0x55, 0x49,
        0x44, 0x01, 0x08, 0x5f, 0x50, 0x52, 0x53, 0x11, 0x09, 0x0a, 0x06, 0x23, 0x20,
        0x0c, 0x18, 0x79, 0x00, 0x14, 0x0f, 0x5f, 0x43, 0x52, 0x53, 0x08, 0xa4, 0x49,
        0x51, 0x43, 0x52, 0x50, 0x52, 0x51, 0x41, 0x14, 0x17, 0x5f, 0x53, 0x52, 0x53,
        0x09, 0x8a, 0x68, 0x0a, 0x05, 0x50, 0x52, 0x52, 0x49, 0x70, 0x50, 0x52, 0x52,
        0x49, 0x50, 0x52, 0x51, 0x41, 0x5b, 0x82, 0x4b, 0x0b, 0x50, 0x43, 0x49, 0x30,
        0x08, 0x5f, 0x48, 0x49, 0x44, 0x0d, 0x50, 0x4e, 0x50, 0x30, 0x41, 0x30, 0x38,
        0x00, 0x08, 0x5f, 0x41, 0x44, 0x52, 0x00, 0x08, 0x5f, 0x43, 0x52, 0x53, 0x11,
        0x15, 0x0a, 0x12, 0x88, 0x0d, 0x00, 0x02, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xff, 0x00, 0x00, 0x00, 0x00, 0x01, 0x79, 0x00, 0x08, 0x50, 0x52, 0x54, 0x50,
        0x12, 0x44, 0x07, 0x09, 0x12, 0x0d, 0x04, 0x0c, 0xff, 0xff, 0x02, 0x00, 0x00,
        0x4c, 0x4e, 0x4b, 0x41, 0x00, 0x12, 0x0b, 0x04, 0x0c, 0xff, 0xff, 0x02, 0x00,
        0x01, 0x00, 0x0a, 0x0b, 0x12, 0x0b, 0x04, 0x0c, 0x00, 0x00, 0x02, 0x00, 0x00,
        0x00, 0x0a, 0x0b, 0x12, 0x0b, 0x04, 0x0c, 0xff, 0xff, 0x03, 0x00, 0x00, 0x00,
        0x0a, 0x10, 0x12, 0x0e, 0x04, 0x0c, 0xff, 0xff, 0x04, 0x00, 0x0a, 0x02, 0x4c,
        0x4e, 0x4b, 0x41, 0x01, 0x12, 0x0b, 0x04, 0x0c, 0xff, 0xff, 0x05, 0x00, 0x00,
        0x00, 0x0a, 0x09, 0x12, 0x0c, 0x04, 0x0c, 0xff, 0xff, 0xff, 0xff, 0x0a, 0x03,
        0x00, 0x0a, 0x08, 0x12, 0x0a, 0x04, 0x0c, 0xff, 0xff, 0x06, 0x00, 0x00, 0x00,
        0x00, 0x12, 0x0b, 0x04, 0x0c, 0xff, 0xff, 0x07, 0x00, 0x00, 0x00, 0x0a, 0x0c,
        0x14, 0x0b, 0x5f, 0x50, 0x52, 0x54, 0x00, 0xa4, 0x50, 0x52, 0x54, 0x50};

    constexpr u8 prt_malformed_aml[] = {
        0x10, 0x47, 0x04, 0x5f, 0x53, 0x42, 0x5f, 0x5b, 0x82, 0x3f, 0x50, 0x43,
        0x49, 0x30, 0x08, 0x5f, 0x48, 0x49, 0x44, 0x0c, 0x41, 0xd0, 0x0a, 0x08,
        0x08, 0x5f, 0x43, 0x52, 0x53, 0x11, 0x15, 0x0a, 0x12, 0x88, 0x0d, 0x00,
        0x02, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x79, 0x00, 0x08, 0x5f, 0x50, 0x52, 0x54, 0x12, 0x0f, 0x01, 0x12,
        0x0c, 0x04, 0x0c, 0xff, 0xff, 0x02, 0x00, 0x0a, 0x04, 0x00, 0x0a, 0x09};

    constexpr u8 prt_absent_aml[] = {
        0x10, 0x31, 0x5f, 0x53, 0x42, 0x5f, 0x5b, 0x82, 0x2a, 0x50, 0x43, 0x49, 0x30,
        0x08, 0x5f, 0x48, 0x49, 0x44, 0x0c, 0x41, 0xd0, 0x0a, 0x08, 0x08, 0x5f, 0x43,
        0x52, 0x53, 0x11, 0x15, 0x0a, 0x12, 0x88, 0x0d, 0x00, 0x02, 0x0c, 0x00, 0x00,
        0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x01, 0x79, 0x00};

    constexpr u8 prt_persist_aml[] = {
        0x10, 0x4c, 0x09, 0x5f, 0x53, 0x42, 0x5f, 0x08, 0x50, 0x45, 0x52, 0x53, 0x11,
        0x0e, 0x0a, 0x0b, 0x89, 0x06, 0x00, 0x09, 0x01, 0x00, 0x00, 0x00, 0x00, 0x79,
        0x00, 0x5b, 0x82, 0x3d, 0x4c, 0x4e, 0x4b, 0x41, 0x08, 0x5f, 0x48, 0x49, 0x44,
        0x0c, 0x41, 0xd0, 0x0c, 0x0f, 0x08, 0x5f, 0x55, 0x49, 0x44, 0x01, 0x08, 0x5f,
        0x50, 0x52, 0x53, 0x11, 0x09, 0x0a, 0x06, 0x23, 0x20, 0x0c, 0x18, 0x79, 0x00,
        0x14, 0x0b, 0x5f, 0x43, 0x52, 0x53, 0x08, 0xa4, 0x50, 0x45, 0x52, 0x53, 0x14,
        0x0c, 0x5f, 0x53, 0x52, 0x53, 0x09, 0x70, 0x68, 0x50, 0x45, 0x52, 0x53, 0x5b,
        0x82, 0x41, 0x04, 0x50, 0x43, 0x49, 0x30, 0x08, 0x5f, 0x48, 0x49, 0x44, 0x0c,
        0x41, 0xd0, 0x0a, 0x08, 0x08, 0x5f, 0x43, 0x52, 0x53, 0x11, 0x15, 0x0a, 0x12,
        0x88, 0x0d, 0x00, 0x02, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00,
        0x00, 0x00, 0x01, 0x79, 0x00, 0x08, 0x5f, 0x50, 0x52, 0x54, 0x12, 0x10, 0x01,
        0x12, 0x0d, 0x04, 0x0c, 0xff, 0xff, 0x02, 0x00, 0x00, 0x4c, 0x4e, 0x4b, 0x41,
        0x00};

    constexpr u8 prt_short_irq_aml[] = {
        0x10, 0x49, 0x08, 0x5f, 0x53, 0x42, 0x5f, 0x5b, 0x82, 0x3e, 0x4c, 0x4e, 0x4b,
        0x41, 0x08, 0x5f, 0x48, 0x49, 0x44, 0x0c, 0x41, 0xd0, 0x0c, 0x0f, 0x08, 0x5f,
        0x55, 0x49, 0x44, 0x01, 0x08, 0x5f, 0x43, 0x52, 0x53, 0x11, 0x0e, 0x0a, 0x0b,
        0x89, 0x06, 0x00, 0x09, 0x01, 0x00, 0x00, 0x00, 0x00, 0x79, 0x00, 0x08, 0x5f,
        0x50, 0x52, 0x53, 0x11, 0x08, 0x0a, 0x05, 0x23, 0x20, 0x00, 0x79, 0x00, 0x14,
        0x06, 0x5f, 0x53, 0x52, 0x53, 0x09, 0x5b, 0x82, 0x41, 0x04, 0x50, 0x43, 0x49,
        0x30, 0x08, 0x5f, 0x48, 0x49, 0x44, 0x0c, 0x41, 0xd0, 0x0a, 0x08, 0x08, 0x5f,
        0x43, 0x52, 0x53, 0x11, 0x15, 0x0a, 0x12, 0x88, 0x0d, 0x00, 0x02, 0x0c, 0x00,
        0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x01, 0x79, 0x00, 0x08,
        0x5f, 0x50, 0x52, 0x54, 0x12, 0x10, 0x01, 0x12, 0x0d, 0x04, 0x0c, 0xff, 0xff,
        0x02, 0x00, 0x00, 0x4c, 0x4e, 0x4b, 0x41, 0x00};

    constexpr u8 scope_aml[] = {
        0x10, 0x3e, 0x5f, 0x53, 0x42, 0x5f, 0x08, 0x46, 0x4f, 0x4f, 0x5f, 0x0a, 0x2a,
        0x5b, 0x82, 0x30, 0x50, 0x43, 0x49, 0x30, 0x08, 0x5f, 0x48, 0x49, 0x44, 0x0c,
        0x41, 0xd0, 0x0a, 0x08, 0x5b, 0x82, 0x1f, 0x4c, 0x4e, 0x4b, 0x41, 0x14, 0x0d,
        0x4d, 0x31, 0x5f, 0x5f, 0x00, 0xa4, 0x5e, 0x5e, 0x46, 0x4f, 0x4f, 0x5f, 0x14,
        0x0b, 0x4d, 0x32, 0x5f, 0x5f, 0x00, 0xa4, 0x46, 0x4f, 0x4f, 0x5f};

    constexpr u8 zero_value_aml[] = {0x10, 0x17, 0x5f, 0x53, 0x42, 0x5f, 0x14, 0x11,
                                     0x4d, 0x5f, 0x5f, 0x5f, 0x00, 0x08, 0x54, 0x4d,
                                     0x50, 0x5f, 0x01, 0xa4, 0x54, 0x4d, 0x50, 0x5f};

    constexpr u8 pci_bound_aml[] = {
        0x10, 0x49, 0x04, 0x5f, 0x53, 0x42, 0x5f, 0x5b, 0x82, 0x41, 0x04, 0x50, 0x43,
        0x49, 0x30, 0x08, 0x5f, 0x48, 0x49, 0x44, 0x0c, 0x41, 0xd0, 0x0a, 0x08, 0x08,
        0x5f, 0x41, 0x44, 0x52, 0x0c, 0x00, 0x00, 0x1f, 0x00, 0x5b, 0x80, 0x52, 0x5f,
        0x5f, 0x5f, 0x02, 0x0b, 0xff, 0xff, 0x0a, 0x02, 0x5b, 0x81, 0x0d, 0x52, 0x5f,
        0x5f, 0x5f, 0x01, 0x00, 0x08, 0x46, 0x5f, 0x5f, 0x5f, 0x08, 0x14, 0x0b, 0x54,
        0x5f, 0x5f, 0x5f, 0x00, 0xa4, 0x46, 0x5f, 0x5f, 0x5f};

    struct fake_region_io {
        u8  ports[256]{};
        u32 writes = 0;
    };

    bool fake_read_region(void* context, u8 space, u64 address, u8 width, u64& value) {
        auto* io = static_cast<fake_region_io*>(context);

        if (io == nullptr || space != 1 || address >= sizeof(io->ports))
            return false;

        const u32 port = static_cast<u32>(address);

        switch (width) {
        case 8:
            value = io->ports[port];

            return true;
        case 16:
            if (port + 2 > sizeof(io->ports))
                return false;

            value = static_cast<u64>(io->ports[port]) |
                    (static_cast<u64>(io->ports[port + 1]) << 8);

            return true;
        case 32:
            if (port + 4 > sizeof(io->ports))
                return false;

            value = static_cast<u64>(io->ports[port]) |
                    (static_cast<u64>(io->ports[port + 1]) << 8) |
                    (static_cast<u64>(io->ports[port + 2]) << 16) |
                    (static_cast<u64>(io->ports[port + 3]) << 24);

            return true;
        default:
            return false;
        }
    }

    bool fake_write_region(void* context, u8 space, u64 address, u8 width, u64 value) {
        auto* io = static_cast<fake_region_io*>(context);

        if (io == nullptr || space != 1 || address >= sizeof(io->ports))
            return false;

        const u32 port = static_cast<u32>(address);

        ++io->writes;

        switch (width) {
        case 8:
            io->ports[port] = static_cast<u8>(value);

            return true;
        case 16:
            if (port + 2 > sizeof(io->ports))
                return false;

            io->ports[port]     = static_cast<u8>(value);
            io->ports[port + 1] = static_cast<u8>(value >> 8);

            return true;
        case 32:
            if (port + 4 > sizeof(io->ports))
                return false;

            for (u32 i = 0; i < 4; ++i) {
                io->ports[port + i] = static_cast<u8>(value >> (8 * i));
            }

            return true;
        default:
            return false;
        }
    }

    void build_aml_tables(table_image& target, const u8* aml, usz length) {
        build_standard_tables(target, false, true, aml, length);

        target.tables.dsdt = {
            astia::span<const u8>(target.data.bytes + dsdt_offset, length + 36),
            image_base + dsdt_offset,
        };
    }

    void build_fadt_with_dsdt(u64 dsdt_address, u8* fadt, usz length) {
        store_u32(fadt + 40, static_cast<u32>(dsdt_address));
        store_u32(fadt + 64, 0x604);

        fadt[89] = 2;

        checksum_table(fadt, length);
    }

    void build_duplicate_signature_tables(table_image& target) {
        const u64 root_address  = image_base + root_offset;
        const u64 fadt_address  = image_base + fadt_offset;
        const u64 dsdt_address  = image_base + dsdt_offset;
        const u64 ssdt1_address = image_base + 0x300;
        const u64 ssdt2_address = image_base + 0x400;

        add_table(target.data, dsdt_offset, "DSDT", 2, name_s5_package,
                  sizeof(name_s5_package));

        u8 fadt_body[80]{};

        store_u32(fadt_body + 4, static_cast<u32>(dsdt_address));
        store_u32(fadt_body + 28, 0x604);

        fadt_body[53] = 2;

        add_table(target.data, fadt_offset, "FACP", 3, fadt_body, sizeof(fadt_body));

        const u8 ssdt_body[] = {0x08, 0x58, 0x58, 0x58, 0x58, 0x00};

        add_table(target.data, 0x300, "SSDT", 2, ssdt_body, sizeof(ssdt_body));
        add_table(target.data, 0x400, "SSDT", 2, ssdt_body, sizeof(ssdt_body));

        u8 root_body[16]{};

        store_u32(root_body + 0, static_cast<u32>(fadt_address));
        store_u32(root_body + 4, static_cast<u32>(dsdt_address));
        store_u32(root_body + 8, static_cast<u32>(ssdt1_address));
        store_u32(root_body + 12, static_cast<u32>(ssdt2_address));

        add_table(target.data, root_offset, "RSDT", 1, root_body, sizeof(root_body));

        write_rsdp(target.data.bytes + rsdp_offset, root_address, 0, false);
    }
} // namespace

ASTIA_TEST(acpi_checked_add_rejects_overflow) {
    u64 result = 0;

    ASTIA_CHECK(astia::acpi::detail::checked_add(0, 0, result) && result == 0);
    ASTIA_CHECK(astia::acpi::detail::checked_add(0x1000, 0x2000, result) &&
                result == 0x3000);
    ASTIA_CHECK(astia::acpi::detail::checked_add(~u64{0} - 1, 1, result) &&
                result == ~u64{0});
    ASTIA_CHECK(!astia::acpi::detail::checked_add(~u64{0}, 1, result));
    ASTIA_CHECK(!astia::acpi::detail::checked_add(1, ~u64{0}, result));
    ASTIA_CHECK(!astia::acpi::detail::checked_add(~u64{0}, ~u64{0}, result));
}

ASTIA_TEST(acpi_checked_align_up_rejects_overflow) {
    constexpr u64 two_m = 2ull << 20;

    u64 result = 0;

    ASTIA_CHECK(astia::acpi::detail::checked_align_up(0, two_m, result) && result == 0);
    ASTIA_CHECK(astia::acpi::detail::checked_align_up(1, two_m, result) &&
                result == two_m);
    ASTIA_CHECK(astia::acpi::detail::checked_align_up(two_m, two_m, result) &&
                result == two_m);
    ASTIA_CHECK(astia::acpi::detail::checked_align_up(two_m + 1, two_m, result) &&
                result == two_m * 2);
    ASTIA_CHECK(
        astia::acpi::detail::checked_align_up(~u64{0} - (two_m - 1), two_m, result) &&
        result == ~u64{0} - (two_m - 1));
    ASTIA_CHECK(
        !astia::acpi::detail::checked_align_up(~u64{0} - (two_m - 2), two_m, result));
    ASTIA_CHECK(!astia::acpi::detail::checked_align_up(~u64{0}, two_m, result));
    ASTIA_CHECK(!astia::acpi::detail::checked_align_up(0, 0, result));
    ASTIA_CHECK(!astia::acpi::detail::checked_align_up(0, 3, result));
}

ASTIA_TEST(acpi_usable_top_ignores_non_usable_regions) {
    astia::mm::memory_map map;

    map.add(0x1000, 0x1000, astia::mm::memory_type::usable);
    map.add(0x5000, 0x1000, astia::mm::memory_type::reserved);
    map.add(0x2000, 0x1000, astia::mm::memory_type::usable);
    ASTIA_CHECK(map.try_add(~u64{0} - 0x10, 0x10, astia::mm::memory_type::reserved));

    u64 top = 0;

    ASTIA_CHECK(astia::acpi::detail::usable_top(map, top));
    ASTIA_CHECK(top == 0x3000);
}

ASTIA_TEST(acpi_usable_top_sees_only_stored_regions) {
    astia::mm::memory_map map;

    ASTIA_CHECK(map.try_add(0x1000, 0x1000, astia::mm::memory_type::usable));

    // The overflowing range is refused at insertion, so no consumer ever
    // sees an inverted region. usable_top() folds the valid entry alone.
    ASTIA_CHECK(!map.try_add(~u64{0} - 0x10, 0x20, astia::mm::memory_type::usable));
    ASTIA_CHECK(map.count() == 1);

    u64 top = 0;

    ASTIA_CHECK(astia::acpi::detail::usable_top(map, top));
    ASTIA_CHECK(top == 0x2000);
}

ASTIA_TEST(acpi_direct_map_limit_uses_aligned_usable_top) {
    astia::mm::memory_map map;

    map.add(0x1000, 0x1000, astia::mm::memory_type::usable);

    u64 limit = 0;

    ASTIA_CHECK(astia::acpi::detail::direct_map_limit(map, direct_map_cap, limit));
    ASTIA_CHECK(limit == astia::acpi::detail::direct_map_alignment);

    map.add(0x2000, 0x1000, astia::mm::memory_type::usable);

    ASTIA_CHECK(astia::acpi::detail::direct_map_limit(map, direct_map_cap, limit));
    ASTIA_CHECK(limit == astia::acpi::detail::direct_map_alignment);
}

ASTIA_TEST(acpi_direct_map_limit_rejects_wrapping_top) {
    astia::mm::memory_map map;

    map.add(~u64{0} - 0xf, 0xf, astia::mm::memory_type::usable);

    u64 top   = 0;
    u64 limit = 0;

    ASTIA_CHECK(astia::acpi::detail::usable_top(map, top));
    ASTIA_CHECK(top == ~u64{0});
    ASTIA_CHECK(!astia::acpi::detail::direct_map_limit(map, direct_map_cap, limit));
}

ASTIA_TEST(acpi_direct_map_limit_covers_firmware_above_usable) {
    constexpr u64 table_address = 0x2'0000'0000ull;

    for (const auto type :
         {astia::mm::memory_type::reserved, astia::mm::memory_type::acpi_reclaimable,
          astia::mm::memory_type::acpi_nvs}) {
        astia::mm::memory_map map;

        map.add(0x1000, 0x1000, astia::mm::memory_type::usable);
        map.add(table_address, 0x1000, type);

        u64 limit = 0;

        ASTIA_CHECK(astia::acpi::detail::direct_map_limit(map, direct_map_cap, limit));
        ASTIA_CHECK(limit > table_address);
        ASTIA_CHECK(limit == table_address + astia::acpi::detail::direct_map_alignment);
    }
}

ASTIA_TEST(acpi_direct_map_limit_ignores_unmappable_regions) {
    astia::mm::memory_map map;

    map.add(0x1000, 0x1000, astia::mm::memory_type::usable);
    map.add(0x2'0000'0000ull, 0x1000, astia::mm::memory_type::unusable);
    map.add(0x3'0000'0000ull, 0x1000, astia::mm::memory_type::disabled);

    u64 limit = 0;

    ASTIA_CHECK(astia::acpi::detail::direct_map_limit(map, direct_map_cap, limit));
    ASTIA_CHECK(limit == astia::acpi::detail::direct_map_alignment);
}

ASTIA_TEST(acpi_direct_map_limit_caps_at_arch_window) {
    astia::mm::memory_map map;

    map.add(0x1000, 0x1000, astia::mm::memory_type::usable);
    map.add(0x2'0000'0000ull, 0x1000, astia::mm::memory_type::acpi_reclaimable);

    u64 limit = 0;

    ASTIA_CHECK(astia::acpi::detail::direct_map_limit(map, 0x4000'0000ull, limit));
    ASTIA_CHECK(limit == 0x4000'0000ull);
}

struct fallback_reader {
    const u8* bytes = nullptr;
    usz       size  = 0;
    u64       base  = 0;
    u32       calls = 0;
};

bool read_fallback(void* context, u64 address, u8* destination, usz length) {
    auto* reader = static_cast<fallback_reader*>(context);

    ++reader->calls;

    if (address < reader->base)
        return false;

    const u64 offset = address - reader->base;

    if (offset > reader->size || length > reader->size - offset)
        return false;

    __builtin_memcpy(destination, reader->bytes + offset, length);

    return true;
}

ASTIA_TEST(acpi_physical_reader_uses_mapped_window) {
    constexpr u64 base = 0x2'0000'0000ull;

    u8 source[8] = {1, 2, 3, 4, 5, 6, 7, 8};

    astia::mm::memory_map map;

    map.add(base, sizeof(source), astia::mm::memory_type::usable);

    astia::acpi::detail::physical_reader reader{
        0,
        base + sizeof(source),
        base + sizeof(source),
        reinterpret_cast<u64>(source) - base,
        nullptr,
        nullptr,
        &map,
    };

    u8 data[4]{};

    ASTIA_CHECK(astia::acpi::detail::read_physical(&reader, base, data, 4));
    ASTIA_CHECK(data[0] == 1 && data[3] == 4);

    ASTIA_CHECK(astia::acpi::detail::read_physical(&reader, base + 4, data, 4));
    ASTIA_CHECK(data[0] == 5 && data[3] == 8);

    ASTIA_CHECK(!astia::acpi::detail::read_physical(&reader, base + 5, data, 4));
    ASTIA_CHECK(
        !astia::acpi::detail::read_physical(&reader, base + sizeof(source), data, 1));
}

ASTIA_TEST(acpi_physical_reader_uses_identity_window) {
    u8 source[4] = {9, 10, 11, 12};

    const u64 address = reinterpret_cast<u64>(source);

    astia::acpi::detail::physical_reader reader{
        address + sizeof(source), 0, 0, 0, nullptr, nullptr, nullptr,
    };

    u8 data[4]{};

    ASTIA_CHECK(astia::acpi::detail::read_physical(&reader, address, data, 4));
    ASTIA_CHECK(data[0] == 9 && data[3] == 12);
    ASTIA_CHECK(!astia::acpi::detail::read_physical(&reader, address + 1, data, 4));
}

ASTIA_TEST(acpi_physical_reader_maps_tables_above_usable_ram) {
    constexpr u64 table_address = 0x2'0000'0000ull;

    u8 source[8] = {1, 2, 3, 4, 5, 6, 7, 8};

    astia::mm::memory_map map;

    map.add(0x1000, 0x1000, astia::mm::memory_type::usable);
    map.add(table_address, sizeof(source), astia::mm::memory_type::acpi_reclaimable);

    u64 mapped = 0;
    u64 window = 0;

    ASTIA_CHECK(astia::acpi::detail::mapped_limit(map, mapped));
    ASTIA_CHECK(mapped < table_address);
    ASTIA_CHECK(astia::acpi::detail::direct_map_limit(map, direct_map_cap, window));
    ASTIA_CHECK(window > table_address + sizeof(source));

    fallback_reader state{source, sizeof(source), table_address, 0};

    astia::acpi::detail::physical_reader reader{
        0, mapped, window, 0, read_fallback, &state, &map,
    };

    u8 data[4]{};

    ASTIA_CHECK(astia::acpi::detail::read_physical(&reader, table_address, data, 4));
    ASTIA_CHECK(data[0] == 1 && data[3] == 4);
    ASTIA_CHECK(state.calls == 1);

    ASTIA_CHECK(astia::acpi::detail::read_physical(&reader, table_address + 4, data, 4));
    ASTIA_CHECK(data[0] == 5 && data[3] == 8);
    ASTIA_CHECK(state.calls == 2);

    ASTIA_CHECK(!astia::acpi::detail::read_physical(&reader, window, data, 1));
    ASTIA_CHECK(state.calls == 2);

    ASTIA_CHECK(!astia::acpi::detail::read_physical(&reader, table_address + 5, data, 4));
    ASTIA_CHECK(state.calls == 3);
}

ASTIA_TEST(acpi_rsdp_v1_and_rsdt_validate) {
    table_image target;

    build_standard_tables(target, false, true, name_s5_package, sizeof(name_s5_package));

    raw_reader context = context_for(target.data);

    ASTIA_CHECK(astia::acpi::detail::discover(
        reader_for(context), image_base + rsdp_offset, host_allocator, target.tables));
    ASTIA_CHECK(target.tables.valid_rsdp);
    ASTIA_CHECK(target.tables.dsdt.bytes.size() == sizeof(name_s5_package) + 36);
    ASTIA_CHECK(target.tables.fadt.bytes.size() == 116);
}

ASTIA_TEST(acpi_rsdp_v2_and_xsdt_validate) {
    table_image target;

    build_standard_tables(target, true, true, name_s5_package, sizeof(name_s5_package));

    raw_reader context = context_for(target.data);

    ASTIA_CHECK(astia::acpi::detail::discover(
        reader_for(context), image_base + rsdp_offset, host_allocator, target.tables));
    ASTIA_CHECK(target.tables.valid_rsdp);
    ASTIA_CHECK(target.tables.root_signature == astia::acpi::detail::xsdt_signature);
}

ASTIA_TEST(acpi_rsdp_v2_both_roots_selects_xsdt) {
    table_image target;

    build_standard_tables(target, true, true, name_s5_package, sizeof(name_s5_package));

    const u64 fadt_address = image_base + fadt_offset;
    const u64 rsdt_address = image_base + 0x300;

    u8 rsdt_body[4]{};

    store_u32(rsdt_body, static_cast<u32>(fadt_address));

    add_table(target.data, 0x300, "RSDT", 1, rsdt_body, sizeof(rsdt_body));

    write_rsdp(target.data.bytes + rsdp_offset, rsdt_address, image_base + root_offset,
               true);

    raw_reader context = context_for(target.data);

    ASTIA_CHECK(astia::acpi::detail::discover(
        reader_for(context), image_base + rsdp_offset, host_allocator, target.tables));
    ASTIA_CHECK(target.tables.root_signature == astia::acpi::detail::xsdt_signature);
    ASTIA_CHECK(target.tables.root_address_space ==
                astia::acpi::detail::address_space_kind::xsdt);
}

ASTIA_TEST(acpi_rsdp_v2_xsdt_only_selects_xsdt) {
    table_image target;

    build_standard_tables(target, true, true, name_s5_package, sizeof(name_s5_package));

    write_rsdp(target.data.bytes + rsdp_offset, 0, image_base + root_offset, true);

    raw_reader context = context_for(target.data);

    ASTIA_CHECK(astia::acpi::detail::discover(
        reader_for(context), image_base + rsdp_offset, host_allocator, target.tables));
    ASTIA_CHECK(target.tables.root_signature == astia::acpi::detail::xsdt_signature);
    ASTIA_CHECK(target.tables.root_address_space ==
                astia::acpi::detail::address_space_kind::xsdt);
}

ASTIA_TEST(acpi_rsdp_v1_rsdt_only_selects_rsdt) {
    table_image target;

    build_standard_tables(target, false, true, name_s5_package, sizeof(name_s5_package));

    raw_reader context = context_for(target.data);

    ASTIA_CHECK(astia::acpi::detail::discover(
        reader_for(context), image_base + rsdp_offset, host_allocator, target.tables));
    ASTIA_CHECK(target.tables.root_signature == astia::acpi::detail::rsdt_signature);
    ASTIA_CHECK(target.tables.root_address_space ==
                astia::acpi::detail::address_space_kind::rsdt);
}

ASTIA_TEST(acpi_rsdp_bad_checksum_rejects) {
    table_image target;

    build_standard_tables(target, false, true, name_s5_package, sizeof(name_s5_package));

    target.data.bytes[rsdp_offset + 8] ^= 0xFF;

    raw_reader context = context_for(target.data);

    ASTIA_CHECK(!astia::acpi::detail::discover(
        reader_for(context), image_base + rsdp_offset, host_allocator, target.tables));
    ASTIA_CHECK(target.tables.error ==
                astia::acpi::detail::table_error::bad_rsdp_checksum);
    ASTIA_CHECK(!target.tables.valid_rsdp);
}

ASTIA_TEST(acpi_table_bad_checksum_rejects) {
    table_image target;

    build_standard_tables(target, false, true, name_s5_package, sizeof(name_s5_package));

    target.data.bytes[dsdt_offset + 9] ^= 0xFF;

    raw_reader context = context_for(target.data);

    ASTIA_CHECK(!astia::acpi::detail::discover(
        reader_for(context), image_base + rsdp_offset, host_allocator, target.tables));
    ASTIA_CHECK(target.tables.error ==
                astia::acpi::detail::table_error::bad_table_checksum);
}

ASTIA_TEST(acpi_table_duplicate_rejects) {
    table_image target;

    build_standard_tables(target, false, true, name_s5_package, sizeof(name_s5_package));

    u8* root = target.data.bytes + root_offset;

    store_u32(root + 40, static_cast<u32>(image_base + fadt_offset));
    checksum_table(root, 44);

    raw_reader context = context_for(target.data);

    ASTIA_CHECK(!astia::acpi::detail::discover(
        reader_for(context), image_base + rsdp_offset, host_allocator, target.tables));
    ASTIA_CHECK(target.tables.error == astia::acpi::detail::table_error::duplicate_table);
}

ASTIA_TEST(acpi_table_store_finds_duplicate_signatures_in_order) {
    table_image target;

    build_duplicate_signature_tables(target);

    raw_reader context = context_for(target.data);

    ASTIA_CHECK(astia::acpi::detail::discover(
        reader_for(context), image_base + rsdp_offset, host_allocator, target.tables));
    ASTIA_CHECK(target.tables.count == 5);

    astia::acpi::detail::table first{};
    astia::acpi::detail::table second{};
    astia::acpi::detail::table missing{};

    ASTIA_CHECK(target.tables.find(astia::acpi::detail::ssdt_signature, 0, first));
    ASTIA_CHECK(target.tables.find(astia::acpi::detail::ssdt_signature, 1, second));
    ASTIA_CHECK(!target.tables.find(astia::acpi::detail::ssdt_signature, 2, missing));
    ASTIA_CHECK(first.address == image_base + 0x300);
    ASTIA_CHECK(second.address == image_base + 0x400);
    ASTIA_CHECK(first.bytes.size() == 42);
    ASTIA_CHECK(second.bytes.size() == 42);
}

ASTIA_TEST(acpi_table_store_owns_bytes_after_source_changes) {
    table_image target;

    build_standard_tables(target, false, true, name_s5_package, sizeof(name_s5_package));

    raw_reader context = context_for(target.data);

    ASTIA_CHECK(astia::acpi::detail::discover(
        reader_for(context), image_base + rsdp_offset, host_allocator, target.tables));

    astia::acpi::detail::table stored{};

    ASTIA_CHECK(target.tables.find(astia::acpi::detail::dsdt_signature, 0, stored));

    const u8 first_byte = stored.bytes[0];

    target.data.bytes[dsdt_offset] = static_cast<u8>(first_byte ^ 0xFF);

    astia::acpi::detail::table again{};

    ASTIA_CHECK(target.tables.find(astia::acpi::detail::dsdt_signature, 0, again));
    ASTIA_CHECK(again.bytes[0] == first_byte);
}

namespace {
    struct failing_allocator {
        usz calls   = 0;
        usz fail_at = 0;
    };

    void* fail_allocate(void* context, usz bytes) {
        auto* state = static_cast<failing_allocator*>(context);

        ++state->calls;

        if (state->calls == state->fail_at)
            return nullptr;

        return std::malloc(bytes);
    }
} // namespace

namespace {
    struct mutating_reader {
        image* target           = nullptr;
        bool   mutate_signature = false;
        int    header_reads     = 0;
    };

    bool read_mutating(void* context, u64 address, u8* destination, usz length) {
        auto* reader = static_cast<mutating_reader*>(context);

        if (reader == nullptr || reader->target == nullptr || address < image_base)
            return false;

        const u64 offset = address - image_base;

        if (offset > image_size || length > image_size - offset)
            return false;

        __builtin_memcpy(destination, reader->target->bytes + offset, length);

        if (address == image_base + root_offset && length == 36 &&
            reader->header_reads++ == 0) {
            if (reader->mutate_signature)
                reader->target->bytes[root_offset] = 'X';
            else
                store_u32(reader->target->bytes + root_offset + 4, 32);
        }

        return true;
    }
} // namespace

ASTIA_TEST(acpi_table_store_rejects_source_header_changes) {
    for (int mutation = 0; mutation < 2; ++mutation) {
        table_image target;

        build_standard_tables(target, false, true, name_s5_package,
                              sizeof(name_s5_package));

        mutating_reader source{
            &target.data,
            mutation != 0,
            0,
        };

        ASTIA_CHECK(!astia::acpi::detail::discover({&source, read_mutating},
                                                   image_base + rsdp_offset,
                                                   host_allocator, target.tables));
        ASTIA_CHECK(target.tables.error ==
                    astia::acpi::detail::table_error::source_changed);
        ASTIA_CHECK(target.tables.count == 0);
        ASTIA_CHECK(target.tables.total_bytes == 0);
    }
}

ASTIA_TEST(acpi_table_store_allocation_failure_cleans_up) {
    table_image target;

    build_standard_tables(target, false, true, name_s5_package, sizeof(name_s5_package));

    raw_reader        context = context_for(target.data);
    failing_allocator state{0, 2};

    ASTIA_CHECK(!astia::acpi::detail::discover(
        reader_for(context), image_base + rsdp_offset,
        {&state, fail_allocate, host_release}, target.tables));
    ASTIA_CHECK(target.tables.error == astia::acpi::detail::table_error::out_of_memory);
    ASTIA_CHECK(target.tables.count == 0);
    ASTIA_CHECK(target.tables.total_bytes == 0);

    astia::acpi::detail::table missing{};

    ASTIA_CHECK(!target.tables.find(astia::acpi::detail::dsdt_signature, 0, missing));
}

ASTIA_TEST(acpi_madt_discovers_enabled_apic_ids) {
    constexpr u8 entries[] = {
        0, 8, 0, 6, 0, 0, 0, 0, 0, 8, 0, 2,  1, 0, 0, 0, 9, 16, 0, 0, 0, 1,
        0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 12, 0, 0, 0, 0, 0, 0,  0, 0, 0, 0,
    };

    for (int extended = 0; extended < 2; ++extended) {
        table_image target;

        build_madt_tables(target, extended != 0, entries, sizeof(entries));

        raw_reader context = context_for(target.data);

        u32 apic_ids[4]{};
        u32 count = 0;

        auto error = astia::acpi::detail::madt_error::none;

        ASTIA_CHECK(astia::acpi::detail::discover_madt(
            reader_for(context), image_base + rsdp_offset, apic_ids, 4, count, error));
        ASTIA_CHECK(error == astia::acpi::detail::madt_error::none);
        ASTIA_CHECK(count == 2);
        ASTIA_CHECK(apic_ids[0] == 2);
        ASTIA_CHECK(apic_ids[1] == 0x100);
    }
}

ASTIA_TEST(acpi_madt_rejects_oversized_lengths) {
    constexpr u8 entries[] = {
        0, 8, 0, 2, 1, 0, 0, 0,
    };

    {
        table_image target;

        build_madt_tables(target, false, entries, sizeof(entries));

        raw_reader context = context_for(target.data);

        store_u32(target.data.bytes + madt_offset + 4, 0xFFFFFFF0u);

        u32 apic_ids[4]{};
        u32 count = 0;

        auto error = astia::acpi::detail::madt_error::none;

        ASTIA_CHECK(!astia::acpi::detail::discover_madt(
            reader_for(context), image_base + rsdp_offset, apic_ids, 4, count, error));
        ASTIA_CHECK(error == astia::acpi::detail::madt_error::bad_table_length);
        ASTIA_CHECK(count == 0);
    }

    {
        table_image target;

        build_madt_tables(target, false, entries, sizeof(entries));

        raw_reader context = context_for(target.data);

        store_u32(target.data.bytes + root_offset + 4, 0xFFFFFFF0u);

        u32 apic_ids[4]{};
        u32 count = 0;

        auto error = astia::acpi::detail::madt_error::none;

        ASTIA_CHECK(!astia::acpi::detail::discover_madt(
            reader_for(context), image_base + rsdp_offset, apic_ids, 4, count, error));
        ASTIA_CHECK(error == astia::acpi::detail::madt_error::bad_table_length);
        ASTIA_CHECK(count == 0);
    }

    {
        table_image target;

        build_madt_tables(target, true, entries, sizeof(entries));

        raw_reader context = context_for(target.data);

        store_u32(target.data.bytes + rsdp_offset + 20, 0xFFFFFFF0u);

        u32 apic_ids[4]{};
        u32 count = 0;

        auto error = astia::acpi::detail::madt_error::none;

        ASTIA_CHECK(!astia::acpi::detail::discover_madt(
            reader_for(context), image_base + rsdp_offset, apic_ids, 4, count, error));
        ASTIA_CHECK(error == astia::acpi::detail::madt_error::bad_rsdp);
        ASTIA_CHECK(count == 0);
    }
}

ASTIA_TEST(acpi_madt_rejects_bad_table_checksum) {
    constexpr u8 entries[] = {
        0, 8, 0, 2, 1, 0, 0, 0,
    };

    table_image target;

    build_madt_tables(target, false, entries, sizeof(entries));

    target.data.bytes[madt_offset + 10] ^= 0xFF;

    raw_reader context = context_for(target.data);

    u32 apic_ids[4]{};
    u32 count = 0;

    auto error = astia::acpi::detail::madt_error::none;

    ASTIA_CHECK(!astia::acpi::detail::discover_madt(
        reader_for(context), image_base + rsdp_offset, apic_ids, 4, count, error));
    ASTIA_CHECK(error == astia::acpi::detail::madt_error::bad_table_checksum);
    ASTIA_CHECK(count == 0);
}

ASTIA_TEST(acpi_madt_rejects_malformed_entries) {
    const auto check_rejected = [](const u8* entries, usz entry_bytes) {
        table_image target;

        build_madt_tables(target, false, entries, entry_bytes);

        raw_reader context = context_for(target.data);

        u32 apic_ids[4]{};
        u32 count = 0;

        auto error = astia::acpi::detail::madt_error::none;

        ASTIA_CHECK(!astia::acpi::detail::discover_madt(
            reader_for(context), image_base + rsdp_offset, apic_ids, 4, count, error));
        ASTIA_CHECK(error == astia::acpi::detail::madt_error::bad_entry);
        ASTIA_CHECK(count == 0);
    };

    constexpr u8 short_entry[]      = {0x00, 0x01};
    constexpr u8 entry_overruns[]   = {0x00, 0x08};
    constexpr u8 short_local_apic[] = {0x00, 0x04, 0x00, 0x00};
    constexpr u8 short_x2apic[]     = {0x09, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    constexpr u8 trailing_byte[]    = {
        0x00, 0x08, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00,
    };

    check_rejected(short_entry, sizeof(short_entry));
    check_rejected(entry_overruns, sizeof(entry_overruns));
    check_rejected(short_local_apic, sizeof(short_local_apic));
    check_rejected(short_x2apic, sizeof(short_x2apic));
    check_rejected(trailing_byte, sizeof(trailing_byte));
}

ASTIA_TEST(acpi_madt_rejects_duplicate_apic_ids) {
    constexpr u8 entries[] = {
        0, 8, 0, 2, 1, 0, 0, 0, 0, 8, 0, 2, 1, 0, 0, 0,
    };

    table_image target;

    build_madt_tables(target, false, entries, sizeof(entries));

    raw_reader context = context_for(target.data);

    u32 apic_ids[4]{};
    u32 count = 0;

    auto error = astia::acpi::detail::madt_error::none;

    ASTIA_CHECK(!astia::acpi::detail::discover_madt(
        reader_for(context), image_base + rsdp_offset, apic_ids, 4, count, error));
    ASTIA_CHECK(error == astia::acpi::detail::madt_error::duplicate_apic_id);
    ASTIA_CHECK(count == 0);
}

ASTIA_TEST(acpi_madt_rejects_missing_or_excess_cpus) {
    constexpr u8 disabled[] = {
        0, 8, 0, 2, 0, 0, 0, 0,
    };
    constexpr u8 two_enabled[] = {
        0, 8, 0, 2, 1, 0, 0, 0, 0, 8, 0, 3, 1, 0, 0, 0,
    };

    {
        table_image target;

        build_madt_tables(target, false, disabled, sizeof(disabled));

        raw_reader context = context_for(target.data);

        u32 apic_ids[4]{};
        u32 count = 0;

        auto error = astia::acpi::detail::madt_error::none;

        ASTIA_CHECK(!astia::acpi::detail::discover_madt(
            reader_for(context), image_base + rsdp_offset, apic_ids, 4, count, error));
        ASTIA_CHECK(error == astia::acpi::detail::madt_error::no_cpus);
        ASTIA_CHECK(count == 0);
    }

    {
        table_image target;

        build_madt_tables(target, false, two_enabled, sizeof(two_enabled));

        raw_reader context = context_for(target.data);

        u32 apic_ids[1]{};
        u32 count = 0;

        auto error = astia::acpi::detail::madt_error::none;

        ASTIA_CHECK(!astia::acpi::detail::discover_madt(
            reader_for(context), image_base + rsdp_offset, apic_ids, 1, count, error));
        ASTIA_CHECK(error == astia::acpi::detail::madt_error::too_many_cpus);
        ASTIA_CHECK(count == 0);
    }
}

ASTIA_TEST(acpi_madt_rejects_out_of_bound_table_and_root_entry) {
    constexpr u8 entries[] = {
        0, 8, 0, 2, 1, 0, 0, 0,
    };

    {
        table_image target;

        build_madt_tables(target, false, entries, sizeof(entries));

        raw_reader context = context_for(target.data);

        store_u32(target.data.bytes + madt_offset + 4, static_cast<u32>(image_size));

        u32 apic_ids[4]{};
        u32 count = 0;

        auto error = astia::acpi::detail::madt_error::none;

        ASTIA_CHECK(!astia::acpi::detail::discover_madt(
            reader_for(context), image_base + rsdp_offset, apic_ids, 4, count, error));
        ASTIA_CHECK(error == astia::acpi::detail::madt_error::bad_table_checksum);
        ASTIA_CHECK(count == 0);
    }

    {
        table_image target;

        build_madt_tables(target, true, entries, sizeof(entries));

        raw_reader context = context_for(target.data);

        u8* root = target.data.bytes + root_offset;

        store_u64(root + 36, 0xFFFFFFFFFF000000ull);
        checksum_table(root, 44);

        u32 apic_ids[4]{};
        u32 count = 0;

        auto error = astia::acpi::detail::madt_error::none;

        ASTIA_CHECK(!astia::acpi::detail::discover_madt(
            reader_for(context), image_base + rsdp_offset, apic_ids, 4, count, error));
        ASTIA_CHECK(error == astia::acpi::detail::madt_error::bad_root_table);
        ASTIA_CHECK(count == 0);
    }
}

ASTIA_TEST(acpi_aml_finds_s5_name_package) {
    table_image target;

    build_standard_tables(target, false, true, name_s5_package, sizeof(name_s5_package));

    target.tables.dsdt = {
        astia::span<const u8>(target.data.bytes + dsdt_offset,
                              sizeof(name_s5_package) + 36),
        image_base + dsdt_offset,
    };

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::value_id package = astia::acpi::detail::no_value;

    ASTIA_CHECK(target.interpreter.evaluate_s5(package));

    const auto* value = target.interpreter.get(package);

    ASTIA_CHECK(value != nullptr);
    ASTIA_CHECK(value->count == 4);

    astia::acpi::detail::value_id item = value->first;

    u64 number = 0;

    ASTIA_CHECK(target.interpreter.integer(item, number));
    ASTIA_CHECK(number == 0);
}

ASTIA_TEST(acpi_aml_finds_s5_method_package) {
    table_image target;

    build_standard_tables(target, false, true, method_s5_package,
                          sizeof(method_s5_package));

    target.tables.dsdt = {
        astia::span<const u8>(target.data.bytes + dsdt_offset,
                              sizeof(method_s5_package) + 36),
        image_base + dsdt_offset,
    };

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::value_id package = astia::acpi::detail::no_value;

    ASTIA_CHECK(target.interpreter.evaluate_s5(package));
    ASTIA_CHECK(target.interpreter.get(package) != nullptr);
    ASTIA_CHECK(target.interpreter.get(package)->count == 4);
}

ASTIA_TEST(acpi_aml_rejects_truncated_input) {
    table_image target;

    build_standard_tables(target, false, true, truncated_aml, sizeof(truncated_aml));

    target.tables.dsdt = {
        astia::span<const u8>(target.data.bytes + dsdt_offset,
                              sizeof(truncated_aml) + 36),
        image_base + dsdt_offset,
    };

    ASTIA_CHECK(!target.interpreter.build(target.tables));
    ASTIA_CHECK(target.interpreter.error() == astia::acpi::detail::aml_error::truncated);
}

ASTIA_TEST(acpi_aml_rejects_truncated_if_package) {
    table_image target;

    build_standard_tables(target, false, true, truncated_if_package_aml,
                          sizeof(truncated_if_package_aml));

    target.tables.dsdt = {
        astia::span<const u8>(target.data.bytes + dsdt_offset,
                              sizeof(truncated_if_package_aml) + 36),
        image_base + dsdt_offset,
    };

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::value_id package = astia::acpi::detail::no_value;

    ASTIA_CHECK(!target.interpreter.evaluate_s5(package));
    ASTIA_CHECK(target.interpreter.error() == astia::acpi::detail::aml_error::truncated);
}

ASTIA_TEST(acpi_aml_rejects_unsupported_opcode) {
    table_image target;

    build_standard_tables(target, false, true, unsupported_aml, sizeof(unsupported_aml));

    target.tables.dsdt = {
        astia::span<const u8>(target.data.bytes + dsdt_offset,
                              sizeof(unsupported_aml) + 36),
        image_base + dsdt_offset,
    };

    ASTIA_CHECK(!target.interpreter.build(target.tables));
    ASTIA_CHECK(target.interpreter.error() ==
                astia::acpi::detail::aml_error::unsupported_opcode);
}

ASTIA_TEST(acpi_aml_s5_alias_resolves) {
    table_image target;

    build_standard_tables(target, false, true, s5_alias_aml, sizeof(s5_alias_aml));

    target.tables.dsdt = {
        astia::span<const u8>(target.data.bytes + dsdt_offset, sizeof(s5_alias_aml) + 36),
        image_base + dsdt_offset,
    };

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::value_id package = astia::acpi::detail::no_value;

    ASTIA_CHECK(target.interpreter.evaluate_s5(package));
    ASTIA_CHECK(target.interpreter.get(package) != nullptr);
    ASTIA_CHECK(target.interpreter.get(package)->count == 4);
}

ASTIA_TEST(acpi_aml_s5_alias_scope_reopen_resolves) {
    table_image target;

    build_standard_tables(target, false, true, s5_alias_scope_reopen_aml,
                          sizeof(s5_alias_scope_reopen_aml));

    target.tables.dsdt = {
        astia::span<const u8>(target.data.bytes + dsdt_offset,
                              sizeof(s5_alias_scope_reopen_aml) + 36),
        image_base + dsdt_offset,
    };

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::value_id package = astia::acpi::detail::no_value;

    ASTIA_CHECK(target.interpreter.evaluate_s5(package));
    ASTIA_CHECK(target.interpreter.get(package) != nullptr);
    ASTIA_CHECK(target.interpreter.get(package)->count == 4);
}

ASTIA_TEST(acpi_aml_alias_does_not_mutate_namespace) {
    table_image target;

    build_standard_tables(target, false, true, alias_sibling_aml,
                          sizeof(alias_sibling_aml));

    target.tables.dsdt = {
        astia::span<const u8>(target.data.bytes + dsdt_offset,
                              sizeof(alias_sibling_aml) + 36),
        image_base + dsdt_offset,
    };

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::value_id package = astia::acpi::detail::no_value;

    ASTIA_CHECK(target.interpreter.evaluate_s5(package));
    ASTIA_CHECK(target.interpreter.get(package) != nullptr);
    ASTIA_CHECK(target.interpreter.get(package)->count == 4);

    package = astia::acpi::detail::no_value;

    ASTIA_CHECK(target.interpreter.evaluate_s5(package));
    ASTIA_CHECK(target.interpreter.get(package) != nullptr);
}

ASTIA_TEST(acpi_aml_rejects_deep_expression_recursion) {
    u8            aml[256]{};
    usz           length     = 0;
    constexpr usz lnot_count = 80;

    const usz body_length   = 1 + lnot_count + 1;
    const usz method_total  = 1 + 2 + 4 + 1 + body_length;
    const usz package_value = method_total - 1;

    aml[length++] = 0x14;
    aml[length++] = static_cast<u8>(0x40 | (package_value & 0x0F));
    aml[length++] = static_cast<u8>(package_value >> 4);
    aml[length++] = 0x5F;
    aml[length++] = 0x53;
    aml[length++] = 0x35;
    aml[length++] = 0x5F;
    aml[length++] = 0x00;
    aml[length++] = 0xA4;

    for (usz i = 0; i < lnot_count; ++i) {
        aml[length++] = 0x92;
    }

    aml[length++] = 0x00;

    table_image target;

    build_standard_tables(target, false, true, aml, length);

    target.tables.dsdt = {
        astia::span<const u8>(target.data.bytes + dsdt_offset, length + 36),
        image_base + dsdt_offset,
    };

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::value_id package = astia::acpi::detail::no_value;

    ASTIA_CHECK(!target.interpreter.evaluate_s5(package));
    ASTIA_CHECK(target.interpreter.error() ==
                astia::acpi::detail::aml_error::recursion_limit);
}

namespace {
    struct write_log {
        u16 io_port[8]{};
        u16 io_value[8]{};
        usz io_count       = 0;
        u64 memory_address = 0;
        u16 memory_value   = 0;
        usz memory_count   = 0;

        u16  io_read_port        = 0;
        u16  io_read_value       = 0;
        usz  io_read_count       = 0;
        u64  memory_read_address = 0;
        u16  memory_read_value   = 0;
        usz  memory_read_count   = 0;
        bool io_read_ok          = true;
        bool io_write_ok         = true;
        bool memory_read_ok      = true;
        bool memory_write_ok     = true;
    };

    bool read_io(void* context, u16 port, u16& value) {
        auto* log = static_cast<write_log*>(context);

        log->io_read_port = port;

        ++log->io_read_count;

        if (!log->io_read_ok)
            return false;

        value = log->io_read_value;

        return true;
    }

    bool record_io(void* context, u16 port, u16 value) {
        auto* log = static_cast<write_log*>(context);

        if (log->io_count < 8) {
            log->io_port[log->io_count]  = port;
            log->io_value[log->io_count] = value;
        }

        ++log->io_count;

        return log->io_write_ok;
    }

    bool read_memory(void* context, u64 address, u16& value) {
        auto* log = static_cast<write_log*>(context);

        log->memory_read_address = address;

        ++log->memory_read_count;

        if (!log->memory_read_ok)
            return false;

        value = log->memory_read_value;

        return true;
    }

    bool record_memory(void* context, u64 address, u16 value) {
        auto* log = static_cast<write_log*>(context);

        log->memory_address = address;
        log->memory_value   = value;

        ++log->memory_count;

        return log->memory_write_ok;
    }

    void make_fadt(table_image& target, bool extended, const u8* aml = name_s5_package,
                   usz aml_length = sizeof(name_s5_package)) {
        const usz length       = extended ? 244 : 116;
        const u64 dsdt_address = image_base + dsdt_offset;

        add_table(target.data, fadt_offset, "FACP", 3, nullptr, length - 36);

        u8* fadt = target.data.bytes + fadt_offset;

        build_fadt_with_dsdt(dsdt_address, fadt, length);

        if (extended) {
            fadt[172] = 1;
            fadt[173] = 16;
            fadt[174] = 0;
            fadt[175] = 2;

            store_u64(fadt + 176, 0x1234);
            checksum_table(fadt, length);
        }

        target.tables.fadt = {
            astia::span<const u8>(fadt, length),
            image_base + fadt_offset,
        };
        target.tables.dsdt = {
            astia::span<const u8>(target.data.bytes + dsdt_offset, aml_length + 36),
            dsdt_address,
        };

        __builtin_memcpy(target.data.bytes + dsdt_offset + 36, aml, aml_length);
    }

    void make_reset_fadt(table_image& target, u8 space, u64 address, u8 value,
                         bool supported = true) {
        make_fadt(target, true);

        u8* fadt = target.data.bytes + fadt_offset;

        store_u32(fadt + 112, supported ? 1u << 10 : 0);

        fadt[116] = space;
        fadt[117] = 8;
        fadt[118] = 0;
        fadt[119] = 1;

        store_u64(fadt + 120, address);

        fadt[128] = value;

        checksum_table(fadt, 244);

        target.tables.fadt = {
            astia::span<const u8>(fadt, 244),
            image_base + fadt_offset,
        };
    }

    struct reset_log {
        u16 io_port        = 0;
        u8  io_value       = 0;
        usz io_count       = 0;
        u64 memory_address = 0;
        u8  memory_value   = 0;
        usz memory_count   = 0;
    };

    bool record_io8(void* context, u16 port, u8 value) {
        auto* log = static_cast<reset_log*>(context);

        log->io_port  = port;
        log->io_value = value;

        ++log->io_count;

        return true;
    }

    bool record_memory8(void* context, u64 address, u8 value) {
        auto* log = static_cast<reset_log*>(context);

        log->memory_address = address;
        log->memory_value   = value;

        ++log->memory_count;

        return true;
    }
} // namespace

ASTIA_TEST(acpi_resource_iterator_frames_descriptors_and_end_tag) {
    using astia::acpi::detail::descriptor_at;
    using astia::acpi::detail::resource_descriptor;
    using astia::acpi::detail::resource_iterator;
    using astia::acpi::detail::resource_status;

    const astia::u8 bytes[] = {
        0x22, 0x20, 0x00, 0x89, 0x06, 0x00, 0x00,
        0x01, 0x0b, 0x00, 0x00, 0x00, 0x79, 0x00,
    };
    const astia::span<const astia::u8> template_bytes(bytes, sizeof(bytes));
    resource_iterator                  iterator(template_bytes);
    resource_descriptor                first{};
    resource_descriptor                second{};
    resource_descriptor                third{};

    ASTIA_CHECK(iterator.next(first) == resource_status::descriptor);
    ASTIA_CHECK(!first.large && first.tag == 0x22 && first.body == 1 &&
                first.length == 2);
    ASTIA_CHECK(iterator.next(second) == resource_status::descriptor);
    ASTIA_CHECK(second.large && second.tag == 0x89 && second.body == 6 &&
                second.length == 6);
    ASTIA_CHECK(iterator.next(third) == resource_status::end_tag);
    ASTIA_CHECK(iterator.next(third) == resource_status::end_tag);
    ASTIA_CHECK(descriptor_at(template_bytes, 0, first));
    ASTIA_CHECK(descriptor_at(template_bytes, 1, second));
    ASTIA_CHECK(!descriptor_at(template_bytes, 2, third));
}

ASTIA_TEST(acpi_resource_iterator_rejects_truncated_lengths) {
    using astia::acpi::detail::resource_descriptor;
    using astia::acpi::detail::resource_iterator;
    using astia::acpi::detail::resource_status;

    const astia::u8 truncated_small[]  = {0x23, 0x20, 0x00};
    const astia::u8 truncated_large[]  = {0x89, 0x06, 0x00, 0x00, 0x01};
    const astia::u8 truncated_header[] = {0x89, 0x02};
    const astia::u8 truncated_end[]    = {0x79};

    resource_iterator small_iterator(
        astia::span<const astia::u8>(truncated_small, sizeof(truncated_small)));
    resource_iterator large_iterator(
        astia::span<const astia::u8>(truncated_large, sizeof(truncated_large)));
    resource_iterator header_iterator(
        astia::span<const astia::u8>(truncated_header, sizeof(truncated_header)));
    resource_iterator end_iterator(
        astia::span<const astia::u8>(truncated_end, sizeof(truncated_end)));
    resource_descriptor descriptor{};

    ASTIA_CHECK(small_iterator.next(descriptor) == resource_status::malformed);
    ASTIA_CHECK(large_iterator.next(descriptor) == resource_status::malformed);
    ASTIA_CHECK(header_iterator.next(descriptor) == resource_status::malformed);
    ASTIA_CHECK(end_iterator.next(descriptor) == resource_status::malformed);
}

ASTIA_TEST(acpi_resource_iterator_enforces_count_and_clean_exhaustion) {
    using astia::acpi::detail::max_resource_descriptors;
    using astia::acpi::detail::resource_descriptor;
    using astia::acpi::detail::resource_iterator;
    using astia::acpi::detail::resource_status;

    astia::u8         descriptors[max_resource_descriptors + 1]{};
    resource_iterator iterator(
        astia::span<const astia::u8>(descriptors, sizeof(descriptors)));
    resource_descriptor descriptor{};

    for (astia::usz i = 0; i < max_resource_descriptors; ++i) {
        ASTIA_CHECK(iterator.next(descriptor) == resource_status::descriptor);
    }

    ASTIA_CHECK(iterator.next(descriptor) == resource_status::malformed);

    const astia::u8   clean[] = {0x22, 0x20, 0x00};
    resource_iterator clean_iterator(astia::span<const astia::u8>(clean, sizeof(clean)));

    ASTIA_CHECK(clean_iterator.next(descriptor) == resource_status::descriptor);
    ASTIA_CHECK(clean_iterator.next(descriptor) == resource_status::end_of_data);
}

ASTIA_TEST(acpi_resource_template_validation_checks_end_tag_and_checksum) {
    using astia::acpi::detail::refresh_template_checksum;
    using astia::acpi::detail::resource_template_status;
    using astia::acpi::detail::validate_template;

    const astia::u8 zero_checksum[]  = {0x22, 0x20, 0x00, 0x79, 0x00};
    const astia::u8 valid_checksum[] = {0x22, 0x20, 0x00, 0x79, 0x45};
    const astia::u8 bad_checksum[]   = {0x22, 0x20, 0x00, 0x79, 0x44};
    const astia::u8 missing_end[]    = {0x22, 0x20, 0x00};
    const astia::u8 truncated_end[]  = {0x22, 0x20, 0x00, 0x79};
    const astia::u8 trailing[]       = {0x22, 0x20, 0x00, 0x79, 0x00, 0x00};
    const astia::u8 malformed[]      = {0x89, 0x06, 0x00, 0x00, 0x01};

    ASTIA_CHECK(validate_template(
                    astia::span<const astia::u8>(zero_checksum, sizeof(zero_checksum))) ==
                resource_template_status::valid);
    ASTIA_CHECK(validate_template(astia::span<const astia::u8>(valid_checksum,
                                                               sizeof(valid_checksum))) ==
                resource_template_status::valid);
    ASTIA_CHECK(validate_template(
                    astia::span<const astia::u8>(bad_checksum, sizeof(bad_checksum))) ==
                resource_template_status::checksum_mismatch);
    ASTIA_CHECK(validate_template(
                    astia::span<const astia::u8>(missing_end, sizeof(missing_end))) ==
                resource_template_status::missing_end_tag);
    ASTIA_CHECK(validate_template(
                    astia::span<const astia::u8>(truncated_end, sizeof(truncated_end))) ==
                resource_template_status::malformed);
    ASTIA_CHECK(validate_template(astia::span<const astia::u8>(
                    trailing, sizeof(trailing))) == resource_template_status::malformed);
    ASTIA_CHECK(
        validate_template(astia::span<const astia::u8>(malformed, sizeof(malformed))) ==
        resource_template_status::malformed);

    astia::u8 refresh[] = {0x22, 0x20, 0x00, 0x79, 0x45};

    refresh[2] = 0x01;

    ASTIA_CHECK(
        refresh_template_checksum(astia::span<astia::u8>(refresh, sizeof(refresh))));
    ASTIA_CHECK(validate_template(astia::span<const astia::u8>(
                    refresh, sizeof(refresh))) == resource_template_status::valid);
    ASTIA_CHECK(refresh[4] == 0x44);

    astia::u8 zero_refresh[] = {0x22, 0x20, 0x00, 0x79, 0x00};

    ASTIA_CHECK(refresh_template_checksum(
        astia::span<astia::u8>(zero_refresh, sizeof(zero_refresh))));
    ASTIA_CHECK(zero_refresh[4] == 0x00);
}

ASTIA_TEST(acpi_resource_decodes_irq_descriptors) {
    using astia::acpi::detail::decode_irq;
    using astia::acpi::detail::interrupt_resource;
    using astia::acpi::detail::irq_vector;
    using astia::acpi::detail::resource_descriptor;
    using astia::acpi::detail::resource_iterator;
    using astia::acpi::detail::resource_status;

    const astia::u8 small[]       = {0x22, 0x20, 0x00};
    const astia::u8 small_flags[] = {0x23, 0x00, 0x08, 0x0c};
    const astia::u8 extended[]    = {
        0x89, 0x0a, 0x00, 0x0c, 0x02, 0x05, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00,
    };
    const astia::u8 short_extended[] = {0x89, 0x05, 0x00, 0x00, 0x01,
                                        0x05, 0x00, 0x00, 0x00};
    const astia::u8 bad_count[]  = {0x89, 0x06, 0x00, 0x00, 0x03, 0x05, 0x00, 0x00, 0x00};
    const astia::u8 zero_count[] = {0x89, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

    resource_descriptor intdescriptor{};
    resource_iterator   int_iterator(astia::span<const astia::u8>(small, sizeof(small)));
    interrupt_resource  resource{};

    ASTIA_CHECK(int_iterator.next(intdescriptor) == resource_status::descriptor);
    ASTIA_CHECK(decode_irq(astia::span<const astia::u8>(small, sizeof(small)),
                           intdescriptor, resource));
    ASTIA_CHECK(!resource.extended && resource.mask == 0x20 &&
                resource.vector_count == 0 && resource.flags == 0);

    resource_iterator flags_iterator(
        astia::span<const astia::u8>(small_flags, sizeof(small_flags)));

    ASTIA_CHECK(flags_iterator.next(intdescriptor) == resource_status::descriptor);
    ASTIA_CHECK(decode_irq(astia::span<const astia::u8>(small_flags, sizeof(small_flags)),
                           intdescriptor, resource));
    ASTIA_CHECK(!resource.extended && resource.mask == 0x0800 &&
                resource.vector_count == 0 && resource.flags == 0x0c);

    resource_iterator extended_iterator(
        astia::span<const astia::u8>(extended, sizeof(extended)));

    ASTIA_CHECK(extended_iterator.next(intdescriptor) == resource_status::descriptor);
    ASTIA_CHECK(decode_irq(astia::span<const astia::u8>(extended, sizeof(extended)),
                           intdescriptor, resource));
    ASTIA_CHECK(resource.extended && resource.vector_count == 2 &&
                resource.flags == 0x0c);
    ASTIA_CHECK(irq_vector(astia::span<const astia::u8>(extended, sizeof(extended)),
                           resource, 0) == 5);
    ASTIA_CHECK(irq_vector(astia::span<const astia::u8>(extended, sizeof(extended)),
                           resource, 1) == 11);
    ASTIA_CHECK(irq_vector(astia::span<const astia::u8>(extended, sizeof(extended)),
                           resource, 2) == 0);

    resource_iterator short_iterator(
        astia::span<const astia::u8>(short_extended, sizeof(short_extended)));

    ASTIA_CHECK(short_iterator.next(intdescriptor) == resource_status::descriptor);
    ASTIA_CHECK(
        !decode_irq(astia::span<const astia::u8>(short_extended, sizeof(short_extended)),
                    intdescriptor, resource));

    resource_iterator count_iterator(
        astia::span<const astia::u8>(bad_count, sizeof(bad_count)));

    ASTIA_CHECK(count_iterator.next(intdescriptor) == resource_status::descriptor);
    ASTIA_CHECK(!decode_irq(astia::span<const astia::u8>(bad_count, sizeof(bad_count)),
                            intdescriptor, resource));

    resource_iterator zero_iterator(
        astia::span<const astia::u8>(zero_count, sizeof(zero_count)));

    ASTIA_CHECK(zero_iterator.next(intdescriptor) == resource_status::descriptor);
    ASTIA_CHECK(!decode_irq(astia::span<const astia::u8>(zero_count, sizeof(zero_count)),
                            intdescriptor, resource));

    resource_descriptor wrong_length{};

    wrong_length.tag    = 0x23;
    wrong_length.body   = 0;
    wrong_length.length = 2;

    ASTIA_CHECK(!decode_irq(astia::span<const astia::u8>(small, sizeof(small)),
                            wrong_length, resource));

    resource_descriptor out_of_bounds{};

    out_of_bounds.tag    = 0x22;
    out_of_bounds.body   = 0;
    out_of_bounds.length = 2;

    ASTIA_CHECK(
        !decode_irq(astia::span<const astia::u8>(small, 1), out_of_bounds, resource));
}

ASTIA_TEST(acpi_resource_patches_small_and_extended_irqs) {
    using astia::acpi::detail::patch_irq;
    using astia::acpi::detail::resource_descriptor;

    astia::u8 small[]           = {0x22, 0x00, 0x00};
    astia::u8 extended[]        = {0x89, 0x06, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00};
    astia::u8 extended_suffix[] = {
        0x89, 0x0c, 0x00, 0x00, 0x01, 0x05, 0x00, 0x00,
        0x00, 0x05, 0x4c, 0x4e, 0x4b, 0x41, 0x00,
    };
    astia::u8           multiple[] = {0x89, 0x0a, 0x00, 0x00, 0x02, 0x00, 0x00,
                                      0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    resource_descriptor small_descriptor{0x22, false, 1, 2};
    resource_descriptor extended_descriptor{0x89, true, 3, 6};
    resource_descriptor suffix_descriptor{0x89, true, 3, 12};
    resource_descriptor multiple_descriptor{0x89, true, 3, 10};

    ASTIA_CHECK(
        patch_irq(astia::span<astia::u8>(small, sizeof(small)), small_descriptor, 9));
    ASTIA_CHECK(small[1] == 0x00 && small[2] == 0x02);

    ASTIA_CHECK(patch_irq(astia::span<astia::u8>(extended, sizeof(extended)),
                          extended_descriptor, 11));
    ASTIA_CHECK(extended[5] == 0x0b && extended[6] == 0x00 && extended[7] == 0x00 &&
                extended[8] == 0x00);

    ASTIA_CHECK(
        patch_irq(astia::span<astia::u8>(extended_suffix, sizeof(extended_suffix)),
                  suffix_descriptor, 11));
    ASTIA_CHECK(extended_suffix[5] == 0x0b && extended_suffix[6] == 0x00 &&
                extended_suffix[7] == 0x00 && extended_suffix[8] == 0x00);
    ASTIA_CHECK(extended_suffix[9] == 0x05 && extended_suffix[10] == 0x4c &&
                extended_suffix[11] == 0x4e && extended_suffix[12] == 0x4b &&
                extended_suffix[13] == 0x41 && extended_suffix[14] == 0x00);

    ASTIA_CHECK(!patch_irq(astia::span<astia::u8>(multiple, sizeof(multiple)),
                           multiple_descriptor, 5));
    ASTIA_CHECK(
        !patch_irq(astia::span<astia::u8>(small, sizeof(small)), small_descriptor, 0));
    ASTIA_CHECK(
        !patch_irq(astia::span<astia::u8>(small, sizeof(small)), small_descriptor, 16));
}

ASTIA_TEST(acpi_resource_decodes_word_bus_number_range) {
    using astia::acpi::detail::bus_number_range;
    using astia::acpi::detail::decode_bus_number;
    using astia::acpi::detail::resource_descriptor;
    using astia::acpi::detail::resource_iterator;
    using astia::acpi::detail::resource_status;

    const astia::u8 descriptor_bytes[] = {
        0x88, 0x0d, 0x00, 0x02, 0x0c, 0x00, 0x00, 0x00,
        0x05, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x06, 0x00,
    };
    const astia::u8 not_bus[] = {
        0x88, 0x0d, 0x00, 0x00, 0x0c, 0x00, 0x00, 0x00,
        0x05, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x06, 0x00,
    };
    const astia::u8 short_descriptor[] = {
        0x88, 0x0c, 0x00, 0x02, 0x0c, 0x00, 0x00, 0x00,
        0x05, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x06,
    };

    resource_descriptor descriptor{};
    resource_iterator   iterator(
        astia::span<const astia::u8>(descriptor_bytes, sizeof(descriptor_bytes)));
    bus_number_range range{};

    ASTIA_CHECK(iterator.next(descriptor) == resource_status::descriptor);
    ASTIA_CHECK(decode_bus_number(
        astia::span<const astia::u8>(descriptor_bytes, sizeof(descriptor_bytes)),
        descriptor, range));
    ASTIA_CHECK(range.minimum == 5 && range.maximum == 10 && range.length == 6);

    resource_iterator not_bus_iterator(
        astia::span<const astia::u8>(not_bus, sizeof(not_bus)));

    ASTIA_CHECK(not_bus_iterator.next(descriptor) == resource_status::descriptor);
    ASTIA_CHECK(!decode_bus_number(astia::span<const astia::u8>(not_bus, sizeof(not_bus)),
                                   descriptor, range));

    resource_iterator short_iterator(
        astia::span<const astia::u8>(short_descriptor, sizeof(short_descriptor)));

    ASTIA_CHECK(short_iterator.next(descriptor) == resource_status::descriptor);
    ASTIA_CHECK(!decode_bus_number(
        astia::span<const astia::u8>(short_descriptor, sizeof(short_descriptor)),
        descriptor, range));
}

ASTIA_TEST(acpi_resource_rejects_inconsistent_word_bus_ranges) {
    using astia::acpi::detail::bus_number_range;
    using astia::acpi::detail::decode_bus_number;
    using astia::acpi::detail::resource_descriptor;

    astia::u8           bytes[16]{};
    bus_number_range    range{};
    resource_descriptor descriptor{0x88, true, 3, 13};

    store_word_bus_descriptor(bytes, 0x0c, 0, 0, 5, 10, 6);
    ASTIA_CHECK(decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                  descriptor, range));

    store_word_bus_descriptor(bytes, 0xFC, 0, 0, 5, 10, 6);
    ASTIA_CHECK(!decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                   descriptor, range));

    store_word_bus_descriptor(bytes, 0x0c, 0, 1, 5, 10, 6);
    ASTIA_CHECK(!decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                   descriptor, range));

    store_word_bus_descriptor(bytes, 0x0c, 0, 0, 5, 10, 5);
    ASTIA_CHECK(!decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                   descriptor, range));

    store_word_bus_descriptor(bytes, 0x08, 0, 0, 5, 10, 6);
    ASTIA_CHECK(!decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                   descriptor, range));

    store_word_bus_descriptor(bytes, 0x04, 0, 0, 5, 10, 6);
    ASTIA_CHECK(!decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                   descriptor, range));

    store_word_bus_descriptor(bytes, 0x00, 0, 0, 10, 5, 0);
    ASTIA_CHECK(!decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                   descriptor, range));

    store_word_bus_descriptor(bytes, 0x04, 0, 3, 5, 10, 0);
    ASTIA_CHECK(!decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                   descriptor, range));

    store_word_bus_descriptor(bytes, 0x08, 0, 3, 0, 10, 0);
    ASTIA_CHECK(!decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                   descriptor, range));

    store_word_bus_descriptor(bytes, 0x0c, 1, 0, 5, 10, 6);
    ASTIA_CHECK(!decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                   descriptor, range));

    store_word_bus_descriptor(bytes, 0x00, 0, 5, 0, 15, 4);
    ASTIA_CHECK(!decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                   descriptor, range));

    store_word_bus_descriptor(bytes, 0x00, 0, 3, 0, 15, 4);
    ASTIA_CHECK(decode_bus_number(astia::span<const astia::u8>(bytes, sizeof(bytes)),
                                  descriptor, range));
}

ASTIA_TEST(acpi_prt_resolves_direct_and_link_routes) {
    table_image target;

    build_aml_tables(target, prt_aml, sizeof(prt_aml));

    fake_region_io io{};

    target.interpreter.set_region_io({&io, fake_read_region, fake_write_region});

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::prt_route route{};
    auto                           error = astia::acpi::detail::prt_error::none;

    ASTIA_CHECK(astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 0, 1,
                                                       route, error));
    ASTIA_CHECK(route.valid && route.direct && route.irq == 11 && route.gsi == 11);

    ASTIA_CHECK(astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 1, 1,
                                                       route, error));
    ASTIA_CHECK(route.valid && !route.direct && route.irq == 10);
    ASTIA_CHECK(io.ports[0x60] == 10);
    ASTIA_CHECK(io.writes != 0);

    ASTIA_CHECK(astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 0, 2,
                                                       route, error));
    ASTIA_CHECK(route.valid && route.direct && route.irq == 11);

    ASTIA_CHECK(astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 5, 0, 1,
                                                       route, error));
    ASTIA_CHECK(route.valid && route.direct && route.irq == 9);

    ASTIA_CHECK(astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 7, 0, 1,
                                                       route, error));
    ASTIA_CHECK(route.valid && route.direct && route.irq == 12);

    ASTIA_CHECK(astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 1, 1,
                                                       route, error));
    ASTIA_CHECK(route.valid && !route.direct && route.irq == 10);

    ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 3, 0, 1,
                                                        route, error));
    ASTIA_CHECK(error == astia::acpi::detail::prt_error::irq_out_of_range);

    ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 4, 0, 3,
                                                        route, error));
    ASTIA_CHECK(error == astia::acpi::detail::prt_error::link_unselected);

    ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 6, 0, 1,
                                                        route, error));
    ASTIA_CHECK(error == astia::acpi::detail::prt_error::irq_out_of_range);

    ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 9, 0, 4,
                                                        route, error));
    ASTIA_CHECK(error == astia::acpi::detail::prt_error::no_route);

    ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 1, 2, 0, 1,
                                                        route, error));
    ASTIA_CHECK(error == astia::acpi::detail::prt_error::no_prt ||
                error == astia::acpi::detail::prt_error::no_route);
}

ASTIA_TEST(acpi_prt_prefers_selected_crs_over_prs) {
    table_image target;

    build_aml_tables(target, prt_aml, sizeof(prt_aml));

    fake_region_io io{};

    io.ports[0x60] = 11;

    target.interpreter.set_region_io({&io, fake_read_region, fake_write_region});

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::prt_route route{};
    auto                           error = astia::acpi::detail::prt_error::none;

    ASTIA_CHECK(astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 1, 1,
                                                       route, error));
    ASTIA_CHECK(route.valid && !route.direct && route.irq == 11);
    ASTIA_CHECK(io.writes == 0);
}

ASTIA_TEST(acpi_prt_matches_string_root_bridge_hid) {
    table_image target;

    build_aml_tables(target, prt_string_hid_aml, sizeof(prt_string_hid_aml));

    fake_region_io io{};

    target.interpreter.set_region_io({&io, fake_read_region, fake_write_region});

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::prt_route route{};
    auto                           error = astia::acpi::detail::prt_error::none;

    ASTIA_CHECK(astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 5, 0, 1,
                                                       route, error));
    ASTIA_CHECK(route.valid && route.direct && route.irq == 9);
}

ASTIA_TEST(acpi_prt_repeats_link_routing_with_persistent_values) {
    table_image target;

    build_aml_tables(target, prt_persist_aml, sizeof(prt_persist_aml));

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::prt_route route{};
    auto                           error = astia::acpi::detail::prt_error::none;

    for (u32 i = 0; i < 5000; ++i) {
        ASTIA_CHECK(astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 0, 1,
                                                           route, error));
        ASTIA_CHECK(route.valid && !route.direct && route.irq == 10);
    }

    ASTIA_CHECK(target.interpreter.value_count() < 100);
}

ASTIA_TEST(acpi_prt_rejects_short_irq_descriptor) {
    table_image target;

    build_aml_tables(target, prt_short_irq_aml, sizeof(prt_short_irq_aml));

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::prt_route route{};
    auto                           error = astia::acpi::detail::prt_error::none;

    ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 0, 1,
                                                        route, error));
    ASTIA_CHECK(error == astia::acpi::detail::prt_error::malformed_crs);
}

ASTIA_TEST(acpi_prt_rejects_malformed_and_absent_tables) {
    {
        table_image target;

        build_aml_tables(target, prt_malformed_aml, sizeof(prt_malformed_aml));

        ASTIA_CHECK(target.interpreter.build(target.tables));

        astia::acpi::detail::prt_route route{};
        auto                           error = astia::acpi::detail::prt_error::none;

        ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 0,
                                                            1, route, error));
        ASTIA_CHECK(error == astia::acpi::detail::prt_error::malformed_prt);
    }

    {
        table_image target;

        build_aml_tables(target, prt_absent_aml, sizeof(prt_absent_aml));

        ASTIA_CHECK(target.interpreter.build(target.tables));

        astia::acpi::detail::prt_route route{};
        auto                           error = astia::acpi::detail::prt_error::none;

        ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 0,
                                                            1, route, error));
        ASTIA_CHECK(error == astia::acpi::detail::prt_error::no_prt);
    }

    {
        table_image target;

        build_aml_tables(target, name_s5_package, sizeof(name_s5_package));

        ASTIA_CHECK(target.interpreter.build(target.tables));

        astia::acpi::detail::prt_route route{};
        auto                           error = astia::acpi::detail::prt_error::none;

        ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 0,
                                                            1, route, error));
        ASTIA_CHECK(error == astia::acpi::detail::prt_error::no_root_bridge);
    }
}

ASTIA_TEST(acpi_prt_rejects_unknown_root_bus) {
    table_image target;

    build_aml_tables(target, prt_absent_aml, sizeof(prt_absent_aml));

    u8* aml = target.data.bytes + dsdt_offset + 36;

    bool patched = false;

    for (usz i = 0; i + 3 < sizeof(prt_absent_aml); ++i) {
        if (aml[i] == 0x88 && aml[i + 1] == 0x0D && aml[i + 2] == 0x00 &&
            aml[i + 3] == 0x02) {
            aml[i]  = 0x87;
            patched = true;

            break;
        }
    }

    ASTIA_CHECK(patched);
    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::prt_route route{};
    auto                           error = astia::acpi::detail::prt_error::none;

    ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 0, 1,
                                                        route, error));
    ASTIA_CHECK(error == astia::acpi::detail::prt_error::no_root_bridge);
}

ASTIA_TEST(acpi_prt_rejects_root_bridge_crs_without_end_tag) {
    table_image target;

    build_aml_tables(target, prt_aml, sizeof(prt_aml));

    u8* aml = target.data.bytes + dsdt_offset + 36;

    bool patched = false;

    for (usz i = 0; i + 17 < sizeof(prt_aml); ++i) {
        if (aml[i] == 0x88 && aml[i + 1] == 0x0D && aml[i + 2] == 0x00 &&
            aml[i + 3] == 0x02) {
            ASTIA_CHECK(aml[i + 16] == 0x79);

            aml[i + 16] = 0x00;
            patched     = true;

            break;
        }
    }

    ASTIA_CHECK(patched);
    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::prt_route route{};
    auto                           error = astia::acpi::detail::prt_error::none;

    ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 0, 1,
                                                        route, error));
    ASTIA_CHECK(error == astia::acpi::detail::prt_error::no_root_bridge);
}

ASTIA_TEST(acpi_prt_rejects_root_bridge_reserved_general_flags) {
    table_image target;

    build_aml_tables(target, prt_aml, sizeof(prt_aml));

    u8* aml = target.data.bytes + dsdt_offset + 36;

    bool patched = false;

    for (usz i = 0; i + 4 < sizeof(prt_aml); ++i) {
        if (aml[i] == 0x88 && aml[i + 1] == 0x0D && aml[i + 2] == 0x00 &&
            aml[i + 3] == 0x02) {
            ASTIA_CHECK(aml[i + 4] == 0x0C);

            aml[i + 4] = 0x1C;
            patched    = true;

            break;
        }
    }

    ASTIA_CHECK(patched);
    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::prt_route route{};
    auto                           error = astia::acpi::detail::prt_error::none;

    ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 0, 1,
                                                        route, error));
    ASTIA_CHECK(error == astia::acpi::detail::prt_error::no_root_bridge);
}

ASTIA_TEST(acpi_prt_rejects_link_crs_without_end_tag) {
    const aml_blob aml = make_prt_link_fixture(true);
    table_image    target;

    build_aml_tables(target, aml.bytes, aml.length);

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::prt_route route{};
    auto                           error = astia::acpi::detail::prt_error::none;

    ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 1, 1,
                                                        route, error));
    ASTIA_CHECK(error == astia::acpi::detail::prt_error::malformed_crs);
}

ASTIA_TEST(acpi_prt_rejects_link_prs_without_end_tag) {
    const aml_blob aml = make_prt_link_fixture(false);
    table_image    target;

    build_aml_tables(target, aml.bytes, aml.length);

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::prt_route route{};
    auto                           error = astia::acpi::detail::prt_error::none;

    ASTIA_CHECK(!astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 1, 1,
                                                        route, error));
    ASTIA_CHECK(error == astia::acpi::detail::prt_error::malformed_crs);
}

ASTIA_TEST(acpi_aml_evaluates_paths_and_buffers) {
    table_image target;

    build_aml_tables(target, prt_aml, sizeof(prt_aml));

    fake_region_io io{};

    target.interpreter.set_region_io({&io, fake_read_region, fake_write_region});

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::value_id value = astia::acpi::detail::no_value;

    ASTIA_CHECK(target.interpreter.evaluate("\\_SB.PCI0._HID", value));

    u64 hid = 0;

    ASTIA_CHECK(target.interpreter.integer(value, hid));
    ASTIA_CHECK(hid == 0x080AD041u);

    ASTIA_CHECK(target.interpreter.evaluate("\\_SB.LNKA._PRS", value));

    const u8* data = nullptr;

    u32 length = 0;

    ASTIA_CHECK(target.interpreter.buffer(value, data, length));
    ASTIA_CHECK(length == 6);

    ASTIA_CHECK(target.interpreter.evaluate("\\_SB.PCI0._PRT", value));

    const astia::acpi::detail::value* package = nullptr;

    ASTIA_CHECK(target.interpreter.package(value, package));
    ASTIA_CHECK(package != nullptr && package->count == 9);
}

ASTIA_TEST(acpi_aml_method_local_nodes_removed_with_zero_static_values) {
    table_image target;

    build_aml_tables(target, zero_value_aml, sizeof(zero_value_aml));

    ASTIA_CHECK(target.interpreter.build(target.tables));

    const usz nodes = target.interpreter.node_count();

    astia::acpi::detail::value_id value = astia::acpi::detail::no_value;
    astia::acpi::detail::node_id  node  = astia::acpi::detail::no_node;

    u64 number = 0;

    ASTIA_CHECK(target.interpreter.evaluate("\\_SB.M", value));
    ASTIA_CHECK(target.interpreter.integer(value, number));
    ASTIA_CHECK(number == 1);
    ASTIA_CHECK(!target.interpreter.find("\\_SB.TMP", 0, node));
    ASTIA_CHECK(target.interpreter.node_count() == nodes);

    ASTIA_CHECK(target.interpreter.evaluate("\\_SB.M", value));
    ASTIA_CHECK(target.interpreter.integer(value, number));
    ASTIA_CHECK(number == 1);
    ASTIA_CHECK(!target.interpreter.find("\\_SB.TMP", 0, node));
    ASTIA_CHECK(target.interpreter.node_count() == nodes);
}

ASTIA_TEST(acpi_prt_removes_method_local_nodes_after_routing) {
    table_image target;

    build_aml_tables(target, prt_aml, sizeof(prt_aml));

    fake_region_io io{};

    target.interpreter.set_region_io({&io, fake_read_region, fake_write_region});

    ASTIA_CHECK(target.interpreter.build(target.tables));

    const usz nodes = target.interpreter.node_count();

    astia::acpi::detail::prt_route route{};
    auto                           error = astia::acpi::detail::prt_error::none;

    for (u32 i = 0; i < 2000; ++i) {
        ASTIA_CHECK(astia::acpi::detail::resolve_prt_route(target.interpreter, 0, 2, 1, 1,
                                                           route, error));
        ASTIA_CHECK(route.valid && !route.direct && route.irq == 10);
    }

    astia::acpi::detail::node_id node = astia::acpi::detail::no_node;

    ASTIA_CHECK(!target.interpreter.find("\\_SB.LNKA.PRR0", 0, node));
    ASTIA_CHECK(!target.interpreter.find("\\_SB.LNKA.PRRI", 0, node));
    ASTIA_CHECK(target.interpreter.node_count() == nodes);
}

ASTIA_TEST(acpi_aml_method_scope_uses_containing_scope) {
    table_image target;

    build_aml_tables(target, scope_aml, sizeof(scope_aml));

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::value_id value = astia::acpi::detail::no_value;

    u64 number = 0;

    ASTIA_CHECK(target.interpreter.evaluate("\\_SB.PCI0.LNKA.M1", value));
    ASTIA_CHECK(target.interpreter.integer(value, number));
    ASTIA_CHECK(number == 42);

    ASTIA_CHECK(target.interpreter.evaluate("\\_SB.PCI0.LNKA.M2", value));
    ASTIA_CHECK(target.interpreter.integer(value, number));
    ASTIA_CHECK(number == 42);
}

ASTIA_TEST(acpi_aml_pci_config_field_offset_carry_rejects) {
    table_image target;

    build_aml_tables(target, pci_bound_aml, sizeof(pci_bound_aml));

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::value_id value = astia::acpi::detail::no_value;

    ASTIA_CHECK(!target.interpreter.evaluate("\\_SB.PCI0.T", value));
    ASTIA_CHECK(target.interpreter.error() ==
                astia::acpi::detail::aml_error::invalid_value);
}

ASTIA_TEST(acpi_power_legacy_pm1a_plan_writes_s5) {
    table_image target;

    make_fadt(target, false);

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::s5_plan     plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(astia::acpi::detail::build_s5_plan(target.tables, target.interpreter,
                                                   plan, error));
    ASTIA_CHECK(!plan.extended);
    ASTIA_CHECK(plan.pm1a.gas.space == astia::acpi::detail::gas_system_io);
    ASTIA_CHECK(plan.pm1a.gas.address == 0x604);

    write_log log{};

    ASTIA_CHECK(astia::acpi::detail::execute_s5(
        plan, {&log, read_io, record_io, read_memory, record_memory}, error));
    ASTIA_CHECK(log.io_count == 1);
    ASTIA_CHECK(log.io_port[0] == 0x604);
    ASTIA_CHECK(log.io_value[0] == 0x2000);
}

ASTIA_TEST(acpi_power_extended_gas_plan_writes_s5) {
    table_image target;

    make_fadt(target, true);

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::s5_plan     plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(astia::acpi::detail::build_s5_plan(target.tables, target.interpreter,
                                                   plan, error));
    ASTIA_CHECK(plan.extended);
    ASTIA_CHECK(plan.pm1a.gas.address == 0x1234);

    write_log log{};

    ASTIA_CHECK(astia::acpi::detail::execute_s5(
        plan, {&log, read_io, record_io, read_memory, record_memory}, error));
    ASTIA_CHECK(log.io_count == 1);
    ASTIA_CHECK(log.io_port[0] == 0x1234);
    ASTIA_CHECK(log.io_value[0] == 0x2000);
}

ASTIA_TEST(acpi_power_mmio_gas_writes_memory) {
    table_image target;

    make_fadt(target, true);

    u8* fadt = target.data.bytes + fadt_offset;

    fadt[172] = 0;

    store_u64(fadt + 176, 0x1000);
    checksum_table(fadt, 244);

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::s5_plan     plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(astia::acpi::detail::build_s5_plan(target.tables, target.interpreter,
                                                   plan, error));

    write_log log{};

    ASTIA_CHECK(astia::acpi::detail::execute_s5(
        plan, {&log, read_io, record_io, read_memory, record_memory}, error));
    ASTIA_CHECK(log.memory_count == 1);
    ASTIA_CHECK(log.memory_address == 0x1000);
    ASTIA_CHECK(log.memory_value == 0x2000);
    ASTIA_CHECK(log.io_count == 0);
}

ASTIA_TEST(acpi_power_pm1_control_rmw_preserves_non_sleep_bits_io) {
    table_image target;

    make_fadt(target, false, name_s5_nonzero_package, sizeof(name_s5_nonzero_package));

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::s5_plan     plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(astia::acpi::detail::build_s5_plan(target.tables, target.interpreter,
                                                   plan, error));
    ASTIA_CHECK(plan.slp_typa == 5);

    write_log log{};

    log.io_read_value = 0x3E07;

    ASTIA_CHECK(astia::acpi::detail::execute_s5(
        plan, {&log, read_io, record_io, read_memory, record_memory}, error));
    ASTIA_CHECK(log.io_read_count == 1);
    ASTIA_CHECK(log.io_read_port == 0x604);
    ASTIA_CHECK(log.io_count == 1);
    ASTIA_CHECK(log.io_port[0] == 0x604);
    ASTIA_CHECK(log.io_value[0] == 0x3607);
}

ASTIA_TEST(acpi_power_pm1_control_rmw_preserves_non_sleep_bits_memory) {
    table_image target;

    make_fadt(target, true, name_s5_nonzero_package, sizeof(name_s5_nonzero_package));

    u8* fadt = target.data.bytes + fadt_offset;

    fadt[172] = 0;

    store_u64(fadt + 176, 0x1000);
    checksum_table(fadt, 244);

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::s5_plan     plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(astia::acpi::detail::build_s5_plan(target.tables, target.interpreter,
                                                   plan, error));
    ASTIA_CHECK(plan.slp_typa == 5);

    write_log log{};

    log.memory_read_value = 0x0003;

    ASTIA_CHECK(astia::acpi::detail::execute_s5(
        plan, {&log, read_io, record_io, read_memory, record_memory}, error));
    ASTIA_CHECK(log.memory_read_count == 1);
    ASTIA_CHECK(log.memory_read_address == 0x1000);
    ASTIA_CHECK(log.memory_count == 1);
    ASTIA_CHECK(log.memory_address == 0x1000);
    ASTIA_CHECK(log.memory_value == 0x3403);
    ASTIA_CHECK(log.io_count == 0);
}

ASTIA_TEST(acpi_power_pm1_control_read_failure_does_not_write) {
    table_image target;

    make_fadt(target, false);

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::s5_plan     plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(astia::acpi::detail::build_s5_plan(target.tables, target.interpreter,
                                                   plan, error));

    write_log log{};

    log.io_read_ok = false;

    ASTIA_CHECK(!astia::acpi::detail::execute_s5(
        plan, {&log, read_io, record_io, read_memory, record_memory}, error));
    ASTIA_CHECK(error == astia::acpi::detail::power_error::read_failed);
    ASTIA_CHECK(log.io_read_count == 1);
    ASTIA_CHECK(log.io_count == 0);
    ASTIA_CHECK(log.memory_count == 0);
}

ASTIA_TEST(acpi_power_pm1_control_write_failure_reports_error) {
    table_image target;

    make_fadt(target, false);

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::s5_plan     plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(astia::acpi::detail::build_s5_plan(target.tables, target.interpreter,
                                                   plan, error));

    write_log log{};

    log.io_write_ok = false;

    ASTIA_CHECK(!astia::acpi::detail::execute_s5(
        plan, {&log, read_io, record_io, read_memory, record_memory}, error));
    ASTIA_CHECK(error == astia::acpi::detail::power_error::write_failed);
    ASTIA_CHECK(log.io_read_count == 1);
    ASTIA_CHECK(log.io_count == 1);
}

ASTIA_TEST(acpi_power_malformed_gas_rejects) {
    table_image target;

    make_fadt(target, true);

    u8* fadt = target.data.bytes + fadt_offset;

    fadt[173] = 8;

    checksum_table(fadt, 244);

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::s5_plan     plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(!astia::acpi::detail::build_s5_plan(target.tables, target.interpreter,
                                                    plan, error));
    ASTIA_CHECK(error == astia::acpi::detail::power_error::invalid_pm1a);
}

ASTIA_TEST(acpi_power_reset_register_supports_io_and_memory) {
    table_image target;

    make_reset_fadt(target, astia::acpi::detail::gas_system_io, 0x64, 0x0e);

    astia::acpi::detail::reset_plan  plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(astia::acpi::detail::build_reset_plan(target.tables, plan, error));
    ASTIA_CHECK(plan.valid && plan.value == 0x0e);

    reset_log log{};

    ASTIA_CHECK(astia::acpi::detail::execute_reset(
        plan, {&log, record_io8, record_memory8}, error));
    ASTIA_CHECK(log.io_count == 1 && log.io_port == 0x64 && log.io_value == 0x0e);

    make_reset_fadt(target, astia::acpi::detail::gas_system_memory, 0x2000, 0x0f);

    ASTIA_CHECK(astia::acpi::detail::build_reset_plan(target.tables, plan, error));
    ASTIA_CHECK(astia::acpi::detail::execute_reset(
        plan, {&log, record_io8, record_memory8}, error));
    ASTIA_CHECK(log.memory_count == 1 && log.memory_address == 0x2000 &&
                log.memory_value == 0x0f);
}

ASTIA_TEST(acpi_power_reset_register_pci_config_is_spec_valid_but_unsupported) {
    table_image target;

    const u64 config = (7ull << 32) | (2ull << 16) | 0x23;

    make_reset_fadt(target, astia::acpi::detail::gas_pci_configuration, config, 0x0d);

    astia::acpi::detail::reset_plan  plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(!astia::acpi::detail::build_reset_plan(target.tables, plan, error));
    ASTIA_CHECK(error == astia::acpi::detail::power_error::unsupported_address_space);
    ASTIA_CHECK(!plan.valid);

    reset_log log{};

    ASTIA_CHECK(!astia::acpi::detail::execute_reset(
        plan, {&log, record_io8, record_memory8}, error));
    ASTIA_CHECK(log.io_count == 0 && log.memory_count == 0);
}

ASTIA_TEST(acpi_power_reset_register_requires_supported_flag_and_valid_fields) {
    table_image target;

    make_reset_fadt(target, astia::acpi::detail::gas_system_io, 0x64, 0x0e, false);

    astia::acpi::detail::reset_plan  plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(!astia::acpi::detail::build_reset_plan(target.tables, plan, error));
    ASTIA_CHECK(error == astia::acpi::detail::power_error::invalid_reset);

    make_reset_fadt(target, astia::acpi::detail::gas_system_io, 0x64, 0x0e);

    target.data.bytes[fadt_offset + 117] = 16;

    checksum_table(target.data.bytes + fadt_offset, 244);

    ASTIA_CHECK(!astia::acpi::detail::build_reset_plan(target.tables, plan, error));
    ASTIA_CHECK(error == astia::acpi::detail::power_error::unsupported_access_size);

    make_reset_fadt(target, astia::acpi::detail::gas_pci_configuration,
                    (1ull << 48) | (2ull << 32) | 0x23, 0x0d);

    ASTIA_CHECK(!astia::acpi::detail::build_reset_plan(target.tables, plan, error));
    ASTIA_CHECK(error == astia::acpi::detail::power_error::invalid_reset);
}

ASTIA_TEST(acpi_power_reset_register_pci_address_boundaries) {
    table_image target;

    astia::acpi::detail::reset_plan  plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    const auto check_config = [&](u64                              address,
                                  astia::acpi::detail::power_error expected) {
        make_reset_fadt(target, astia::acpi::detail::gas_pci_configuration, address,
                        0x0d);

        ASTIA_CHECK(!astia::acpi::detail::build_reset_plan(target.tables, plan, error));
        ASTIA_CHECK(error == expected);
        ASTIA_CHECK(!plan.valid);
    };

    check_config((31ull << 32) | (7ull << 16) | 0xFFF,
                 astia::acpi::detail::power_error::unsupported_address_space);
    check_config((32ull << 32) | (0ull << 16) | 0,
                 astia::acpi::detail::power_error::invalid_reset);
    check_config((0ull << 32) | (8ull << 16) | 0,
                 astia::acpi::detail::power_error::invalid_reset);
    check_config((0ull << 32) | (0ull << 16) | 0x1000,
                 astia::acpi::detail::power_error::invalid_reset);
    check_config(1ull << 48, astia::acpi::detail::power_error::invalid_reset);

    // A conventional ECAM bus-1 address is not a valid GAS PCI address: the
    // GAS encoding has no bus field and requires segment group 0, bus 0.
    check_config(1ull << 20, astia::acpi::detail::power_error::invalid_reset);
}

ASTIA_TEST(acpi_power_reset_plan_is_independent_of_aml) {
    table_image target;

    make_reset_fadt(target, astia::acpi::detail::gas_system_io, 0x64, 0x0e);

    target.tables.dsdt = {
        astia::span<const u8>(truncated_aml, sizeof(truncated_aml)),
        image_base + dsdt_offset,
    };

    ASTIA_CHECK(!target.interpreter.build(target.tables));

    astia::acpi::detail::reset_plan  plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(astia::acpi::detail::build_reset_plan(target.tables, plan, error));
    ASTIA_CHECK(plan.valid && plan.gas.space == astia::acpi::detail::gas_system_io);
}

ASTIA_TEST(acpi_power_invalid_sleep_type_rejects) {
    table_image target;

    const usz dsdt_length = add_table(target.data, dsdt_offset, "DSDT", 2,
                                      name_s5_invalid, sizeof(name_s5_invalid));
    const usz fadt_length = 116;

    add_table(target.data, fadt_offset, "FACP", 3, nullptr, fadt_length - 36);

    u8* fadt = target.data.bytes + fadt_offset;

    build_fadt_with_dsdt(image_base + dsdt_offset, fadt, fadt_length);

    target.tables.fadt = {
        astia::span<const u8>(fadt, fadt_length),
        image_base + fadt_offset,
    };
    target.tables.dsdt = {
        astia::span<const u8>(target.data.bytes + dsdt_offset, dsdt_length),
        image_base + dsdt_offset,
    };

    ASTIA_CHECK(target.interpreter.build(target.tables));

    astia::acpi::detail::s5_plan     plan{};
    astia::acpi::detail::power_error error = astia::acpi::detail::power_error::none;

    ASTIA_CHECK(!astia::acpi::detail::build_s5_plan(target.tables, target.interpreter,
                                                    plan, error));
    ASTIA_CHECK(error == astia::acpi::detail::power_error::invalid_sleep_type);
}

namespace {
    int shutdown_calls[8]{};
    int shutdown_count = 0;

    void reset_shutdown_log() {
        shutdown_count = 0;

        for (int& call : shutdown_calls) {
            call = 0;
        }
    }

    bool record_handler_1(void*) {
        shutdown_calls[shutdown_count++] = 1;

        return true;
    }

    bool record_handler_2(void*) {
        shutdown_calls[shutdown_count++] = 2;

        return false;
    }

    bool record_handler_3(void*) {
        shutdown_calls[shutdown_count++] = 3;

        return true;
    }

    bool record_handler_4(void*) {
        shutdown_calls[shutdown_count++] = 4;

        return true;
    }

    bool record_handler_5(void*) {
        shutdown_calls[shutdown_count++] = 5;

        return true;
    }

    bool late_registration_ok = true;

    bool record_handler_6(void*) {
        late_registration_ok = astia::shutdown::register_handler(
            astia::shutdown::tier::prepare, "late", record_handler_1);

        shutdown_calls[shutdown_count++] = 6;

        return true;
    }

    bool record_handler_7(void*) {
        shutdown_calls[shutdown_count++] = 7;

        return true;
    }

    bool record_handler_8(void*) {
        shutdown_calls[shutdown_count++] = 8;

        return true;
    }

    bool record_handler_9(void*) {
        shutdown_calls[shutdown_count++] = 9;

        return false;
    }
} // namespace

ASTIA_TEST(acpi_shutdown_tiers_are_ordered_and_failures_continue) {
    astia::shutdown::detail::reset_for_test();
    reset_shutdown_log();

    late_registration_ok = true;

    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::final, "final",
                                                  record_handler_1));
    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::platform,
                                                  "platform", record_handler_5));
    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::prepare,
                                                  "prepare-one", record_handler_2));
    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::prepare,
                                                  "prepare-two", record_handler_3));
    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::flush, "flush",
                                                  record_handler_4));
    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::quiesce,
                                                  "quiesce", record_handler_6));
    ASTIA_CHECK(!astia::shutdown::register_handler(astia::shutdown::tier::final,
                                                   "second-final", record_handler_5));

    ASTIA_CHECK(!astia::shutdown::initiate());
    ASTIA_CHECK(shutdown_count == 6);
    ASTIA_CHECK(shutdown_calls[0] == 2);
    ASTIA_CHECK(shutdown_calls[1] == 3);
    ASTIA_CHECK(shutdown_calls[2] == 4);
    ASTIA_CHECK(shutdown_calls[3] == 6);
    ASTIA_CHECK(shutdown_calls[4] == 5);
    ASTIA_CHECK(shutdown_calls[5] == 1);
    ASTIA_CHECK(!late_registration_ok);
    ASTIA_CHECK(!astia::shutdown::initiate());
    ASTIA_CHECK(!astia::shutdown::register_handler(astia::shutdown::tier::prepare, "late",
                                                   record_handler_1));
}

ASTIA_TEST(acpi_shutdown_requires_platform_handler) {
    astia::shutdown::detail::reset_for_test();
    reset_shutdown_log();

    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::prepare,
                                                  "prepare", record_handler_1));

    ASTIA_CHECK(!astia::shutdown::initiate());
    ASTIA_CHECK(shutdown_count == 1);
}

ASTIA_TEST(acpi_shutdown_final_override_runs_after_tiers_and_skips_registered_final) {
    astia::shutdown::detail::reset_for_test();
    reset_shutdown_log();

    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::final,
                                                  "registered-final", record_handler_8));
    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::platform,
                                                  "platform", record_handler_5));
    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::prepare,
                                                  "prepare", record_handler_1));
    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::flush, "flush",
                                                  record_handler_3));
    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::quiesce,
                                                  "quiesce", record_handler_4));

    ASTIA_CHECK(astia::shutdown::initiate(record_handler_7, nullptr));
    ASTIA_CHECK(shutdown_count == 5);
    ASTIA_CHECK(shutdown_calls[0] == 1);
    ASTIA_CHECK(shutdown_calls[1] == 3);
    ASTIA_CHECK(shutdown_calls[2] == 4);
    ASTIA_CHECK(shutdown_calls[3] == 5);
    ASTIA_CHECK(shutdown_calls[4] == 7);
}

ASTIA_TEST(acpi_shutdown_final_override_failure_stays_best_effort) {
    astia::shutdown::detail::reset_for_test();
    reset_shutdown_log();

    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::final,
                                                  "registered-final", record_handler_8));
    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::platform,
                                                  "platform", record_handler_5));
    ASTIA_CHECK(astia::shutdown::register_handler(astia::shutdown::tier::prepare,
                                                  "prepare", record_handler_1));

    ASTIA_CHECK(!astia::shutdown::initiate(record_handler_9, nullptr));
    ASTIA_CHECK(shutdown_count == 3);
    ASTIA_CHECK(shutdown_calls[0] == 1);
    ASTIA_CHECK(shutdown_calls[1] == 5);
    ASTIA_CHECK(shutdown_calls[2] == 9);
    ASTIA_CHECK(shutdown_calls[3] == 0);
}

namespace {
    constexpr usz mcfg_test_header = 44;
    constexpr usz mcfg_test_entry  = 16;
    constexpr usz mcfg_test_slots  = 4;

    struct mcfg_blob {
        u8  bytes[mcfg_test_header + mcfg_test_entry * mcfg_test_slots]{};
        usz length = mcfg_test_header;
    };

    void mcfg_add(mcfg_blob& blob, u64 base, u16 segment, u8 start, u8 end,
                  u32 reserved = 0) {
        u8* entry = blob.bytes + blob.length;

        store_u64(entry, base);
        store_u16(entry + 8, segment);

        entry[10] = start;
        entry[11] = end;

        store_u32(entry + 12, reserved);

        blob.length += mcfg_test_entry;
    }

    void mcfg_finish(mcfg_blob& blob) {
        blob.bytes[8] = 1;
        blob.bytes[9] = 0;

        store_u32(blob.bytes, astia::acpi::detail::signature("MCFG"));
        store_u32(blob.bytes + 4, static_cast<u32>(blob.length));

        u8 sum = 0;

        for (usz index = 0; index < blob.length; ++index) {
            sum = static_cast<u8>(sum + blob.bytes[index]);
        }

        blob.bytes[9] = static_cast<u8>(0u - sum);
    }

    astia::acpi::detail::table mcfg_table_of(const mcfg_blob& blob) {
        return {astia::span<const u8>(blob.bytes, blob.length), 0};
    }
} // namespace

ASTIA_TEST(acpi_mcfg_parses_valid_windows) {
    mcfg_blob blob{};

    mcfg_add(blob, 0xB0000000ull, 0, 0, 255);
    mcfg_finish(blob);

    astia::acpi::detail::mcfg_table table{};

    ASTIA_CHECK(astia::acpi::detail::parse_mcfg(mcfg_table_of(blob), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::none);
    ASTIA_CHECK(table.count == 1);
    ASTIA_CHECK(table.windows[0].base == 0xB0000000ull);
    ASTIA_CHECK(table.windows[0].segment == 0);
    ASTIA_CHECK(table.windows[0].start_bus == 0);
    ASTIA_CHECK(table.windows[0].end_bus == 255);

    u64 first = 0;
    u64 size  = 0;

    ASTIA_CHECK(astia::hw::pci_ecam_resolve(table.windows[0], first, size) ==
                astia::hw::pci_ecam_window_status::ok);
    ASTIA_CHECK(first == 0xB0000000ull);
    ASTIA_CHECK(size == 0x10000000ull);
}

ASTIA_TEST(acpi_mcfg_parses_multiple_non_overlapping_windows) {
    mcfg_blob blob{};

    mcfg_add(blob, 0xA0000000ull, 0, 0, 63);
    mcfg_add(blob, 0xA0000000ull, 0, 64, 255);
    mcfg_add(blob, 0xC0000000ull, 1, 0, 15);
    mcfg_finish(blob);

    astia::acpi::detail::mcfg_table table{};

    ASTIA_CHECK(astia::acpi::detail::parse_mcfg(mcfg_table_of(blob), table));
    ASTIA_CHECK(table.count == 3);
    ASTIA_CHECK(table.windows[1].segment == 0);
    ASTIA_CHECK(table.windows[1].start_bus == 64);
    ASTIA_CHECK(table.windows[2].segment == 1);

    u64 first = 0;
    u64 size  = 0;

    ASTIA_CHECK(astia::hw::pci_ecam_resolve(table.windows[1], first, size) ==
                astia::hw::pci_ecam_window_status::ok);
    ASTIA_CHECK(first == 0xA4000000ull);
    ASTIA_CHECK(size == 0x0C000000ull);
}

ASTIA_TEST(acpi_mcfg_rejects_bad_header) {
    astia::acpi::detail::mcfg_table table{};
    mcfg_blob                       blob{};

    mcfg_add(blob, 0xB0000000ull, 0, 0, 255);
    mcfg_finish(blob);

    mcfg_blob bad_signature = blob;

    bad_signature.bytes[0] ^= 0xff;

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(mcfg_table_of(bad_signature), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::bad_signature);

    mcfg_blob bad_revision = blob;

    bad_revision.bytes[8] = 2;

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(mcfg_table_of(bad_revision), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::bad_revision);

    mcfg_blob bad_length = blob;

    store_u32(bad_length.bytes + 4, static_cast<u32>(mcfg_test_header + 8));

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(mcfg_table_of(bad_length), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::bad_length);

    mcfg_blob bad_checksum = blob;

    bad_checksum.bytes[10] ^= 0x01;

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(mcfg_table_of(bad_checksum), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::bad_checksum);

    mcfg_blob bad_reserved = blob;

    bad_reserved.bytes[36] = 1;

    mcfg_finish(bad_reserved);

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(mcfg_table_of(bad_reserved), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::reserved_nonzero);

    astia::acpi::detail::table short_table{
        astia::span<const u8>(blob.bytes, mcfg_test_header - 1), 0};

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(short_table, table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::bad_length);
}

ASTIA_TEST(acpi_mcfg_rejects_bad_entry_fields) {
    astia::acpi::detail::mcfg_table table{};

    mcfg_blob bad_range{};

    mcfg_add(bad_range, 0xB0000000ull, 0, 2, 1);
    mcfg_finish(bad_range);

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(mcfg_table_of(bad_range), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::bad_bus_range);

    mcfg_blob bad_alignment{};

    mcfg_add(bad_alignment, 0xB0001000ull, 0, 0, 0);
    mcfg_finish(bad_alignment);

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(mcfg_table_of(bad_alignment), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::misaligned_base);

    mcfg_blob bad_reserved{};

    mcfg_add(bad_reserved, 0xB0000000ull, 0, 0, 0, 1);
    mcfg_finish(bad_reserved);

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(mcfg_table_of(bad_reserved), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::reserved_nonzero);

    mcfg_blob overflow{};

    mcfg_add(overflow, 0xFFFFFFFFFFF00000ull, 0, 0, 2);
    mcfg_finish(overflow);

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(mcfg_table_of(overflow), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::address_overflow);
}

ASTIA_TEST(acpi_mcfg_rejects_duplicate_and_overlapping_windows) {
    astia::acpi::detail::mcfg_table table{};

    mcfg_blob duplicate{};

    mcfg_add(duplicate, 0xB0000000ull, 0, 0, 15);
    mcfg_add(duplicate, 0xB0000000ull, 0, 0, 15);
    mcfg_finish(duplicate);

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(mcfg_table_of(duplicate), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::duplicate);

    mcfg_blob overlapping_bus{};

    mcfg_add(overlapping_bus, 0xA0000000ull, 0, 0, 127);
    mcfg_add(overlapping_bus, 0xA0000000ull, 0, 64, 255);
    mcfg_finish(overlapping_bus);

    ASTIA_CHECK(!astia::acpi::detail::parse_mcfg(mcfg_table_of(overlapping_bus), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::overlap);

    mcfg_blob overlapping_physical{};

    mcfg_add(overlapping_physical, 0xB0000000ull, 0, 0, 0);
    mcfg_add(overlapping_physical, 0xB0000000ull, 1, 0, 0);
    mcfg_finish(overlapping_physical);

    ASTIA_CHECK(
        !astia::acpi::detail::parse_mcfg(mcfg_table_of(overlapping_physical), table));
    ASTIA_CHECK(table.error == astia::acpi::detail::mcfg_error::overlap);
}

ASTIA_TEST(acpi_mcfg_address_calculation_boundaries) {
    const astia::hw::pci_ecam_window window{0xA0000000ull, 0, 0x20, 0x3f};

    u64 first = 0;
    u64 size  = 0;

    ASTIA_CHECK(astia::hw::pci_ecam_resolve(window, first, size) ==
                astia::hw::pci_ecam_window_status::ok);
    ASTIA_CHECK(first == 0xA2000000ull);
    ASTIA_CHECK(size == 0x02000000ull);

    u64 delta = 0;

    ASTIA_CHECK(astia::hw::pci_ecam_offset(window, {0x21, 3, 5}, 0x1fc, 4, delta));
    ASTIA_CHECK(delta == (1ull << 20) + (3ull << 15) + (5ull << 12) + 0x1fc);

    ASTIA_CHECK(astia::hw::pci_ecam_offset(window, {0x3f, 31, 7}, 0xffc, 4, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x3f, 31, 7}, 0xffd, 4, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x3f, 31, 7}, 0x1000, 1, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x3f, 31, 7}, 0x100, 3, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x1f, 0, 0}, 0, 4, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x40, 0, 0}, 0, 4, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x20, 32, 0}, 0, 4, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x20, 0, 8}, 0, 4, delta));
}
