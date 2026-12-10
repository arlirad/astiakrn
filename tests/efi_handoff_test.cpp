#include <astia/boot/efi_handoff.hpp>
#include <astia/boot/virt/efi.hpp>

#include "test.hpp"

#include <cstring>

namespace {
    using byte = unsigned char;

    constexpr astia::usz buffer_size    = 0x4000;
    constexpr astia::usz handoff_offset = 0x3000;
    constexpr astia::usz cmdline_offset = 0x1000;

    /* The command line sits below the handoff on purpose: the early identity
     * map starts at physical zero, not at the handoff address. */
    struct fixture {
        byte storage[buffer_size]{};

        fixture() {
            auto* handoff =
                reinterpret_cast<astia::boot::efi_handoff*>(storage + handoff_offset);

            handoff->magic   = astia::boot::efi_handoff_magic;
            handoff->version = astia::boot::efi_handoff_version;
        }

        astia::boot::efi_handoff* handoff() {
            return reinterpret_cast<astia::boot::efi_handoff*>(storage + handoff_offset);
        }

        void set_cmdline(const char* text) {
            std::strcpy(reinterpret_cast<char*>(storage + cmdline_offset), text);

            handoff()->cmdline = reinterpret_cast<astia::u64>(storage + cmdline_offset);
        }

        astia::span<const astia::u8> handoff_span() const {
            return astia::span<const astia::u8>(storage + handoff_offset,
                                                sizeof(astia::boot::efi_handoff));
        }

        astia::span<const astia::u8> memory_span() const {
            return astia::span<const astia::u8>(storage, sizeof storage);
        }
    };
} // namespace

ASTIA_TEST(efi_handoff_reads_cmdline_below_the_handoff) {
    fixture                image;
    astia::boot::boot_info info;

    image.set_cmdline("console=ttyS0 --init /sbin/init");

    ASTIA_CHECK(astia::boot::virt::parse_efi_handoff(image.handoff_span(),
                                                     image.memory_span(), info));
    ASTIA_CHECK(info.cmdline != nullptr);
    ASTIA_CHECK(std::strcmp(info.cmdline, "console=ttyS0 --init /sbin/init") == 0);
}

ASTIA_TEST(efi_handoff_rejects_cmdline_outside_the_identity_map) {
    fixture                image;
    astia::boot::boot_info info;

    image.set_cmdline("console=ttyS0");

    image.handoff()->cmdline = buffer_size;

    ASTIA_CHECK(astia::boot::virt::parse_efi_handoff(image.handoff_span(),
                                                     image.memory_span(), info));
    ASTIA_CHECK(info.cmdline == nullptr);
}

ASTIA_TEST(efi_handoff_rejects_unterminated_cmdline) {
    fixture                image;
    astia::boot::boot_info info;

    std::memset(image.storage + cmdline_offset, 'x', 0x20);

    image.handoff()->cmdline =
        reinterpret_cast<astia::u64>(image.storage + cmdline_offset);

    /* The mapped span ends inside the unterminated text, so the scan hits its
     * limit without finding a NUL. */
    const astia::span<const astia::u8> mapped(image.storage, cmdline_offset + 0x20);

    ASTIA_CHECK(astia::boot::virt::parse_efi_handoff(image.handoff_span(), mapped, info));
    ASTIA_CHECK(info.cmdline == nullptr);
}

ASTIA_TEST(efi_handoff_keeps_mmio_out_of_the_direct_map) {
    fixture                image;
    astia::boot::boot_info info;

    image.handoff()->region_count = 1;
    image.handoff()->regions[0]   = {0xe0000000, 0x10000000,
                                     astia::boot::efi_region_kind::mmio, 0};

    ASTIA_CHECK(astia::boot::virt::parse_efi_handoff(image.handoff_span(),
                                                     image.memory_span(), info));
    ASTIA_CHECK(info.memory.count() == 1);
    ASTIA_CHECK(info.memory[0].type == astia::mm::memory_type::mmio);
    ASTIA_CHECK(!astia::mm::direct_map_type(info.memory[0].type));
}
