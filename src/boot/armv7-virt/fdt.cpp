#include <astia/arch/armv7/user_layout.hpp>
#include <astia/boot/armv7/fdt.hpp>
#include <astia/boot/fdt.hpp>
#include <astia/core/endian.hpp>

#include "board.hpp"

namespace astia::boot::armv7::fdt {
    namespace {
        constexpr usz max_register_pairs = 4;
        constexpr u32 max_depth          = 64;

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

        [[nodiscard]] bool base_name_is(const char* name, const char* text) {
            u32 base_length = 0;

            while (name[base_length] != '\0' && name[base_length] != '@') {
                ++base_length;
            }

            return equal_bytes(reinterpret_cast<const u8*>(name), base_length, text);
        }

        /// True for a direct child of /cpus ("/cpus/cpu@N"): the CPU nodes
        /// only, not cpu-map entries or other nodes that happen to share the
        /// base name.
        [[nodiscard]] bool path_is_cpu_child(const char* path) {
            const char* prefix = "/cpus/";

            while (*prefix != '\0') {
                if (*path++ != *prefix++)
                    return false;
            }

            if (*path == '\0')
                return false;

            while (*path != '\0') {
                if (*path == '/')
                    return false;

                ++path;
            }

            return true;
        }

        /// Copy a NUL-terminated path into `destination`, failing instead of
        /// leaving it unterminated when it does not fit.
        [[nodiscard]] bool copy_path(const char* source, char* destination,
                                     usz capacity) {
            usz index = 0;

            while (index < capacity && source[index] != '\0') {
                destination[index] = source[index];

                ++index;
            }

            if (index >= capacity)
                return false;

            destination[index] = '\0';

            return true;
        }

        /// Big-endian FDT value of 4 or 8 bytes: the initrd range properties
        /// are one or two cells depending on the loader.
        [[nodiscard]] bool read_be_value(const u8* bytes, u32 length, u64& out) {
            if (length != 4 && length != 8)
                return false;

            out = 0;

            for (u32 index = 0; index < length; ++index) {
                out = (out << 8) | bytes[index];
            }

            return true;
        }

        /// Decode 1..3 big-endian cells into a u64, rejecting a value that
        /// would not fit instead of silently dropping its high bits.
        [[nodiscard]] bool decode_cells(const u8* value, u32 count, u64& result) {
            if (count == 0 || count > 3)
                return false;

            result = 0;

            for (u32 index = 0; index < count; ++index) {
                if (index != 0 && (result >> 32) != 0)
                    return false;

                result = (result << 32) | core::be<u32>::load(value + index * 4);
            }

            return true;
        }

        /// Decode a PCI child-bus address: the first cell is phys.hi, whose
        /// top bits carry the address space type, and the remaining cells
        /// are the address itself.
        [[nodiscard]] bool decode_pci_address(const u8* value, u32 count, u32& space,
                                              u64& address) {
            if (count == 0 || count > 3)
                return false;

            const u32 high = core::be<u32>::load(value);

            space   = (high >> 24) & 0x3u;
            address = high & 0x00ffffffu;

            for (u32 index = 1; index < count; ++index) {
                if ((address >> 32) != 0)
                    return false;

                address = (address << 32) | core::be<u32>::load(value + index * 4);
            }

            return true;
        }

        /// Half-open extent intersection that treats an overflowing extent
        /// as a conflict: the caller only uses it to reject unsafe windows.
        [[nodiscard]] bool overlaps(u64 first, u64 first_size, u64 second,
                                    u64 second_size) {
            if (first_size == 0 || second_size == 0)
                return false;

            if (first > ~u64{0} - first_size || second > ~u64{0} - second_size)
                return true;

            return first < second ? second - first < first_size
                                  : first - second < second_size;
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

        /// Per-node classification state.  Nodes nest, so it is indexed by
        /// depth; the walker hands the path and bus cells back at end_node.
        struct node_state {
            bool      is_pl011          = false;
            bool      is_pl031          = false;
            bool      is_gic            = false;
            bool      is_chosen         = false;
            bool      is_cpu            = false;
            bool      is_psci           = false;
            bool      is_pci            = false;
            bool      disabled          = false;
            const u8* reg               = nullptr;
            u32       reg_length        = 0;
            bool      enable_psci       = false;
            bool      has_enable_method = false;
            const u8* ranges            = nullptr;
            u32       ranges_length     = 0;
            const u8* bus_range         = nullptr;
            u32       bus_range_length  = 0;
            // The cells a node declares for its children, needed to decode
            // `ranges`: the PCI bus address space is not the parent's.
            u32  child_address_cells     = 2;
            u32  child_size_cells        = 1;
            bool has_child_address_cells = false;
            bool has_child_size_cells    = false;
            u32  interrupt_cells         = 0;
            u32  interrupt_type          = 0;
            u32  interrupt_number        = 0;
            bool has_interrupt           = false;
            // Effective interrupt parent: the node's own property or the
            // one inherited from its enclosing node.
            u32       interrupt_parent     = 0;
            bool      has_interrupt_parent = false;
            u32       phandle              = 0;
            bool      has_phandle          = false;
            const u8* intx_map             = nullptr;
            u32       intx_map_length      = 0;
            const u8* intx_mask            = nullptr;
            u32       intx_mask_length     = 0;

            bool has_initrd_start = false;
            bool has_initrd_end   = false;
            u64  initrd_start     = 0;
            u64  initrd_end       = 0;
        };

        class virt_interpreter final : public astia::boot::fdt::visitor {
            public:
            virt_interpreter(console_policy console, virt::boot_info& info)
                : console_(console), info_(info) {}

            bool begin_node(const astia::boot::fdt::node& value) override {
                if (value.depth >= max_depth) {
                    status_ = error::depth_overflow;

                    return false;
                }

                states_[value.depth]           = node_state{};
                states_[value.depth].is_chosen = base_name_is(value.name, "chosen");

                // interrupt-parent applies to the node and everything below
                // it: the console often inherits it from /soc instead of
                // carrying its own property.
                if (value.depth != 0) {
                    states_[value.depth].interrupt_parent =
                        states_[value.depth - 1].interrupt_parent;
                    states_[value.depth].has_interrupt_parent =
                        states_[value.depth - 1].has_interrupt_parent;
                }

                states_[value.depth].is_cpu = value.depth != 0 &&
                                              path_is_cpu_child(value.path) &&
                                              base_name_is(value.name, "cpu");
                states_[value.depth].is_psci = equal_text(value.path, "/psci");
                current_depth_               = value.depth;

                return true;
            }

            bool property(const astia::boot::fdt::property& value) override {
                node_state& state = states_[current_depth_];

                // The walker already rejected a malformed cells property:
                // its length is 4 here.  Remember what this node declares for
                // its children so `ranges` can be decoded per the binding.
                if (equal_text(value.name, "#address-cells")) {
                    state.child_address_cells     = core::be<u32>::load(value.value);
                    state.has_child_address_cells = true;

                    return true;
                }

                if (equal_text(value.name, "#size-cells")) {
                    state.child_size_cells     = core::be<u32>::load(value.value);
                    state.has_child_size_cells = true;

                    return true;
                }

                if (equal_text(value.name, "reg")) {
                    state.reg        = value.value;
                    state.reg_length = value.length;

                    return true;
                }

                if (equal_text(value.name, "ranges")) {
                    state.ranges        = value.value;
                    state.ranges_length = value.length;

                    return true;
                }

                if (equal_text(value.name, "bus-range")) {
                    state.bus_range        = value.value;
                    state.bus_range_length = value.length;

                    return true;
                }

                if (equal_text(value.name, "#interrupt-cells")) {
                    if (value.length != 4) {
                        status_ = error::bad_cells;

                        return false;
                    }

                    state.interrupt_cells = core::be<u32>::load(value.value);

                    return true;
                }

                if (equal_text(value.name, "interrupt-parent")) {
                    if (value.length != 4) {
                        status_ = error::bad_cells;

                        return false;
                    }

                    state.interrupt_parent     = core::be<u32>::load(value.value);
                    state.has_interrupt_parent = true;

                    return true;
                }

                // Interrupt specifiers are resolved after the walk: the
                // parent's #interrupt-cells may appear on a later node.  Keep
                // the first specifier (the console is the only consumer).
                if (equal_text(value.name, "interrupts")) {
                    if (value.length >= 8) {
                        state.interrupt_type   = core::be<u32>::load(value.value);
                        state.interrupt_number = core::be<u32>::load(value.value + 4);
                        state.has_interrupt    = true;
                    }

                    return true;
                }

                if (equal_text(value.name, "phandle") ||
                    equal_text(value.name, "linux,phandle")) {
                    if (value.length != 4) {
                        status_ = error::bad_cells;

                        return false;
                    }

                    state.phandle     = core::be<u32>::load(value.value);
                    state.has_phandle = true;

                    return true;
                }

                if (equal_text(value.name, "interrupt-map")) {
                    state.intx_map        = value.value;
                    state.intx_map_length = value.length;

                    return true;
                }

                if (equal_text(value.name, "interrupt-map-mask")) {
                    state.intx_mask        = value.value;
                    state.intx_mask_length = value.length;

                    return true;
                }

                if (equal_text(value.name, "compatible")) {
                    const astia::boot::fdt::property compatible{value.name, value.value,
                                                                value.length};

                    if (astia::boot::fdt::compatible_contains(compatible, "arm,pl011"))
                        state.is_pl011 = true;

                    if (astia::boot::fdt::compatible_contains(compatible, "arm,pl031"))
                        state.is_pl031 = true;

                    if (astia::boot::fdt::compatible_contains(compatible,
                                                              "arm,cortex-a15-gic") ||
                        astia::boot::fdt::compatible_contains(compatible,
                                                              "arm,gic-400") ||
                        astia::boot::fdt::compatible_contains(compatible,
                                                              "arm,cortex-a9-gic") ||
                        astia::boot::fdt::compatible_contains(compatible, "arm,gic"))
                        state.is_gic = true;

                    if (astia::boot::fdt::compatible_contains(compatible,
                                                              "pci-host-ecam-generic"))
                        state.is_pci = true;

                    return true;
                }

                if (state.is_cpu && equal_text(value.name, "enable-method")) {
                    char method[16]{};

                    if (!read_string(value.value, value.length, method, sizeof method)) {
                        status_ = error::bad_string;

                        return false;
                    }

                    state.has_enable_method = true;
                    state.enable_psci       = equal_text(method, "psci");

                    return true;
                }

                if (state.is_cpu && equal_text(value.name, "status")) {
                    char status[16]{};

                    if (!read_string(value.value, value.length, status, sizeof status)) {
                        status_ = error::bad_string;

                        return false;
                    }

                    state.disabled =
                        !(equal_text(status, "okay") || equal_text(status, "ok"));

                    return true;
                }

                if (state.is_psci && equal_text(value.name, "method")) {
                    char method[8]{};

                    if (!read_string(value.value, value.length, method, sizeof method)) {
                        status_ = error::bad_string;

                        return false;
                    }

                    // The conduit is a closed set: silently treating an
                    // unknown value as HVC would issue the wrong call on
                    // SMC-only firmware.
                    if (equal_text(method, "smc")) {
                        info_.psci.smc = true;
                    }
                    else if (equal_text(method, "hvc")) {
                        info_.psci.smc = false;
                    }
                    else {
                        status_ = error::bad_psci;

                        return false;
                    }

                    info_.psci.present = true;

                    return true;
                }

                if (state.is_psci && equal_text(value.name, "cpu_on")) {
                    u64 function = 0;

                    if (!read_be_value(value.value, value.length, function)) {
                        status_ = error::bad_cells;

                        return false;
                    }

                    info_.psci.present         = true;
                    info_.psci.cpu_on_function = static_cast<u32>(function);

                    return true;
                }

                if (state.is_chosen && equal_text(value.name, "bootargs")) {
                    if (!read_string(value.value, value.length, info_.cmdline,
                                     sizeof info_.cmdline)) {
                        status_ = error::bad_string;

                        return false;
                    }

                    return true;
                }

                if (state.is_chosen && equal_text(value.name, "rng-seed")) {
                    // Loader entropy: keep the whole property, bounded.
                    const u32 count = value.length < sizeof info_.rng_seed
                                          ? static_cast<u32>(value.length)
                                          : static_cast<u32>(sizeof info_.rng_seed);

                    for (u32 index = 0; index < count; ++index) {
                        info_.rng_seed[index] = value.value[index];
                    }

                    info_.rng_seed_length = count;

                    return true;
                }

                if (state.is_chosen && equal_text(value.name, "linux,initrd-start")) {
                    if (!read_be_value(value.value, value.length, state.initrd_start)) {
                        status_ = error::bad_cells;

                        return false;
                    }

                    state.has_initrd_start = true;

                    return true;
                }

                if (state.is_chosen && equal_text(value.name, "linux,initrd-end")) {
                    if (!read_be_value(value.value, value.length, state.initrd_end)) {
                        status_ = error::bad_cells;

                        return false;
                    }

                    state.has_initrd_end = true;

                    return true;
                }

                if (equal_text(value.name, "stdout-path")) {
                    char path[virt::console_path_capacity]{};

                    if (!read_string(value.value, value.length, path, sizeof path)) {
                        status_ = error::bad_string;

                        return false;
                    }

                    // stdout-path may carry an option suffix (":115200n8");
                    // only the path participates in the console comparison.
                    for (usz index = 0; index < sizeof path; ++index) {
                        if (path[index] == ':') {
                            path[index] = '\0';

                            break;
                        }

                        if (path[index] == '\0')
                            break;
                    }

                    // An alias (not an absolute path) is left to the platform
                    // default policy; only absolute paths are compared.
                    if (path[0] == '/' &&
                        copy_path(path, stdout_path_, sizeof stdout_path_))
                        has_stdout_path_ = true;
                }

                return true;
            }

            bool end_node(const astia::boot::fdt::node& value) override {
                const node_state& state = states_[value.depth];

                // A /psci node without a method property keeps the HVC
                // default: QEMU virt uses HVC whenever EL2 is provided.  An
                // unknown method was rejected while parsing it.
                if (state.is_psci && !info_.psci.present)
                    info_.psci.present = true;

                if (base_name_is(value.name, "memory"))
                    return finish_memory(state, value);

                if (state.is_cpu)
                    return finish_cpu(state, value);

                if (state.is_chosen) {
                    if (!state.has_initrd_start && !state.has_initrd_end)
                        return true;

                    if (!state.has_initrd_start || !state.has_initrd_end ||
                        state.initrd_end <= state.initrd_start) {
                        status_ = error::bad_cells;

                        return false;
                    }

                    info_.initrd = {state.initrd_start,
                                    state.initrd_end - state.initrd_start};

                    return true;
                }

                if (state.is_pl011)
                    return finish_pl011(state, value);

                if (state.is_pl031)
                    return finish_rtc(state, value);

                if (state.is_gic)
                    return finish_gic(state, value);

                if (state.is_pci)
                    return finish_pci(state, value);

                return true;
            }

            [[nodiscard]] error status() const {
                return status_;
            }

            [[nodiscard]] bool finish() {
                if (info_.memory_count == 0) {
                    status_ = error::no_memory;

                    return false;
                }

                // A tree without CPU nodes still describes the boot CPU.
                if (info_.cpu_count == 0)
                    info_.cpus[info_.cpu_count++] = {};

                if (!found_console_) {
                    status_ = error::no_console;

                    return false;
                }

                if (has_stdout_path_ && !equal_text(stdout_path_, info_.console_path)) {
                    status_ = error::bad_console;

                    return false;
                }

                // The console's interrupt specifier is a GIC one only when
                // its effective interrupt-parent is the GIC's phandle and
                // the tree declared the standard three cells.  A missing or
                // foreign parent, or an unroutable specifier, leaves the
                // console write-only.
                if (console_has_interrupt_ && gic_interrupt_cells_ == 3 &&
                    gic_phandle_ != 0 && console_interrupt_parent_ == gic_phandle_) {
                    // Only shared SPIs (type 0) are routable here.  A PPI
                    // (type 1) lives in the local 16..31 range, where the
                    // timer already owns PPI 30: accepting it would hand the
                    // console a line that belongs to the timer.
                    if (console_interrupt_type_ == 0 && console_interrupt_number_ <= 987)
                        info_.console_irq = 32 + console_interrupt_number_;
                }

                const error intx = resolve_pci_intx();

                if (intx != error::none) {
                    status_ = intx;

                    return false;
                }

                if (!validate_pci_windows()) {
                    status_ = error::bad_pci;

                    return false;
                }

                // The RTC is writable through set_wall_clock(), so it must
                // not alias any other device or RAM the kernel owns.
                if (info_.rtc.base != 0) {
                    const u64 base = info_.rtc.base;
                    const u64 size = info_.rtc.size;

                    bool clash =
                        overlaps(base, size, info_.console.base, info_.console.size) ||
                        overlaps(base, size, info_.gic_distributor.base,
                                 info_.gic_distributor.size) ||
                        overlaps(base, size, info_.gic_cpu_interface.base,
                                 info_.gic_cpu_interface.size) ||
                        overlaps(base, size, info_.pci_ecam.base, info_.pci_ecam.size) ||
                        overlaps(base, size, info_.pci_mmio.base, info_.pci_mmio.size);

                    for (u32 index = 0; index < info_.memory_count && !clash; ++index) {
                        clash = overlaps(base, size, info_.memory[index].base,
                                         info_.memory[index].size);
                    }

                    if (clash) {
                        status_ = error::bad_cells;

                        return false;
                    }
                }

                return true;
            }

            private:
            [[nodiscard]] bool decode(const node_state&                state,
                                      const astia::boot::fdt::node&    owner,
                                      astia::boot::fdt::address_range* ranges,
                                      u32 capacity, u32& count) const {
                if (state.reg == nullptr)
                    return false;

                astia::boot::fdt::node bus = owner;

                bus.address_cells = owner.address_cells;
                bus.size_cells    = owner.size_cells;

                return astia::boot::fdt::decode_reg(
                    bus, astia::boot::fdt::property{"reg", state.reg, state.reg_length},
                    ranges, capacity, count);
            }

            /// A CPU node is a candidate when it carries a `reg` (the MPIDR)
            /// and does not opt out of PSCI through `enable-method`.  The
            /// custom arm32 DTBs used by the port sometimes omit
            /// enable-method entirely, so absence means PSCI when /psci is
            /// present.  The MPIDR is the low 32-bit cell of the address,
            /// whichever #address-cells the /cpus node declares.
            bool finish_cpu(const node_state&             state,
                            const astia::boot::fdt::node& value) {
                const u32 cells = value.address_cells == 0 ? 1 : value.address_cells;

                if (state.disabled || state.reg == nullptr ||
                    state.reg_length < cells * 4)
                    return true;

                if (state.has_enable_method && !state.enable_psci)
                    return true;

                // GICv2 tops out at eight CPU interfaces; a larger tree is
                // clamped rather than rejected.
                if (info_.cpu_count >= virt::max_cpus)
                    return true;

                info_.cpus[info_.cpu_count++] = {
                    astia::core::be<u32>::load(state.reg + (cells - 1) * 4)};

                return true;
            }

            bool finish_memory(const node_state&             state,
                               const astia::boot::fdt::node& value) {
                astia::boot::fdt::address_range ranges[max_register_pairs]{};

                u32 count = 0;

                if (!decode(state, value, ranges, max_register_pairs, count)) {
                    status_ = error::bad_cells;

                    return false;
                }

                for (u32 index = 0; index < count; ++index) {
                    if (ranges[index].size == 0)
                        continue;

                    if (info_.memory_count >= virt::max_memory_regions) {
                        status_ = error::too_many_regions;

                        return false;
                    }

                    info_.memory[info_.memory_count++] = {ranges[index].base,
                                                          ranges[index].size};
                }

                return true;
            }

            bool finish_pl011(const node_state&             state,
                              const astia::boot::fdt::node& value) {
                astia::boot::fdt::address_range ranges[max_register_pairs]{};

                u32 count = 0;

                if (!decode(state, value, ranges, max_register_pairs, count) ||
                    count < 1) {
                    status_ = error::bad_console;

                    return false;
                }

                if (ranges[0].base != console_.base ||
                    ranges[0].size < console_.minimum_size || found_console_) {
                    status_ = error::bad_console;

                    return false;
                }

                if (!copy_path(value.path, info_.console_path,
                               virt::console_path_capacity)) {
                    status_ = error::bad_console;

                    return false;
                }

                info_.console  = {ranges[0].base, ranges[0].size};
                found_console_ = true;

                if (state.has_interrupt) {
                    console_interrupt_type_   = state.interrupt_type;
                    console_interrupt_number_ = state.interrupt_number;
                    console_interrupt_parent_ =
                        state.has_interrupt_parent ? state.interrupt_parent : 0;
                    console_has_interrupt_ = true;
                }

                return true;
            }

            /// The PL031 real-time clock is optional, but set_wall_clock()
            /// writes through its data register, so a node that claims one
            /// must decode to a full 32-bit register inside the identity
            /// device window below RAM.  Overlap is checked in finish(),
            /// once the whole tree is known, so node order cannot decide
            /// validity.
            bool finish_rtc(const node_state&             state,
                            const astia::boot::fdt::node& value) {
                astia::boot::fdt::address_range ranges[max_register_pairs]{};

                u32 count = 0;

                constexpr u64 window_base =
                    astia::arch::armv7::user_layout_policy::kernel_window_base;

                if (!decode(state, value, ranges, max_register_pairs, count) ||
                    count < 1 || ranges[0].size < sizeof(u32) ||
                    ranges[0].base < window_base ||
                    ranges[0].base > astia::plat::armv7_virt::ram_base ||
                    ranges[0].size > astia::plat::armv7_virt::ram_base - ranges[0].base ||
                    info_.rtc.base != 0) {
                    status_ = error::bad_cells;

                    return false;
                }

                info_.rtc = {ranges[0].base, ranges[0].size};

                return true;
            }

            bool finish_gic(const node_state&             state,
                            const astia::boot::fdt::node& value) {
                astia::boot::fdt::address_range ranges[max_register_pairs]{};

                u32 count = 0;

                if (!decode(state, value, ranges, max_register_pairs, count) ||
                    count < 2 || ranges[0].base == 0 || ranges[0].size == 0 ||
                    ranges[1].base == 0 || ranges[1].size == 0) {
                    status_ = error::bad_gic;

                    return false;
                }

                info_.gic_distributor   = {ranges[0].base, ranges[0].size};
                info_.gic_cpu_interface = {ranges[1].base, ranges[1].size};

                // The GIC is the interrupt parent the host bridge map points
                // at; keep its phandle and child cell counts for the INTx
                // translation, which runs after the whole tree is walked.
                gic_phandle_              = state.has_phandle ? state.phandle : 0;
                gic_parent_address_cells_ = state.child_address_cells;
                gic_interrupt_cells_      = state.interrupt_cells;

                return true;
            }

            /// PCIe host bridge: `reg` is the ECAM window (root bus cells),
            /// `bus-range` the configured buses and `ranges` the MMIO window
            /// BARs are assigned from.  Only 32-bit reachable windows are
            /// accepted: the ARMv7 port runs in a 32-bit address space.
            ///
            /// `ranges` entries are <child address, parent address, size>
            /// with the PCI node's own #address-cells/#size-cells for the
            /// child side and the parent's #address-cells for the CPU side.
            /// This port maps BARs identity, so a translating bridge is
            /// rejected instead of silently using the wrong side.
            bool finish_pci(const node_state&             state,
                            const astia::boot::fdt::node& value) {
                astia::boot::fdt::address_range ranges[max_register_pairs]{};

                u32 count = 0;

                if (!decode(state, value, ranges, max_register_pairs, count) ||
                    count < 1 || ranges[0].base == 0 || ranges[0].size == 0 ||
                    ranges[0].base > 0xffffffffull ||
                    ranges[0].size > 0x100000000ull - ranges[0].base) {
                    status_ = error::bad_pci;

                    return false;
                }

                u8 bus_start = 0;
                u8 bus_end   = 0;

                if (state.bus_range != nullptr) {
                    if (state.bus_range_length != 8) {
                        status_ = error::bad_pci;

                        return false;
                    }

                    const u32 first = core::be<u32>::load(state.bus_range);
                    const u32 last  = core::be<u32>::load(state.bus_range + 4);

                    if (first > 255 || last > 255 || first > last) {
                        status_ = error::bad_pci;

                        return false;
                    }

                    bus_start = static_cast<u8>(first);
                    bus_end   = static_cast<u8>(last);
                }

                const u32 child_cells =
                    state.has_child_address_cells ? state.child_address_cells : 2;
                const u32 child_size_cells =
                    state.has_child_size_cells ? state.child_size_cells : 1;
                const u32 parent_cells = value.address_cells;

                if (child_cells == 0 || child_cells > 3 || child_size_cells == 0 ||
                    child_size_cells > 3 || parent_cells == 0 || parent_cells > 3) {
                    status_ = error::bad_pci;

                    return false;
                }

                const u32 entry_bytes =
                    (child_cells + parent_cells + child_size_cells) * 4;

                astia::boot::fdt::address_range mmio{};

                bool have_mmio = false;

                if (state.ranges != nullptr) {
                    if (state.ranges_length == 0 ||
                        state.ranges_length % entry_bytes != 0) {
                        status_ = error::bad_pci;

                        return false;
                    }

                    for (u32 offset = 0; offset < state.ranges_length;
                         offset += entry_bytes) {
                        const u8* cell = state.ranges + offset;

                        u32 space  = 0;
                        u64 child  = 0;
                        u64 parent = 0;
                        u64 size   = 0;

                        if (!decode_pci_address(cell, child_cells, space, child) ||
                            !decode_cells(cell + child_cells * 4, parent_cells, parent) ||
                            !decode_cells(cell + (child_cells + parent_cells) * 4,
                                          child_size_cells, size)) {
                            status_ = error::bad_pci;

                            return false;
                        }

                        // Only a 32-bit memory window is usable here; I/O,
                        // configuration and 64-bit entries are not BAR space
                        // the port can reach.
                        if (space != 2 || size == 0)
                            continue;

                        if (child > 0xffffffffull || size > 0x100000000ull - child ||
                            parent > 0xffffffffull)
                            continue;

                        if (child != parent) {
                            status_ = error::bad_pci;

                            return false;
                        }

                        if (have_mmio) {
                            if (mmio.base != child || mmio.size != size) {
                                status_ = error::bad_pci;

                                return false;
                            }

                            continue;
                        }

                        mmio      = {child, size};
                        have_mmio = true;
                    }
                }

                info_.pci_ecam      = {ranges[0].base, ranges[0].size};
                info_.pci_mmio      = {mmio.base, mmio.size};
                info_.pci_bus_start = bus_start;
                info_.pci_bus_end   = bus_end;
                info_.pci_present   = true;

                // INTx routing is resolved after the walk: the interrupt-map's
                // parent cell counts come from the GIC node, which may follow
                // this one in the blob.
                if (state.intx_map != nullptr) {
                    intx_map_                   = state.intx_map;
                    intx_map_length_            = state.intx_map_length;
                    intx_child_address_cells_   = state.child_address_cells;
                    intx_child_interrupt_cells_ = state.interrupt_cells;
                    has_pci_intx_               = true;
                }

                if (state.intx_mask != nullptr) {
                    intx_mask_        = state.intx_mask;
                    intx_mask_length_ = state.intx_mask_length;
                    has_intx_mask_    = true;
                }

                return true;
            }

            /// Translate the host bridge interrupt-map into the runtime INTx
            /// table.  One entry is <child unit address, child interrupt
            /// specifier, parent phandle, parent unit address, parent interrupt
            /// specifier>.  Every entry must name the GIC as its parent: the
            /// stride depends on the parent's cell counts, so a foreign parent
            /// cannot be skipped without losing the position of the rest.
            [[nodiscard]] error resolve_pci_intx() {
                if (!has_pci_intx_)
                    return error::none;

                // No GIC: the map cannot be translated, and the PCI host
                // stays usable through polling.
                if (gic_phandle_ == 0 || info_.gic_distributor.base == 0)
                    return error::none;

                if (intx_child_address_cells_ != astia::arch::pci_intx_address_cells ||
                    intx_child_interrupt_cells_ != 1 || (intx_map_length_ & 3u) != 0 ||
                    intx_map_length_ == 0)
                    return error::bad_cells;

                if (gic_interrupt_cells_ != 3 || gic_parent_address_cells_ > 4)
                    return error::bad_cells;

                const u32 total_cells = intx_map_length_ / 4;
                const u32 entry_cells = intx_child_address_cells_ +
                                        intx_child_interrupt_cells_ + 1 +
                                        gic_parent_address_cells_ + gic_interrupt_cells_;

                if (total_cells % entry_cells != 0)
                    return error::bad_cells;

                astia::arch::pci_intx_table table{};

                // intx_map_/intx_mask_ still point into the DTB here; every
                // entry is decoded now and the result below is a plain value
                // table, so the blob is not referenced after this function.

                for (u32& mask : table.address_mask) {
                    mask = 0xffffffffU;
                }

                table.pin_mask = 0xffffffffU;

                if (has_intx_mask_) {
                    const u32 mask_cells =
                        intx_child_address_cells_ + intx_child_interrupt_cells_;

                    if ((intx_mask_length_ & 3u) != 0 ||
                        intx_mask_length_ / 4 != mask_cells)
                        return error::bad_cells;

                    for (u32 cell = 0; cell < mask_cells; ++cell) {
                        const u32 value = core::be<u32>::load(intx_mask_ + cell * 4);

                        if (cell < astia::arch::pci_intx_address_cells)
                            table.address_mask[cell] = value;
                        else
                            table.pin_mask = value;
                    }
                }

                for (u32 offset = 0; offset < total_cells; offset += entry_cells) {
                    const u8* entry = intx_map_ + offset * 4;

                    u32 cursor = 0;
                    u32 address[astia::arch::pci_intx_address_cells]{};

                    for (u32 cell = 0; cell < intx_child_address_cells_; ++cell) {
                        address[cell] = core::be<u32>::load(entry + (cursor++) * 4);
                    }

                    const u32 pin    = core::be<u32>::load(entry + (cursor++) * 4);
                    const u32 parent = core::be<u32>::load(entry + (cursor++) * 4);

                    if (parent != gic_phandle_)
                        return error::bad_cells;

                    cursor += gic_parent_address_cells_;

                    const u32 type   = core::be<u32>::load(entry + (cursor++) * 4);
                    const u32 number = core::be<u32>::load(entry + (cursor++) * 4);
                    const u32 flags  = core::be<u32>::load(entry + (cursor++) * 4);

                    // Only SPI parents are routable through the GICv2
                    // distributor's shared interrupt space.
                    if (type != 0 || number > 987)
                        continue;

                    if (table.count >= astia::arch::max_pci_intx_entries)
                        return error::too_many_regions;

                    astia::arch::pci_intx_entry& out = table.entries[table.count++];

                    for (u32 cell = 0; cell < astia::arch::pci_intx_address_cells;
                         ++cell) {
                        out.address[cell] =
                            cell < intx_child_address_cells_ ? address[cell] : 0;
                    }

                    out.pin     = pin;
                    out.intid   = 32 + number;
                    out.trigger = flags;
                }

                info_.pci_intx = table;

                return error::none;
            }

            /// The ECAM and BAR windows are untrusted DTB values: both must
            /// live inside the identity-mapped device window below RAM, stay
            /// clear of every memory region and of the GIC/console, and not
            /// alias each other.  Runs after the whole tree is walked because
            /// node order is arbitrary.
            [[nodiscard]] bool validate_pci_windows() const {
                if (!info_.pci_present)
                    return true;

                constexpr u32 ecam_bus_shift = 20;

                const u64 window_base =
                    astia::arch::armv7::user_layout_policy::kernel_window_base;
                const u64 window_end = astia::plat::armv7_virt::ram_base;

                const auto inside_window = [&](const virt::address_range& region) {
                    return region.size != 0 && region.base >= window_base &&
                           region.base < window_end &&
                           region.size <= window_end - region.base;
                };

                const virt::address_range& ecam = info_.pci_ecam;
                const virt::address_range& mmio = info_.pci_mmio;

                if (!inside_window(ecam) || !inside_window(mmio))
                    return false;

                if (overlaps(ecam.base, ecam.size, mmio.base, mmio.size))
                    return false;

                for (usz index = 0; index < info_.memory_count; ++index) {
                    const virt::address_range& memory = info_.memory[index];

                    if (overlaps(ecam.base, ecam.size, memory.base, memory.size) ||
                        overlaps(mmio.base, mmio.size, memory.base, memory.size))
                        return false;
                }

                const virt::address_range clear_of[] = {
                    info_.gic_distributor, info_.gic_cpu_interface, info_.console};

                for (const virt::address_range& region : clear_of) {
                    if (overlaps(ecam.base, ecam.size, region.base, region.size) ||
                        overlaps(mmio.base, mmio.size, region.base, region.size))
                        return false;
                }

                // One 4 KiB config page per function: the base must be page
                // aligned and the window must cover every configured bus.
                if ((ecam.base & 0xfffull) != 0)
                    return false;

                const u64 buses =
                    static_cast<u64>(info_.pci_bus_end) - info_.pci_bus_start + 1;

                return buses <= (ecam.size >> ecam_bus_shift);
            }

            console_policy   console_{};
            virt::boot_info& info_;

            node_state states_[max_depth]{};
            u32        current_depth_ = 0;

            bool found_console_   = false;
            bool has_stdout_path_ = false;
            char stdout_path_[virt::console_path_capacity]{};

            // Host bridge INTx state: the raw interrupt-map (a window into
            // the blob), its mask, and the cell counts of both ends.  The
            // pointers are borrowed from the DTB and only valid while the
            // walk runs: resolve_pci_intx() consumes them before parse()
            // returns and copies the translated entries into the owned
            // info_.pci_intx table, so nothing here outlives the blob.
            bool      has_pci_intx_               = false;
            const u8* intx_map_                   = nullptr;
            u32       intx_map_length_            = 0;
            const u8* intx_mask_                  = nullptr;
            u32       intx_mask_length_           = 0;
            bool      has_intx_mask_              = false;
            u32       intx_child_address_cells_   = 0;
            u32       intx_child_interrupt_cells_ = 0;

            // Interrupt parent (the GIC) as described by its own node.
            u32 gic_phandle_              = 0;
            u32 gic_parent_address_cells_ = 0;
            u32 gic_interrupt_cells_      = 0;

            // Console interrupt specifier and the interrupt parent in
            // effect at its node, resolved once the GIC's phandle and cell
            // count are known (node order is arbitrary).
            u32  console_interrupt_type_   = 0;
            u32  console_interrupt_number_ = 0;
            u32  console_interrupt_parent_ = 0;
            bool console_has_interrupt_    = false;

            error status_ = error::none;
        };

        [[nodiscard]] error translate(astia::boot::fdt::error value) {
            using shared = astia::boot::fdt::error;

            switch (value) {
            case shared::none:
                return error::none;
            case shared::bad_magic:
                return error::bad_magic;
            case shared::too_small:
                return error::too_small;
            case shared::bad_version:
                return error::bad_version;
            case shared::bad_bounds:
                return error::bad_bounds;
            case shared::bad_structure:
                return error::bad_structure;
            case shared::bad_token:
                return error::bad_token;
            case shared::depth_overflow:
                return error::depth_overflow;
            case shared::bad_string:
                return error::bad_string;
            case shared::bad_name:
                return error::bad_name;
            case shared::rejected:
                return error::none;
            }

            return error::bad_structure;
        }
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
        case error::bad_alignment:
            return "misaligned block";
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
        case error::bad_cells:
            return "invalid cell encoding";
        case error::too_many_regions:
            return "too many memory or register regions";
        case error::no_memory:
            return "no usable memory node";
        case error::no_console:
            return "no PL011 console node";
        case error::bad_console:
            return "console outside the platform policy";
        case error::bad_gic:
            return "invalid GIC node";
        case error::bad_psci:
            return "unsupported PSCI conduit";
        case error::bad_pci:
            return "invalid PCIe host bridge node";
        }

        return "unknown";
    }

    error parse(const u8* blob, u32 window_size, console_policy console,
                virt::boot_info& info) {
        virt_interpreter interpreter{console, info};

        const astia::boot::fdt::error walk_result =
            astia::boot::fdt::walk(blob, window_size, interpreter);

        if (walk_result == astia::boot::fdt::error::rejected)
            return interpreter.status();

        const error translated = translate(walk_result);

        if (translated != error::none)
            return translated;

        if (!interpreter.finish())
            return interpreter.status();

        const u32 totalsize = core::be<u32>::load(blob + 4);

        info.dtb_size = totalsize;

        return error::none;
    }
} // namespace astia::boot::armv7::fdt
