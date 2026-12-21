#include "handoff.hpp"

#include <astia/arch/armv7/entropy.hpp>
#include <astia/boot/fdt.hpp>

#include "board.hpp"

namespace astia::boot::armv7::sun4i {
    namespace {
        using namespace astia::plat::sun4i;

        constexpr u32 atags_core    = 0x54410001;
        constexpr u32 atags_mem     = 0x54410002;
        constexpr u32 atags_cmdline = 0x54410009;
        constexpr u32 atags_initrd2 = 0x54420005;
        constexpr u32 fdt_magic     = 0xd00dfeed;

        /// Largest window a handoff blob may occupy below DRAM end.
        constexpr u32 max_window = 0x100000;

        constexpr u64 dram_end = ram_base + ram_window;

        bool in_ram(u64 address, u64 size) {
            return address >= ram_base && size <= ram_window &&
                   address + size >= address && address + size <= dram_end;
        }

        u32 read_le32(const u8* bytes) {
            return static_cast<u32>(bytes[0]) | (static_cast<u32>(bytes[1]) << 8) |
                   (static_cast<u32>(bytes[2]) << 16) |
                   (static_cast<u32>(bytes[3]) << 24);
        }

        u32 read_be32(const u8* bytes) {
            return (static_cast<u32>(bytes[0]) << 24) |
                   (static_cast<u32>(bytes[1]) << 16) |
                   (static_cast<u32>(bytes[2]) << 8) | static_cast<u32>(bytes[3]);
        }

        bool equal_text(const char* first, const char* second) {
            while (*first != '\0' && *first == *second) {
                ++first;
                ++second;
            }

            return *first == *second;
        }

        bool starts_with(const char* text, const char* prefix) {
            while (*prefix != '\0') {
                if (*text != *prefix)
                    return false;

                ++text;
                ++prefix;
            }

            return true;
        }

        /// Copy a NUL-terminated string of at most `length` bytes, stopping at
        /// the terminator or the destination capacity.
        void copy_text(const char* source, u32 length, char* destination, u32 capacity) {
            u32 index = 0;

            while (index + 1 < capacity && index < length && source[index] != '\0') {
                destination[index] = source[index];

                ++index;
            }

            destination[index] = '\0';
        }

        void add_memory(boot_info& info, u64 base, u64 size) {
            if (size == 0 || info.memory_count >= max_memory_regions ||
                !in_ram(base, size))
                return;

            info.memory[info.memory_count++] = {base, size};
        }

        void parse_atags(const u8* blob, u32 window, boot_info& info) {
            u32 offset = 0;
            u32 tags   = 0;

            while (offset + 8 <= window && tags < 256) {
                // An ATAG size counts 32-bit words, including the size and
                // tag words themselves; ATAG_END is the only zero-size tag.
                const u32 words = read_le32(blob + offset);
                const u32 tag   = read_le32(blob + offset + 4);

                if (tag == 0 || words < 2 || words > (window - offset) / 4)
                    break;

                const u32 size = words * 4;

                switch (tag) {
                case atags_core:
                    info.kind = handoff_kind::atags;

                    break;
                case atags_mem:
                    if (size >= 16)
                        add_memory(info, read_le32(blob + offset + 12),
                                   read_le32(blob + offset + 8));

                    break;
                case atags_initrd2:
                    if (size >= 16) {
                        const u64 initrd_base = read_le32(blob + offset + 8);
                        const u64 initrd_size = read_le32(blob + offset + 12);

                        if (in_ram(initrd_base, initrd_size))
                            info.initrd = {initrd_base, initrd_size};
                    }

                    break;
                case atags_cmdline:
                    copy_text(reinterpret_cast<const char*>(blob + offset + 8), size - 8,
                              info.cmdline, cmdline_capacity);
                    break;
                default:
                    break;
                }

                offset += size;

                ++tags;
            }
        }

        /// Interprets the nodes the A10 cares about from an untrusted FDT:
        /// the memory nodes, the UART0 console and the /chosen handoff data.
        class handoff_visitor final : public astia::boot::fdt::visitor {
            public:
            handoff_visitor(boot_info& info, u64 uart_base)
                : info_(info), uart_base_(uart_base) {}

            bool begin_node(const astia::boot::fdt::node& value) override {
                node_        = value;
                memory_node_ = starts_with(value.name, "memory");
                chosen_node_ = equal_text(value.path, "/chosen");
                uart_node_ =
                    starts_with(value.name, "uart") || starts_with(value.name, "serial");
                uart_compatible_ = false;

                return true;
            }

            bool property(const astia::boot::fdt::property& value) override {
                if (equal_text(value.name, "device_type"))
                    memory_node_ = memory_node_ || text_is(value, "memory");

                if (equal_text(value.name, "compatible") && uart_node_)
                    uart_compatible_ =
                        astia::boot::fdt::compatible_contains(value, "snps,dw-apb-uart");

                if (equal_text(value.name, "reg"))
                    read_reg(value);

                if (chosen_node_)
                    read_chosen(value);

                return true;
            }

            bool end_node(const astia::boot::fdt::node&) override {
                return true;
            }

            private:
            /// Compare a property that should be one NUL-terminated string.
            /// The terminator must lie inside the property length, so a
            /// malformed blob cannot make the comparison read past it.
            static bool text_is(const astia::boot::fdt::property& value,
                                const char*                       text) {
                u32 index = 0;

                while (index < value.length && text[index] != '\0') {
                    if (value.value[index] != static_cast<astia::u8>(text[index]))
                        return false;

                    ++index;
                }

                return index < value.length && text[index] == '\0';
            }

            void read_reg(const astia::boot::fdt::property& value) {
                astia::boot::fdt::address_range ranges[max_memory_regions]{};

                u32 count = 0;

                if (!astia::boot::fdt::decode_reg(node_, value, ranges,
                                                  max_memory_regions, count))
                    return;

                if (memory_node_) {
                    for (u32 index = 0; index < count; ++index) {
                        add_memory(info_, ranges[index].base, ranges[index].size);
                    }
                }
                else if (uart_node_ && uart_compatible_ && count >= 1 &&
                         ranges[0].base == uart_base_ && ranges[0].size >= uart0_size) {
                    info_.console = {ranges[0].base, ranges[0].size};
                }
            }

            void read_chosen(const astia::boot::fdt::property& value) {
                if (equal_text(value.name, "bootargs")) {
                    copy_text(reinterpret_cast<const char*>(value.value), value.length,
                              info_.cmdline, cmdline_capacity);
                }
                else if (equal_text(value.name, "linux,initrd-start")) {
                    initrd_start_ = be_value(value);
                    initrd_seen_ |= 0x1u;
                }
                else if (equal_text(value.name, "linux,initrd-end")) {
                    initrd_end_ = be_value(value);
                    initrd_seen_ |= 0x2u;
                }
                else if (equal_text(value.name, "rng-seed")) {
                    // The bootloader's per-boot entropy, if it provides one.
                    // QEMU's cubieboard machine has no FDT of its own, so
                    // this only fires when the handed-over DTB carries it.
                    astia::arch::armv7::install_boot_random_seed(value.value,
                                                                 value.length);
                }

                if (initrd_seen_ == 0x3u && initrd_end_ > initrd_start_ &&
                    in_ram(initrd_start_, initrd_end_ - initrd_start_))
                    info_.initrd = {initrd_start_, initrd_end_ - initrd_start_};
            }

            static u64 be_value(const astia::boot::fdt::property& value) {
                u64 result = 0;

                for (u32 index = 0; index < value.length && index < 8; ++index) {
                    result = (result << 8) | value.value[index];
                }

                return result;
            }

            boot_info&             info_;
            u64                    uart_base_ = 0;
            astia::boot::fdt::node node_{};
            bool                   memory_node_     = false;
            bool                   chosen_node_     = false;
            bool                   uart_node_       = false;
            bool                   uart_compatible_ = false;
            u64                    initrd_start_    = 0;
            u64                    initrd_end_      = 0;
            u32                    initrd_seen_     = 0;
        };

        void parse_fdt(const u8* blob, u32 window, boot_info& info) {
            const u32 totalsize = read_be32(blob + 4);
            if (totalsize > window)
                return;

            handoff_visitor visitor{info, uart0_base};

            if (astia::boot::fdt::walk(blob, window, visitor) !=
                astia::boot::fdt::error::none)
                return;

            info.kind     = handoff_kind::fdt;
            info.dtb_size = totalsize;
            info.dtb_base = static_cast<u64>(reinterpret_cast<usz>(blob));
        }

        /// Settle the DRAM extent the MMU and heap placement use.
        void finalize(boot_info& info) {
            u64 limit = ram_base;

            for (u32 index = 0; index < info.memory_count; ++index) {
                const u64 end = info.memory[index].base + info.memory[index].size;
                if (end > limit)
                    limit = end;
            }

            info.ram_limit = info.memory_count == 0 ? ram_base + qemu_default_ram : limit;
        }
    } // namespace

    void parse_blob(const u8* blob, u32 window, boot_info& info) {
        info = {};

        if (blob != nullptr && window >= 8) {
            if (read_be32(blob) == fdt_magic)
                parse_fdt(blob, window, info);
            else if (read_le32(blob + 4) == atags_core)
                parse_atags(blob, window, info);
        }

        finalize(info);
    }

    void parse(u32 hint, boot_info& info) {
        // Only read the pointer when it is aligned and inside DRAM; the
        // blob's own totags/totalsize then bound every access.
        if (hint != 0 && (hint & 3u) == 0 && in_ram(hint, 8)) {
            const u64 remaining = dram_end - hint;
            const u32 window =
                remaining < max_window ? static_cast<u32>(remaining) : max_window;

            parse_blob(reinterpret_cast<const u8*>(static_cast<u64>(hint)), window, info);

            return;
        }

        info = {};

        finalize(info);
    }
} // namespace astia::boot::armv7::sun4i
