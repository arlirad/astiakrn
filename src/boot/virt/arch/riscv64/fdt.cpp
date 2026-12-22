#include <astia/boot/fdt.hpp>
#include <astia/boot/riscv64/fdt.hpp>
#include <astia/core/endian.hpp>

#include "board.hpp"

namespace astia::boot::riscv64::fdt {
    namespace {
        constexpr u32 max_depth   = 32;
        constexpr u32 max_aliases = 8;

        constexpr u64 board_ram_base = astia::plat::riscv64_virt::ram_base;
        constexpr u64 board_ram_end =
            board_ram_base + astia::plat::riscv64_virt::ram_window;

        /// A memory region must lie inside the board's RAM window; the DTB
        /// never gets to declare device MMIO as ordinary memory.
        [[nodiscard]] bool memory_range_fits(u64 base, u64 size) {
            if (base < board_ram_base || base >= board_ram_end || size == 0)
                return false;

            return size <= board_ram_end - base;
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

        [[nodiscard]] u64 decode_cells(const u8* value, u32 cells) {
            u64 result = 0;

            for (u32 index = 0; index < cells; ++index) {
                result = (result << 32) |
                         static_cast<u64>(core::be<u32>::load(value + index * 4));
            }

            return result;
        }

        [[nodiscard]] astia::boot::fdt::property view(const u8* value, u32 length) {
            astia::boot::fdt::property result{};

            result.value  = value;
            result.length = length;

            return result;
        }

        /// One open node: its name plus the properties that classify it.
        /// Properties may arrive in any order, so classification is deferred
        /// to the node's end.
        struct node_frame {
            const char* name = "";

            /// Exact-path identity: /chosen and /aliases only count as direct
            /// children of the root, never as a same-named node elsewhere.
            bool is_chosen  = false;
            bool is_aliases = false;

            /// `status` gates the node: absent means enabled, "okay"/"ok"
            /// mean enabled, anything else (disabled, fail, fail-sss, ...)
            /// means the hardware is not usable.
            const u8* status        = nullptr;
            u32       status_length = 0;

            const u8* reg        = nullptr;
            u32       reg_length = 0;

            const u8* device_type        = nullptr;
            u32       device_type_length = 0;

            const u8* compatible        = nullptr;
            u32       compatible_length = 0;

            u32  timebase_frequency = 0;
            bool has_timebase       = false;

            const u8* interrupt_map         = nullptr;
            u32       interrupt_map_length  = 0;
            const u8* interrupt_mask        = nullptr;
            u32       interrupt_mask_length = 0;
            u32       phandle               = 0;
            bool      has_phandle           = false;
            u32       own_address_cells     = 2;
            u32       interrupt_cells       = 0;
            bool      has_interrupt_cells   = false;

            u64  initrd_start     = 0;
            u64  initrd_end       = 0;
            bool has_initrd_start = false;
            bool has_initrd_end   = false;

            const u8* rng_seed        = nullptr;
            u32       rng_seed_length = 0;

            u32 address_cells = 2;
            u32 size_cells    = 1;
        };

        /// One /aliases entry.  Names and values point into the FDT blob,
        /// which outlives the walk, so no text is copied.
        struct alias_entry {
            const char* name   = nullptr;
            const u8*   value  = nullptr;
            u32         length = 0;
        };

        class platform_visitor final : public astia::boot::fdt::visitor {
            public:
            platform_visitor(console_policy console, plic_policy plic,
                             virt::boot_info& info)
                : console_(console), plic_(plic), info_(info) {}

            bool begin_node(const astia::boot::fdt::node& value) override {
                if (depth_ >= max_depth) {
                    platform_error_ = error::depth_overflow;

                    return false;
                }

                frames_[depth_]               = node_frame{};
                frames_[depth_].name          = value.name;
                frames_[depth_].address_cells = value.address_cells;
                frames_[depth_].size_cells    = value.size_cells;
                frames_[depth_].is_chosen     = equal_text(value.path, "/chosen");
                frames_[depth_].is_aliases    = equal_text(value.path, "/aliases");

                ++depth_;

                return true;
            }

            bool property(const astia::boot::fdt::property& value) override {
                if (depth_ == 0) {
                    platform_error_ = error::bad_structure;

                    return false;
                }

                node_frame& frame = frames_[depth_ - 1];

                if (equal_text(value.name, "status")) {
                    frame.status        = value.value;
                    frame.status_length = value.length;
                }
                else if (equal_text(value.name, "reg")) {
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
                else if (equal_text(value.name, "interrupt-map")) {
                    frame.interrupt_map        = value.value;
                    frame.interrupt_map_length = value.length;
                }
                else if (equal_text(value.name, "interrupt-map-mask")) {
                    frame.interrupt_mask        = value.value;
                    frame.interrupt_mask_length = value.length;
                }
                else if (equal_text(value.name, "phandle") && value.length == 4) {
                    frame.phandle     = core::be<u32>::load(value.value);
                    frame.has_phandle = true;
                }
                else if (equal_text(value.name, "#address-cells") ||
                         equal_text(value.name, "#interrupt-cells")) {
                    if (value.length != 4) {
                        platform_error_ = error::bad_cells;

                        return false;
                    }

                    if (equal_text(value.name, "#address-cells")) {
                        frame.own_address_cells = core::be<u32>::load(value.value);
                    }
                    else {
                        frame.interrupt_cells     = core::be<u32>::load(value.value);
                        frame.has_interrupt_cells = true;
                    }
                }
                else if (equal_text(value.name, "initrd-start") ||
                         equal_text(value.name, "linux,initrd-start")) {
                    if (value.length == 4 || value.length == 8) {
                        frame.initrd_start = decode_cells(value.value, value.length / 4);
                        frame.has_initrd_start = true;
                    }
                }
                else if (equal_text(value.name, "initrd-end") ||
                         equal_text(value.name, "linux,initrd-end")) {
                    if (value.length == 4 || value.length == 8) {
                        frame.initrd_end = decode_cells(value.value, value.length / 4);
                        frame.has_initrd_end = true;
                    }
                }
                else if (equal_text(value.name, "rng-seed")) {
                    frame.rng_seed        = value.value;
                    frame.rng_seed_length = value.length;
                }
                else if (equal_text(value.name, "timebase-frequency")) {
                    if (value.length >= 4) {
                        frame.timebase_frequency = core::be<u32>::load(value.value);
                        frame.has_timebase       = true;
                    }
                }
                else if (frame.is_chosen && (equal_text(value.name, "stdout-path") ||
                                             equal_text(value.name, "stdout"))) {
                    char text[virt::console_path_capacity]{};

                    // The value may carry an option suffix (":115200n8") and
                    // may name an alias; both forms are resolved after the
                    // walk, when /aliases has been seen too.
                    if (!has_stdout_target_ &&
                        read_string(value.value, value.length, text,
                                    virt::console_path_capacity)) {
                        usz used = 0;

                        while (text[used] != '\0' && text[used] != ':') {
                            stdout_target_[used] = text[used];

                            ++used;
                        }

                        stdout_target_[used] = '\0';
                        has_stdout_target_   = used != 0;
                    }
                }
                else if (frame.is_aliases) {
                    add_alias(value.name, value.value, value.length);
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
            [[nodiscard]] error result(astia::boot::fdt::error walk_error) {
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

                if (memory_mismatch_)
                    return error::bad_memory;

                if (info_.memory_count == 0)
                    return error::no_memory;

                // A mismatching UART is only fatal when no UART matched the
                // trusted policy: a multi-UART tree may carry extra nodes.
                if (!found_console_)
                    return console_mismatch_ ? error::bad_console : error::no_console;

                const char* selected = resolved_stdout_path();

                if (selected != nullptr && !equal_text(selected, info_.console_path))
                    return error::bad_console;

                if (plic_mismatch_)
                    return error::bad_plic;

                if (!found_plic_)
                    return error::no_plic;

                const error intx_error = resolve_pci_intx();

                if (intx_error != error::none)
                    return intx_error;

                return error::none;
            }

            private:
            [[nodiscard]] astia::boot::fdt::node owner(const node_frame& frame) const {
                astia::boot::fdt::node result{};

                result.address_cells = frame.address_cells;
                result.size_cells    = frame.size_cells;

                return result;
            }

            /// `status` gates the node: absent means enabled, "okay"/"ok"
            /// mean enabled, everything else means unusable hardware
            /// (devicetree specification 2.3.4).
            [[nodiscard]] bool frame_enabled(const node_frame& frame) const {
                if (frame.status == nullptr)
                    return true;

                return property_equals(frame.status, frame.status_length, "okay") ||
                       property_equals(frame.status, frame.status_length, "ok");
            }

            void add_alias(const char* name, const u8* value, u32 length) {
                if (name == nullptr || value == nullptr || alias_count_ >= max_aliases)
                    return;

                aliases_[alias_count_++] = {name, value, length};
            }

            /// /chosen's stdout selection as an absolute path.  An alias is
            /// looked up in /aliases; an unresolvable one leaves the console
            /// to the trusted platform policy.
            [[nodiscard]] const char* resolved_stdout_path() {
                if (!has_stdout_target_)
                    return nullptr;

                if (stdout_target_[0] == '/')
                    return stdout_target_;

                for (u32 index = 0; index < alias_count_; ++index) {
                    if (!equal_text(aliases_[index].name, stdout_target_))
                        continue;

                    if (read_string(aliases_[index].value, aliases_[index].length,
                                    resolved_path_, virt::console_path_capacity))
                        return resolved_path_;

                    break;
                }

                return nullptr;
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

            [[nodiscard]] error resolve_pci_intx() {
                if (!has_pci_interrupt_map_)
                    return error::none;

                if (info_.plic_phandle == 0 || !pci_has_interrupt_cells_ ||
                    !plic_has_interrupt_cells_ ||
                    pci_address_cells_ != astia::arch::pci_intx_address_cells ||
                    pci_interrupt_cells_ != 1 || plic_interrupt_cells_ != 1 ||
                    plic_address_cells_ != 0 || pci_interrupt_mask_ == nullptr ||
                    pci_interrupt_mask_length_ !=
                        (astia::arch::pci_intx_address_cells + 1) * sizeof(u32))
                    return error::bad_cells;

                const u32 entry_cells = pci_address_cells_ + pci_interrupt_cells_ + 1 +
                                        plic_address_cells_ + plic_interrupt_cells_;

                if (pci_interrupt_map_length_ == 0 ||
                    pci_interrupt_map_length_ % (entry_cells * sizeof(u32)) != 0)
                    return error::bad_cells;

                astia::arch::pci_intx_table table{};

                for (u32& mask : table.address_mask) {
                    mask = 0xffffffffU;
                }

                table.pin_mask = 0xffffffffU;

                const u32 count = pci_interrupt_map_length_ / (entry_cells * sizeof(u32));

                for (u32 row = 0; row < count; ++row) {
                    if (table.count >= astia::arch::max_pci_intx_entries)
                        return error::too_many_regions;

                    const u8* bytes =
                        pci_interrupt_map_ + row * entry_cells * sizeof(u32);

                    u32 cursor = 0;

                    auto& out = table.entries[table.count];

                    for (u32 cell = 0; cell < pci_address_cells_; ++cell) {
                        out.address[cell] = core::be<u32>::load(bytes + (cursor++) * 4);
                    }

                    out.pin = core::be<u32>::load(bytes + (cursor++) * 4);

                    const u32 parent = core::be<u32>::load(bytes + (cursor++) * 4);

                    if (parent != info_.plic_phandle)
                        return error::bad_cells;

                    cursor += plic_address_cells_;
                    out.intid   = core::be<u32>::load(bytes + (cursor++) * 4);
                    out.trigger = 0;

                    ++table.count;
                }

                for (u32 cell = 0; cell < astia::arch::pci_intx_address_cells; ++cell) {
                    table.address_mask[cell] =
                        core::be<u32>::load(pci_interrupt_mask_ + cell * 4);
                }

                table.pin_mask = core::be<u32>::load(
                    pci_interrupt_mask_ + astia::arch::pci_intx_address_cells * 4);
                info_.pci_intx = table;

                return error::none;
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
                        memory_mismatch_ = true;

                        return;
                    }
                }

                for (u32 index = 0; index < count; ++index) {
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

                if (frame.interrupt_map != nullptr &&
                    astia::boot::fdt::compatible_contains(
                        view(frame.compatible, frame.compatible_length),
                        "pci-host-ecam-generic")) {
                    pci_interrupt_map_         = frame.interrupt_map;
                    pci_interrupt_map_length_  = frame.interrupt_map_length;
                    pci_interrupt_mask_        = frame.interrupt_mask;
                    pci_interrupt_mask_length_ = frame.interrupt_mask_length;
                    pci_address_cells_         = frame.own_address_cells;
                    pci_interrupt_cells_       = frame.interrupt_cells;
                    pci_has_interrupt_cells_   = frame.has_interrupt_cells;
                    has_pci_interrupt_map_     = true;
                }

                const bool enabled = frame_enabled(frame);

                // Memory nodes describe the root's physical map: only a
                // direct child of the root is a memory bank.
                if (index == 1 && enabled && base_name_is(frame.name, "memory") &&
                    property_equals(frame.device_type, frame.device_type_length,
                                    "memory")) {
                    decode_memory(frame);

                    return;
                }

                if (enabled && base_name_is(frame.name, "serial") &&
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

                if (enabled && (astia::boot::fdt::compatible_contains(
                                    view(frame.compatible, frame.compatible_length),
                                    "riscv,plic0") ||
                                astia::boot::fdt::compatible_contains(
                                    view(frame.compatible, frame.compatible_length),
                                    "sifive,plic-1.0.0"))) {
                    virt::address_range range{};

                    if (!decode_first_range(frame, range))
                        return;

                    // The DTB never chooses where the stage writes: the
                    // range must match the platform policy.
                    if (range.base != plic_.base || range.size < plic_.minimum_size) {
                        plic_mismatch_ = true;

                        return;
                    }

                    info_.plic  = range;
                    found_plic_ = true;

                    if (frame.has_phandle)
                        info_.plic_phandle = frame.phandle;

                    plic_address_cells_       = frame.own_address_cells;
                    plic_interrupt_cells_     = frame.interrupt_cells;
                    plic_has_interrupt_cells_ = frame.has_interrupt_cells;

                    return;
                }

                if (frame.is_chosen && frame.has_initrd_start && frame.has_initrd_end) {
                    info_.initrd_start = frame.initrd_start;
                    info_.initrd_end   = frame.initrd_end;
                }

                if (frame.is_chosen && frame.rng_seed != nullptr &&
                    frame.rng_seed_length >= sizeof(info_.boot_entropy_seed)) {
                    for (u32 index = 0; index < 4; ++index) {
                        info_.boot_entropy_seed[index] =
                            core::be<u64>::load(frame.rng_seed + index * sizeof(u64));
                    }

                    info_.boot_entropy_words = 4;
                }

                if (base_name_is(frame.name, "cpus") && frame.has_timebase)
                    info_.timebase_frequency = frame.timebase_frequency;

                if (base_name_is(frame.name, "cpu") && frame.reg_length >= 4) {
                    if (info_.hart_count < virt::max_harts) {
                        info_.hart_ids[info_.hart_count] =
                            astia::core::be<u32>::load(frame.reg);

                        ++info_.hart_count;
                    }
                }
            }

            console_policy   console_;
            plic_policy      plic_;
            virt::boot_info& info_;
            node_frame       frames_[max_depth]{};
            u32              depth_                     = 0;
            bool             found_console_             = false;
            bool             console_mismatch_          = false;
            bool             found_plic_                = false;
            bool             plic_mismatch_             = false;
            bool             memory_mismatch_           = false;
            bool             has_pci_interrupt_map_     = false;
            bool             pci_has_interrupt_cells_   = false;
            bool             plic_has_interrupt_cells_  = false;
            u32              pci_address_cells_         = 0;
            u32              pci_interrupt_cells_       = 0;
            u32              plic_address_cells_        = 0;
            u32              plic_interrupt_cells_      = 0;
            const u8*        pci_interrupt_map_         = nullptr;
            u32              pci_interrupt_map_length_  = 0;
            const u8*        pci_interrupt_mask_        = nullptr;
            u32              pci_interrupt_mask_length_ = 0;
            error            platform_error_            = error::none;
            alias_entry      aliases_[max_aliases]{};
            u32              alias_count_ = 0;
            char             stdout_target_[virt::console_path_capacity]{};
            char             resolved_path_[virt::console_path_capacity]{};
            bool             has_stdout_target_ = false;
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
} // namespace astia::boot::riscv64::fdt
