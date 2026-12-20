#include <astia/boot/fdt.hpp>
#include <astia/boot/ppc/virt.hpp>
#include <astia/core/endian.hpp>

namespace astia::boot::ppc::fdt {
    namespace {
        using astia::boot::fdt::address_range;
        using astia::boot::fdt::node;
        using astia::boot::fdt::property;

        constexpr u32 max_bus_depth  = 8;
        constexpr u32 max_bus_ranges = 4;
        constexpr u32 max_node_regs  = 4;
        constexpr u32 max_cells      = 2;

        struct bus_range {
            u64 child  = 0;
            u64 parent = 0;
            u64 size   = 0;
        };

        struct bus_frame {
            u32 inherited_address_cells = 2;
            u32 inherited_size_cells    = 1;
            u32 own_address_cells       = 2;
            u32 own_size_cells          = 1;
            /// Unclamped #address-cells this node declares for its children:
            /// an interrupt controller may legitimately declare zero.
            u32 declared_address_cells = 2;

            u32       range_count = 0;
            bus_range ranges[max_bus_ranges]{};

            // `ranges` may appear before #address-cells/#size-cells in the
            // blob, so keep the raw property and decode it on demand.
            const u8* ranges_data   = nullptr;
            u32       ranges_length = 0;
            bool      ranges_parsed = false;

            // State of the node that owns this frame, resolved at end_node so
            // property order inside the node does not matter.
            bool          is_memory               = false;
            bool          is_uart                 = false;
            bool          is_pci_host             = false;
            bool          is_interrupt_controller = false;
            bool          is_mpic                 = false;
            u32           interrupt_cells         = 0;
            u32           phandle                 = 0;
            u32           reg_count               = 0;
            address_range reg[max_node_regs]{};
            u32           clock_hz = 0;

            // interrupt-map and its mask are resolved after the walk, when
            // every node's cells and phandle are known.
            const u8* interrupt_map             = nullptr;
            u32       interrupt_map_length      = 0;
            const u8* interrupt_map_mask        = nullptr;
            u32       interrupt_map_mask_length = 0;
        };

        void copy_text(char* destination, usz capacity, const char* source) {
            usz index = 0;

            while (source[index] != '\0' && index + 1 < capacity) {
                destination[index] = source[index];

                ++index;
            }

            destination[index] = '\0';
        }

        bool text_equals(const char* first, const char* second) {
            while (*first != '\0' && *first == *second) {
                ++first;
                ++second;
            }

            return *first == *second;
        }

        bool path_starts_with(const char* path, const char* prefix) {
            while (*prefix != '\0') {
                if (*path != *prefix)
                    return false;

                ++path;
                ++prefix;
            }

            return true;
        }

        bool property_equals(const property& value, const char* text) {
            for (u32 index = 0; index < value.length; ++index) {
                if (text[index] == '\0')
                    return value.value[index] == 0 && index + 1 == value.length;

                if (value.value[index] != static_cast<u8>(text[index]))
                    return false;
            }

            return false;
        }

        void copy_property_string(char* destination, usz capacity,
                                  const property& value) {
            usz index = 0;

            while (index < value.length && value.value[index] != 0 &&
                   index + 1 < capacity) {
                destination[index] = static_cast<char>(value.value[index]);

                ++index;
            }

            destination[index] = '\0';
        }

        u32 clamp_cells(u32 value) {
            if (value == 0)
                return 1;

            return value > max_cells ? max_cells : value;
        }

        u64 read_cells(const u8* data, u32 cells) {
            u64 value = 0;

            for (u32 index = 0; index < cells; ++index) {
                value = (value << 32) |
                        astia::core::be<u32>::load(data + index * sizeof(u32));
            }

            return value;
        }

        u64 translate_up(bus_frame& bus, u64 address) {
            for (u32 index = 0; index < bus.range_count; ++index) {
                const bus_range& range = bus.ranges[index];

                if (address >= range.child && address - range.child < range.size)
                    return range.parent + (address - range.child);
            }

            return address;
        }

        class parser final : public astia::boot::fdt::visitor {
            public:
            explicit parser(virt::boot_info& value) : info_(value) {}

            bool begin_node(const node& value) override {
                copy_text(path_, sizeof(path_), value.path);
                node_address_cells_ = value.address_cells;
                node_size_cells_    = value.size_cells;

                if (depth_ < max_bus_depth) {
                    bus_frame& frame = buses_[depth_];

                    frame                         = bus_frame{};
                    frame.inherited_address_cells = value.address_cells;
                    frame.inherited_size_cells    = value.size_cells;
                    frame.own_address_cells       = value.address_cells;
                    frame.own_size_cells          = value.size_cells;
                    frame.declared_address_cells  = value.address_cells;
                }

                ++depth_;

                return true;
            }

            bool property(const astia::boot::fdt::property& value) override {
                bus_frame* frame = current_frame();

                if (frame == nullptr)
                    return true;

                if (text_equals(value.name, "#address-cells")) {
                    if (value.length >= sizeof(u32)) {
                        frame->declared_address_cells =
                            astia::core::be<u32>::load(value.value);
                        frame->own_address_cells =
                            clamp_cells(frame->declared_address_cells);
                    }
                }
                else if (text_equals(value.name, "#size-cells")) {
                    if (value.length >= sizeof(u32))
                        frame->own_size_cells =
                            clamp_cells(astia::core::be<u32>::load(value.value));
                }
                else if (text_equals(value.name, "ranges")) {
                    frame->ranges_data   = value.value;
                    frame->ranges_length = value.length;
                    frame->ranges_parsed = false;
                }
                else if (text_equals(value.name, "reg")) {
                    parse_reg(*frame, value);
                }
                else if (text_equals(value.name, "compatible")) {
                    if (astia::boot::fdt::compatible_contains(value, "ns16550") ||
                        astia::boot::fdt::compatible_contains(value, "ns16550a"))
                        frame->is_uart = true;

                    // The first interrupt-controller under /soc is only the
                    // MPIC when the firmware says so; a board may describe
                    // another controller there.
                    if (astia::boot::fdt::compatible_contains(value, "fsl,mpic") ||
                        astia::boot::fdt::compatible_contains(value, "open-pic") ||
                        astia::boot::fdt::compatible_contains(value, "chrp,open-pic"))
                        frame->is_mpic = true;
                }
                else if (text_equals(value.name, "device_type")) {
                    if (property_equals(value, "memory"))
                        frame->is_memory = true;
                    else if (property_equals(value, "pci"))
                        frame->is_pci_host = true;
                }
                else if (text_equals(value.name, "interrupt-controller")) {
                    frame->is_interrupt_controller = true;
                }
                else if (text_equals(value.name, "#interrupt-cells")) {
                    if (value.length >= sizeof(u32))
                        frame->interrupt_cells = astia::core::be<u32>::load(value.value);
                }
                else if (text_equals(value.name, "interrupt-map")) {
                    frame->interrupt_map        = value.value;
                    frame->interrupt_map_length = value.length;
                }
                else if (text_equals(value.name, "interrupt-map-mask")) {
                    frame->interrupt_map_mask        = value.value;
                    frame->interrupt_map_mask_length = value.length;
                }
                else if (text_equals(value.name, "phandle") ||
                         text_equals(value.name, "linux,phandle")) {
                    if (value.length >= sizeof(u32))
                        frame->phandle = astia::core::be<u32>::load(value.value);
                }
                else if (text_equals(value.name, "clock-frequency")) {
                    if (value.length >= sizeof(u32))
                        frame->clock_hz = astia::core::be<u32>::load(value.value);
                }
                else if (text_equals(value.name, "timebase-frequency")) {
                    if (value.length >= sizeof(u32))
                        info_.timebase_hz = astia::core::be<u32>::load(value.value);
                }
                else if (text_equals(value.name, "model")) {
                    if (depth_ == 1)
                        copy_property_string(info_.model, sizeof(info_.model), value);
                }
                else if (text_equals(value.name, "stdout-path") ||
                         text_equals(value.name, "linux,stdout-path")) {
                    // /chosen itself only: a prefix match would also take a
                    // sibling like /chosenfoo or a nested node.
                    if (text_equals(path_, "/chosen"))
                        copy_property_string(info_.stdout_path, sizeof(info_.stdout_path),
                                             value);
                }
                else if (text_equals(value.name, "linux,initrd-start") ||
                         text_equals(value.name, "initrd-start")) {
                    // QEMU writes a single 32-bit cell on ppce500; other
                    // firmwares describe the address with two cells, so accept
                    // both widths and reject anything else.
                    if (text_equals(path_, "/chosen") &&
                        (value.length == sizeof(u32) || value.length == sizeof(u64)))
                        info_.initrd_start = read_cells(value.value, value.length / 4);
                }
                else if (text_equals(value.name, "linux,initrd-end") ||
                         text_equals(value.name, "initrd-end")) {
                    if (text_equals(path_, "/chosen") &&
                        (value.length == sizeof(u32) || value.length == sizeof(u64)))
                        info_.initrd_end = read_cells(value.value, value.length / 4);
                }
                else if (text_equals(value.name, "rng-seed")) {
                    // /chosen only: raw loader entropy, kept verbatim for the
                    // entropy pool (QEMU injects a fresh seed into every boot).
                    if (text_equals(path_, "/chosen")) {
                        const u32 copy = value.length < sizeof(info_.rng_seed)
                                             ? value.length
                                             : static_cast<u32>(sizeof(info_.rng_seed));

                        for (u32 index = 0; index < copy; ++index) {
                            info_.rng_seed[index] = value.value[index];
                        }

                        info_.rng_seed_length = copy;
                    }
                }

                return true;
            }

            bool end_node(const node& value) override {
                (void) value;

                bus_frame* frame = current_frame();

                if (frame != nullptr) {
                    if (path_starts_with(path_, "/soc")) {
                        ensure_ranges(*frame);

                        // The SoC bus describes where the CCSR really lives;
                        // the UART and interrupt controller offsets are
                        // relative to it.
                        if (frame->range_count > 0 && frame->ranges[0].parent != 0) {
                            info_.ccsr.base = frame->ranges[0].parent;
                            info_.ccsr.size = frame->ranges[0].size;
                        }

                        if (frame->is_interrupt_controller && frame->is_mpic &&
                            frame->reg_count > 0 && info_.pci.mpic.size == 0) {
                            info_.pci.mpic = {translate_to_root(frame->reg[0].base),
                                              frame->reg[0].size};
                            info_.pci.mpic_address_cells = frame->declared_address_cells;
                            info_.pci.mpic_interrupt_cells = frame->interrupt_cells;
                            mpic_phandle_                  = frame->phandle;
                        }
                    }

                    if (frame->is_pci_host) {
                        info_.pci.present = true;

                        if (frame->reg_count > 0)
                            info_.pci.reg = {translate_to_root(frame->reg[0].base),
                                             frame->reg[0].size};

                        parse_pci_ranges(*frame);

                        intx_map_                   = frame->interrupt_map;
                        intx_map_length_            = frame->interrupt_map_length;
                        intx_map_mask_              = frame->interrupt_map_mask;
                        intx_map_mask_length_       = frame->interrupt_map_mask_length;
                        intx_child_address_cells_   = frame->declared_address_cells;
                        intx_child_interrupt_cells_ = frame->interrupt_cells;
                    }

                    if (frame->is_memory || path_starts_with(path_, "/memory")) {
                        for (u32 index = 0; index < frame->reg_count &&
                                            info_.memory_count < virt::max_memory_regions;
                             ++index) {
                            virt::address_range entry{};

                            entry.base = translate_to_root(frame->reg[index].base);
                            entry.size = frame->reg[index].size;
                            info_.memory[info_.memory_count++] = entry;
                        }
                    }

                    if (frame->is_uart && info_.uart.size == 0 && frame->reg_count > 0) {
                        info_.uart.base     = translate_to_root(frame->reg[0].base);
                        info_.uart.size     = frame->reg[0].size;
                        info_.uart_clock_hz = frame->clock_hz;
                    }
                }

                if (depth_ > 0)
                    --depth_;

                return true;
            }

            /// Post-walk validation: resolve data that needs every node's
            /// cells and phandle (the /pci interrupt-map).
            [[nodiscard]] virt::error finish() {
                return resolve_pci_intx();
            }

            private:
            bus_frame* current_frame() {
                if (depth_ == 0 || depth_ - 1 >= max_bus_depth)
                    return nullptr;

                return &buses_[depth_ - 1];
            }

            /// Translate an address from the current node's parent bus space
            /// up through every ancestor bus to the root physical space.
            u64 translate_to_root(u64 address) {
                u64 result = address;

                if (depth_ < 2)
                    return result;

                for (u32 level = depth_ - 1; level > 0;) {
                    --level;

                    if (level >= max_bus_depth)
                        continue;

                    ensure_ranges(buses_[level]);

                    result = translate_up(buses_[level], result);

                    if (level == 0)
                        break;
                }

                return result;
            }

            /// Decode the host bridge `ranges` into PCI/CPU window pairs.  The
            /// child address of a PCI node is <space, base-hi, base-lo>; the
            /// space cell selects I/O versus memory and is kept separately.
            void parse_pci_ranges(const bus_frame& frame) {
                if (frame.ranges_data == nullptr)
                    return;

                // The child side is a full PCI address: space plus up to two
                // address cells.  own_address_cells is clamped for the u64
                // reg decoder, so the unclamped declaration is what counts -
                // but anything outside 1..3 is not a PCI address and would let
                // a huge declaration wrap the entry size.
                const u32 child_cells = frame.declared_address_cells;

                if (child_cells == 0 || child_cells > 3)
                    return;

                // IEEE 1275 ranges tuples are (child address, parent
                // address, length): the child address uses this node's
                // #address-cells, the parent address the parent's, and the
                // length this node's #size-cells (the child address space).
                const u64 entry_cells = static_cast<u64>(child_cells) +
                                        frame.inherited_address_cells +
                                        frame.own_size_cells;
                const u64 entry_bytes = entry_cells * sizeof(u32);

                if (entry_bytes == 0 || entry_bytes > frame.ranges_length)
                    return;

                for (u64 offset = 0; offset + entry_bytes <= frame.ranges_length &&
                                     info_.pci.range_count < virt::max_pci_ranges;
                     offset += entry_bytes) {
                    const u8* entry = frame.ranges_data + offset;

                    u32 cursor = 0;

                    const u32 space = astia::core::be<u32>::load(entry);

                    ++cursor;

                    u64 child = 0;

                    for (u32 cell = cursor; cell < child_cells; ++cell) {
                        child = (child << 32) | astia::core::be<u32>::load(
                                                    entry + (cursor++) * sizeof(u32));
                    }

                    u64 parent = 0;

                    for (u32 cell = 0; cell < frame.inherited_address_cells; ++cell) {
                        parent = (parent << 32) | astia::core::be<u32>::load(
                                                      entry + (cursor++) * sizeof(u32));
                    }

                    u64 size = 0;

                    for (u32 cell = 0; cell < frame.own_size_cells; ++cell) {
                        size = (size << 32) | astia::core::be<u32>::load(
                                                  entry + (cursor++) * sizeof(u32));
                    }

                    if (size == 0 || child > ~u64{0} - size || parent > ~u64{0} - size)
                        continue;

                    info_.pci.ranges[info_.pci.range_count++] = {space, child, parent,
                                                                 size};
                }
            }

            /// Turn the host bridge interrupt-map into the architecture's
            /// INTx table once every node's cells and phandle are known.
            /// This port's OpenPIC has no parent address cells and two
            /// interrupt cells; a map naming any other parent is rejected
            /// rather than misparsed.
            [[nodiscard]] virt::error resolve_pci_intx() {
                if (!info_.pci.present || intx_map_ == nullptr)
                    return virt::error::none;

                if (intx_child_address_cells_ != astia::arch::pci_intx_address_cells ||
                    intx_child_interrupt_cells_ != 1 || (intx_map_length_ & 3u) != 0)
                    return virt::error::bad_pci;

                if (info_.pci.mpic.size == 0 || mpic_phandle_ == 0 ||
                    info_.pci.mpic_interrupt_cells != 2)
                    return virt::error::bad_pci;

                // This OpenPIC has no parent address cells.  A map naming
                // any would also let entry_cells wrap to zero (division by
                // zero) or move the cursor past the entry.
                if (info_.pci.mpic_address_cells != 0)
                    return virt::error::bad_pci;

                const u32 total_cells = intx_map_length_ / sizeof(u32);
                const u64 entry_cells = static_cast<u64>(intx_child_address_cells_) +
                                        intx_child_interrupt_cells_ + 1 +
                                        info_.pci.mpic_interrupt_cells;

                if (total_cells == 0 || entry_cells == 0 ||
                    (total_cells % entry_cells) != 0)
                    return virt::error::bad_pci;

                const u32 stride = static_cast<u32>(entry_cells);

                // Build the table locally: a malformed later entry must not
                // leave a partial map installed in the boot info.
                astia::arch::pci_intx_table table{};

                for (u32& mask : table.address_mask) {
                    mask = ~u32{0};
                }

                table.pin_mask = ~u32{0};

                if (intx_map_mask_ != nullptr) {
                    const u32 mask_cells =
                        intx_child_address_cells_ + intx_child_interrupt_cells_;

                    if (intx_map_mask_length_ != mask_cells * sizeof(u32))
                        return virt::error::bad_pci;

                    for (u32 index = 0; index < astia::arch::pci_intx_address_cells;
                         ++index) {
                        table.address_mask[index] = astia::core::be<u32>::load(
                            intx_map_mask_ + index * sizeof(u32));
                    }

                    table.pin_mask = astia::core::be<u32>::load(
                        intx_map_mask_ + intx_child_address_cells_ * sizeof(u32));
                }

                for (u32 offset = 0; offset < total_cells; offset += stride) {
                    const u8* entry = intx_map_ + offset * sizeof(u32);

                    u32 cursor = 0;

                    astia::arch::pci_intx_entry out{};

                    for (u32 cell = 0; cell < intx_child_address_cells_; ++cell) {
                        out.address[cell] =
                            astia::core::be<u32>::load(entry + (cursor++) * sizeof(u32));
                    }

                    const u32 pin =
                        astia::core::be<u32>::load(entry + (cursor++) * sizeof(u32));
                    const u32 parent =
                        astia::core::be<u32>::load(entry + (cursor++) * sizeof(u32));

                    if (parent != mpic_phandle_)
                        return virt::error::bad_pci;

                    cursor += info_.pci.mpic_address_cells;

                    out.pin = pin;
                    out.intid =
                        astia::core::be<u32>::load(entry + (cursor++) * sizeof(u32));
                    out.trigger =
                        astia::core::be<u32>::load(entry + (cursor++) * sizeof(u32));

                    if (table.count >= astia::arch::max_pci_intx_entries)
                        return virt::error::bad_pci;

                    table.entries[table.count++] = out;
                }

                info_.pci.intx = table;

                return virt::error::none;
            }

            void ensure_ranges(bus_frame& frame) {
                if (frame.ranges_parsed)
                    return;

                frame.ranges_parsed = true;

                if (frame.ranges_data == nullptr)
                    return;

                const u32 entry_bytes =
                    (frame.own_address_cells + frame.inherited_address_cells +
                     frame.own_size_cells) *
                    sizeof(u32);
                if (entry_bytes == 0)
                    return;

                u32 offset = 0;

                while (offset + entry_bytes <= frame.ranges_length &&
                       frame.range_count < max_bus_ranges) {
                    bus_range range{};

                    range.child =
                        read_cells(frame.ranges_data + offset, frame.own_address_cells);
                    offset += frame.own_address_cells * sizeof(u32);

                    range.parent = read_cells(frame.ranges_data + offset,
                                              frame.inherited_address_cells);
                    offset += frame.inherited_address_cells * sizeof(u32);

                    range.size =
                        read_cells(frame.ranges_data + offset, frame.own_size_cells);
                    offset += frame.own_size_cells * sizeof(u32);

                    frame.ranges[frame.range_count++] = range;
                }
            }

            void parse_reg(bus_frame& frame, const astia::boot::fdt::property& value) {
                node owner{};

                owner.address_cells = node_address_cells_;
                owner.size_cells    = node_size_cells_;

                u32 count = 0;

                if (astia::boot::fdt::decode_reg(owner, value, frame.reg, max_node_regs,
                                                 count))
                    frame.reg_count = count;
            }

            virt::boot_info& info_;
            bus_frame        buses_[max_bus_depth]{};
            u32              depth_              = 0;
            u32              node_address_cells_ = 2;
            u32              node_size_cells_    = 1;
            char             path_[virt::path_capacity]{};

            // /pci interrupt-map state, resolved after the walk.
            const u8* intx_map_                   = nullptr;
            u32       intx_map_length_            = 0;
            const u8* intx_map_mask_              = nullptr;
            u32       intx_map_mask_length_       = 0;
            u32       intx_child_address_cells_   = 0;
            u32       intx_child_interrupt_cells_ = 0;
            u32       mpic_phandle_               = 0;
        };
    } // namespace

    virt::error parse(const u8* blob, u32 window_size, virt::boot_info& info) {
        if (blob == nullptr || window_size == 0)
            return virt::error::bad_window;

        parser sink{info};

        if (astia::boot::fdt::walk(blob, window_size, sink) !=
            astia::boot::fdt::error::none)
            return virt::error::walk_failed;

        if (const virt::error pci = sink.finish(); pci != virt::error::none)
            return pci;

        if (info.memory_count == 0)
            return virt::error::missing_memory;

        if (info.uart.size == 0)
            return virt::error::missing_console;

        return virt::error::none;
    }
} // namespace astia::boot::ppc::fdt

namespace astia::boot::ppc::virt {
    const pci_range* memory_range(const pci_host& host) {
        for (usz index = 0; index < host.range_count && index < max_pci_ranges; ++index) {
            // Space code bit 30 marks a prefetchable window; both plain and
            // prefetchable memory ranges are usable BAR space.
            const u32 space = host.ranges[index].space & ~0x40000000u;

            if (space == 0x02000000u || space == 0x03000000u)
                return &host.ranges[index];
        }

        return nullptr;
    }

    const char* describe(error value) {
        switch (value) {
        case error::none:
            return "none";
        case error::bad_window:
            return "bad-window";
        case error::walk_failed:
            return "walk-failed";
        case error::missing_memory:
            return "missing-memory";
        case error::missing_console:
            return "missing-console";
        case error::bad_pci:
            return "bad-pci";
        }

        return "unknown";
    }
} // namespace astia::boot::ppc::virt
