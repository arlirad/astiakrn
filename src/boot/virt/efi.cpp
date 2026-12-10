// UKI stub handoff parsing.
//
// The stub describes firmware state in astia::boot::efi_handoff and jumps to
// the kernel with a pointer to it.  The structure lives in the first GiB, so
// the early identity map can read it; nothing here allocates.

#include <astia/boot/efi_handoff.hpp>
#include <astia/boot/virt/efi.hpp>

namespace astia::boot::virt {
    namespace {
        constexpr usz cmdline_capacity = 256;

        char cmdline_storage[cmdline_capacity];

        mm::memory_type translate(efi_region_kind kind) {
            switch (kind) {
            case efi_region_kind::usable:
                return mm::memory_type::usable;
            case efi_region_kind::acpi_reclaim:
                return mm::memory_type::acpi_reclaimable;
            case efi_region_kind::acpi_nvs:
                return mm::memory_type::acpi_nvs;
            case efi_region_kind::mmio:
                return mm::memory_type::mmio;
            case efi_region_kind::reserved:
                break;
            }

            return mm::memory_type::reserved;
        }

        void copy_cmdline(span<const u8> memory, u64 address, boot_info& out) {
            if (address == 0 || address < memory.address())
                return;

            const u64 offset = address - memory.address();

            if (offset >= static_cast<u64>(memory.size()))
                return;

            const char* text = reinterpret_cast<const char*>(address);

            const usz limit = memory.size() - static_cast<usz>(offset);

            usz length = 0;

            while (length < limit && length + 1 < cmdline_capacity &&
                   text[length] != '\0') {
                ++length;
            }

            if (length == limit || text[length] != '\0')
                return;

            for (usz i = 0; i <= length; ++i) {
                cmdline_storage[i] = text[i];
            }

            out.cmdline = cmdline_storage;
        }

        void copy_framebuffer(const efi_handoff& handoff, boot_info& out) {
            if (handoff.frame_buffer == 0 || handoff.width == 0 || handoff.height == 0 ||
                handoff.pitch == 0)
                return;

            framebuffer_pixel_format format = framebuffer_pixel_format::rgbx8888;

            switch (handoff.pixel_format) {
            case 0:
                format = framebuffer_pixel_format::rgbx8888;

                break;
            case 1:
                format = framebuffer_pixel_format::bgrx8888;

                break;
            default:
                // Bitmask and blt-only modes have no matching kernel format.
                return;
            }

            out.framebuffer.physical_address = handoff.frame_buffer;
            out.framebuffer.width            = handoff.width;
            out.framebuffer.height           = handoff.height;
            out.framebuffer.pitch            = handoff.pitch;
            out.framebuffer.pixel_format     = format;
        }
    } // namespace

    bool is_efi_handoff(span<const u8> handoff) {
        if (handoff.size() < sizeof(u32))
            return false;

        u32 magic = 0;

        __builtin_memcpy(&magic, handoff.data(), sizeof(magic));

        return magic == efi_handoff_magic;
    }

    bool parse_efi_handoff(span<const u8> memory, span<const u8> mapped, boot_info& out) {
        if (memory.size() < sizeof(efi_handoff))
            return false;

        efi_handoff handoff{};

        __builtin_memcpy(&handoff, memory.data(), sizeof(handoff));

        if (handoff.magic != efi_handoff_magic ||
            handoff.version != efi_handoff_version ||
            handoff.region_count > efi_handoff_max_regions)
            return false;

        for (unsigned int i = 0; i < handoff.region_count; ++i) {
            const efi_memory_region& region = handoff.regions[i];

            if (region.size == 0)
                continue;

            if (region.base > ~u64{0} - region.size)
                return false;

            if (!out.memory.try_add(region.base, region.size, translate(region.kind)))
                return false;
        }

        out.rsdp   = handoff.rsdp;
        out.initrd = {handoff.initrd_base, handoff.initrd_size};

        copy_framebuffer(handoff, out);
        copy_cmdline(mapped, handoff.cmdline, out);

        return true;
    }
} // namespace astia::boot::virt
