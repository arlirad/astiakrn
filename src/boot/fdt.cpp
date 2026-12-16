#include <astia/boot/fdt.hpp>
#include <astia/core/endian.hpp>

namespace astia::boot::fdt {
    namespace {
        constexpr u32 header_size   = 40;
        constexpr u32 max_depth     = 64;
        constexpr u32 path_capacity = 256;
        constexpr u32 max_bus_cells = 0x10;

        constexpr u32 token_begin_node = 0x00000001;
        constexpr u32 token_end_node   = 0x00000002;
        constexpr u32 token_prop       = 0x00000003;
        constexpr u32 token_nop        = 0x00000004;
        constexpr u32 token_end        = 0x00000009;

        constexpr u32 min_version = 17;
        constexpr u32 min_compat  = 16;

        constexpr u32 fdt_magic = 0xd00dfeed;

        [[nodiscard]] bool align_up4(u32 value, u32& result) {
            if (value > 0xfffffffcU)
                return false;

            result = (value + 3U) & ~3U;

            return true;
        }

        [[nodiscard]] bool range_fits(u32 offset, u32 size, u32 total) {
            return offset <= total && size <= total - offset;
        }

        [[nodiscard]] bool valid_name_character(u8 value) {
            return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'z') ||
                   (value >= 'A' && value <= 'Z') || value == ',' || value == '.' ||
                   value == '_' || value == '+' || value == '-';
        }

        [[nodiscard]] bool valid_node_name(const u8* name, u32 length) {
            if (length == 0)
                return false;

            bool saw_unit_address = false;

            for (u32 index = 0; index < length; ++index) {
                if (name[index] == '@') {
                    if (saw_unit_address || index == 0 || index + 1 == length)
                        return false;

                    saw_unit_address = true;

                    continue;
                }

                if (!valid_name_character(name[index]))
                    return false;
            }

            return true;
        }

        [[nodiscard]] bool decode_cells(const u8* value, u32 count, u64& result) {
            if (count == 0 || count > 2)
                return false;

            result = 0;

            for (u32 index = 0; index < count; ++index) {
                result = (result << 32) |
                         static_cast<u64>(core::be<u32>::load(value + index * 4));
            }

            return true;
        }

        /// One open node: its name, the path length to restore on exit, the
        /// bus cells inherited for its own reg, and the cells it declares for
        /// its children.
        struct frame {
            const u8* name                = nullptr;
            u32       name_length         = 0;
            u32       path_length_before  = 0;
            u32       address_cells       = 2;
            u32       size_cells          = 1;
            u32       child_address_cells = 2;
            u32       child_size_cells    = 1;
        };

        class walker {
            public:
            walker(const u8* blob, u32 window_size, visitor& sink)
                : blob_(blob), window_size_(window_size), sink_(sink) {}

            [[nodiscard]] error run() {
                const u32 magic = core::be<u32>::load(blob_);
                if (magic != fdt_magic)
                    return error::bad_magic;

                totalsize_ = core::be<u32>::load(blob_ + 4);

                if (totalsize_ < header_size || totalsize_ > window_size_)
                    return error::too_small;

                const u32 version                 = core::be<u32>::load(blob_ + 20);
                const u32 last_compatible_version = core::be<u32>::load(blob_ + 24);

                if (version < min_version || last_compatible_version > min_version ||
                    last_compatible_version < min_compat)
                    return error::bad_version;

                struct_offset_  = core::be<u32>::load(blob_ + 8);
                strings_offset_ = core::be<u32>::load(blob_ + 12);
                strings_size_   = core::be<u32>::load(blob_ + 32);
                struct_size_    = core::be<u32>::load(blob_ + 36);

                if ((struct_offset_ & 3u) != 0 ||
                    !range_fits(struct_offset_, struct_size_, totalsize_) ||
                    !range_fits(strings_offset_, strings_size_, totalsize_))
                    return error::bad_bounds;

                return walk();
            }

            private:
            [[nodiscard]] const u8* structure() const {
                return blob_ + struct_offset_;
            }

            [[nodiscard]] const u8* strings() const {
                return blob_ + strings_offset_;
            }

            [[nodiscard]] const char* property_name_at(u32 name_offset) const {
                if (name_offset >= strings_size_)
                    return nullptr;

                const char* name = reinterpret_cast<const char*>(strings() + name_offset);

                u32 length = 0;

                while (name_offset + length < strings_size_ && name[length] != '\0') {
                    ++length;
                }

                return name_offset + length < strings_size_ ? name : nullptr;
            }

            [[nodiscard]] node current_node() const {
                const frame& top = frames_[depth_ - 1];

                return {path_, reinterpret_cast<const char*>(top.name), depth_ - 1,
                        top.address_cells, top.size_cells};
            }

            [[nodiscard]] bool push_path(const frame& value) {
                if (depth_ == 0) {
                    path_length_ = 1;
                    path_[0]     = '/';
                    path_[1]     = '\0';

                    return true;
                }

                u32 used = path_length_;

                // The root path is already "/", so a child of the root only
                // appends its name; deeper nodes append "/name".
                if (depth_ > 1) {
                    if (used + 1 >= path_capacity)
                        return false;

                    path_[used++] = '/';
                }

                for (u32 index = 0; index < value.name_length; ++index) {
                    if (used + 1 >= path_capacity)
                        return false;

                    path_[used++] = static_cast<char>(value.name[index]);
                }

                path_[used]  = '\0';
                path_length_ = used;

                return true;
            }

            [[nodiscard]] error walk() {
                u32  offset  = 0;
                bool saw_end = false;

                while (offset < struct_size_) {
                    if (!range_fits(offset, 4, struct_size_))
                        return error::bad_structure;

                    const u32 token = core::be<u32>::load(structure() + offset);

                    offset += 4;

                    if (token == token_begin_node) {
                        const u8* name_start = structure() + offset;

                        u32 name_length = 0;

                        while (offset + name_length < struct_size_ &&
                               name_start[name_length] != 0) {
                            ++name_length;
                        }

                        if (offset + name_length >= struct_size_)
                            return error::bad_structure;

                        if (!valid_node_name(name_start, name_length) &&
                            !(depth_ == 0 && name_length == 0))
                            return error::bad_name;

                        u32 next = 0;

                        if (!align_up4(offset + name_length + 1, next) ||
                            next > struct_size_)
                            return error::bad_structure;

                        offset = next;

                        if (depth_ >= max_depth)
                            return error::depth_overflow;

                        if (depth_ == 0 && root_seen_)
                            return error::bad_structure;

                        frames_[depth_] = frame{};

                        frames_[depth_].name        = name_start;
                        frames_[depth_].name_length = name_length;

                        if (depth_ != 0) {
                            const frame& parent = frames_[depth_ - 1];

                            frames_[depth_].address_cells = parent.child_address_cells;
                            frames_[depth_].size_cells    = parent.child_size_cells;
                        }
                        else {
                            root_seen_ = true;
                        }

                        frames_[depth_].child_address_cells =
                            frames_[depth_].address_cells;
                        frames_[depth_].child_size_cells = frames_[depth_].size_cells;

                        frames_[depth_].path_length_before = path_length_;

                        if (!push_path(frames_[depth_]))
                            return error::bad_name;

                        ++depth_;

                        if (!sink_.begin_node(current_node()))
                            return error::rejected;
                    }
                    else if (token == token_end_node) {
                        if (depth_ == 0)
                            return error::bad_structure;

                        if (!sink_.end_node(current_node()))
                            return error::rejected;

                        --depth_;

                        path_length_        = frames_[depth_].path_length_before;
                        path_[path_length_] = '\0';
                    }
                    else if (token == token_prop) {
                        if (depth_ == 0 || !range_fits(offset, 8, struct_size_))
                            return error::bad_structure;

                        const u32 length = core::be<u32>::load(structure() + offset);
                        const u32 name_offset =
                            core::be<u32>::load(structure() + offset + 4);

                        offset += 8;

                        if (!range_fits(offset, length, struct_size_))
                            return error::bad_structure;

                        const char* name = property_name_at(name_offset);
                        if (name == nullptr)
                            return error::bad_string;

                        if (!handle_cells_property(name, structure() + offset, length))
                            return error::bad_bounds;

                        if (!sink_.property(property{name, structure() + offset, length}))
                            return error::rejected;

                        u32 next = 0;

                        if (!align_up4(offset + length, next) || next > struct_size_)
                            return error::bad_structure;

                        offset = next;
                    }
                    else if (token == token_nop) {
                        continue;
                    }
                    else if (token == token_end) {
                        if (depth_ != 0)
                            return error::bad_structure;

                        // FDT_END terminates the structure block: nothing may
                        // follow it inside the declared structure size.
                        if (offset != struct_size_)
                            return error::bad_structure;

                        saw_end = true;

                        break;
                    }
                    else {
                        return error::bad_token;
                    }
                }

                return saw_end ? error::none : error::bad_structure;
            }

            /// The walker owns the bus cell bookkeeping so every platform's
            /// reg decoding sees the same inherited values.
            [[nodiscard]] bool handle_cells_property(const char* name, const u8* value,
                                                     u32 length) {
                const bool is_address = name[0] == '#' && name[1] == 'a';
                const bool is_size    = name[0] == '#' && name[1] == 's';

                if (!is_address && !is_size)
                    return true;

                // Exact names only: "#address-cells", "#size-cells".
                const char* expected = is_address ? "#address-cells" : "#size-cells";

                u32 index = 0;

                while (expected[index] != '\0') {
                    if (name[index] != expected[index])
                        return true;

                    ++index;
                }

                if (name[index] != '\0' || length != 4)
                    return false;

                const u32 count = core::be<u32>::load(value);
                if (count > max_bus_cells)
                    return false;

                if (is_address)
                    frames_[depth_ - 1].child_address_cells = count;
                else
                    frames_[depth_ - 1].child_size_cells = count;

                return true;
            }

            const u8* blob_        = nullptr;
            u32       window_size_ = 0;
            visitor&  sink_;

            u32 totalsize_      = 0;
            u32 struct_offset_  = 0;
            u32 struct_size_    = 0;
            u32 strings_offset_ = 0;
            u32 strings_size_   = 0;

            frame frames_[max_depth]{};
            u32   depth_     = 0;
            bool  root_seen_ = false;

            char path_[path_capacity]{};
            u32  path_length_ = 0;
        };
    } // namespace

    const char* describe(error value) {
        switch (value) {
        case error::none:
            return "none";
        case error::bad_magic:
            return "bad magic";
        case error::too_small:
            return "blob does not fit the window";
        case error::bad_version:
            return "unsupported FDT version";
        case error::bad_bounds:
            return "structure or strings block out of bounds";
        case error::bad_structure:
            return "malformed structure block";
        case error::bad_token:
            return "unknown structure token";
        case error::depth_overflow:
            return "device tree nesting too deep";
        case error::bad_string:
            return "malformed string";
        case error::bad_name:
            return "invalid node name";
        case error::rejected:
            return "visitor rejected the tree";
        }

        return "unknown";
    }

    error walk(const u8* blob, u32 window_size, visitor& sink) {
        if (blob == nullptr || window_size < header_size)
            return error::too_small;

        walker traversal{blob, window_size, sink};

        return traversal.run();
    }

    bool decode_reg(const node& owner, const property& reg, address_range* ranges,
                    u32 capacity, u32& count) {
        const u32 cells = owner.address_cells + owner.size_cells;

        if (reg.value == nullptr || ranges == nullptr || cells == 0 ||
            (reg.length % (cells * 4)) != 0)
            return false;

        const u32 entries = reg.length / (cells * 4);

        if (entries == 0 || entries > capacity)
            return false;

        for (u32 entry = 0; entry < entries; ++entry) {
            const u8* cell = reg.value + entry * cells * 4;

            if (!decode_cells(cell, owner.address_cells, ranges[entry].base) ||
                !decode_cells(cell + owner.address_cells * 4, owner.size_cells,
                              ranges[entry].size))
                return false;
        }

        count = entries;

        return true;
    }

    bool compatible_contains(const property& compatible, const char* expected) {
        if (compatible.value == nullptr)
            return false;

        u32 index = 0;

        while (index < compatible.length) {
            const u32 start = index;

            while (index < compatible.length && compatible.value[index] != '\0') {
                ++index;
            }

            if (index == compatible.length)
                return false;

            const u32 length         = index - start;
            u32       expected_index = 0;

            while (expected_index < length &&
                   compatible.value[start + expected_index] ==
                       static_cast<u8>(expected[expected_index])) {
                ++expected_index;
            }

            if (expected_index == length && expected[expected_index] == '\0')
                return true;

            ++index;
        }

        return false;
    }
} // namespace astia::boot::fdt
