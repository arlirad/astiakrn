#include <astia/boot/fdt.hpp>
#include <astia/boot/riscv32/fdt.hpp>
#include <astia/core/endian.hpp>

#include "board.hpp"

namespace astia::boot::riscv32::fdt {
    namespace {
        constexpr u32 max_depth     = 32;
        constexpr u32 max_node_name = 128;

        constexpr u64 board_ram_base = astia::plat::riscv32_virt::ram_base;
        constexpr u64 board_ram_end =
            board_ram_base + astia::plat::riscv32_virt::ram_window;

        /// A memory region must lie inside the board's RAM window and stay
        /// representable in the 32-bit physical address space.
        [[nodiscard]] bool memory_range_fits(u64 base, u64 size) {
            if (base < board_ram_base || base >= board_ram_end || size == 0)
                return false;

            return size <= board_ram_end - base;
        }

        void copy_text(char* destination, u32 capacity, const char* source) {
            u32 index = 0;

            while (index + 1 < capacity && source[index] != '\0') {
                destination[index] = source[index];

                ++index;
            }

            destination[index] = '\0';
        }

        [[nodiscard]] bool equal_text(const char* first, const char* second) {
            while (*first != '\0' && *first == *second) {
                ++first;
                ++second;
            }

            return *first == *second;
        }

        /// Compares a string property value, which includes its trailing NUL
        /// in the FDT property length, with a C string.
        [[nodiscard]] bool property_equals(const u8* value, u32 length,
                                           const char* text) {
            if (value == nullptr)
                return false;

            if (length > 0 && value[length - 1] == '\0')
                --length;

            u32 index = 0;

            while (index < length && text[index] != '\0') {
                if (value[index] != static_cast<u8>(text[index]))
                    return false;

                ++index;
            }

            return index == length && text[index] == '\0';
        }

        /// True when the node's base name (the part before '@') is `text`.
        [[nodiscard]] bool base_name_is(const char* name, const char* text) {
            u32 base_length = 0;

            while (name[base_length] != '\0' && name[base_length] != '@') {
                ++base_length;
            }

            return property_equals(reinterpret_cast<const u8*>(name), base_length, text);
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

        [[nodiscard]] astia::boot::fdt::property view(const u8* value, u32 length) {
            astia::boot::fdt::property result{};

            result.value  = value;
            result.length = length;

            return result;
        }

        /// Decodes a big-endian integer property of 4 or 8 bytes.
        [[nodiscard]] bool decode_integer(const u8* value, u32 length, u64& out) {
            if (value == nullptr || (length != 4 && length != 8))
                return false;

            u64 result = 0;

            for (u32 index = 0; index < length; ++index) {
                result = (result << 8) | value[index];
            }

            out = result;

            return true;
        }

        /// One open node: its name plus the properties that classify it.
        /// Properties may arrive in any order, so classification is deferred
        /// to the node's end.  The name is copied because the walker only
        /// guarantees it for the duration of the callback.
        struct node_frame {
            char name[max_node_name]{};

            const u8* reg        = nullptr;
            u32       reg_length = 0;

            const u8* device_type        = nullptr;
            u32       device_type_length = 0;

            const u8* compatible        = nullptr;
            u32       compatible_length = 0;

            u32  timebase_frequency = 0;
            bool has_timebase       = false;

            u32 address_cells = 2;
            u32 size_cells    = 1;
        };

        class platform_visitor final : public astia::boot::fdt::visitor {
            public:
            platform_visitor(console_policy console, plic_policy plic,
                             virt::boot_info& info)
                : console_(console), plic_policy_(plic), info_(info) {}

            bool begin_node(const astia::boot::fdt::node& value) override {
                if (depth_ >= max_depth) {
                    platform_error_ = error::depth_overflow;

                    return false;
                }

                frames_[depth_] = node_frame{};
                copy_text(frames_[depth_].name, max_node_name, value.name);
                frames_[depth_].address_cells = value.address_cells;
                frames_[depth_].size_cells    = value.size_cells;

                ++depth_;

                return true;
            }

            bool property(const astia::boot::fdt::property& value) override {
                if (depth_ == 0) {
                    platform_error_ = error::bad_structure;

                    return false;
                }

                node_frame& frame = frames_[depth_ - 1];

                if (equal_text(value.name, "reg")) {
                    frame.reg        = value.value;
                    frame.reg_length = value.length;
                }
                else if (equal_text(value.name, "device_type")) {
                    frame.device_type        = value.value;
                    frame.device_type_length = value.length;
                }
                else if (equal_text(value.name, "compatible")) {
                    frame.compatible        = value.value;
                    frame.compatible_length = value.length;
                }
                else if (equal_text(value.name, "timebase-frequency")) {
                    if (value.length >= 4) {
                        frame.timebase_frequency = core::be<u32>::load(value.value);
                        frame.has_timebase       = true;
                    }
                }
                else if (equal_text(value.name, "linux,initrd-start") ||
                         equal_text(value.name, "initrd-start")) {
                    (void) decode_integer(value.value, value.length, info_.initrd_start);
                }
                else if (equal_text(value.name, "linux,initrd-end") ||
                         equal_text(value.name, "initrd-end")) {
                    (void) decode_integer(value.value, value.length, info_.initrd_end);
                }
                else if (equal_text(value.name, "rng-seed")) {
                    // /chosen only: raw bytes, kept verbatim for the entropy
                    // pool (QEMU injects a fresh seed into every boot).
                    const u32 copy = value.length < sizeof(info_.rng_seed)
                                         ? value.length
                                         : static_cast<u32>(sizeof(info_.rng_seed));

                    for (u32 index = 0; index < copy; ++index) {
                        info_.rng_seed[index] = value.value[index];
                    }

                    info_.rng_seed_length = copy;
                }
                else if (equal_text(value.name, "stdout-path") ||
                         equal_text(value.name, "stdout")) {
                    char text[virt::console_path_capacity]{};

                    // An alias such as "serial0:115200n8" is not a path; only
                    // absolute paths are comparable with the console node.
                    if (!has_stdout_path_ &&
                        read_string(value.value, value.length, text,
                                    virt::console_path_capacity) &&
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

                return true;
            }

            bool end_node(const astia::boot::fdt::node& value) override {
                if (depth_ == 0) {
                    platform_error_ = error::bad_structure;

                    return false;
                }

                --depth_;
                finish_node(depth_, value.path);

                // A platform rejection stops the walk; result() reports the
                // recorded error even though the node itself was well formed.
                return platform_error_ == error::none;
            }

            /// Platform checks run after the walk; `walk_error` is the shared
            /// walker's result.
            [[nodiscard]] error result(astia::boot::fdt::error walk_error) const {
                if (platform_error_ != error::none)
                    return platform_error_;

                if (walk_error == astia::boot::fdt::error::rejected)
                    return error::bad_structure;

                switch (walk_error) {
                case astia::boot::fdt::error::none:
                    break;
                case astia::boot::fdt::error::bad_magic:
                    return error::bad_magic;
                case astia::boot::fdt::error::too_small:
                    return error::too_small;
                case astia::boot::fdt::error::bad_version:
                    return error::bad_version;
                case astia::boot::fdt::error::bad_bounds:
                    return error::bad_bounds;
                case astia::boot::fdt::error::bad_structure:
                    return error::bad_structure;
                case astia::boot::fdt::error::bad_token:
                    return error::bad_token;
                case astia::boot::fdt::error::depth_overflow:
                    return error::depth_overflow;
                case astia::boot::fdt::error::bad_string:
                    return error::bad_string;
                case astia::boot::fdt::error::bad_name:
                    return error::bad_name;
                case astia::boot::fdt::error::rejected:
                    break;
                }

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

                if (plic_mismatch_)
                    return error::bad_plic;

                return error::none;
            }

            private:
            [[nodiscard]] astia::boot::fdt::node owner(const node_frame& frame) const {
                astia::boot::fdt::node result{};

                result.address_cells = frame.address_cells;
                result.size_cells    = frame.size_cells;

                return result;
            }

            [[nodiscard]] bool decode_first_range(const node_frame&    frame,
                                                  virt::address_range& range) {
                const astia::boot::fdt::node     owner_node = owner(frame);
                const astia::boot::fdt::property reg = view(frame.reg, frame.reg_length);

                astia::boot::fdt::address_range ranges[4]{};

                u32 count = 0;

                if (!astia::boot::fdt::decode_reg(owner_node, reg, ranges, 4, count) ||
                    count == 0) {
                    platform_error_ = error::bad_cells;

                    return false;
                }

                range.base = ranges[0].base;
                range.size = ranges[0].size;

                return true;
            }

            void decode_memory(const node_frame& frame) {
                const astia::boot::fdt::node     owner_node = owner(frame);
                const astia::boot::fdt::property reg = view(frame.reg, frame.reg_length);

                astia::boot::fdt::address_range ranges[virt::max_memory_regions]{};

                u32       count     = 0;
                const usz remaining = virt::max_memory_regions - info_.memory_count;

                if (!astia::boot::fdt::decode_reg(owner_node, reg, ranges,
                                                  static_cast<u32>(remaining), count)) {
                    platform_error_ =
                        remaining == 0 ? error::too_many_regions : error::bad_cells;

                    return;
                }

                for (u32 index = 0; index < count; ++index) {
                    if (!memory_range_fits(ranges[index].base, ranges[index].size)) {
                        platform_error_ = error::bad_memory;

                        return;
                    }

                    info_.memory[info_.memory_count].base = ranges[index].base;
                    info_.memory[info_.memory_count].size = ranges[index].size;

                    ++info_.memory_count;
                }
            }

            void copy_console_path(const char* path) {
                usz index = 0;

                while (path[index] != '\0' && index + 1 < virt::console_path_capacity) {
                    info_.console_path[index] = path[index];

                    ++index;
                }

                info_.console_path[index] = '\0';
            }

            void finish_node(u32 index, const char* path) {
                const node_frame& frame = frames_[index];

                if (base_name_is(frame.name, "memory") &&
                    property_equals(frame.device_type, frame.device_type_length,
                                    "memory")) {
                    decode_memory(frame);

                    return;
                }

                if (base_name_is(frame.name, "serial") &&
                    astia::boot::fdt::compatible_contains(
                        view(frame.compatible, frame.compatible_length), "ns16550a")) {
                    virt::address_range range{};

                    if (!decode_first_range(frame, range))
                        return;

                    if (range.base != console_.base ||
                        range.size < console_.minimum_size) {
                        console_mismatch_ = true;

                        return;
                    }

                    info_.console  = range;
                    found_console_ = true;

                    copy_console_path(path);

                    return;
                }

                if (astia::boot::fdt::compatible_contains(
                        view(frame.compatible, frame.compatible_length), "riscv,plic0") ||
                    astia::boot::fdt::compatible_contains(
                        view(frame.compatible, frame.compatible_length),
                        "sifive,plic-1.0.0")) {
                    virt::address_range range{};

                    if (decode_first_range(frame, range)) {
                        // The DTB never chooses where the stage writes: the
                        // range must match the platform policy and fit the
                        // 32-bit address space.
                        const u64 end = range.base + range.size;

                        if (range.base != plic_policy_.base ||
                            range.size < plic_policy_.minimum_size ||
                            end > (u64{1} << 32)) {
                            plic_mismatch_ = true;

                            return;
                        }

                        info_.plic  = range;
                        found_plic_ = true;
                    }

                    return;
                }

                if (base_name_is(frame.name, "cpus") && frame.has_timebase)
                    info_.timebase_frequency = frame.timebase_frequency;
            }

            console_policy   console_;
            plic_policy      plic_policy_;
            virt::boot_info& info_;
            node_frame       frames_[max_depth]{};
            u32              depth_            = 0;
            bool             found_console_    = false;
            bool             console_mismatch_ = false;
            bool             found_plic_       = false;
            bool             plic_mismatch_    = false;
            bool             has_stdout_path_  = false;
            error            platform_error_   = error::none;
            char             stdout_path_[virt::console_path_capacity]{};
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
        case error::bad_memory:
            return "bad-memory";
        case error::no_console:
            return "no-console";
        case error::bad_console:
            return "bad-console";
        case error::no_plic:
            return "no-plic";
        case error::bad_plic:
            return "bad-plic";
        }

        return "unknown";
    }

    error parse(const u8* blob, u32 window_size, console_policy console, plic_policy plic,
                virt::boot_info& info) {
        platform_visitor visitor{console, plic, info};

        const astia::boot::fdt::error walk_error =
            astia::boot::fdt::walk(blob, window_size, visitor);

        if (walk_error == astia::boot::fdt::error::none)
            info.dtb_size = core::be<u32>::load(blob + 4);

        return visitor.result(walk_error);
    }
} // namespace astia::boot::riscv32::fdt
