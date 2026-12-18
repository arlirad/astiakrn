#include <astia/arch/pci_config.hpp>

#include "../src/arch/riscv32/pci_ecam.hpp"
#include "support/test.hpp"

// ECAM geometry for the riscv32 PCIe host bridge: the offsets follow the
// PCIe BDF layout and every out-of-bounds access is rejected before the port
// dereferences a device address.
namespace {
    using astia::arch::pci_bdf;
    using astia::arch::riscv32::ecam_offset;
    using astia::arch::riscv32::ecam_window;
    using astia::arch::riscv32::invalid_offset;

    // Bus 0 only, as mapped on QEMU virt.
    constexpr ecam_window window{0x30000000ull, 0x100000ull, 0, 0};

    ASTIA_TEST(riscv32_ecam_offsets_follow_the_bdf_layout) {
        ASTIA_CHECK(ecam_offset(window, {0, 1, 0}, 0x10, 4) == (1u << 15) + 0x10);
        ASTIA_CHECK(ecam_offset(window, {0, 0, 7}, 0xffc, 4) == (7u << 12) + 0xffc);

        // One 4 KiB page per function.
        ASTIA_CHECK((ecam_offset(window, {0, 3, 2}, 0, 4) & 0xfffu) == 0);
    }

    ASTIA_TEST(riscv32_ecam_bounds_reject_bad_accesses) {
        ASTIA_CHECK(ecam_offset(window, {1, 0, 0}, 0, 4) == invalid_offset);
        ASTIA_CHECK(ecam_offset(window, {0, 32, 0}, 0, 4) == invalid_offset);
        ASTIA_CHECK(ecam_offset(window, {0, 0, 8}, 0, 4) == invalid_offset);
        ASTIA_CHECK(ecam_offset(window, {0, 0, 0}, 0x1000, 1) == invalid_offset);
        ASTIA_CHECK(ecam_offset(window, {0, 0, 0}, 0xffe, 4) == invalid_offset);

        // The last dword of the window fits; nothing beyond it does.
        ASTIA_CHECK(ecam_offset(window, {0, 31, 7}, 0xffc, 4) != invalid_offset);

        // A window that is not page aligned or too small for its buses is
        // never used.
        ASTIA_CHECK(ecam_offset(ecam_window{}, {0, 0, 0}, 0, 4) == invalid_offset);
        ASTIA_CHECK(ecam_offset(ecam_window{0x30000001ull, 0x100000ull, 0, 0}, {0, 0, 0},
                                0, 4) == invalid_offset);
        ASTIA_CHECK(ecam_offset(ecam_window{0x30000000ull, 0x80000ull, 0, 0}, {0, 0, 0},
                                0, 4) == invalid_offset);
    }

    ASTIA_TEST(riscv32_ecam_byte_access_stays_inside_the_function_page) {
        // The three trailing bytes of a function page are reachable byte-wise
        // even though a dword access there would cross into the next
        // function: the pointer is the dword-aligned base plus (offset & 3).
        constexpr pci_bdf address{0, 1, 0};

        ASTIA_CHECK(ecam_offset(window, address, 0xffd, 1) == (1u << 15) + 0xffc);
        ASTIA_CHECK(ecam_offset(window, address, 0xfff, 1) == (1u << 15) + 0xffc);
        ASTIA_CHECK(ecam_offset(window, address, 0xffd, 4) == invalid_offset);
    }
} // namespace
