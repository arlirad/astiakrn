#pragma once

// Handoff from the UEFI (UKI) stub to the kernel.
//
// The stub runs as a PE32+ EFI application with the Microsoft x64 ABI, so
// this header must stay free of kernel includes: both sides compile it with
// different toolchains and ABIs.  Plain fixed-width types only, and the
// layout is the ABI.
//
// The stub fills the structure in memory the kernel can reach through its
// early identity map, then jumps to the kernel's EFI entry point with a
// pointer to it.  The boot step detects the magic, translates the regions
// into astia::boot::boot_info and copies anything that must outlive the
// stub's own memory.

namespace astia::boot {
    inline constexpr unsigned int efi_handoff_magic       = 0x554b4931; // "UKI1"
    inline constexpr unsigned int efi_handoff_version     = 1;
    inline constexpr unsigned int efi_handoff_max_regions = 128;

    /// How the kernel should treat a region.  The stub has already applied
    /// the EFI rules: boot services and loader memory is only usable after
    /// ExitBootServices, which happens before the jump.
    enum class efi_region_kind : unsigned int {
        usable = 0,
        reserved,
        acpi_reclaim,
        acpi_nvs,
        mmio,
    };

    struct efi_memory_region {
        unsigned long long base;
        unsigned long long size;
        efi_region_kind    kind;
        unsigned int       reserved;
    };

    struct efi_handoff {
        unsigned int       magic;
        unsigned int       version;
        unsigned int       region_count;
        unsigned int       reserved;
        unsigned long long rsdp;
        unsigned long long frame_buffer;
        unsigned int       width;
        unsigned int       height;
        /// Stride in bytes.
        unsigned int pitch;
        /// 0 = RGBX8888, 1 = BGRX8888; the stub normalises GOP's pixel
        /// format (including bitmask modes) to these two.
        unsigned int       pixel_format;
        unsigned long long initrd_base;
        unsigned long long initrd_size;
        /// Physical address of the NUL-terminated command line, 0 if absent.
        unsigned long long cmdline;
        efi_memory_region  regions[efi_handoff_max_regions];
    };

    static_assert(sizeof(efi_memory_region) == 24);
    static_assert(__builtin_offsetof(efi_handoff, regions) == 72);
} // namespace astia::boot
