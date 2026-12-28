#include <astia/boot/fdt.hpp>
#include <astia/di/context.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/platform.hpp>

// Platform bus: firmware-described devices.  The device-tree walk is bounded
// by the shared FDT reader; this file only interprets the nodes the platform
// layer cares about and gives them the same device-info shape PCI devices
// have.
namespace astia::hw {
    namespace {
        constexpr u32 max_interrupt_controllers = 4;
        constexpr u32 max_interrupt_cells       = 4;
        constexpr u32 max_depth                 = 64; // matches the FDT walker

        platform_registry& current_platform_registry() {
            return *di::current().resolve<platform_registry>();
        }

        bus& current_platform_bus() {
            return di::current().resolve<bus_topology>()->platform_bus();
        }

        driver_registry& current_driver_registry() {
            return *di::current().resolve<driver_registry>();
        }

        /// Nodes the platform bus publishes for this slice.  A driver matches
        /// on the same strings, so the table and the drivers stay in step.
        constexpr const char* platform_compatible_table[] = {
            "allwinner,sun4i-a10-ehci",
        };

        /// The A10 interrupt controller.  The compatible whitelist above is
        /// A10-specific, so assuming its INTC is the interrupt parent is
        /// enough for this slice; a second controller would be resolved
        /// through its phandle like any other node.
        constexpr const char* interrupt_controller_table[] = {
            "allwinner,sun4i-a10-ic",
            "allwinner,sun4i-a10-intc",
            "allwinner,sun4i-ic",
        };

        struct interrupt_controller {
            u32 phandle = 0;
            u32 cells   = 0;
        };

        bool text_equal(const char* first, const char* second) {
            while (*first != '\0' && *first == *second) {
                ++first;
                ++second;
            }

            return *first == *second;
        }

        bool property_is(const boot::fdt::property& value, const char* name) {
            return text_equal(value.name, name);
        }

        /// Compare a property that should hold one NUL-terminated string.
        /// The terminator must lie inside the property length.
        bool text_is(const boot::fdt::property& value, const char* text) {
            u32 index = 0;

            while (index < value.length && text[index] != '\0') {
                if (value.value[index] != static_cast<u8>(text[index]))
                    return false;

                ++index;
            }

            return index < value.length && text[index] == '\0';
        }

        u32 read_be32(const u8* value) {
            return (static_cast<u32>(value[0]) << 24) |
                   (static_cast<u32>(value[1]) << 16) |
                   (static_cast<u32>(value[2]) << 8) | static_cast<u32>(value[3]);
        }

        u32 property_u32(const boot::fdt::property& value) {
            return value.length >= 4 ? read_be32(value.value) : 0;
        }

        void copy_text(const char* source, char* destination, usz capacity) {
            usz index = 0;

            while (source != nullptr && index + 1 < capacity && source[index] != '\0') {
                destination[index] = source[index];

                ++index;
            }

            destination[index] = '\0';
        }

        bool supported_compatible(const boot::fdt::property& value,
                                  const char*&               matched) {
            for (const char* candidate : platform_compatible_table) {
                if (boot::fdt::compatible_contains(value, candidate)) {
                    matched = candidate;

                    return true;
                }
            }

            return false;
        }

        /// First pass: locate every interrupt controller and remember the
        /// phandle and cell count its children inherit.
        class interrupt_controller_finder final : public boot::fdt::visitor {
            public:
            bool begin_node(const boot::fdt::node&) override {
                is_controller_ = false;
                phandle_       = 0;
                cells_         = 0;

                return true;
            }

            bool property(const boot::fdt::property& value) override {
                if (property_is(value, "compatible")) {
                    for (const char* candidate : interrupt_controller_table) {
                        if (boot::fdt::compatible_contains(value, candidate)) {
                            is_controller_ = true;

                            break;
                        }
                    }
                }

                if (property_is(value, "phandle") || property_is(value, "linux,phandle"))
                    phandle_ = property_u32(value);

                if (property_is(value, "#interrupt-cells"))
                    cells_ = property_u32(value);

                return true;
            }

            bool end_node(const boot::fdt::node&) override {
                if (is_controller_ && count_ < max_interrupt_controllers)
                    entries_[count_++] = {phandle_, cells_};

                return true;
            }

            const interrupt_controller* entries() const {
                return entries_;
            }

            u32 count() const {
                return count_;
            }

            private:
            bool                 is_controller_ = false;
            u32                  phandle_       = 0;
            u32                  cells_         = 0;
            interrupt_controller entries_[max_interrupt_controllers]{};
            u32                  count_ = 0;
        };

        u32 interrupt_cells(const interrupt_controller* entries, u32 count, u32 parent) {
            for (u32 index = 0; index < count; ++index) {
                if (entries[index].phandle == parent)
                    return entries[index].cells;
            }

            // No interrupt-parent on the path: the A10 INTC is the assumed
            // controller for this slice.
            return parent == 0 && count != 0 ? entries[0].cells : 0;
        }

        /// Second pass: publish the whitelisted nodes.  `interrupt-parent` is
        /// inherited down the tree, so one value per depth is enough.  A
        /// node's properties all precede its children, so a candidate is
        /// finalized as soon as the next node begins (or at its own end).
        class device_visitor final : public boot::fdt::visitor {
            public:
            device_visitor(const interrupt_controller* entries, u32 count)
                : entries_(entries), count_(count) {}

            bool begin_node(const boot::fdt::node& value) override {
                finalize();

                node_ = value;

                pending_         = platform_device{};
                candidate_       = false;
                status_enabled_  = true;
                interrupt_count_ = 0;
                pending_depth_   = value.depth;

                copy_text(value.path, pending_.path, sizeof pending_.path);
                copy_text(value.name, pending_.name, sizeof pending_.name);

                if (value.depth < max_depth)
                    parents_[value.depth] =
                        value.depth == 0 ? 0 : parents_[value.depth - 1];

                return true;
            }

            bool property(const boot::fdt::property& value) override {
                if (property_is(value, "compatible")) {
                    const char* matched = nullptr;

                    if (supported_compatible(value, matched)) {
                        candidate_ = true;

                        copy_text(matched, pending_.compatible,
                                  sizeof pending_.compatible);
                    }
                }
                else if (property_is(value, "reg")) {
                    boot::fdt::address_range ranges[platform_device::max_ranges]{};

                    u32 count = 0;

                    if (boot::fdt::decode_reg(node_, value, ranges,
                                              platform_device::max_ranges, count)) {
                        for (u32 index = 0; index < count; ++index) {
                            pending_.ranges[index] = {ranges[index].base,
                                                      ranges[index].size};
                        }

                        pending_.range_count = count;
                    }
                }
                else if (property_is(value, "interrupts")) {
                    interrupt_count_ = 0;

                    for (u32 offset = 0; offset + 4 <= value.length &&
                                         interrupt_count_ < max_interrupt_cells;
                         offset += 4) {
                        interrupt_cells_[interrupt_count_++] =
                            read_be32(value.value + offset);
                    }
                }
                else if (property_is(value, "interrupt-parent")) {
                    if (node_.depth < max_depth)
                        parents_[node_.depth] = property_u32(value);
                }
                else if (property_is(value, "status")) {
                    status_enabled_ =
                        !text_is(value, "disabled") && !text_is(value, "fail");
                }

                return true;
            }

            bool end_node(const boot::fdt::node& value) override {
                if (pending_depth_ == value.depth)
                    finalize();

                return true;
            }

            private:
            void finalize() {
                if (!candidate_ || !status_enabled_) {
                    pending_ = platform_device{};

                    return;
                }

                const u32 parent =
                    pending_depth_ < max_depth ? parents_[pending_depth_] : 0;
                const u32 cells = interrupt_cells(entries_, count_, parent);

                if (cells >= 1 && interrupt_count_ >= 1) {
                    pending_.interrupt     = interrupt_cells_[0];
                    pending_.has_interrupt = true;
                }

                const mm::shptr<platform_device_info> added =
                    current_platform_registry().add_shared(pending_);
                if (added)
                    (void) current_platform_bus().add_child(added);

                pending_   = platform_device{};
                candidate_ = false;
            }

            const interrupt_controller* entries_ = nullptr;
            u32                         count_   = 0;

            boot::fdt::node node_{};
            platform_device pending_{};
            u32             pending_depth_  = 0;
            bool            candidate_      = false;
            bool            status_enabled_ = true;
            u32             interrupt_cells_[max_interrupt_cells]{};
            u32             interrupt_count_ = 0;
            u32             parents_[max_depth]{};
        };
    } // namespace

    platform_device_info::platform_device_info(const platform_device& value)
        : astia::hw::device(value.name), value_(value) {
        set_name(value.name);
    }

    const void* platform_device_info::type_tag() const {
        return tag();
    }

    bool platform_device_info::equals(const hw::device_info& other) const {
        const platform_device_info* platform = get(other);

        return platform != nullptr && text_equal(value_.path, platform->value_.path);
    }

    void platform_device_info::describe(hw::device_attribute_sink& sink) const {
        hw::device::describe(sink);

        (void) sink.attribute("compatible", value_.compatible);

        for (u32 index = 0; index < value_.range_count; ++index) {
            char key[16]{};

            key[0] = 'r';
            key[1] = 'e';
            key[2] = 'g';
            key[3] = static_cast<char>('0' + (index % 10));
            key[4] = '-';

            key[5] = 'b';
            key[6] = 'a';
            key[7] = 's';
            key[8] = 'e';
            key[9] = '\0';

            (void) sink.number(key, value_.ranges[index].base, 8);

            key[5] = 's';
            key[6] = 'i';
            key[7] = 'z';
            key[8] = 'e';

            (void) sink.number(key, value_.ranges[index].size, 8);
        }

        if (value_.has_interrupt)
            (void) sink.number("irq", value_.interrupt, 2);
    }

    const platform_device& platform_device_info::device() const {
        return value_;
    }

    const char* platform_device_info::path() const {
        return value_.path;
    }

    const char* platform_device_info::compatible() const {
        return value_.compatible;
    }

    bool platform_device_info::compatible_is(const char* text) const {
        return text_equal(value_.compatible, text);
    }

    u32 platform_device_info::range_count() const {
        return value_.range_count;
    }

    platform_range platform_device_info::range(u32 index) const {
        if (index >= value_.range_count || index >= platform_device::max_ranges)
            return {};

        return value_.ranges[index];
    }

    u32 platform_device_info::interrupt() const {
        return value_.interrupt;
    }

    bool platform_device_info::has_interrupt() const {
        return value_.has_interrupt;
    }

    const platform_device_info* platform_device_info::get(const hw::device_info& value) {
        return value.bus() == hw::bus_kind::platform && value.type_tag() == tag()
                   ? static_cast<const platform_device_info*>(&value)
                   : nullptr;
    }

    const void* platform_device_info::tag() {
        static const u8 value = 0;

        return &value;
    }

    void platform_registry::clear() {
        for (auto& slot : devices_) {
            if (!slot)
                continue;

            slot->detach();

            slot = {};
        }
    }

    mm::shptr<platform_device_info>
    platform_registry::add_shared(const platform_device& value) {
        for (auto& slot : devices_) {
            if (slot)
                continue;

            slot = mm::shptr<platform_device_info>(new platform_device_info(value));
            if (!slot)
                return {};

            return slot;
        }

        return {};
    }

    platform_device_info* platform_registry::add(const platform_device& value) {
        return add_shared(value).get();
    }

    u32 platform_registry::count() const {
        u32 count = 0;

        for (const auto& slot : devices_) {
            if (slot)
                ++count;
        }

        return count;
    }

    platform_device_info* platform_registry::at_info(u32 index) {
        return index < max_devices && devices_[index] ? devices_[index].get() : nullptr;
    }

    const platform_device_info* platform_registry::at_info(u32 index) const {
        return index < max_devices && devices_[index] ? devices_[index].get() : nullptr;
    }

    mm::shptr<platform_device_info> platform_registry::at_shared(u32 index) const {
        return index < max_devices ? devices_[index] : mm::shptr<platform_device_info>{};
    }

    core::task<bool> platform_add(const platform_device& value) {
        (void) current_platform_bus();

        const mm::shptr<platform_device_info> added =
            current_platform_registry().add_shared(value);

        if (!added || !current_platform_bus().add_child(added))
            co_return false;

        mm::shptr<hw::device_info> candidate(added);

        hw::device_handle handle{};

        (void) co_await current_driver_registry().bind_device(
            static_cast<mm::shptr<hw::device_info>&&>(candidate), handle);

        co_return true;
    }

    core::task<u32> platform_enumerate(const u8* blob, u32 window_size) {
        current_platform_registry().clear();
        (void) current_platform_bus();

        if (blob == nullptr || window_size == 0)
            co_return 0;

        interrupt_controller_finder finder;

        if (boot::fdt::walk(blob, window_size, finder) != boot::fdt::error::none)
            co_return 0;

        device_visitor devices{finder.entries(), finder.count()};

        if (boot::fdt::walk(blob, window_size, devices) != boot::fdt::error::none) {
            current_platform_registry().clear();

            co_return 0;
        }

        const u32 count = current_platform_registry().count();

        for (u32 index = 0; index < count; ++index) {
            mm::shptr<platform_device_info> owned =
                current_platform_registry().at_shared(index);
            if (!owned)
                continue;

            mm::shptr<hw::device_info> candidate(owned);

            hw::device_handle handle{};

            (void) co_await current_driver_registry().bind_device(
                static_cast<mm::shptr<hw::device_info>&&>(candidate), handle);
        }

        co_return count;
    }
} // namespace astia::hw
