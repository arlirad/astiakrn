#include <astia/boot/aarch64/fdt.hpp>
#include <astia/boot/fdt.hpp>
#include <astia/core/endian.hpp>

namespace astia::boot::aarch64::fdt {
    namespace {
        namespace shared = ::astia::boot::fdt;

        constexpr u32 header_size      = 40;
        constexpr u32 max_depth        = 64;
        constexpr u32 max_cell_count   = 4;
        constexpr u32 max_decode_cells = 2;

        constexpr usz max_aliases                = 16;
        constexpr usz alias_name_size            = 32;
        constexpr usz max_memory_ranges_per_node = 4;
        constexpr usz max_register_pairs         = 2;
        constexpr usz max_console_nodes          = 8;
        constexpr u32 console_path_size          = virt::console_path_capacity;
        constexpr u32 gic_interrupt_cells        = 3;
        constexpr u32 gic_spi_intid_base         = 32;
        constexpr u32 gic_ppi_intid_base         = 16;
        constexpr u32 gic_max_spi_number         = 987;
        constexpr u32 gic_max_ppi_number         = 15;
        constexpr u32 gic_redistributor_regions  = 1;
        constexpr u32 max_intx_mask_cells        = 8;

        constexpr u32 min_version = 17;
        constexpr u32 min_compat  = 16;

        [[nodiscard]] bool add_checked(u64 left, u64 right, u64& result) {
            if (left > ~u64{0} - right)
                return false;

            result = left + right;

            return true;
        }

        struct address_range {
            u64 base = 0;
            u64 size = 0;
        };

        [[nodiscard]] bool ranges_overlap(const address_range& first,
                                          const address_range& second) {
            u64 first_end  = 0;
            u64 second_end = 0;

            if (!add_checked(first.base, first.size, first_end) ||
                !add_checked(second.base, second.size, second_end))
                return true;

            return first.base < second_end && second.base < first_end;
        }

        [[nodiscard]] bool range_fits(u32 offset, u32 size, u32 total) {
            return offset <= total && size <= total - offset;
        }

        /// GIC interrupt specifier type 0 is an SPI, 1 a PPI (IHI 0069G,
        /// Table 2-1).  Anything else is not an INTID this port can route.
        [[nodiscard]] constexpr u32 gic_intid(u32 type, u32 number) {
            if (type == 0 && number <= gic_max_spi_number)
                return gic_spi_intid_base + number;

            if (type == 1 && number <= gic_max_ppi_number)
                return gic_ppi_intid_base + number;

            return 0;
        }

        [[nodiscard]] bool equal_bytes(const u8* bytes, u32 length, const char* text) {
            u32 index = 0;

            while (index < length && text[index] != '\0') {
                if (bytes[index] != static_cast<u8>(text[index]))
                    return false;

                ++index;
            }

            return index == length && text[index] == '\0';
        }

        [[nodiscard]] bool equal_text(const char* first, const char* second) {
            while (*first != '\0' && *first == *second) {
                ++first;
                ++second;
            }

            return *first == *second;
        }

        [[nodiscard]] bool starts_with(const char* text, const char* prefix) {
            while (*prefix != '\0') {
                if (*text++ != *prefix++)
                    return false;
            }

            return true;
        }

        [[nodiscard]] u32 text_length(const char* text) {
            u32 length = 0;

            while (text[length] != '\0') {
                ++length;
            }

            return length;
        }

        [[nodiscard]] bool value_equals_text(const u8* value, u32 length,
                                             const char* text) {
            u32 text_length = 0;

            while (text[text_length] != '\0') {
                ++text_length;
            }

            return length == text_length + 1 && value[text_length] == '\0' &&
                   equal_bytes(value, text_length, text);
        }

        [[nodiscard]] bool read_string(const u8* bytes, u32 length, char* destination,
                                       usz capacity) {
            u32 index = 0;

            while (index < length && bytes[index] != '\0') {
                if (index + 1 >= capacity)
                    return false;

                destination[index] = static_cast<char>(bytes[index]);

                ++index;
            }

            if (index == length)
                return false;

            destination[index] = '\0';

            return true;
        }

        [[nodiscard]] bool read_integer(const u8* bytes, u32 length, u64& value) {
            if (length == 4) {
                value = core::be<u32>::load(bytes);

                return true;
            }

            if (length == 8) {
                value = (static_cast<u64>(core::be<u32>::load(bytes)) << 32) |
                        core::be<u32>::load(bytes + 4);

                return true;
            }

            return false;
        }

        [[nodiscard]] bool decode_cells(const u8* value, u32 count, u64& result) {
            if (count == 0 || count > max_decode_cells)
                return false;

            result = 0;

            for (u32 index = 0; index < count; ++index) {
                result = (result << 32) |
                         static_cast<u64>(core::be<u32>::load(value + index * 4));
            }

            return true;
        }

        /// Per-open-node policy state.  The shared walker owns the path and the
        /// inherited bus cells; this frame keeps only what the AArch64
        /// interpreter decides about the node.
        struct node_frame {
            u32           address_cells           = 2;
            u32           size_cells              = 1;
            u32           own_address_cells       = 2;
            u32           own_size_cells          = 1;
            u64           register_base           = 0;
            u64           register_size           = 0;
            bool          has_register            = false;
            bool          is_pl011                = false;
            u32           clock_hz                = 0;
            bool          is_gic                  = false;
            bool          is_legacy_gic           = false;
            bool          is_interrupt_controller = false;
            bool          is_memory               = false;
            bool          device_type_memory      = false;
            bool          is_cpu                  = false;
            bool          enable_psci             = false;
            bool          is_virtio_mmio          = false;
            bool          is_pci_ecam             = false;
            bool          is_pl031                = false;
            bool          is_chosen               = false;
            bool          is_psci_node            = false;
            bool          is_aliases              = false;
            bool          is_reserved_child       = false;
            bool          has_pci_bus_range       = false;
            u32           pci_bus_start           = 0;
            u32           pci_bus_end             = 0;
            const u8*     ranges_value            = nullptr;
            u32           ranges_length           = 0;
            u32           interrupt_cells         = 0;
            u32           interrupt_type          = 0;
            u32           interrupt_number        = 0;
            bool          has_interrupt           = false;
            u32           phandle                 = 0;
            bool          has_phandle             = false;
            const u8*     intx_map                = nullptr;
            u32           intx_map_length         = 0;
            u32           intx_mask[max_intx_mask_cells]{};
            u32           intx_mask_cells       = 0;
            bool          has_intx_mask         = false;
            u32           redistributor_regions = gic_redistributor_regions;
            address_range memory_ranges[max_memory_ranges_per_node]{};
            u32           memory_range_count = 0;
            address_range registers[max_register_pairs]{};
            u32           register_count = 0;
            u32           register_total = 0;
        };

        struct alias_entry {
            char name[alias_name_size]{};
            char target[console_path_size]{};
        };

        struct console_candidate {
            char path[console_path_size]{};
            u64  base     = 0;
            u32  size     = 0;
            u32  clock_hz = 0;
            u32  irq      = 0;
        };

        class parser final : public shared::visitor {
            public:
            parser(const u8* blob, u32 window_size, console_policy console,
                   virt::boot_info& info)
                : blob_(blob), window_(window_size), console_(console), info_(info) {}

            [[nodiscard]] error run() {
                error status = parse_header();

                if (status != error::none)
                    return status;

                status = parse_reservations();

                if (status != error::none)
                    return status;

                const shared::error walked = shared::walk(blob_, window_, *this);

                if (walked != shared::error::none)
                    return translate(walked);

                if (!has_memory_)
                    return error::no_memory;

                status = resolve_pci_intx();

                if (status != error::none)
                    return status;

                status = finalize_psci();

                if (status != error::none)
                    return status;

                resolve_console();

                info_.dtb      = blob_;
                info_.dtb_size = header_.totalsize;

                return error::none;
            }

            [[nodiscard]] bool begin_node(const shared::node& value) override {
                if (value.depth >= max_depth)
                    return reject(error::depth_overflow);

                if (value.depth == 0 && root_seen_)
                    return reject(error::bad_structure);

                node_frame& frame = frames_[value.depth];

                frame                   = node_frame{};
                frame.address_cells     = value.address_cells;
                frame.size_cells        = value.size_cells;
                frame.own_address_cells = value.address_cells;
                frame.own_size_cells    = value.size_cells;
                frame.is_memory         = value.depth != 0 && path_is_memory(value.path);
                frame.is_cpu            = value.depth != 0 && path_is_cpu(value.path);
                frame.is_chosen         = path_is(value.path, "/chosen");
                frame.is_psci_node      = path_is(value.path, "/psci");
                frame.is_aliases        = path_is(value.path, "/aliases");
                frame.is_reserved_child = path_is_reserved_child(value.path);

                if (value.depth == 0) {
                    if (value.name[0] != '\0')
                        return reject(error::bad_name);

                    root_seen_ = true;
                }

                ++depth_;

                return true;
            }

            [[nodiscard]] bool property(const shared::property& value) override {
                if (depth_ == 0)
                    return reject(error::bad_structure);

                if (value.name == nullptr || value.name[0] == '\0')
                    return reject(error::bad_string);

                const error status = parse_property(value);

                if (status != error::none)
                    return reject(status);

                return true;
            }

            [[nodiscard]] bool end_node(const shared::node& value) override {
                if (depth_ == 0)
                    return reject(error::bad_structure);

                node_frame& frame = frames_[depth_ - 1];

                if (frame.is_legacy_gic && frame.is_interrupt_controller)
                    return reject(error::bad_gic);

                if (frame.is_gic) {
                    const error status = parse_gic_node(frame);

                    if (status != error::none)
                        return reject(status);

                    gic_phandle_              = frame.has_phandle ? frame.phandle : 0;
                    gic_parent_address_cells_ = frame.own_address_cells;
                    gic_interrupt_cells_      = frame.interrupt_cells;
                }

                if (frame.is_cpu && frame.enable_psci && frame.has_register) {
                    if (info_.cpu_count >= virt::max_cpus)
                        return reject(error::too_many_regions);

                    info_.cpus[info_.cpu_count++] = {frame.register_base};
                }

                if (frame.is_virtio_mmio && frame.has_register &&
                    frame.register_size != 0 && frame.register_size <= 0xffffffffULL) {
                    if (info_.virtio_mmio_count >= virt::max_virtio_mmio)
                        return reject(error::too_many_regions);

                    info_.virtio_mmio[info_.virtio_mmio_count++] = {
                        frame.register_base, static_cast<u32>(frame.register_size)};
                }

                if (frame.is_pci_ecam && frame.has_register && frame.register_size != 0) {
                    const u32 bus_start =
                        frame.has_pci_bus_range ? frame.pci_bus_start : 0;
                    const u32 bus_end =
                        frame.has_pci_bus_range ? frame.pci_bus_end : 0xff;

                    if (bus_start > 0xff || bus_end > 0xff || bus_start > bus_end)
                        return reject(error::bad_cells);

                    info_.pci.base      = frame.register_base;
                    info_.pci.size      = frame.register_size;
                    info_.pci.bus_start = static_cast<u8>(bus_start);
                    info_.pci.bus_end   = static_cast<u8>(bus_end);
                    info_.pci.present   = true;

                    const error ranges = parse_pci_ranges(frame);

                    if (ranges != error::none)
                        return reject(ranges);

                    if (frame.intx_map != nullptr) {
                        intx_map_                  = frame.intx_map;
                        intx_map_length_           = frame.intx_map_length;
                        intx_mask_cells_           = frame.intx_mask_cells;
                        has_intx_mask_             = frame.has_intx_mask;
                        intx_child_address_cells   = frame.own_address_cells;
                        intx_child_interrupt_cells = frame.interrupt_cells;
                        has_pci_intx_              = true;

                        for (u32 index = 0; index < frame.intx_mask_cells; ++index) {
                            intx_mask_[index] = frame.intx_mask[index];
                        }
                    }
                }

                if (frame.is_memory && frame.device_type_memory) {
                    for (u32 index = 0; index < frame.memory_range_count; ++index) {
                        if (info_.memory.count() >= mm::memory_map::max_regions)
                            return reject(error::too_many_regions);

                        info_.memory.add(frame.memory_ranges[index].base,
                                         frame.memory_ranges[index].size,
                                         mm::memory_type::usable);

                        has_memory_ = true;
                    }
                }

                if (frame.is_pl031 && frame.has_register) {
                    if (frame.register_size > 0xffffffffULL)
                        return reject(error::too_many_regions);

                    info_.rtc.base    = frame.register_base;
                    info_.rtc.size    = static_cast<u32>(frame.register_size);
                    info_.rtc.present = true;
                }

                if (frame.is_pl011 && frame.has_register) {
                    if (frame.register_size > 0xffffffffULL ||
                        console_count_ >= max_console_nodes)
                        return reject(error::too_many_regions);

                    console_candidate& candidate = consoles_[console_count_++];

                    u32 index = 0;

                    while (value.path[index] != '\0') {
                        if (index + 1 >= console_path_size)
                            return reject(error::bad_name);

                        candidate.path[index] = value.path[index];

                        ++index;
                    }

                    candidate.path[index] = '\0';
                    candidate.base        = frame.register_base;
                    candidate.size        = static_cast<u32>(frame.register_size);
                    candidate.clock_hz    = frame.clock_hz;
                    candidate.irq =
                        frame.has_interrupt
                            ? gic_intid(frame.interrupt_type, frame.interrupt_number)
                            : 0;
                }

                --depth_;

                return true;
            }

            private:
            struct header {
                u32 magic          = 0;
                u32 totalsize      = 0;
                u32 off_struct     = 0;
                u32 off_strings    = 0;
                u32 off_rsvmap     = 0;
                u32 version        = 0;
                u32 last_compat    = 0;
                u32 size_strings   = 0;
                u32 size_structure = 0;
            };

            [[nodiscard]] bool reject(error value) {
                last_error_ = value;

                return false;
            }

            [[nodiscard]] error translate(shared::error value) const {
                switch (value) {
                case shared::error::none:
                    return error::none;
                case shared::error::bad_magic:
                    return error::bad_magic;
                case shared::error::too_small:
                    return error::too_small;
                case shared::error::bad_version:
                    return error::bad_version;
                case shared::error::bad_bounds:
                    return error::bad_bounds;
                case shared::error::bad_structure:
                    return error::bad_structure;
                case shared::error::bad_token:
                    return error::bad_token;
                case shared::error::depth_overflow:
                    return error::depth_overflow;
                case shared::error::bad_string:
                    return error::bad_string;
                case shared::error::bad_name:
                    return error::bad_name;
                case shared::error::rejected:
                    return last_error_ == error::none ? error::bad_structure
                                                      : last_error_;
                }

                return error::bad_structure;
            }

            [[nodiscard]] error parse_header() {
                if (window_ < header_size)
                    return error::too_small;

                header_.magic          = core::be<u32>::load(blob_ + 0);
                header_.totalsize      = core::be<u32>::load(blob_ + 4);
                header_.off_struct     = core::be<u32>::load(blob_ + 8);
                header_.off_strings    = core::be<u32>::load(blob_ + 12);
                header_.off_rsvmap     = core::be<u32>::load(blob_ + 16);
                header_.version        = core::be<u32>::load(blob_ + 20);
                header_.last_compat    = core::be<u32>::load(blob_ + 24);
                header_.size_strings   = core::be<u32>::load(blob_ + 32);
                header_.size_structure = core::be<u32>::load(blob_ + 36);

                if (header_.magic != 0xd00dfeedU)
                    return error::bad_magic;

                if (header_.totalsize < header_size)
                    return error::too_small;

                if (header_.totalsize > window_)
                    return error::bad_bounds;

                if (header_.version < min_version || header_.last_compat < min_compat ||
                    header_.last_compat > header_.version)
                    return error::bad_version;

                if (header_.size_structure < 4)
                    return error::bad_structure;

                if ((header_.off_struct & 3U) != 0 || (header_.off_rsvmap & 7U) != 0)
                    return error::bad_alignment;

                if (!range_fits(header_.off_struct, header_.size_structure,
                                header_.totalsize) ||
                    !range_fits(header_.off_strings, header_.size_strings,
                                header_.totalsize) ||
                    !range_fits(header_.off_rsvmap, 0, header_.totalsize))
                    return error::bad_bounds;

                const u32 structure_end = header_.off_struct + header_.size_structure;
                const u32 strings_end   = header_.off_strings + header_.size_strings;

                if (header_.off_rsvmap < header_size ||
                    header_.off_struct < header_size || header_.off_strings < header_size)
                    return error::bad_bounds;

                if (!(structure_end <= header_.off_strings ||
                      strings_end <= header_.off_struct))
                    return error::bad_bounds;

                const auto starts_inside = [](u32 start, u32 end, u32 point) {
                    return start <= point && point < end;
                };

                if (starts_inside(header_.off_struct, structure_end,
                                  header_.off_rsvmap) ||
                    starts_inside(header_.off_strings, strings_end, header_.off_rsvmap))
                    return error::bad_bounds;

                reservation_limit_ = header_.totalsize;

                if (header_.off_struct > header_.off_rsvmap &&
                    header_.off_struct < reservation_limit_)
                    reservation_limit_ = header_.off_struct;

                if (header_.off_strings > header_.off_rsvmap &&
                    header_.off_strings < reservation_limit_)
                    reservation_limit_ = header_.off_strings;

                return error::none;
            }

            [[nodiscard]] error parse_reservations() {
                u32 cursor = header_.off_rsvmap;

                while (true) {
                    if (!range_fits(cursor, 16, reservation_limit_))
                        return error::bad_bounds;

                    const u64 address = core::be<u64>::load(blob_ + cursor);
                    const u64 size    = core::be<u64>::load(blob_ + cursor + 8);

                    cursor += 16;

                    if (address == 0 && size == 0)
                        return error::none;

                    u64 end = 0;

                    if (!add_checked(address, size, end))
                        return error::bad_cells;

                    if (info_.reserved.count() >= mm::memory_map::max_regions)
                        return error::too_many_regions;

                    info_.reserved.add(address, size, mm::memory_type::reserved);
                }
            }

            [[nodiscard]] error parse_gic_node(const node_frame& frame) {
                if (!frame.is_interrupt_controller ||
                    frame.interrupt_cells != gic_interrupt_cells ||
                    frame.redistributor_regions != gic_redistributor_regions ||
                    frame.register_total != max_register_pairs ||
                    frame.register_count != max_register_pairs || info_.gic.present)
                    return error::bad_gic;

                for (u32 index = 0; index < frame.register_count; ++index) {
                    const address_range& range = frame.registers[index];

                    if (range.size == 0 || (range.base & 0xfffULL) != 0 ||
                        (range.size & 0xfffULL) != 0)
                        return error::bad_gic;
                }

                if (ranges_overlap(frame.registers[0], frame.registers[1]))
                    return error::bad_gic;

                info_.gic.distributor_base      = frame.registers[0].base;
                info_.gic.distributor_size      = frame.registers[0].size;
                info_.gic.redistributor_base    = frame.registers[1].base;
                info_.gic.redistributor_size    = frame.registers[1].size;
                info_.gic.redistributor_regions = frame.redistributor_regions;
                info_.gic.present               = true;

                return error::none;
            }

            /// PCI `ranges` entries are <child address, parent address,
            /// child size>. The first child cell carries the space type and
            /// the prefetchable bit; only memory ranges are kept, since the
            /// generic PCI core assigns memory BARs.  The MMIO mapper's
            /// simpler window view is derived from the same entries.
            [[nodiscard]] error parse_pci_ranges(const node_frame& frame) {
                info_.pci.range_count = 0;
                info_.pci.mmio_count  = 0;

                if (frame.ranges_value == nullptr || frame.ranges_length == 0)
                    return error::none;

                const u32 entry_cells =
                    frame.own_address_cells + frame.address_cells + frame.own_size_cells;
                if (entry_cells == 0)
                    return error::bad_cells;

                const u32 entry_bytes = entry_cells * 4;
                u32       offset      = 0;

                while (offset < frame.ranges_length) {
                    if (!range_fits(offset, entry_bytes, frame.ranges_length))
                        return error::bad_cells;

                    const u8* entry = frame.ranges_value + offset;

                    const u32  flags        = core::be<u32>::load(entry);
                    const u32  space        = (flags >> 24) & 0x3u;
                    const bool prefetchable = (flags & (1u << 30)) != 0;

                    u32 cursor = frame.own_address_cells * 4;
                    u64 base   = 0;
                    u64 size   = 0;

                    if (!decode_cells(entry + cursor, frame.address_cells, base))
                        return error::bad_cells;

                    cursor += frame.address_cells * 4;

                    if (!decode_cells(entry + cursor, frame.own_size_cells, size))
                        return error::bad_cells;

                    offset += entry_bytes;

                    // Space 0 is config space and 1 is I/O; neither is a
                    // memory BAR window.
                    if (space < 2u || size == 0)
                        continue;

                    u64 end = 0;

                    if (!add_checked(base, size, end))
                        return error::bad_cells;

                    if (info_.pci.range_count >= virt::max_pci_ranges)
                        return error::too_many_regions;

                    info_.pci.ranges[info_.pci.range_count++] = {base, size, space == 3u,
                                                                 prefetchable};

                    bool duplicate = false;

                    for (u32 index = 0; index < info_.pci.mmio_count; ++index) {
                        if (info_.pci.mmio[index].base == base &&
                            info_.pci.mmio[index].size == size)
                            duplicate = true;
                    }

                    if (!duplicate && info_.pci.mmio_count < virt::max_pci_mmio_windows)
                        info_.pci.mmio[info_.pci.mmio_count++] = {base, size};
                }

                return error::none;
            }

            [[nodiscard]] error parse_property(const shared::property& value) {
                node_frame& frame = frames_[depth_ - 1];

                const char* name = value.name;

                if (equal_text(name, "#address-cells") ||
                    equal_text(name, "#size-cells")) {
                    u32 cells = 0;

                    const error status =
                        parse_cells_property(value.value, value.length, cells);

                    if (status != error::none)
                        return status;

                    if (equal_text(name, "#address-cells"))
                        frame.own_address_cells = cells;
                    else
                        frame.own_size_cells = cells;

                    return error::none;
                }

                if (equal_text(name, "phandle") || equal_text(name, "linux,phandle")) {
                    if (value.length != 4)
                        return error::bad_cells;

                    frame.phandle     = core::be<u32>::load(value.value);
                    frame.has_phandle = true;

                    return error::none;
                }

                if (frame.is_chosen) {
                    if (equal_text(name, "stdout-path") ||
                        equal_text(name, "linux,stdout-path")) {
                        if (!read_string(value.value, value.length, stdout_path_,
                                         console_path_size))
                            return error::bad_string;

                        has_stdout_ = true;

                        return error::none;
                    }

                    if (equal_text(name, "bootargs")) {
                        if (!read_string(value.value, value.length, info_.cmdline,
                                         sizeof info_.cmdline))
                            return error::bad_string;

                        return error::none;
                    }

                    if (equal_text(name, "linux,initrd-start")) {
                        if (!read_integer(value.value, value.length, info_.initrd_start))
                            return error::bad_cells;

                        return error::none;
                    }

                    if (equal_text(name, "linux,initrd-end")) {
                        if (!read_integer(value.value, value.length, info_.initrd_end))
                            return error::bad_cells;

                        return error::none;
                    }

                    if (equal_text(name, "rng-seed")) {
                        const usz count = value.length < sizeof info_.rng_seed
                                              ? value.length
                                              : sizeof info_.rng_seed;

                        for (usz index = 0; index < count; ++index) {
                            info_.rng_seed[index] = value.value[index];
                        }

                        info_.rng_seed_length = static_cast<u32>(count);

                        return error::none;
                    }
                }

                if (frame.is_psci_node) {
                    if (equal_text(name, "method")) {
                        if (!read_string(value.value, value.length, psci_method_,
                                         sizeof psci_method_))
                            return error::bad_string;

                        has_psci_method_ = true;

                        return error::none;
                    }

                    if (equal_text(name, "psci_version")) {
                        if (value.length != 4)
                            return error::bad_cells;

                        psci_version_     = core::be<u32>::load(value.value);
                        has_psci_version_ = true;

                        return error::none;
                    }

                    if (equal_text(name, "cpu_on")) {
                        if (value.length != 4)
                            return error::bad_cells;

                        info_.psci.cpu_on_function = core::be<u32>::load(value.value);

                        return error::none;
                    }
                }

                if (frame.is_aliases) {
                    add_alias(name, text_length(name), value.value, value.length);

                    return error::none;
                }

                if (equal_text(name, "device_type")) {
                    frame.device_type_memory =
                        value_equals_text(value.value, value.length, "memory");

                    return error::none;
                }

                if (frame.is_cpu && equal_text(name, "enable-method")) {
                    frame.enable_psci =
                        value_equals_text(value.value, value.length, "psci");

                    return error::none;
                }

                if (frame.is_cpu && equal_text(name, "reg"))
                    return parse_cpu_reg(value.value, value.length, frame);

                if (equal_text(name, "bus-range")) {
                    if (value.length != 8)
                        return error::bad_cells;

                    frame.pci_bus_start     = core::be<u32>::load(value.value);
                    frame.pci_bus_end       = core::be<u32>::load(value.value + 4);
                    frame.has_pci_bus_range = true;

                    return error::none;
                }

                if (equal_text(name, "clock-frequency")) {
                    if (value.length != 4)
                        return error::bad_cells;

                    frame.clock_hz = core::be<u32>::load(value.value);

                    return error::none;
                }

                if (equal_text(name, "compatible")) {
                    frame.is_pl011 = shared::compatible_contains(value, "arm,pl011");
                    frame.is_pl031 = shared::compatible_contains(value, "arm,pl031");
                    frame.is_gic   = shared::compatible_contains(value, "arm,gic-v3");
                    frame.is_legacy_gic =
                        shared::compatible_contains(value, "arm,cortex-a15-gic") ||
                        shared::compatible_contains(value, "arm,gic-400") ||
                        shared::compatible_contains(value, "arm,gic-v2");
                    frame.is_virtio_mmio =
                        shared::compatible_contains(value, "virtio,mmio");
                    frame.is_pci_ecam =
                        shared::compatible_contains(value, "pci-host-ecam-generic");

                    return error::none;
                }

                if (equal_text(name, "interrupt-controller")) {
                    if (value.length != 0)
                        return error::bad_cells;

                    frame.is_interrupt_controller = true;

                    return error::none;
                }

                if (equal_text(name, "#interrupt-cells"))
                    return parse_cells_property(value.value, value.length,
                                                frame.interrupt_cells);

                // The host bridge's properties are unordered: compatible may
                // come after the map, so collect them per node and only use
                // them when the node pops as the PCI ECAM host.  Lengths are
                // validated at that point so an unrelated nexus cannot reject
                // the boot.
                if (equal_text(name, "interrupt-map")) {
                    frame.intx_map        = value.value;
                    frame.intx_map_length = value.length;

                    return error::none;
                }

                if (equal_text(name, "interrupt-map-mask")) {
                    const u32 cells = value.length / 4;

                    if ((value.length & 3U) != 0 || cells > max_intx_mask_cells)
                        return error::bad_cells;

                    for (u32 index = 0; index < cells; ++index) {
                        frame.intx_mask[index] =
                            core::be<u32>::load(value.value + index * 4);
                    }

                    frame.intx_mask_cells = cells;
                    frame.has_intx_mask   = true;

                    return error::none;
                }

                // A GIC interrupt specifier is <type number flags>.  Keep the
                // first one; only the PL011 console consumes it, and FDT
                // property order is arbitrary so it is resolved at node pop.
                if (equal_text(name, "interrupts")) {
                    if (value.length < gic_interrupt_cells * 4)
                        return error::none;

                    frame.interrupt_type   = core::be<u32>::load(value.value);
                    frame.interrupt_number = core::be<u32>::load(value.value + 4);
                    frame.has_interrupt    = true;

                    return error::none;
                }

                if (equal_text(name, "#redistributor-regions"))
                    return parse_cells_property(value.value, value.length,
                                                frame.redistributor_regions);

                if (equal_text(name, "ranges")) {
                    frame.ranges_value  = value.value;
                    frame.ranges_length = value.length;

                    return error::none;
                }

                if (equal_text(name, "reg"))
                    return parse_register(value.value, value.length, frame);

                return error::none;
            }

            [[nodiscard]] error parse_cells_property(const u8* value, u32 length,
                                                     u32& destination) const {
                if (length != 4)
                    return error::bad_cells;

                const u32 cells = core::be<u32>::load(value);
                if (cells > max_cell_count)
                    return error::bad_cells;

                destination = cells;

                return error::none;
            }

            void add_alias(const char* name, u32 length, const u8* value,
                           u32 value_length) {
                if (alias_count_ >= max_aliases || length == 0 ||
                    length + 1 > alias_name_size)
                    return;

                alias_entry& alias = aliases_[alias_count_];

                for (u32 index = 0; index < length; ++index) {
                    alias.name[index] = name[index];
                }

                alias.name[length] = '\0';

                if (!read_string(value, value_length, alias.target, console_path_size))
                    return;

                ++alias_count_;
            }

            /// CPU nodes carry a `reg` that is only an affinity value: the
            /// parent `/cpus` declares `#size-cells = 0`, so the generic
            /// register parser (which requires a size) does not apply.
            [[nodiscard]] error parse_cpu_reg(const u8* value, u32 length,
                                              node_frame& frame) {
                if (depth_ < 2)
                    return error::none;

                const u32 address_cells = frame.address_cells;

                if (address_cells == 0 || address_cells > max_decode_cells ||
                    length != address_cells * 4)
                    return error::bad_cells;

                u64 base = 0;

                if (!decode_cells(value, address_cells, base))
                    return error::bad_cells;

                frame.register_base = base;
                frame.has_register  = true;

                return error::none;
            }

            [[nodiscard]] error parse_register(const u8* value, u32 length,
                                               node_frame& frame) {
                if (depth_ < 2)
                    return error::none;

                const bool memory_node   = frame.is_memory;
                const bool reserved_node = frame.is_reserved_child;

                const u32 address_cells = frame.address_cells;
                const u32 size_cells    = frame.size_cells;

                if (address_cells == 0 || size_cells == 0 ||
                    address_cells > max_decode_cells || size_cells > max_decode_cells)
                    return memory_node || reserved_node ? error::bad_cells : error::none;

                const u32 pair_cells = address_cells + size_cells;
                const u32 pair_bytes = pair_cells * 4;

                if (length == 0 || (length % pair_bytes) != 0)
                    return memory_node || reserved_node ? error::bad_cells : error::none;

                const u32 pairs = length / pair_bytes;

                for (u32 index = 0; index < pairs; ++index) {
                    const u8* pair = value + index * pair_bytes;

                    u64 base = 0;
                    u64 size = 0;

                    if (!decode_cells(pair, address_cells, base) ||
                        !decode_cells(pair + address_cells * 4, size_cells, size))
                        return error::bad_cells;

                    u64 end = 0;

                    if (!add_checked(base, size, end))
                        return error::bad_cells;

                    ++frame.register_total;

                    if (frame.register_count < max_register_pairs)
                        frame.registers[frame.register_count++] = {base, size};

                    if (memory_node && size != 0) {
                        if (frame.memory_range_count >= max_memory_ranges_per_node)
                            return error::too_many_regions;

                        frame.memory_ranges[frame.memory_range_count++] = {base, size};
                    }

                    if (reserved_node && size != 0) {
                        if (info_.reserved.count() >= mm::memory_map::max_regions)
                            return error::too_many_regions;

                        info_.reserved.add(base, size, mm::memory_type::reserved);
                    }

                    if (index == 0 && !memory_node && !reserved_node) {
                        frame.register_base = base;
                        frame.register_size = size;
                        frame.has_register  = true;
                    }
                }

                return error::none;
            }

            [[nodiscard]] bool path_is(const char* path, const char* text) const {
                return equal_text(path, text);
            }

            [[nodiscard]] bool path_is_cpu(const char* path) const {
                constexpr const char* prefix = "/cpus/cpu@";

                constexpr u32 size = 10;

                return text_length(path) > size && starts_with(path, prefix);
            }

            [[nodiscard]] bool path_is_memory(const char* path) const {
                constexpr const char* prefix = "/memory";

                constexpr u32 size = 7;

                const u32 length = text_length(path);

                if (length < size || !starts_with(path, prefix))
                    return false;

                return length == size || path[size] == '@';
            }

            [[nodiscard]] bool path_is_reserved_child(const char* path) const {
                constexpr const char* prefix = "/reserved-memory/";

                constexpr u32 size = 17;

                return text_length(path) > size && starts_with(path, prefix);
            }

            /// Translate the host bridge interrupt-map entries whose parent is
            /// the GICv3 into the runtime INTx table.  One entry is <child
            /// unit address, child interrupt specifier, parent phandle, parent
            /// unit address, parent interrupt specifier>.  Every entry must
            /// name the GIC as its parent: the stride depends on the parent's
            /// cell counts, so a foreign parent cannot be skipped without
            /// losing the position of the remaining entries.  The parent cell
            /// counts come from the GIC node, so the map is resolved after the
            /// walk.
            [[nodiscard]] error resolve_pci_intx() {
                if (!has_pci_intx_ || gic_phandle_ == 0 || !info_.gic.present)
                    return error::none;

                if (intx_child_address_cells != astia::arch::pci_intx_address_cells ||
                    intx_child_interrupt_cells != 1 || (intx_map_length_ & 3U) != 0)
                    return error::bad_cells;

                if (gic_interrupt_cells_ != gic_interrupt_cells)
                    return error::bad_cells;

                const u32 total_cells = intx_map_length_ / 4;
                const u32 entry_cells = intx_child_address_cells +
                                        intx_child_interrupt_cells + 1 +
                                        gic_parent_address_cells_ + gic_interrupt_cells_;

                if (total_cells == 0 || entry_cells == 0 ||
                    (total_cells % entry_cells) != 0)
                    return error::bad_cells;

                astia::arch::pci_intx_table table{};

                for (u32& mask : table.address_mask) {
                    mask = 0xffffffffU;
                }

                table.pin_mask = 0xffffffffU;

                if (has_intx_mask_) {
                    const u32 mask_cells =
                        intx_child_address_cells + intx_child_interrupt_cells;

                    if (intx_mask_cells_ != mask_cells)
                        return error::bad_cells;

                    for (u32 index = 0; index < astia::arch::pci_intx_address_cells;
                         ++index) {
                        table.address_mask[index] =
                            index < intx_child_address_cells ? intx_mask_[index] : 0;
                    }

                    table.pin_mask = intx_mask_[intx_child_address_cells];
                }

                for (u32 offset = 0; offset < total_cells; offset += entry_cells) {
                    const u8* entry = intx_map_ + offset * 4;

                    u32 cursor = 0;
                    u32 address[astia::arch::pci_intx_address_cells]{};

                    for (u32 cell = 0; cell < intx_child_address_cells; ++cell) {
                        address[cell] = core::be<u32>::load(entry + (cursor++) * 4);
                    }

                    const u32 pin    = core::be<u32>::load(entry + (cursor++) * 4);
                    const u32 parent = core::be<u32>::load(entry + (cursor++) * 4);

                    // A foreign interrupt parent has its own cell counts, so
                    // the rest of the map cannot be walked reliably.
                    if (parent != gic_phandle_)
                        return error::bad_cells;

                    cursor += gic_parent_address_cells_;

                    const u32 type   = core::be<u32>::load(entry + (cursor++) * 4);
                    const u32 number = core::be<u32>::load(entry + (cursor++) * 4);
                    const u32 flags  = core::be<u32>::load(entry + (cursor++) * 4);

                    const u32 intid = gic_intid(type, number);

                    if (intid == 0)
                        continue;

                    if (table.count >= astia::arch::max_pci_intx_entries)
                        return error::too_many_regions;

                    astia::arch::pci_intx_entry& out = table.entries[table.count++];

                    for (u32 cell = 0; cell < astia::arch::pci_intx_address_cells;
                         ++cell) {
                        out.address[cell] =
                            cell < intx_child_address_cells ? address[cell] : 0;
                    }

                    out.pin     = pin;
                    out.intid   = intid;
                    out.trigger = flags;
                }

                info_.pci.intx = table;

                return error::none;
            }

            [[nodiscard]] error finalize_psci() {
                if (!has_psci_method_ && !has_psci_version_)
                    return error::none;

                if (!has_psci_method_)
                    return error::bad_psci;

                if (equal_text(psci_method_, "hvc"))
                    info_.psci.smc = false;
                else if (equal_text(psci_method_, "smc"))
                    info_.psci.smc = true;
                else
                    return error::bad_psci;

                info_.psci.present = true;
                info_.psci.version = psci_version_;

                return error::none;
            }

            void resolve_console() {
                info_.console.base   = 0;
                info_.console.size   = 0;
                info_.console.irq    = 0;
                info_.console.source = virt::console_source::platform_default;

                __builtin_memset(info_.console.path, 0, sizeof info_.console.path);

                if (!has_stdout_)
                    return;

                char target[console_path_size]{};
                u32  target_length = 0;

                for (u32 index = 0; index < console_path_size - 1; ++index) {
                    const char value = stdout_path_[index];

                    if (value == '\0' || value == ':')
                        break;

                    target[target_length++] = value;
                }

                target[target_length] = '\0';

                if (target_length == 0)
                    return;

                const char* resolved = target;

                if (target[0] != '/') {
                    resolved = nullptr;

                    for (usz index = 0; index < alias_count_; ++index) {
                        if (equal_text(aliases_[index].name, target)) {
                            resolved = aliases_[index].target;

                            break;
                        }
                    }

                    if (resolved == nullptr)
                        return;
                }

                for (usz index = 0; index < console_count_; ++index) {
                    const console_candidate& candidate = consoles_[index];

                    if (!equal_text(candidate.path, resolved))
                        continue;

                    if (candidate.base != console_.base ||
                        candidate.size < console_.minimum_size)
                        continue;

                    info_.console.base     = candidate.base;
                    info_.console.size     = candidate.size;
                    info_.console.clock_hz = candidate.clock_hz;
                    info_.console.irq      = candidate.irq;
                    info_.console.source   = virt::console_source::device_tree;

                    for (u32 character = 0; character < console_path_size; ++character) {
                        info_.console.path[character] = candidate.path[character];

                        if (candidate.path[character] == '\0')
                            break;
                    }

                    return;
                }
            }

            const u8*         blob_   = nullptr;
            u32               window_ = 0;
            console_policy    console_;
            virt::boot_info&  info_;
            header            header_{};
            node_frame        frames_[max_depth]{};
            u32               depth_ = 0;
            alias_entry       aliases_[max_aliases]{};
            usz               alias_count_ = 0;
            console_candidate consoles_[max_console_nodes]{};
            usz               console_count_ = 0;
            char              stdout_path_[console_path_size]{};
            char              psci_method_[8]{};
            bool              has_psci_method_   = false;
            bool              has_psci_version_  = false;
            u32               psci_version_      = 0;
            bool              has_stdout_        = false;
            bool              root_seen_         = false;
            bool              has_memory_        = false;
            u32               reservation_limit_ = 0;
            error             last_error_        = error::none;

            // PCI INTx state: the host bridge's raw interrupt-map (a window
            // into the blob), its mask, and the GIC parent's phandle/cell
            // counts collected during the walk and resolved afterwards.
            const u8* intx_map_        = nullptr;
            u32       intx_map_length_ = 0;
            u32       intx_mask_[max_intx_mask_cells]{};
            u32       intx_mask_cells_           = 0;
            bool      has_intx_mask_             = false;
            u32       intx_child_address_cells   = 0;
            u32       intx_child_interrupt_cells = 0;
            bool      has_pci_intx_              = false;
            u32       gic_phandle_               = 0;
            u32       gic_parent_address_cells_  = 0;
            u32       gic_interrupt_cells_       = 0;
        };
    } // namespace

    const char* describe(error value) {
        switch (value) {
        case error::none:
            return "none";
        case error::bad_magic:
            return "bad-magic";
        case error::too_small:
            return "too-small";
        case error::bad_version:
            return "bad-version";
        case error::bad_bounds:
            return "bad-bounds";
        case error::bad_alignment:
            return "bad-alignment";
        case error::bad_structure:
            return "bad-structure";
        case error::bad_token:
            return "bad-token";
        case error::depth_overflow:
            return "depth-overflow";
        case error::bad_string:
            return "bad-string";
        case error::bad_name:
            return "bad-name";
        case error::bad_cells:
            return "bad-cells";
        case error::too_many_regions:
            return "too-many-regions";
        case error::no_memory:
            return "no-memory";
        case error::bad_gic:
            return "bad-gic";
        case error::bad_psci:
            return "bad-psci";
        }

        return "unknown";
    }

    error parse(const u8* blob, u32 window_size, console_policy console,
                virt::boot_info& info) {
        if (blob == nullptr)
            return error::bad_bounds;

        info = {};

        parser instance{blob, window_size, console, info};

        return instance.run();
    }
} // namespace astia::boot::aarch64::fdt
