#include "handoff.hpp"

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

        constexpr u64 dram_end = ram_base + ram_window;

        bool in_ram(u64 address, u64 size) {
            return address >= ram_base && size <= ram_window &&
                   address + size >= address && address + size <= dram_end;
        }

        u32 read_le32(u64 address) {
            return *reinterpret_cast<const volatile u32*>(address);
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

        void copy_text(const char* source, char* destination, u32 capacity) {
            u32 index = 0;

            while (index + 1 < capacity && source[index] != '\0') {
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

        void parse_atags(u32 hint, boot_info& info) {
            u64 address = hint;
            u32 tags    = 0;

            while (address + 8 <= dram_end && tags < 256) {
                const u32 size = read_le32(address);
                const u32 tag  = read_le32(address + 4);

                if (tag == 0 || size < 8 || (size & 3u) != 0 || address + size > dram_end)
                    break;

                switch (tag) {
                case atags_core:
                    info.kind = handoff_kind::atags;
                    break;
                case atags_mem:
                    if (size >= 16)
                        add_memory(info, read_le32(address + 12), read_le32(address + 8));
                    break;
                case atags_initrd2:
                    if (size >= 16) {
                        const u64 initrd_base = read_le32(address + 8);
                        const u64 initrd_size = read_le32(address + 12);

                        if (in_ram(initrd_base, initrd_size))
                            info.initrd = {initrd_base, initrd_size};
                    }
                    break;
                case atags_cmdline:
                    copy_text(reinterpret_cast<const char*>(address + 8), info.cmdline,
                              cmdline_capacity);
                    break;
                default:
                    break;
                }

                address += size;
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
            static bool text_is(const astia::boot::fdt::property& value,
                                const char*                       text) {
                return value.length == 0
                           ? false
                           : equal_text(reinterpret_cast<const char*>(value.value), text);
            }

            void read_reg(const astia::boot::fdt::property& value) {
                astia::boot::fdt::address_range ranges[max_memory_regions]{};
                u32                             count = 0;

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
                    const char* text = reinterpret_cast<const char*>(value.value);
                    char        terminated[cmdline_capacity]{};
                    u32         index = 0;

                    while (index + 1 < cmdline_capacity && index < value.length &&
                           text[index] != '\0') {
                        terminated[index] = text[index];

                        ++index;
                    }

                    copy_text(terminated, info_.cmdline, cmdline_capacity);
                }
                else if (equal_text(value.name, "linux,initrd-start")) {
                    initrd_start_ = be_value(value);
                    initrd_seen_ |= 0x1u;
                }
                else if (equal_text(value.name, "linux,initrd-end")) {
                    initrd_end_ = be_value(value);
                    initrd_seen_ |= 0x2u;
                }

                if (initrd_seen_ == 0x3u && initrd_end_ > initrd_start_ &&
                    in_ram(initrd_start_, initrd_end_ - initrd_start_)) {
                    info_.initrd = {initrd_start_, initrd_end_ - initrd_start_};
                }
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

        void parse_fdt(u32 hint, boot_info& info) {
            const u32 totalsize =
                read_be32(reinterpret_cast<const u8*>(static_cast<u64>(hint)) + 4);

            if (!in_ram(hint, totalsize))
                return;

            const u32 window = totalsize < 0x100000u ? 0x100000u : totalsize;

            handoff_visitor visitor{info, uart0_base};

            if (astia::boot::fdt::walk(
                    reinterpret_cast<const u8*>(static_cast<u64>(hint)), window,
                    visitor) != astia::boot::fdt::error::none) {
                return;
            }

            info.kind     = handoff_kind::fdt;
            info.dtb_size = totalsize;
        }
    } // namespace

    void parse(u32 hint, boot_info& info) {
        info = {};

        if (hint != 0 && (hint & 3u) == 0 && in_ram(hint, 8)) {
            const auto* bytes = reinterpret_cast<const u8*>(static_cast<u64>(hint));

            if (read_be32(bytes) == fdt_magic)
                parse_fdt(hint, info);
            else if (read_le32(static_cast<u64>(hint) + 4) == atags_core)
                parse_atags(hint, info);
        }

        u64 limit = ram_base;

        for (u32 index = 0; index < info.memory_count; ++index) {
            const u64 end = info.memory[index].base + info.memory[index].size;

            if (end > limit)
                limit = end;
        }

        info.ram_limit = info.memory_count == 0 ? ram_base + qemu_default_ram : limit;
    }
} // namespace astia::boot::armv7::sun4i
