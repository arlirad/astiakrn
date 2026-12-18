#include "multiboot.hpp"

#include <astia/arch/layout.hpp>
#include <astia/mm/memory_map.hpp>

namespace astia::boot::i686::pc {
    namespace {
        constexpr u32 flag_memory  = 1u << 0;
        constexpr u32 flag_cmdline = 1u << 2;
        constexpr u32 flag_mods    = 1u << 3;
        constexpr u32 flag_mmap    = 1u << 6;

        // Multiboot1 information structure, up to the modules.
        struct [[gnu::packed]] multiboot_info {
            u32 flags;
            u32 mem_lower;
            u32 mem_upper;
            u32 boot_device;
            u32 cmdline;
            u32 mods_count;
            u32 mods_addr;
            u32 syms[4];
            u32 mmap_length;
            u32 mmap_addr;
        };

        struct [[gnu::packed]] multiboot_module {
            u32 start;
            u32 end;
            u32 string;
            u32 reserved;
        };

        struct [[gnu::packed]] multiboot_mmap_entry {
            u32 size;
            u64 base;
            u64 length;
            u32 type;
        };

        u32 read_u32(u32 address) {
            return *reinterpret_cast<const volatile u32*>(static_cast<usz>(address));
        }

        mm::memory_type translate_type(u32 type) {
            switch (type) {
            case 1:
                return mm::memory_type::usable;
            case 3:
                return mm::memory_type::acpi_reclaimable;
            case 4:
                return mm::memory_type::acpi_nvs;
            case 5:
                return mm::memory_type::unusable;
            default:
                return mm::memory_type::reserved;
            }
        }

        /// NUL-terminated string length, bounded by `limit`.
        u32 bounded_length(u32 address, u32 limit) {
            const auto* bytes = reinterpret_cast<const char*>(static_cast<usz>(address));

            u32 length = 0;

            while (length < limit && bytes[length] != '\0') {
                ++length;
            }

            return length;
        }
    } // namespace

    bool parse_multiboot1(u32 address, boot_info& out) {
        if (address == 0)
            return false;

        // The structure is loader-provided and may be unaligned.
        const u32 flags       = read_u32(address + 0);
        const u32 mem_lower   = read_u32(address + 4);
        const u32 mem_upper   = read_u32(address + 8);
        const u32 cmdline     = read_u32(address + 16);
        const u32 mods_count  = read_u32(address + 20);
        const u32 mods_addr   = read_u32(address + 24);
        const u32 mmap_length = read_u32(address + 44);
        const u32 mmap_addr   = read_u32(address + 48);

        boot_info parsed{};

        if ((flags & flag_mmap) != 0 && mmap_length != 0 && mmap_addr != 0) {
            u32 offset = 0;

            while (offset + sizeof(multiboot_mmap_entry) <= mmap_length) {
                const auto* entry = reinterpret_cast<const multiboot_mmap_entry*>(
                    static_cast<usz>(mmap_addr) + offset);

                if (entry->size < 20 || entry->size > mmap_length - offset)
                    return false;

                parsed.memory.add(entry->base, entry->length,
                                  translate_type(entry->type));

                offset += entry->size + sizeof(entry->size);
            }
        }
        else if ((flags & flag_memory) != 0) {
            // Classic layout: KiB below 1 MiB and above 1 MiB, no holes.
            parsed.memory.add(0, static_cast<u64>(mem_lower) * 1024ull,
                              mm::memory_type::usable);
            parsed.memory.add(0x100000, static_cast<u64>(mem_upper) * 1024ull,
                              mm::memory_type::usable);
        }
        else {
            return false;
        }

        // The i686 kernel addresses 32 bits with a 4 GiB PAE direct map:
        // memory above it is unreachable, so the frame allocator must never
        // see it (a frame there would truncate in a 32-bit CR3 or table
        // pointer).
        parsed.memory.clip(astia::arch::direct_map_limit);

        if ((flags & flag_cmdline) != 0 && cmdline != 0)
            parsed.cmdline = reinterpret_cast<const char*>(static_cast<usz>(cmdline));

        // Loader-owned low-memory structures: the information block, the
        // memory map, the command line and the module table.  They sit in
        // RAM the map calls usable, so the frame allocator must not take
        // them.  One span covers them all.
        u32 owned_begin = address;
        u32 owned_end   = address + sizeof(multiboot_info);

        if ((flags & flag_mmap) != 0 && mmap_addr != 0) {
            if (mmap_addr < owned_begin)
                owned_begin = mmap_addr;

            if (mmap_addr + mmap_length > owned_end)
                owned_end = mmap_addr + mmap_length;
        }

        if ((flags & flag_cmdline) != 0 && cmdline != 0) {
            if (cmdline < owned_begin)
                owned_begin = cmdline;

            const u32 end = cmdline + bounded_length(cmdline, 4096) + 1;
            if (end > owned_end)
                owned_end = end;
        }

        if ((flags & flag_mods) != 0 && mods_count != 0 && mods_addr != 0) {
            const u32 mods_end = mods_addr + mods_count * sizeof(multiboot_module);

            if (mods_addr < owned_begin)
                owned_begin = mods_addr;

            if (mods_end > owned_end)
                owned_end = mods_end;

            // The first module is the initrd by the same convention the PVH
            // path uses; the rest are ordinary loader modules.
            for (u32 index = 0; index < mods_count; ++index) {
                const auto* module = reinterpret_cast<const multiboot_module*>(
                    static_cast<usz>(mods_addr) + index * sizeof(multiboot_module));

                if (module->end < module->start)
                    return false;

                const module_info value{module->start,
                                        static_cast<u64>(module->end) - module->start};

                if (index == 0)
                    parsed.initrd = value;
                else if (parsed.module_count < max_modules)
                    parsed.modules[parsed.module_count++] = value;
            }
        }

        parsed.boot_data = {owned_begin, static_cast<u64>(owned_end) - owned_begin};

        out = parsed;

        return true;
    }
} // namespace astia::boot::i686::pc
