#include "fdt.hpp"

#include <astia/core/endian.hpp>

namespace astia::boot::pseries {
    namespace {
        namespace devtree = astia::boot::fdt;

        constexpr u32 max_depth                  = 64;
        constexpr u32 max_reg_entries            = 8;
        constexpr u32 min_htab_shift             = 18;
        constexpr u32 max_htab_shift             = 46;
        constexpr u32 pseries_htab_divisor_shift = 7;

        bool text_equals(const char* first, const char* second) {
            while (*first != '\0' && *first == *second) {
                ++first;
                ++second;
            }

            return *first == *second;
        }

        void copy_text(char* destination, u32 capacity, const char* source) {
            if (destination == nullptr || capacity == 0)
                return;

            u32 index = 0;

            while (source[index] != '\0' && index + 1 < capacity) {
                destination[index] = source[index];

                ++index;
            }

            destination[index] = '\0';
        }

        bool ascii_equals(const u8* value, u32 length, const char* expected) {
            // Device-tree strings are NUL terminated inside the property.
            if (length > 0 && value[length - 1] == '\0')
                --length;

            u32 index = 0;

            while (index < length && expected[index] != '\0') {
                if (value[index] != static_cast<u8>(expected[index]))
                    return false;

                ++index;
            }

            return index == length && expected[index] == '\0';
        }

        bool ascii_starts_with(const u8* value, u32 length, const char* prefix) {
            u32 index = 0;

            while (index < length && prefix[index] != '\0') {
                if (value[index] != static_cast<u8>(prefix[index]))
                    return false;

                ++index;
            }

            return prefix[index] == '\0';
        }

        u32 count_leading_zeros(u64 value) {
            if (value == 0)
                return 64;

            u32 count = 0;

            while ((value & (1ULL << 63)) == 0) {
                value <<= 1;

                ++count;
            }

            return count;
        }

        u32 log2_floor(u64 value) {
            return 63 - count_leading_zeros(value);
        }

        /// Big-endian cell run as one integer; up to eight cells (64 bits).
        u64 read_cells(const u8* value, u32 cells) {
            u64 result = 0;

            for (u32 index = 0; index < cells && index < 8; ++index) {
                result = (result << 32) | astia::core::be<u32>::load(value + index * 4);
            }

            return result;
        }

        u32 htab_shift_for_memory(u64 bytes) {
            if (bytes == 0)
                return min_htab_shift;

            u32 memshift = log2_floor(bytes);

            // Round up to the next power of two.  Values at or above 2^63
            // saturate: the exponent cannot grow past 63.
            if (memshift < 63 && bytes > (1ULL << memshift))
                ++memshift;

            if (memshift < pseries_htab_divisor_shift)
                return min_htab_shift;

            // QEMU pseries sizes the HPT at 1/128 of RAM, rounded up, with the
            // architected 256 KiB minimum and a 64 TiB maximum.
            u32 shift = memshift - pseries_htab_divisor_shift;
            if (shift < min_htab_shift)
                shift = min_htab_shift;

            if (shift > max_htab_shift)
                shift = max_htab_shift;

            return shift;
        }

        struct node_state {
            u32                  address_cells       = 2;
            u32                  size_cells          = 1;
            bool                 is_memory           = false;
            bool                 is_hvterm           = false;
            bool                 is_uart             = false;
            bool                 is_pci              = false;
            bool                 has_reg             = false;
            u64                  reg_base            = 0;
            u64                  reg_size            = 0;
            const u8*            reg_value           = nullptr;
            u32                  reg_length          = 0;
            const u8*            available_value     = nullptr;
            u32                  available_length    = 0;
            u32                  reg_shift           = 0;
            u32                  reg_io_width        = 1;
            u32                  clock_frequency     = 0;
            u32                  bus_first           = 0;
            u32                  bus_last            = 0;
            bool                 has_bus_range       = false;
            u32                  child_address_cells = 3;
            u32                  child_size_cells    = 2;
            boot_info::pci_range ranges[boot_info::max_pci_ranges]{};
            u32                  range_count       = 0;
            u32                  dma_address_cells = 2;
            u32                  dma_size_cells    = 2;
            const u8*            dma_window_value  = nullptr;
            u32                  dma_window_length = 0;
            u32                  ddw_tokens[3]{};
            bool                 has_ddw            = false;
            u32                  path_length_before = 0;
        };

        /// Decode the PHB `ranges` property with the inherited parent cells
        /// and the node's own child cells.  Each entry is
        /// [child address, parent address, size]; the first child cell of a
        /// PCI address carries the space code in its top bits.
        void decode_pci_ranges(node_state& state, const devtree::property& value) {
            const u32 parent_cells = state.address_cells;
            const u32 child_cells  = state.child_address_cells;
            const u32 size_cells   = state.child_size_cells;

            if (child_cells < 1 || child_cells > 3 || parent_cells < 1 ||
                parent_cells > 2 || size_cells < 1 || size_cells > 2)
                return;

            const u32 entry_cells = parent_cells + child_cells + size_cells;
            const u32 entry_bytes = entry_cells * 4;

            if (entry_bytes == 0)
                return;

            for (u32 offset = 0; offset + entry_bytes <= value.length &&
                                 state.range_count < boot_info::max_pci_ranges;
                 offset += entry_bytes) {
                const u8* entry = value.value + offset;

                boot_info::pci_range range{};

                range.flags       = astia::core::be<u32>::load(entry);
                range.pci_address = read_cells(entry + 4, child_cells - 1);
                range.cpu_address = read_cells(entry + child_cells * 4, parent_cells);
                range.size =
                    read_cells(entry + (child_cells + parent_cells) * 4, size_cells);

                if (range.size != 0)
                    state.ranges[state.range_count++] = range;
            }
        }

        class pseries_visitor final : public devtree::visitor {
            public:
            explicit pseries_visitor(boot_info& info) : info_(info) {}

            bool begin_node(const devtree::node& value) override {
                if (depth_ >= max_depth)
                    return false;

                node_state& state = stack_[depth_];

                state               = node_state{};
                state.address_cells = value.address_cells;
                state.size_cells    = value.size_cells;

                {
                    u32 name_length = 0;

                    while (value.name[name_length] != '\0') {
                        ++name_length;
                    }

                    state.is_pci = ascii_starts_with(
                        reinterpret_cast<const u8*>(value.name), name_length, "pci@");
                }

                state.path_length_before = path_length_;

                copy_text(path_, sizeof path_, value.path);

                path_length_ = 0;

                while (path_[path_length_] != '\0')
                    ++path_length_;

                ++depth_;

                return true;
            }

            bool property(const devtree::property& value) override {
                if (depth_ == 0)
                    return false;

                node_state& state = stack_[depth_ - 1];

                if (text_equals(path_, "/chosen")) {
                    if (text_equals(value.name, "stdout-path") ||
                        (text_equals(value.name, "linux,stdout-path") &&
                         info_.stdout_path[0] == '\0')) {
                        if (!read_string(value, info_.stdout_path, console_path_capacity))
                            return false;
                    }

                    if (text_equals(value.name, "bootargs") &&
                        !read_string(value, info_.cmdline, console_path_capacity))
                        return false;

                    // QEMU pseries advertises the initrd in /chosen; the
                    // registers are only a fallback.
                    if (text_equals(value.name, "linux,initrd-start") &&
                        !read_cells(value, info_.initrd_start))
                        return false;

                    if (text_equals(value.name, "linux,initrd-end") &&
                        !read_cells(value, info_.initrd_end))
                        return false;
                }

                if (text_equals(value.name, "device_type") &&
                    ascii_equals(value.value, value.length, "memory")) {
                    state.is_memory = true;
                }

                if (text_equals(value.name, "compatible")) {
                    if (compatible_equals(value, "hvterm1") ||
                        compatible_equals(value, "IBM,hvterm1"))
                        state.is_hvterm = true;

                    if (compatible_prefix(value, "ns16550"))
                        state.is_uart = true;
                }

                if (text_equals(path_, "/rtas") && value.length >= 4) {
                    // /rtas carries the firmware image size and one token
                    // property per RTAS function.
                    const u32 cell = astia::core::be<u32>::load(value.value);

                    if (text_equals(value.name, "linux,rtas-base"))
                        info_.rtas_base = cell;
                    else if (text_equals(value.name, "linux,rtas-entry"))
                        info_.rtas_entry = cell;
                    else if (text_equals(value.name, "rtas-size"))
                        info_.rtas_size = cell;
                    else if (text_equals(value.name, "ibm,read-pci-config"))
                        info_.rtas_read_pci_config_token = cell;
                    else if (text_equals(value.name, "ibm,write-pci-config"))
                        info_.rtas_write_pci_config_token = cell;
                }

                if (text_equals(value.name, "reg")) {
                    state.has_reg    = true;
                    state.reg_value  = value.value;
                    state.reg_length = value.length;

                    decode_first_reg(state);
                }

                if (text_equals(value.name, "available")) {
                    state.available_value  = value.value;
                    state.available_length = value.length;
                }

                if (text_equals(value.name, "ibm,pft-size")) {
                    if (value.length >= 8)
                        info_.htab_shift = astia::core::be<u32>::load(value.value + 4);
                    else if (value.length == 4)
                        info_.htab_shift = astia::core::be<u32>::load(value.value);
                }

                if (text_equals(value.name, "timebase-frequency") && value.length == 4) {
                    info_.timebase_frequency = astia::core::be<u32>::load(value.value);
                }

                if (text_equals(value.name, "reg-shift") && value.length == 4)
                    state.reg_shift = astia::core::be<u32>::load(value.value);

                if (text_equals(value.name, "reg-io-width") && value.length == 4)
                    state.reg_io_width = astia::core::be<u32>::load(value.value);

                if (text_equals(value.name, "clock-frequency") && value.length == 4)
                    state.clock_frequency = astia::core::be<u32>::load(value.value);

                // The PHB bus range bounds the configuration addresses the
                // firmware accepts (one MiB of config space per bus).
                if (state.is_pci && text_equals(value.name, "bus-range") &&
                    value.length >= 8) {
                    state.bus_first     = astia::core::be<u32>::load(value.value);
                    state.bus_last      = astia::core::be<u32>::load(value.value + 4);
                    state.has_bus_range = true;
                }

                if (state.is_pci && text_equals(value.name, "#address-cells") &&
                    value.length == 4) {
                    state.child_address_cells = astia::core::be<u32>::load(value.value);
                }

                if (state.is_pci && text_equals(value.name, "#size-cells") &&
                    value.length == 4) {
                    state.child_size_cells = astia::core::be<u32>::load(value.value);
                }

                if (state.is_pci && text_equals(value.name, "ranges"))
                    decode_pci_ranges(state, value);

                // The DMA window address/size cell counts precede the window
                // property in practice, but decode the window at end_node so
                // the order in the blob cannot matter.
                if (state.is_pci && text_equals(value.name, "ibm,#dma-address-cells") &&
                    value.length == 4) {
                    state.dma_address_cells = astia::core::be<u32>::load(value.value);
                }

                if (state.is_pci && text_equals(value.name, "ibm,#dma-size-cells") &&
                    value.length == 4) {
                    state.dma_size_cells = astia::core::be<u32>::load(value.value);
                }

                if (state.is_pci && text_equals(value.name, "ibm,dma-window")) {
                    state.dma_window_value  = value.value;
                    state.dma_window_length = value.length;
                }

                if (state.is_pci && text_equals(value.name, "ibm,ddw-applicable") &&
                    value.length >= 12) {
                    for (u32 token = 0; token < 3; ++token) {
                        state.ddw_tokens[token] =
                            astia::core::be<u32>::load(value.value + token * 4);
                    }

                    state.has_ddw = true;
                }

                return true;
            }

            bool end_node(const devtree::node& value) override {
                if (depth_ == 0)
                    return false;

                node_state& state = stack_[depth_ - 1];

                if (state.is_pci && info_.pci_node_count < boot_info::max_pci_nodes) {
                    boot_info::pci_node& entry = info_.pci_nodes[info_.pci_node_count++];

                    copy_text(entry.path, sizeof entry.path, value.path);

                    entry.reg_length    = state.reg_length;
                    entry.bus_first     = state.bus_first;
                    entry.bus_last      = state.bus_last;
                    entry.has_bus_range = state.has_bus_range;
                    entry.range_count   = state.range_count;
                    entry.has_ddw       = state.has_ddw;

                    for (u32 token = 0; token < 3; ++token) {
                        entry.ddw_tokens[token] = state.ddw_tokens[token];
                    }

                    for (u32 range = 0; range < state.range_count; ++range) {
                        entry.ranges[range] = state.ranges[range];
                    }

                    // ibm,dma-window: LIOBN, bus address, size, with the
                    // address/size cell counts advertised by the node.
                    const u32 dma_address_cells = state.dma_address_cells;
                    const u32 dma_size_cells    = state.dma_size_cells;

                    if (state.dma_window_value != nullptr && dma_address_cells >= 1 &&
                        dma_address_cells <= 2 && dma_size_cells >= 1 &&
                        dma_size_cells <= 2 &&
                        state.dma_window_length >=
                            4 + 4 * (dma_address_cells + dma_size_cells)) {
                        entry.dma_liobn =
                            astia::core::be<u32>::load(state.dma_window_value);
                        entry.dma_bus_base = ::astia::boot::pseries::read_cells(
                            state.dma_window_value + 4, dma_address_cells);
                        entry.dma_size = ::astia::boot::pseries::read_cells(
                            state.dma_window_value + 4 + dma_address_cells * 4,
                            dma_size_cells);
                        entry.has_dma_window = entry.dma_size != 0;
                    }

                    for (u32 cell = 0; cell < 4 && (cell + 1) * 4 <= state.reg_length;
                         ++cell) {
                        entry.cells[cell] =
                            astia::core::be<u32>::load(state.reg_value + cell * 4);
                    }
                }

                if (text_equals(value.path, "/rtas")) {
                    info_.rtas_present = true;

                    if (state.has_reg) {
                        info_.rtas_base = state.reg_base;
                        info_.rtas_size = static_cast<u32>(state.reg_size);
                    }
                }

                if (state.has_reg) {
                    const devtree::node     owner{value.path, value.name, value.depth,
                                              state.address_cells, state.size_cells};
                    const devtree::property reg{"reg", state.reg_value, state.reg_length};

                    if (state.is_memory)
                        append_memory(owner, reg, state);

                    if (state.is_hvterm || state.is_uart)
                        append_console(value.path, state);
                }

                path_length_        = state.path_length_before;
                path_[path_length_] = '\0';

                --depth_;

                return true;
            }

            private:
            bool read_string(const devtree::property& value, char* destination,
                             u32 capacity) {
                u32 index = 0;

                while (index < value.length && value.value[index] != '\0') {
                    if (index + 1 >= capacity)
                        return false;

                    destination[index] = static_cast<char>(value.value[index]);

                    ++index;
                }

                if (index == value.length)
                    return false;

                destination[index] = '\0';

                return true;
            }

            /// Decode a big-endian 1- or 2-cell property into an integer.
            bool read_cells(const devtree::property& value, u64& result) {
                if (value.length == 4) {
                    result = core::be<u32>::load(value.value);

                    return true;
                }

                if (value.length == 8) {
                    result = (static_cast<u64>(core::be<u32>::load(value.value)) << 32) |
                             core::be<u32>::load(value.value + 4);

                    return true;
                }

                return false;
            }

            bool compatible_equals(const devtree::property& value, const char* expected) {
                u32 index = 0;

                while (index < value.length) {
                    const u32 start = index;

                    while (index < value.length && value.value[index] != '\0') {
                        ++index;
                    }

                    if (index == value.length)
                        return false;

                    if (ascii_equals(value.value + start, index - start, expected))
                        return true;

                    ++index;
                }

                return false;
            }

            bool compatible_prefix(const devtree::property& value, const char* prefix) {
                u32 index = 0;

                while (index < value.length) {
                    const u32 start = index;

                    while (index < value.length && value.value[index] != '\0') {
                        ++index;
                    }

                    if (index == value.length)
                        return false;

                    if (ascii_starts_with(value.value + start, index - start, prefix))
                        return true;

                    ++index;
                }

                return false;
            }

            void decode_first_reg(node_state& state) {
                const devtree::node     owner{path_, "", depth_ - 1, state.address_cells,
                                          state.size_cells};
                const devtree::property reg{"reg", state.reg_value, state.reg_length};

                if (owner.size_cells == 0) {
                    // /vdevice children have #size-cells = 0: reg is only the
                    // address.  The shared decode_reg requires a size cell, so
                    // read the address cells directly (still core::be).
                    if (state.reg_length != owner.address_cells * 4)
                        return;

                    u64 base = 0;

                    for (u32 index = 0; index < owner.address_cells; ++index) {
                        base = (base << 32) |
                               astia::core::be<u32>::load(state.reg_value + index * 4);
                    }

                    state.reg_base = base;
                    state.reg_size = 0;

                    return;
                }

                devtree::address_range ranges[max_reg_entries]{};

                u32 count = 0;

                if (!devtree::decode_reg(owner, reg, ranges, max_reg_entries, count))
                    return;

                state.reg_base = ranges[0].base;
                state.reg_size = ranges[0].size;
            }

            void append_memory(const devtree::node& owner, const devtree::property& reg,
                               const node_state& state) {
                devtree::address_range ranges[max_reg_entries]{};

                u32 count = 0;

                // The /memory "available" property already excludes firmware,
                // the hypervisor HPT and other reserved holes; prefer it over
                // the raw reg extent when the firmware provides it.
                const devtree::property available{"available", state.available_value,
                                                  state.available_length};

                if (available.value != nullptr &&
                    devtree::decode_reg(owner, available, ranges, max_reg_entries,
                                        count)) {
                }
                else if (!devtree::decode_reg(owner, reg, ranges, max_reg_entries,
                                              count)) {
                    return;
                }

                for (u32 index = 0; index < count; ++index) {
                    if (info_.memory_count >= max_memory_ranges)
                        return;

                    info_.memory[info_.memory_count].base = ranges[index].base;
                    info_.memory[info_.memory_count].size = ranges[index].size;

                    ++info_.memory_count;
                }
            }

            void append_console(const char* path, const node_state& state) {
                if (info_.console_count >= max_console_candidates)
                    return;

                console_candidate& candidate = info_.consoles[info_.console_count];

                copy_text(candidate.path, console_path_capacity, path);

                candidate.kind =
                    state.is_hvterm ? console_kind::hvterm : console_kind::uart16550;
                candidate.base            = state.reg_base;
                candidate.size            = state.reg_size;
                candidate.termno          = state.reg_base;
                candidate.reg_shift       = state.reg_shift;
                candidate.reg_io_width    = state.reg_io_width;
                candidate.clock_frequency = state.clock_frequency;
                candidate.has_reg         = true;

                ++info_.console_count;
            }

            boot_info& info_;
            node_state stack_[max_depth]{};
            char       path_[console_path_capacity]{};
            u32        path_length_ = 0;
            u32        depth_       = 0;
        };

        bool resolve_console(boot_info& info) {
            console_candidate chosen{};

            if (info.stdout_path[0] != '\0') {
                for (u32 index = 0; index < info.console_count; ++index) {
                    if (!text_equals(info.consoles[index].path, info.stdout_path))
                        continue;

                    chosen = info.consoles[index];

                    break;
                }
            }

            if (chosen.kind == console_kind::none) {
                for (u32 index = 0; index < info.console_count; ++index) {
                    if (info.consoles[index].kind != console_kind::hvterm)
                        continue;

                    chosen = info.consoles[index];

                    break;
                }
            }

            if (chosen.kind == console_kind::none) {
                for (u32 index = 0; index < info.console_count; ++index) {
                    if (info.consoles[index].kind != console_kind::uart16550)
                        continue;

                    chosen = info.consoles[index];

                    break;
                }
            }

            if (chosen.kind == console_kind::none)
                return false;

            info.console = chosen;

            return true;
        }
    } // namespace

    const char* describe(error value) {
        switch (value) {
        case error::none:
            return "none";
        case error::walk_failed:
            return "device tree walk failed";
        case error::no_console:
            return "no console node in the device tree";
        }

        return "unknown";
    }

    error parse(const u8* blob, u32 size, boot_info& info) {
        if (blob == nullptr || size == 0)
            return error::walk_failed;

        info.dtb      = blob;
        info.dtb_size = size;

        pseries_visitor      visitor{info};
        const devtree::error walk_error = devtree::walk(blob, size, visitor);

        if (walk_error != devtree::error::none)
            return error::walk_failed;

        if (!resolve_console(info))
            return error::no_console;

        if (info.htab_shift == 0) {
            u64 total = 0;

            for (u32 index = 0; index < info.memory_count; ++index) {
                total += info.memory[index].size;
            }

            info.htab_shift = htab_shift_for_memory(total);
        }

        return error::none;
    }
} // namespace astia::boot::pseries
