#include "handoff.hpp"

#include <astia/core/endian.hpp>

#include "board.hpp"

namespace astia::boot::sparc::sun4m::handoff {
    namespace {
        namespace platform = astia::plat::sparc_sun4m;

        // Sun romvec v0 field offsets (struct linux_romvec in OpenBIOS
        // arch/sparc32/openprom.h).  Every member is one 32-bit cell.
        constexpr u32 romvec_magic_offset   = 0x00;
        constexpr u32 romvec_version_offset = 0x04;
        constexpr u32 romvec_plugin_offset  = 0x08;
        constexpr u32 romvec_print_offset   = 0x0c;
        constexpr u32 romvec_nodeops_offset = 0x1c;
        constexpr u32 romvec_putchar_offset = 0x54;

        // struct linux_nodeops field offsets.
        constexpr u32 nodeops_nextnode_offset = 0x00;
        constexpr u32 nodeops_child_offset    = 0x04;
        constexpr u32 nodeops_proplen_offset  = 0x08;
        constexpr u32 nodeops_getprop_offset  = 0x0c;

        constexpr u32 no_node     = 0xffffffffu;
        constexpr u32 node_budget = 512;
        constexpr u32 depth_limit = 16;
        constexpr u32 reg_buffer  = 64;
        constexpr u32 name_buffer = 64;

        using next_node_fn       = int (*)(int);
        using child_fn           = int (*)(int);
        using property_length_fn = int (*)(int, const char*);
        using get_property_fn    = int (*)(int, const char*, char*);

        u32 load_u32(u32 address) {
            return astia::core::be<u32>::load(
                reinterpret_cast<const void*>(static_cast<astia::usz>(address)));
        }

        bool within_prom(u32 address) {
            return address >= platform::prom_client_base &&
                   (address - platform::prom_client_base) < platform::prom_client_window;
        }

        bool string_equals(const char* left, const char* right) {
            while (*left != '\0' && *left == *right) {
                ++left;
                ++right;
            }

            return *left == *right;
        }

        struct walker {
            next_node_fn       next_node;
            child_fn           child;
            property_length_fn property_length;
            get_property_fn    get_property;
            boot_info*         info;
            u32                address_cells;
            u32                size_cells;
            u32                visited;
            error              result;

            /// Read a property into `buffer`; the caller terminates strings.
            bool read_property(u32 node, const char* name, char* buffer, u32 capacity,
                               u32& length) {
                const int property_size = property_length(static_cast<int>(node), name);

                if (property_size <= 0 || static_cast<u32>(property_size) > capacity)
                    return false;

                if (get_property(static_cast<int>(node), name, buffer) < 0)
                    return false;

                length = static_cast<u32>(property_size);

                return true;
            }

            bool read_string(u32 node, const char* name, char* buffer, u32 capacity) {
                u32 length = 0;

                if (!read_property(node, name, buffer, capacity - 1, length)) {
                    buffer[0] = '\0';

                    return false;
                }

                buffer[length] = '\0';

                return true;
            }

            /// Translate one `reg` entry of the 2/1 address shape used by the
            /// OpenBIOS sun4m tree; returns false when the high cell is set.
            bool translate(const char* cells, u32& address, u32& size) const {
                const u32 high = astia::core::be<u32>::load(cells);
                const u32 low  = astia::core::be<u32>::load(cells + 4);

                size = astia::core::be<u32>::load(cells + 8);

                if (high != 0)
                    return false;

                address = low;

                return true;
            }

            void handle_memory(u32 node);
            void handle_zs(u32 node);
            void handle_counter(u32 node);
            void handle_interrupt(u32 node);
            void visit(u32 node, u32 depth);
        };

        void walker::handle_memory(u32 node) {
            char reg[reg_buffer]{};
            u32  length = 0;

            if (!read_property(node, "reg", reg, reg_buffer, length))
                return;

            const u32 cells       = address_cells + size_cells;
            const u32 entry_bytes = cells * 4;

            if (cells != 3 || length == 0 || (length % entry_bytes) != 0) {
                result = error::bad_memory_range;

                return;
            }

            for (u32 offset = 0; offset < length; offset += entry_bytes) {
                u32 base = 0;
                u32 size = 0;

                if (!translate(reg + offset, base, size)) {
                    result = error::bad_memory_range;

                    return;
                }

                if (size == 0 || (base & 0xfff) != 0 || (size & 0xfff) != 0 ||
                    base > 0xffffffffu - size) {
                    result = error::bad_memory_range;

                    return;
                }

                if (info->memory_count == max_memory_ranges) {
                    result = error::memory_overflow;

                    return;
                }

                info->memory[info->memory_count++] = memory_range{base, size};
            }
        }

        void walker::handle_zs(u32 node) {
            char reg[reg_buffer]{};
            u32  length = 0;

            if (!read_property(node, "reg", reg, reg_buffer, length))
                return;

            for (u32 offset = 0; offset + 12 <= length; offset += 12) {
                u32 address = 0;
                u32 size    = 0;

                if (!translate(reg + offset, address, size))
                    continue;

                if (platform::obio_base + address != platform::escc_ttya_base || size < 8)
                    continue;

                info->console_base = platform::escc_ttya_base;

                char prom_address[4]{};
                u32  prom_length = 0;

                if (read_property(node, "address", prom_address, sizeof(prom_address),
                                  prom_length) &&
                    prom_length == 4) {
                    const u32 mapped = astia::core::be<u32>::load(prom_address);

                    if (within_prom(mapped))
                        info->console_prom_address = mapped;
                }
            }
        }

        void walker::handle_counter(u32 node) {
            char reg[reg_buffer]{};
            u32  length = 0;

            if (!read_property(node, "reg", reg, reg_buffer, length))
                return;

            for (u32 offset = 0; offset + 12 <= length; offset += 12) {
                u32 address = 0;
                u32 size    = 0;

                if (!translate(reg + offset, address, size))
                    continue;

                if (platform::obio_base + address == platform::system_timer_base &&
                    size >= 0x10)
                    info->timer_base = platform::system_timer_base;
            }
        }

        void walker::handle_interrupt(u32 node) {
            char reg[reg_buffer]{};
            u32  length = 0;

            if (!read_property(node, "reg", reg, reg_buffer, length))
                return;

            for (u32 offset = 0; offset + 12 <= length; offset += 12) {
                u32 address = 0;
                u32 size    = 0;

                if (!translate(reg + offset, address, size))
                    continue;

                if (size < platform::interrupt_window)
                    continue;

                if (platform::obio_base + address == platform::interrupt_cpu_base)
                    info->interrupt_cpu_base = platform::interrupt_cpu_base;
                else if (platform::obio_base + address == platform::interrupt_master_base)
                    info->interrupt_master_base = platform::interrupt_master_base;
            }
        }

        void walker::visit(u32 node, u32 depth) {
            if (result != error::none)
                return;

            if (depth > depth_limit) {
                result = error::tree_too_deep;

                return;
            }

            if (++visited > node_budget) {
                result = error::node_budget_exhausted;

                return;
            }

            char name[name_buffer]{};

            read_string(node, "name", name, name_buffer);

            if (string_equals(name, "memory"))
                handle_memory(node);
            else if (string_equals(name, "zs"))
                handle_zs(node);
            else if (string_equals(name, "counter"))
                handle_counter(node);
            else if (string_equals(name, "interrupt"))
                handle_interrupt(node);

            for (u32 current = static_cast<u32>(child(static_cast<int>(node)));
                 current != 0 && current != no_node;
                 current = static_cast<u32>(next_node(static_cast<int>(current)))) {
                visit(current, depth + 1);
            }
        }
    } // namespace

    error parse(u32 romvec_pointer, boot_info& info) {
        info = boot_info{};

        if (romvec_pointer == 0)
            return error::null_pointer;

        if ((romvec_pointer & 3) != 0)
            return error::misaligned;

        if (!within_prom(romvec_pointer))
            return error::outside_prom;

        info.romvec = romvec_pointer;
        info.magic  = load_u32(romvec_pointer + romvec_magic_offset);

        if (info.magic != romvec_magic)
            return error::bad_magic;

        info.rom_version     = load_u32(romvec_pointer + romvec_version_offset);
        info.plugin_revision = load_u32(romvec_pointer + romvec_plugin_offset);
        info.print_revision  = load_u32(romvec_pointer + romvec_print_offset);
        info.putchar         = load_u32(romvec_pointer + romvec_putchar_offset);

        if (info.putchar == 0 || !within_prom(info.putchar))
            return error::outside_prom;

        const u32 nodeops = load_u32(romvec_pointer + romvec_nodeops_offset);
        if (nodeops == 0)
            return error::null_pointer;

        if ((nodeops & 3) != 0)
            return error::misaligned;

        if (!within_prom(nodeops))
            return error::outside_prom;

        walker tree{};

        tree.next_node = reinterpret_cast<next_node_fn>(
            static_cast<astia::usz>(load_u32(nodeops + nodeops_nextnode_offset)));
        tree.child = reinterpret_cast<child_fn>(
            static_cast<astia::usz>(load_u32(nodeops + nodeops_child_offset)));
        tree.property_length = reinterpret_cast<property_length_fn>(
            static_cast<astia::usz>(load_u32(nodeops + nodeops_proplen_offset)));
        tree.get_property = reinterpret_cast<get_property_fn>(
            static_cast<astia::usz>(load_u32(nodeops + nodeops_getprop_offset)));
        tree.info   = &info;
        tree.result = error::none;

        if (tree.next_node == nullptr || tree.child == nullptr ||
            tree.property_length == nullptr || tree.get_property == nullptr)
            return error::bad_nodeops;

        const u32 root = static_cast<u32>(tree.next_node(0));

        if (root == 0 || root == no_node)
            return error::no_root;

        info.root_node = root;

        // The root node carries the tree-wide address shape and the CPU clock.
        char cells[16]{};
        u32  cells_length = 0;

        if (!tree.read_property(root, "#address-cells", cells, sizeof(cells),
                                cells_length) ||
            cells_length != 4)
            return error::no_address_cells;

        tree.address_cells = astia::core::be<u32>::load(cells);

        if (!tree.read_property(root, "#size-cells", cells, sizeof(cells),
                                cells_length) ||
            cells_length != 4)
            return error::no_address_cells;

        tree.size_cells = astia::core::be<u32>::load(cells);

        if (tree.address_cells != 2 || tree.size_cells != 1)
            return error::bad_address_cells;

        char clock[4]{};

        if (!tree.read_property(root, "clock-frequency", clock, sizeof(clock),
                                cells_length) ||
            cells_length != 4)
            return error::no_cpu_clock;

        info.cpu_clock_hz = astia::core::be<u32>::load(clock);

        if (info.cpu_clock_hz == 0 || info.cpu_clock_hz > 1000000000u)
            return error::bad_cpu_clock;

        for (u32 current = static_cast<u32>(tree.child(static_cast<int>(root)));
             current != 0 && current != no_node;
             current = static_cast<u32>(tree.next_node(static_cast<int>(current)))) {
            tree.visit(current, 0);
        }

        if (tree.result != error::none)
            return tree.result;

        if (info.memory_count == 0)
            return error::no_memory;

        if (info.console_base == 0)
            return error::no_console;

        if (info.timer_base == 0)
            return error::no_timer;

        if (info.interrupt_cpu_base == 0 || info.interrupt_master_base == 0)
            return error::no_interrupt_controller;

        return error::none;
    }

    const char* describe(error value) {
        switch (value) {
        case error::none:
            return "none";
        case error::null_pointer:
            return "null-pointer";
        case error::misaligned:
            return "misaligned";
        case error::outside_prom:
            return "outside-prom";
        case error::bad_magic:
            return "bad-magic";
        case error::bad_nodeops:
            return "bad-nodeops";
        case error::no_root:
            return "no-root";
        case error::no_address_cells:
            return "no-address-cells";
        case error::bad_address_cells:
            return "bad-address-cells";
        case error::no_memory:
            return "no-memory";
        case error::bad_memory_range:
            return "bad-memory-range";
        case error::memory_overflow:
            return "memory-overflow";
        case error::no_console:
            return "no-console";
        case error::no_timer:
            return "no-timer";
        case error::no_interrupt_controller:
            return "no-interrupt-controller";
        case error::no_cpu_clock:
            return "no-cpu-clock";
        case error::bad_cpu_clock:
            return "bad-cpu-clock";
        case error::node_budget_exhausted:
            return "node-budget-exhausted";
        case error::tree_too_deep:
            return "tree-too-deep";
        }

        return "unknown";
    }
} // namespace astia::boot::sparc::sun4m::handoff
