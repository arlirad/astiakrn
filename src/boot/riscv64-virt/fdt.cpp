#include <astia/boot/riscv64/fdt.hpp>
#include <astia/core/endian.hpp>

namespace astia::boot::riscv64::fdt {
    namespace {
        constexpr u32 header_size      = 40;
        constexpr u32 max_depth        = 32;
        constexpr u32 max_decode_cells = 2;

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

        [[nodiscard]] bool list_contains_text(const u8* value, u32 length,
                                              const char* expected) {
            u32 index = 0;

            while (index < length) {
                const u32 start = index;

                while (index < length && value[index] != '\0') {
                    ++index;
                }

                if (index == length)
                    return false;

                if (equal_bytes(value + start, index - start, expected))
                    return true;

                ++index;
            }

            return false;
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

        /// Compares a string property value, which includes its trailing NUL
        /// in the FDT property length, with a C string.
        [[nodiscard]] bool property_equals(const u8* value, u32 length,
                                           const char* text) {
            if (value == nullptr)
                return false;

            if (length > 0 && value[length - 1] == '\0')
                --length;

            return equal_bytes(value, length, text);
        }

        /// True when the node's base name (the part before '@') is `text`.
        [[nodiscard]] bool base_name_is(const u8* name, u32 length, const char* text) {
            u32 base_length = 0;

            while (base_length < length && name[base_length] != '@') {
                ++base_length;
            }

            return equal_bytes(name, base_length, text);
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

        /// Decodes one big-endian cell sequence of at most two cells.
        [[nodiscard]] u64 decode_value(const u8* value, u32 cells) {
            u64 result = 0;

            for (u32 index = 0; index < cells; ++index) {
                result = (result << 32) |
                         static_cast<u64>(core::be<u32>::load(value + index * 4));
            }

            return result;
        }

        using address_range = virt::address_range;

        /// One open node on the walk stack: its name plus the properties that
        /// classify it.  Properties may arrive in any order, so classification
        /// is deferred to the node's end.  Bus cell counts are inherited from
        /// the parent at entry, exactly as the FDT specification defines them.
        struct node_frame {
            const u8* name        = nullptr;
            u32       name_length = 0;

            const u8* reg        = nullptr;
            u32       reg_length = 0;

            const u8* device_type        = nullptr;
            u32       device_type_length = 0;

            const u8* compatible        = nullptr;
            u32       compatible_length = 0;

            u32  timebase_frequency = 0;
            bool has_timebase       = false;

            u32 address_cells       = 2;
            u32 size_cells          = 1;
            u32 child_address_cells = 2;
            u32 child_size_cells    = 1;
        };

        class parser {
            public:
            parser(const u8* blob, u32 window_size, console_policy console,
                   virt::boot_info& info)
                : blob_(blob), window_size_(window_size), console_(console), info_(info) {
            }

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

                const error walk_result = walk();

                if (walk_result != error::none)
                    return walk_result;

                if (info_.memory_count == 0)
                    return error::no_memory;

                if (console_mismatch_)
                    return error::bad_console;

                if (!found_console_)
                    return error::no_console;

                if (has_stdout_path_ && !equal_text(stdout_path_, info_.console_path))
                    return error::bad_console;

                if (!found_plic_)
                    return error::no_plic;

                info_.dtb_size = totalsize_;

                return error::none;
            }

            private:
            [[nodiscard]] const u8* structure() const {
                return blob_ + struct_offset_;
            }

            [[nodiscard]] const u8* strings() const {
                return blob_ + strings_offset_;
            }

            /// Path of the node being finished, which the walk has already
            /// popped: frames_[0] is the root and frames_[depth_] the node.
            [[nodiscard]] bool current_path(char* out, usz capacity) const {
                usz used = 0;

                out[used++] = '/';

                for (u32 index = 1; index <= depth_; ++index) {
                    if (index != 1) {
                        if (used + 1 >= capacity)
                            return false;

                        out[used++] = '/';
                    }

                    const node_frame& frame = frames_[index];

                    for (u32 character = 0; character < frame.name_length; ++character) {
                        if (used + 1 >= capacity)
                            return false;

                        out[used++] = static_cast<char>(frame.name[character]);
                    }
                }

                out[used] = '\0';

                return true;
            }

            void decode_memory(const node_frame& frame) {
                const u32 entry_cells = frame.address_cells + frame.size_cells;

                if (entry_cells == 0 || frame.address_cells == 0)
                    return;

                const u32 entry_bytes = entry_cells * 4;

                for (u32 offset = 0; offset + entry_bytes <= frame.reg_length;
                     offset += entry_bytes) {
                    if (info_.memory_count >= virt::max_memory_regions) {
                        memory_overflow_ = true;

                        return;
                    }

                    const u8* entry = frame.reg + offset;

                    address_range range{};

                    range.base = decode_value(entry, frame.address_cells);
                    range.size =
                        decode_value(entry + frame.address_cells * 4, frame.size_cells);

                    if (range.size == 0)
                        continue;

                    info_.memory[info_.memory_count++] = range;
                }
            }

            [[nodiscard]] bool decode_first_range(const node_frame& frame,
                                                  address_range&    range) const {
                const u32 entry_cells = frame.address_cells + frame.size_cells;

                if (frame.reg == nullptr || frame.address_cells == 0 ||
                    entry_cells == 0 || frame.reg_length < entry_cells * 4)
                    return false;

                range.base = decode_value(frame.reg, frame.address_cells);
                range.size =
                    decode_value(frame.reg + frame.address_cells * 4, frame.size_cells);

                return true;
            }

            void finish_node(u32 index) {
                const node_frame& frame = frames_[index];

                if (base_name_is(frame.name, frame.name_length, "memory") &&
                    property_equals(frame.device_type, frame.device_type_length,
                                    "memory")) {
                    decode_memory(frame);

                    return;
                }

                if (base_name_is(frame.name, frame.name_length, "serial") &&
                    list_contains_text(frame.compatible, frame.compatible_length,
                                       "ns16550a")) {
                    address_range range{};

                    if (!decode_first_range(frame, range) ||
                        range.base != console_.base ||
                        range.size < console_.minimum_size) {
                        console_mismatch_ = true;

                        return;
                    }

                    info_.console  = range;
                    found_console_ = true;

                    if (!current_path(info_.console_path, virt::console_path_capacity))
                        info_.console_path[0] = '\0';

                    return;
                }

                if (list_contains_text(frame.compatible, frame.compatible_length,
                                       "riscv,plic0") ||
                    list_contains_text(frame.compatible, frame.compatible_length,
                                       "sifive,plic-1.0.0")) {
                    address_range range{};

                    if (decode_first_range(frame, range)) {
                        info_.plic  = range;
                        found_plic_ = true;
                    }

                    return;
                }

                if (base_name_is(frame.name, frame.name_length, "cpus") &&
                    frame.has_timebase)
                    info_.timebase_frequency = frame.timebase_frequency;
            }

            void handle_property(const char* name, const u8* data, u32 length) {
                node_frame& frame = frames_[depth_ - 1];

                if (equal_text(name, "reg")) {
                    frame.reg        = data;
                    frame.reg_length = length;
                }
                else if (equal_text(name, "device_type")) {
                    frame.device_type        = data;
                    frame.device_type_length = length;
                }
                else if (equal_text(name, "compatible")) {
                    frame.compatible        = data;
                    frame.compatible_length = length;
                }
                else if (equal_text(name, "#address-cells")) {
                    if (length >= 4)
                        frame.child_address_cells = core::be<u32>::load(data);
                }
                else if (equal_text(name, "#size-cells")) {
                    if (length >= 4)
                        frame.child_size_cells = core::be<u32>::load(data);
                }
                else if (equal_text(name, "timebase-frequency")) {
                    if (length >= 4) {
                        frame.timebase_frequency = core::be<u32>::load(data);
                        frame.has_timebase       = true;
                    }
                }
                else if (equal_text(name, "stdout-path") || equal_text(name, "stdout")) {
                    char text[virt::console_path_capacity]{};

                    // An alias such as "serial0:115200n8" is not a path; only
                    // absolute paths are comparable with the console node.
                    if (!has_stdout_path_ &&
                        read_string(data, length, text, virt::console_path_capacity) &&
                        text[0] == '/') {
                        usz used = 0;

                        while (text[used] != '\0' && text[used] != ':') {
                            stdout_path_[used] = text[used];

                            ++used;
                        }

                        stdout_path_[used] = '\0';
                        has_stdout_path_   = true;
                    }
                }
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

                        frames_[depth_] = node_frame{};

                        node_frame& frame = frames_[depth_];

                        frame.name        = name_start;
                        frame.name_length = name_length;

                        if (depth_ != 0) {
                            const node_frame& parent = frames_[depth_ - 1];

                            frame.address_cells = parent.child_address_cells;
                            frame.size_cells    = parent.child_size_cells;
                        }

                        frame.child_address_cells = frame.address_cells;
                        frame.child_size_cells    = frame.size_cells;

                        ++depth_;
                    }
                    else if (token == token_end_node) {
                        if (depth_ == 0)
                            return error::bad_structure;

                        --depth_;
                        finish_node(depth_);
                    }
                    else if (token == token_prop) {
                        if (!range_fits(offset, 8, struct_size_))
                            return error::bad_structure;

                        if (depth_ == 0)
                            return error::bad_structure;

                        const u32 length  = core::be<u32>::load(structure() + offset);
                        const u32 nameoff = core::be<u32>::load(structure() + offset + 4);

                        offset += 8;

                        if (!range_fits(offset, length, struct_size_))
                            return error::bad_structure;

                        if (nameoff >= strings_size_)
                            return error::bad_string;

                        bool terminated = false;

                        for (u32 index = nameoff; index < strings_size_; ++index) {
                            if (strings()[index] == 0) {
                                terminated = true;

                                break;
                            }
                        }

                        if (!terminated)
                            return error::bad_string;

                        handle_property(
                            reinterpret_cast<const char*>(strings() + nameoff),
                            structure() + offset, length);

                        u32 next = 0;

                        if (!align_up4(offset + length, next) || next > struct_size_)
                            return error::bad_structure;

                        offset = next;
                    }
                    else if (token == token_nop) {
                        continue;
                    }
                    else if (token == token_end) {
                        saw_end = true;

                        break;
                    }
                    else {
                        return error::bad_token;
                    }
                }

                if (!saw_end || depth_ != 0)
                    return error::bad_structure;

                if (memory_overflow_)
                    return error::too_many_regions;

                return error::none;
            }

            const u8*        blob_;
            u32              window_size_;
            console_policy   console_;
            virt::boot_info& info_;

            u32 totalsize_      = 0;
            u32 struct_offset_  = 0;
            u32 struct_size_    = 0;
            u32 strings_offset_ = 0;
            u32 strings_size_   = 0;

            node_frame frames_[max_depth]{};
            u32        depth_ = 0;

            bool found_console_    = false;
            bool console_mismatch_ = false;
            bool found_plic_       = false;
            bool memory_overflow_  = false;
            bool has_stdout_path_  = false;

            char stdout_path_[virt::console_path_capacity]{};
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
        case error::no_console:
            return "no-console";
        case error::bad_console:
            return "bad-console";
        case error::no_plic:
            return "no-plic";
        }

        return "unknown";
    }

    error parse(const u8* blob, u32 window_size, console_policy console,
                virt::boot_info& info) {
        parser walker{blob, window_size, console, info};

        return walker.run();
    }
} // namespace astia::boot::riscv64::fdt
