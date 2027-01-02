#include <astia/arch/layout.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/endian.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/di/context.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/pci_ecam.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>

// Hardware-layer implementation.
namespace astia::hw {
    namespace {
        void format_pci_name(const pci_device& value, char (&out)[node::max_name]) {
            static constexpr char digits[] = "0123456789abcdef";

            char* cursor = out;

            *cursor++ = 'p';
            *cursor++ = 'c';
            *cursor++ = 'i';
            *cursor++ = ':';

            const auto byte = [&](u8 number) {
                *cursor++ = digits[number >> 4];
                *cursor++ = digits[number & 0xf];
            };

            byte(value.bdf.bus);

            *cursor++ = ':';

            byte(value.bdf.device);

            *cursor++ = '.';
            *cursor++ = digits[value.bdf.function & 0xf];
            *cursor   = '\0';
        }
    } // namespace

    pci_device_info::pci_device_info(const pci_device& value)
        : pci_device_info(value, {}) {}

    pci_device_info::pci_device_info(const pci_device&         value,
                                     const pci_interrupt_info& msi_interrupt)
        : value_(value), _msi_interrupt(msi_interrupt) {
        char name[node::max_name];

        format_pci_name(value, name);
        set_name(name);
    }

    const pci_device_info* pci_device_info::get(const hw::device_info& value) {
        return value.bus() == hw::bus_kind::pci && value.type_tag() == tag()
                   ? static_cast<const pci_device_info*>(&value)
                   : nullptr;
    }

    bool pci_device_info::equals(const hw::device_info& other) const {
        const pci_device_info* pci = get(other);

        return pci != nullptr && device().bdf == pci->device().bdf;
    }

    void pci_device_info::describe(hw::device_attribute_sink& sink) const {
        hw::device::describe(sink);

        (void) sink.number("vendor", value_.vendor_id, 4);
        (void) sink.number("device", value_.device_id, 4);
        (void) sink.number("class", value_.class_code, 2);
        (void) sink.number("subclass", value_.subclass, 2);
        (void) sink.number("prog-if", value_.programming_interface, 2);
    }

    namespace {
        constexpr u16 command_status_offset = 0x04;
        constexpr u16 header_offset         = 0x0e;
        constexpr u16 bar_offset            = 0x10;
        constexpr u16 capability_offset     = 0x34;
        constexpr u16 capability_bit        = 1u << 4;
        constexpr u16 command_io            = 1u << 0;
        constexpr u16 command_memory        = 1u << 1;
        constexpr u16 command_bus_master    = 1u << 2;
        constexpr u8  capability_msi        = 0x05;
        constexpr u8  capability_msix       = 0x11;
        constexpr u16 ext_cap_start         = 0x100;
        constexpr u16 ext_cap_end           = 0xffc;
        constexpr u32 resource_limit        = resource_limits::policy::pci_resources;
        constexpr u32 restore_attempts      = 2;

        using logs = astia::log::context<"hw">::child<"pci">;

        /// Serialises the shared PCI state below: the config backend, the
        /// platform mapper/validator, the BAR windows and the resource
        /// (allocator) table.  Interrupt-safe because a driver may reach
        /// config space or a BAR table from an IRQ handler while another CPU
        /// enumerates or probes.  Never held across configuration I/O that can
        /// sleep, and never nested under the device-registry lock.
        core::spinlock pci_state_lock;

        pci_config_backend  backend{};
        pci_mmio_map_fn     mmio_map     = nullptr;
        pci_bar_validate_fn bar_validate = nullptr;
        pci_mmio_unmap_fn   mmio_unmap   = nullptr;
        pci_dma_map_fn      dma_map      = nullptr;
        pci_dma_unmap_fn    dma_unmap    = nullptr;

        struct resource {
            u64     base = 0;
            u64     size = 0;
            pci_bdf owner{};
            u8      bar  = 0;
            bool    used = false;
        };

        resource resources[resource_limit]{};

        constexpr u32 window_limit = resource_limits::policy::pci_windows;

        struct bar_window {
            u64  base     = 0;
            u64  limit    = 0;
            bool is_64bit = false;
            bool used     = false;
        };

        bar_window bar_windows[window_limit]{};

        struct programmed_bar {
            u8   index    = 0;
            u32  low      = 0;
            u32  high     = 0;
            bool is_64bit = false;
        };

        enum class bar_move : u8 { programmed, rolled_back, stuck };

        bool align_up(u64 value, u64 alignment, u64& result) {
            if (alignment == 0)
                return false;

            const u64 remainder = value % alignment;
            if (remainder == 0) {
                result = value;

                return true;
            }

            const u64 delta = alignment - remainder;

            if (value > ~u64{0} - delta)
                return false;

            result = value + delta;

            return true;
        }

        bool windows_configured() {
            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            for (const bar_window& window : bar_windows) {
                if (window.used)
                    return true;
            }

            return false;
        }

        u32 default_read(pci_bdf address, u16 offset) {
            u32 value = 0;

            if (pci_ecam_read32(address, offset, value))
                return value;

            return arch::pci_config_read32(address, offset);
        }

        void default_write(pci_bdf address, u16 offset, u32 value) {
            if (pci_ecam_write32(address, offset, value))
                return;

            arch::pci_config_write32(address, offset, value);
        }

        pci_config_read_fn read_fn() {
            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            return backend.read == nullptr ? default_read : backend.read;
        }

        pci_config_write_fn write_fn() {
            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            return backend.write == nullptr ? default_write : backend.write;
        }

        pci_bar_validate_fn bar_validator() {
            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            return bar_validate;
        }

        pci_mmio_map_fn mmio_mapper() {
            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            return mmio_map;
        }

        pci_mmio_unmap_fn mmio_unmapper() {
            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            return mmio_unmap;
        }

        bool valid_offset(u16 offset) {
            return offset <= ext_cap_end && (offset & 3u) == 0;
        }

        bool read_dword(pci_bdf address, u16 offset, u32& value) {
            if (!address.valid() || !valid_offset(offset)) {
                value = ~u32{0};

                return false;
            }

            value = read_fn()(address, offset);

            // Configuration space is little-endian; a big-endian host reads
            // the dword byte-swapped.  The write path applies the same
            // conversion, and it is an involution.
            if (!core::host_little_endian)
                value = core::byteswap(value);

            return true;
        }

        bool write_dword(pci_bdf address, u16 offset, u32 value) {
            if (!address.valid() || !valid_offset(offset))
                return false;

            if (!core::host_little_endian)
                value = core::byteswap(value);

            write_fn()(address, offset, value);

            return true;
        }

        bool read_word(pci_bdf address, u16 offset, u16& value) {
            u32 raw = 0;

            if (!address.valid() || offset > 0xffeu ||
                !read_dword(address, static_cast<u16>(offset & ~3u), raw)) {
                value = ~u16{0};

                return false;
            }

            value = static_cast<u16>(raw >> ((offset & 2u) * 8u));

            return true;
        }

        bool read_byte(pci_bdf address, u16 offset, u8& value) {
            u32 raw = 0;

            if (!address.valid() || offset > 0xfffu ||
                !read_dword(address, static_cast<u16>(offset & ~3u), raw)) {
                value = ~u8{0};

                return false;
            }

            value = static_cast<u8>(raw >> ((offset & 3u) * 8u));

            return true;
        }

        bool write_word_raw(pci_bdf address, u16 offset, u16 value, bool preserve_high) {
            u32 raw = 0;

            if (offset > 0xffeu)
                return false;

            if (preserve_high &&
                !read_dword(address, static_cast<u16>(offset & ~3u), raw))
                return false;

            if (preserve_high && offset == command_status_offset)
                raw &= 0xffffu;

            const u16 shift = static_cast<u16>((offset & 2u) * 8u);

            raw = (raw & ~(0xffffu << shift)) | (static_cast<u32>(value) << shift);

            return write_dword(address, static_cast<u16>(offset & ~3u), raw);
        }

        bool restore_dword(pci_bdf address, u16 offset, u32 value) {
            for (u32 attempt = 0; attempt < restore_attempts; ++attempt) {
                if (!write_dword(address, offset, value))
                    return false;

                u32 observed = 0;

                if (read_dword(address, offset, observed) && observed == value)
                    return true;
            }

            return false;
        }

        bool restore_word(pci_bdf address, u16 offset, u16 value) {
            for (u32 attempt = 0; attempt < restore_attempts; ++attempt) {
                if (!write_word_raw(address, offset, value, false))
                    return false;

                u16 observed = 0;

                if (read_word(address, offset, observed) && observed == value)
                    return true;
            }

            return false;
        }

        bool restore_bar(pci_bdf address, u16 offset, const pci_bar& bar, u32 original,
                         u32 original_high) {
            bool restored = true;

            if (bar.is_64bit &&
                !restore_dword(address, static_cast<u16>(offset + 4), original_high))
                restored = false;

            if (!restore_dword(address, offset, original))
                restored = false;

            return restored;
        }

        void mark_bar_unusable(pci_device& device, u8 index) {
            // Keep the pair marker: the upper half of a 64-bit BAR must not
            // be probed as an independent 32-bit BAR.
            const bool pair = device.bars[index].is_64bit;

            device.bars[index]              = {};
            device.bars[index].index        = index;
            device.bars[index].is_64bit     = pair;
            device.bars[index].probe_failed = true;
        }

        bool overlap(u64 first, u64 size, u64 other, u64 other_size) {
            return first < other ? other - first < size : first - other < other_size;
        }

        /// Caller holds pci_state_lock.
        bool reserve_range_locked(u64 base, u64 size, pci_bdf owner, u8 bar) {
            if (size == 0 || base > ~u64{0} - size)
                return false;

            // Re-reserving the exact same BAR is what a driver mapping an
            // already assigned BAR does: it must not conflict with itself.
            for (const resource& item : resources) {
                if (item.used && item.owner == owner && item.bar == bar)
                    return item.base == base && item.size == size;
            }

            for (const resource& item : resources) {
                if (item.used && overlap(base, size, item.base, item.size))
                    return false;
            }

            for (resource& item : resources) {
                if (!item.used) {
                    item = {base, size, owner, bar, true};

                    return true;
                }
            }

            return false;
        }

        bool reserve_range(u64 base, u64 size, pci_bdf owner, u8 bar) {
            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            return reserve_range_locked(base, size, owner, bar);
        }

        bool reserve_resource(pci_device& device, u8 bar) {
            const pci_bar& value = device.bars[bar];

            if (!value.present || value.size == 0)
                return false;

            return reserve_range(value.address, value.size, device.bdf, bar);
        }

        void release_resource(pci_bdf address, u8 bar) {
            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            for (resource& item : resources) {
                if (item.used && item.owner == address && item.bar == bar) {
                    item = {};

                    return;
                }
            }
        }

        void release_device_resources(pci_bdf address) {
            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            for (resource& item : resources) {
                if (item.used && item.owner == address)
                    item = {};
            }
        }

        /// Lowest aligned hole in one window that no live resource covers.
        /// Caller holds pci_state_lock (the search and the reservation must be
        /// one critical section or two allocators can pick the same hole).
        bool allocate_in_window(const bar_window& window, u64 size, pci_bdf owner, u8 bar,
                                u64& address) {
            if (!window.used || size == 0 || window.base >= window.limit)
                return false;

            u64 candidate = 0;

            if (!align_up(window.base, size, candidate))
                return false;

            while (candidate < window.limit && size <= window.limit - candidate) {
                bool conflict = false;
                u64  next     = 0;

                for (const resource& item : resources) {
                    if (!item.used || !overlap(candidate, size, item.base, item.size))
                        continue;

                    if (!align_up(item.base + item.size, size, next) || next <= candidate)
                        return false;

                    candidate = next;
                    conflict  = true;

                    break;
                }

                if (conflict)
                    continue;

                // A 32-bit BAR cannot encode an address above 4 GiB.
                if (!window.is_64bit &&
                    (size > 0x100000000ull || candidate > 0xffffffffull - (size - 1)))
                    return false;

                if (!reserve_range_locked(candidate, size, owner, bar))
                    return false;

                address = candidate;

                return true;
            }

            return false;
        }

        /// Choose a window for one memory BAR: same width first, then for a
        /// 64-bit BAR a 32-bit window when the whole range fits below 4 GiB.
        bool allocate_bar(pci_device& device, u8 index, u64& address) {
            const pci_bar& bar = device.bars[index];

            if (!bar.present || bar.io || bar.size == 0)
                return false;

            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            for (u32 pass = 0; pass < 2; ++pass) {
                if (pass == 1 && !bar.is_64bit)
                    break;

                const bool want_64bit = pass == 0 ? bar.is_64bit : !bar.is_64bit;

                for (const bar_window& window : bar_windows) {
                    if (!window.used || window.is_64bit != want_64bit)
                        continue;

                    if (allocate_in_window(window, bar.size, device.bdf, index, address))
                        return true;
                }
            }

            return false;
        }

        /// Program one BAR (and the upper half of a 64-bit pair), verifying
        /// the readback. The caller keeps memory decode off for the whole
        /// assignment, so this never touches the command register.
        bar_move program_bar(pci_device& device, u8 index, u64 address,
                             programmed_bar& saved) {
            const u16 offset = static_cast<u16>(bar_offset + index * 4);

            u32 original      = 0;
            u32 original_high = 0;

            if (!read_dword(device.bdf, offset, original))
                return bar_move::stuck;

            const bool is_64bit = device.bars[index].is_64bit;

            if (is_64bit &&
                !read_dword(device.bdf, static_cast<u16>(offset + 4), original_high))
                return bar_move::stuck;

            saved = {index, original, original_high, is_64bit};

            const u32 low  = (original & 0xfu) | static_cast<u32>(address & ~u64{0xf});
            const u32 high = static_cast<u32>(address >> 32);

            const bool wrote_low  = write_dword(device.bdf, offset, low);
            bool       wrote_high = false;

            if (wrote_low && is_64bit)
                wrote_high = write_dword(device.bdf, static_cast<u16>(offset + 4), high);

            bool written = wrote_low && (!is_64bit || wrote_high);

            u32 observed      = 0;
            u32 observed_high = 0;

            if (written)
                written = read_dword(device.bdf, offset, observed) && observed == low;

            if (written && is_64bit)
                written =
                    read_dword(device.bdf, static_cast<u16>(offset + 4), observed_high) &&
                    observed_high == high;

            if (written) {
                device.bars[index].address = address;

                return bar_move::programmed;
            }

            // Restore only what was touched, and only report a clean
            // rollback when the readback proves the original is back.
            bool restored = true;

            if (is_64bit && wrote_low)
                restored = restore_dword(device.bdf, static_cast<u16>(offset + 4),
                                         original_high) &&
                           restored;

            if (wrote_low)
                restored = restore_dword(device.bdf, offset, original) && restored;

            logs::error("bar %u at %u:%u.%u: address programming failed", index,
                        device.bdf.bus, device.bdf.device, device.bdf.function);

            return restored ? bar_move::rolled_back : bar_move::stuck;
        }

        /// Restore a programmed BAR. The reservation and the recorded address
        /// survive unless the readback confirms the restore.
        bool undo_programmed_bar(pci_device& device, const programmed_bar& saved) {
            const u16 offset = static_cast<u16>(bar_offset + saved.index * 4);

            bool restored = restore_dword(device.bdf, offset, saved.low);

            if (saved.is_64bit)
                restored =
                    restore_dword(device.bdf, static_cast<u16>(offset + 4), saved.high) &&
                    restored;

            if (!restored) {
                logs::error("bar %u at %u:%u.%u: rollback restore failed", saved.index,
                            device.bdf.bus, device.bdf.device, device.bdf.function);

                return false;
            }

            release_resource(device.bdf, saved.index);

            if (saved.index < device.bar_count)
                device.bars[saved.index].address = 0;

            return true;
        }

        /// Mark every memory BAR unusable: the device failed its resource
        /// accounting and no driver may map it.
        void quarantine_memory_bars(pci_device& device) {
            for (u8 index = 0; index < device.bar_count; ++index) {
                const bool pair = device.bars[index].is_64bit;

                if (device.bars[index].present && !device.bars[index].io &&
                    device.bars[index].size != 0)
                    mark_bar_unusable(device, index);

                if (pair)
                    ++index;
            }
        }

        /// Mark only still-unaddressed memory BARs unusable: placed BARs keep
        /// their address and reservation.
        void quarantine_unassigned_bars(pci_device& device) {
            for (u8 index = 0; index < device.bar_count; ++index) {
                const bool pair = device.bars[index].is_64bit;

                if (device.bars[index].present && !device.bars[index].io &&
                    device.bars[index].size != 0 && device.bars[index].address == 0)
                    mark_bar_unusable(device, index);

                if (pair)
                    ++index;
            }
        }

        /// Assign addresses to unassigned memory BARs from the advertised
        /// windows, then enable memory decoding. All-or-nothing per device:
        /// a partial set is rolled back so no zero BAR can decode low memory.
        /// Returns false only when the device's resource accounting cannot be
        /// trusted and the function must not be registered.
        bool prepare_device_bars(pci_device& device) {
            if (!windows_configured())
                return true;

            const pci_bar_validate_fn validate = bar_validator();

            u32  memory_bars      = 0;
            bool needs_assignment = false;

            for (u8 index = 0; index < device.bar_count; ++index) {
                const pci_bar& bar = device.bars[index];

                const bool pair = bar.is_64bit;

                if (bar.present && !bar.io && bar.size != 0) {
                    ++memory_bars;

                    if (bar.address == 0) {
                        needs_assignment = true;
                    }
                    else if ((validate != nullptr && !validate(bar.address, bar.size)) ||
                             !reserve_resource(device, index)) {
                        logs::error("bar %u at %u:%u.%u: address range not usable", index,
                                    device.bdf.bus, device.bdf.device,
                                    device.bdf.function);

                        // No half-reserved device: give the reservations back
                        // and leave every memory BAR unusable.
                        release_device_resources(device.bdf);
                        quarantine_memory_bars(device);

                        return false;
                    }
                }

                if (pair)
                    ++index;
            }

            if (memory_bars == 0)
                return true;

            if (!needs_assignment) {
                if (!pci_enable_memory(device))
                    logs::error("pci %u:%u.%u: memory decode enable failed",
                                device.bdf.bus, device.bdf.device, device.bdf.function);

                return true;
            }

            u16 command = 0;

            if (!read_word(device.bdf, command_status_offset, command) ||
                !write_word_raw(device.bdf, command_status_offset,
                                command & ~(command_io | command_memory), false)) {
                logs::error("pci %u:%u.%u: cannot disable decode for BAR assignment",
                            device.bdf.bus, device.bdf.device, device.bdf.function);
                quarantine_unassigned_bars(device);

                return true;
            }

            programmed_bar programmed[resource_limits::abi::pci_bar_count]{};

            u32  programmed_count = 0;
            bool assigned         = true;

            for (u8 index = 0; index < device.bar_count; ++index) {
                const pci_bar& bar = device.bars[index];

                const bool pair = bar.is_64bit;

                if (bar.present && !bar.io && bar.size != 0 && bar.address == 0) {
                    u64 address = 0;

                    if (!allocate_bar(device, index, address)) {
                        assigned = false;
                    }
                    else {
                        const bar_move moved = program_bar(device, index, address,
                                                           programmed[programmed_count]);

                        if (moved == bar_move::programmed) {
                            ++programmed_count;
                        }
                        else {
                            // Only the failed index: firmware BARs stay
                            // programmed and keep their reservations.
                            if (moved == bar_move::rolled_back)
                                release_resource(device.bdf, index);

                            assigned = false;
                        }
                    }

                    if (!assigned)
                        break;
                }

                if (pair)
                    ++index;
            }

            if (!assigned) {
                for (u32 undo = programmed_count; undo > 0; --undo) {
                    (void) undo_programmed_bar(device, programmed[undo - 1]);
                }
            }

            // Decode was off for the whole move: restore the original command
            // once, after every BAR is settled.
            if (!restore_word(device.bdf, command_status_offset, command)) {
                logs::error("pci %u:%u.%u: command restore failed", device.bdf.bus,
                            device.bdf.device, device.bdf.function);
                quarantine_unassigned_bars(device);

                return true;
            }

            device.command        = command;
            device.memory_enabled = (command & command_memory) != 0;

            if (!assigned) {
                quarantine_unassigned_bars(device);

                return true;
            }

            if (!pci_enable_memory(device))
                logs::error("pci %u:%u.%u: memory decode enable failed", device.bdf.bus,
                            device.bdf.device, device.bdf.function);

            return true;
        }

        void parse_interrupt_capability(pci_device&           device,
                                        pci_interrupt_info&   msi_interrupt,
                                        const pci_capability& cap) {
            if (cap.id == capability_msi) {
                u16 control = 0;

                if (!read_word(device.bdf, static_cast<u16>(cap.offset + 2), control))
                    return;

                const u8 capable = static_cast<u8>((control >> 1) & 7u);
                const u8 enable  = static_cast<u8>((control >> 4) & 7u);

                pci_interrupt_info info{};

                info.present         = true;
                info.msix            = false;
                info.capability      = cap.offset;
                info.enabled         = (control & 1u) != 0;
                info.is_64bit        = (control & (1u << 7)) != 0;
                info.per_vector_mask = (control & (1u << 8)) != 0;
                info.vector_capable  = static_cast<u16>(1u << capable);
                info.vector_count    = static_cast<u16>(1u << enable);

                pci_interrupt_blocker blocker = pci_interrupt_blocker::none;

                if (enable > capable) {
                    info.vector_count = 0;
                    blocker           = pci_interrupt_blocker::invalid_capability;
                }

                // Keep the MSI capability even when MSI-X is also present:
                // the shared IRQ layer falls back to MSI if MSI-X cannot be
                // routed.  MSI-X remains the primary descriptor when found.
                msi_interrupt = info;

                if (!device.interrupt.present || !device.interrupt.msix) {
                    device.interrupt         = info;
                    device.interrupt_blocker = blocker;
                }
            }
            else if (cap.id == capability_msix) {
                u16 control = 0;
                u32 table   = 0;
                u32 pba     = 0;

                if (!read_word(device.bdf, static_cast<u16>(cap.offset + 2), control) ||
                    !read_dword(device.bdf, static_cast<u16>(cap.offset + 4), table) ||
                    !read_dword(device.bdf, static_cast<u16>(cap.offset + 8), pba))
                    return;

                device.interrupt.present      = true;
                device.interrupt.msix         = true;
                device.interrupt.capability   = cap.offset;
                device.interrupt.enabled      = (control & (1u << 15)) != 0;
                device.interrupt.vector_count = static_cast<u16>((control & 0x7ffu) + 1);
                device.interrupt.vector_capable = device.interrupt.vector_count;
                device.interrupt.table_bar      = static_cast<u8>(table & 7u);
                device.interrupt.pba_bar        = static_cast<u8>(pba & 7u);
                device.interrupt.table_offset   = table & ~7u;
                device.interrupt.pba_offset     = pba & ~7u;
                device.interrupt_blocker = pci_interrupt_blocker::msix_table_unmapped;
            }
        }

        bool describe_caps(pci_device& device, pci_interrupt_info& msi_interrupt) {
            device.capability_count  = 0;
            device.extended_count    = 0;
            device.interrupt         = {};
            msi_interrupt            = {};
            device.interrupt_blocker = pci_interrupt_blocker::no_capability;

            if ((device.status & capability_bit) != 0) {
                u8 pointer = 0;

                if (!read_byte(device.bdf, capability_offset, pointer))
                    return false;

                bool visited[256]{};

                for (u32 step = 0;
                     step < resource_limits::abi::pci_capability_count && pointer != 0;
                     ++step) {
                    if (pointer < 0x40 || pointer > 0xfc || (pointer & 3u) != 0 ||
                        visited[pointer]) {
                        logs::error("capability list invalid at %x", pointer);

                        break;
                    }

                    visited[pointer] = true;

                    u8 id   = 0;
                    u8 next = 0;

                    if (!read_byte(device.bdf, pointer, id) ||
                        !read_byte(device.bdf, static_cast<u16>(pointer + 1), next)) {
                        logs::error("capability list read failed at %x", pointer);

                        break;
                    }

                    if (device.capability_count <
                        resource_limits::abi::pci_capability_count)
                        device.capabilities[device.capability_count++] = {id, pointer,
                                                                          next};

                    parse_interrupt_capability(device, msi_interrupt,
                                               {id, pointer, next});

                    pointer = next;
                }
            }

            u16  offset = ext_cap_start;
            bool visited[1024]{};

            for (u32 step = 0;
                 step < resource_limits::abi::pci_extended_capability_count &&
                 offset != 0;
                 ++step) {
                if (offset < ext_cap_start || offset > ext_cap_end ||
                    (offset & 3u) != 0) {
                    logs::error("extended capability list invalid at %x", offset);

                    break;
                }

                const u32 slot = (offset - ext_cap_start) / 4;

                if (visited[slot]) {
                    logs::error("extended capability list loops at %x", offset);

                    break;
                }

                visited[slot] = true;

                u32 header = 0;

                if (!read_dword(device.bdf, offset, header) || header == 0 ||
                    header == ~u32{0})
                    break;

                if (device.extended_count <
                    resource_limits::abi::pci_extended_capability_count)
                    device.extended_capabilities[device.extended_count++] = {
                        static_cast<u16>(header & 0xffffu),
                        static_cast<u16>((header >> 16) & 0xfu), offset,
                        static_cast<u16>((header >> 20) & 0xfffu)};

                offset = static_cast<u16>((header >> 20) & 0xfffu);
            }

            if (device.interrupt.msix) {
                const pci_interrupt_info& interrupt = device.interrupt;

                if (interrupt.table_bar >= device.bar_count ||
                    interrupt.pba_bar >= device.bar_count ||
                    interrupt.table_offset >= device.bars[interrupt.table_bar].size ||
                    interrupt.pba_offset >= device.bars[interrupt.pba_bar].size ||
                    interrupt.vector_count >
                        (device.bars[interrupt.table_bar].size - interrupt.table_offset) /
                            16)
                    device.interrupt_blocker = pci_interrupt_blocker::invalid_capability;
            }

            return true;
        }

        bool describe_bars(pci_device& device) {
            const u8 header = device.header_type & 0x7fu;
            const u8 count  = header == 0x00   ? resource_limits::abi::pci_bar_count
                              : header == 0x01 ? 2
                                               : 0;

            device.bar_count = count;

            for (u8 index = 0; index < count; ++index) {
                device.bars[index].index = index;

                if (!pci_probe_bar(device, index))
                    return false;

                if (device.bars[index].is_64bit)
                    ++index;
            }

            return true;
        }

        bool describe(pci_bdf address, pci_device& result,
                      pci_interrupt_info& msi_interrupt) {
            result          = pci_device{};
            msi_interrupt   = {};
            result.bdf      = address;
            result.bus      = address.bus;
            result.device   = address.device;
            result.function = address.function;

            if (!read_word(address, 0x00, result.vendor_id) ||
                result.vendor_id == 0xffffu ||
                !read_word(address, 0x02, result.device_id))
                return false;

            u32 command_status = 0;

            if (!read_dword(address, command_status_offset, command_status) ||
                !read_byte(address, 0x08, result.revision) ||
                !read_byte(address, 0x09, result.programming_interface) ||
                !read_byte(address, 0x0a, result.subclass) ||
                !read_byte(address, 0x0b, result.class_code) ||
                !read_byte(address, header_offset, result.header_type) ||
                !read_byte(address, 0x3c, result.interrupt_line) ||
                !read_byte(address, 0x3d, result.interrupt_pin))
                return false;

            result.command            = static_cast<u16>(command_status);
            result.status             = static_cast<u16>(command_status >> 16);
            result.bus_master_enabled = (result.command & command_bus_master) != 0;
            result.memory_enabled     = (result.command & command_memory) != 0;

            return describe_bars(result) && describe_caps(result, msi_interrupt);
        }
    }

    bool pci_set_config_backend(pci_config_backend value) {
        if (value.read == nullptr || value.write == nullptr)
            return false;

        astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

        backend = value;

        return true;
    }

    void pci_reset_config_backend() {
        astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

        backend = {};
    }

    bool pci_add_bar_window(const pci_bar_window& window) {
        if (window.base == 0 || window.base >= window.limit)
            return false;

        // A 32-bit BAR cannot encode an address at or above 4 GiB.
        if (!window.is_64bit && window.base >= 0x100000000ull)
            return false;

        astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

        for (const bar_window& item : bar_windows) {
            if (item.used && item.base == window.base && item.limit == window.limit &&
                item.is_64bit == window.is_64bit)
                return true;
        }

        for (bar_window& item : bar_windows) {
            if (item.used)
                continue;

            item = {window.base, window.limit, window.is_64bit, true};

            return true;
        }

        return false;
    }

    void pci_reset_bar_windows() {
        astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

        for (bar_window& item : bar_windows) {
            item = {};
        }
    }

    bool pci_config_read32(pci_bdf address, u16 offset, u32& value) {
        return read_dword(address, offset, value);
    }

    bool pci_config_read16(pci_bdf address, u16 offset, u16& value) {
        return read_word(address, offset, value);
    }

    bool pci_config_read8(pci_bdf address, u16 offset, u8& value) {
        return read_byte(address, offset, value);
    }

    bool pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        return write_dword(address, offset, value);
    }

    bool pci_config_write16(pci_bdf address, u16 offset, u16 value) {
        return write_word_raw(address, offset, value, true);
    }

    bool pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        u32 raw = 0;

        if (!read_dword(address, static_cast<u16>(offset & ~3u), raw))
            return false;

        raw = (raw & ~(0xffu << ((offset & 3u) * 8u))) |
              (static_cast<u32>(value) << ((offset & 3u) * 8u));

        return write_dword(address, static_cast<u16>(offset & ~3u), raw);
    }

    void pci_registry::clear() {
        // Detach every slot under the lock, then tear the devices down
        // without it: teardown takes the PCI state lock (BAR release), and
        // the state lock may take this one (pci_set_mmio_mapper), so holding
        // both in the other order would deadlock.
        mm::shptr<pci_device_info> removed[max_devices]{};

        const pci_mmio_unmap_fn unmap = mmio_unmapper();

        {
            core::spinlock_guard guard(_lock);

            for (u32 index = 0; index < max_devices; ++index) {
                removed[index]  = devices_[index];
                devices_[index] = {};
            }
        }

        for (auto& slot : removed) {
            if (!slot)
                continue;

            pci_device& device = slot->mutable_device();

            for (u8 bar = 0;
                 bar < device.bar_count && bar < resource_limits::abi::pci_bar_count;
                 ++bar) {
                if (device.bars[bar].mapped_valid) {
                    if (unmap != nullptr)
                        unmap(device.bars[bar].mapped, device.bars[bar].size);

                    // A holder (the IRQ slot table) may keep the device
                    // object alive past clear(); its BAR state must match the
                    // mapping this loop just dropped or a later unmap would
                    // release the same address twice.
                    device.bars[bar].mapped       = 0;
                    device.bars[bar].mapped_valid = false;
                }

                // Assigned BARs hold a reservation even before a driver maps
                // them; the next enumeration must be able to allocate them
                // again, so drop it with the device.  This empties the
                // allocator: every reservation is owned by a registered
                // device and released here, so a re-enumeration starts from
                // the same table state as the first one.
                release_resource(device.bdf, bar);
            }

            slot->detach();
        }
    }

    mm::shptr<pci_device_info> pci_registry::add_shared(const pci_device& value) {
        return add_shared(value, {});
    }

    mm::shptr<pci_device_info>
    pci_registry::add_shared(const pci_device&         value,
                             const pci_interrupt_info& msi_interrupt) {
        // Allocate before taking the lock: the heap may block, the lock may
        // not be held across it.
        mm::shptr<pci_device_info> node(new pci_device_info(value, msi_interrupt));

        if (!node)
            return {};

        core::spinlock_guard guard(_lock);

        for (const auto& slot : devices_) {
            if (slot && slot->device().bdf == value.bdf)
                return {};
        }

        for (auto& slot : devices_) {
            if (slot)
                continue;

            slot = node;

            return slot;
        }

        return {};
    }

    pci_device_info* pci_registry::add(const pci_device& value) {
        return add_shared(value).get();
    }

    pci_device* pci_registry::find(pci_bdf address) {
        core::spinlock_guard guard(_lock);

        for (auto& slot : devices_) {
            if (slot && slot->device().bdf == address)
                return &slot->mutable_device();
        }

        return nullptr;
    }

    const pci_device* pci_registry::find(pci_bdf address) const {
        core::spinlock_guard guard(_lock);

        for (const auto& slot : devices_) {
            if (slot && slot->device().bdf == address)
                return &slot->device();
        }

        return nullptr;
    }

    u32 pci_registry::count() const {
        core::spinlock_guard guard(_lock);

        u32 count = 0;

        for (const auto& slot : devices_) {
            if (slot)
                ++count;
        }

        return count;
    }

    pci_device_info* pci_registry::at_info(u32 index) {
        core::spinlock_guard guard(_lock);

        return index < max_devices && devices_[index] ? devices_[index].get() : nullptr;
    }

    const pci_device_info* pci_registry::at_info(u32 index) const {
        core::spinlock_guard guard(_lock);

        return index < max_devices && devices_[index] ? devices_[index].get() : nullptr;
    }

    mm::shptr<pci_device_info> pci_registry::shared_at(u32 index) {
        core::spinlock_guard guard(_lock);

        return index < max_devices ? devices_[index] : mm::shptr<pci_device_info>{};
    }

    pci_device* pci_registry::at(u32 index) {
        pci_device_info* info = at_info(index);

        return info != nullptr ? &info->mutable_device() : nullptr;
    }

    const pci_device* pci_registry::at(u32 index) const {
        const pci_device_info* info = at_info(index);

        return info != nullptr ? &info->device() : nullptr;
    }

    core::task<u32> pci_enumerate(pci_filter_fn filter) {
        (void) di::current().resolve<bus_topology>()->pci_bus();
        (void) co_await di::current().resolve<driver_registry>()->unbind_all();
        di::current().resolve<pci_registry>()->clear();

        u32 found = 0;

        for (u32 bus = 0; bus < 256; ++bus) {
            for (u32 slot = 0; slot < 32; ++slot) {
                const pci_bdf zero{static_cast<u8>(bus), static_cast<u8>(slot), 0};

                u16 vendor = 0;

                if (!pci_config_read16(zero, 0, vendor) || vendor == 0xffffu)
                    continue;

                u8 header = 0;

                if (!pci_config_read8(zero, header_offset, header))
                    continue;

                const u8 functions = (header & 0x80u) == 0 ? 1 : 8;

                for (u8 function = 0; function < functions; ++function) {
                    const pci_bdf address{static_cast<u8>(bus), static_cast<u8>(slot),
                                          function};

                    u16 current_vendor = 0;

                    if (!pci_config_read16(address, 0, current_vendor) ||
                        current_vendor == 0xffffu)
                        continue;

                    pci_device         described{};
                    pci_interrupt_info msi_interrupt{};

                    if (!describe(address, described, msi_interrupt) ||
                        (filter != nullptr && !filter(described)))
                        continue;

                    // Assign BARs and enable memory decoding before any
                    // driver can bind: with a -kernel boot no firmware has
                    // programmed the BARs. A device whose resource
                    // accounting cannot be trusted is left out entirely.
                    if (!prepare_device_bars(described))
                        continue;

                    mm::shptr<pci_device_info> added =
                        di::current().resolve<pci_registry>()->add_shared(described,
                                                                          msi_interrupt);
                    if (!added) {
                        release_device_resources(described.bdf);

                        co_return found;
                    }

                    (void) di::current().resolve<bus_topology>()->pci_bus().add_child(
                        added);

                    ++found;

                    // Owning, not borrowed: a device waiting for a driver
                    // is kept by a weak reference, which can only track the
                    // lifetime of a real control block.
                    mm::shptr<hw::device_info> candidate(
                        static_cast<mm::shptr<pci_device_info>&&>(added));

                    hw::device_handle handle{};

                    (void) co_await di::current().resolve<driver_registry>()->bind_device(
                        static_cast<mm::shptr<hw::device_info>&&>(candidate), handle);
                }
            }
        }

        co_return found;
    }

    bool pci_probe_bar(pci_device& device, u8 index) {
        if (index >= resource_limits::abi::pci_bar_count || index >= device.bar_count)
            return false;

        const u16 offset   = static_cast<u16>(bar_offset + index * 4);
        u32       original = 0;

        if (!read_dword(device.bdf, offset, original))
            return false;

        pci_bar result{};

        result.index        = index;
        result.io           = (original & 1u) != 0;
        result.kind         = result.io ? pci_bar_kind::io : pci_bar_kind::memory;
        result.prefetchable = !result.io && (original & 8u) != 0;
        result.is_64bit     = !result.io && ((original >> 1) & 3u) == 2u;
        result.address_bits = result.is_64bit ? 64 : 32;

        u32 original_high = 0;

        if (result.is_64bit) {
            // A 64-bit BAR in the last slot has no upper half: the header is
            // malformed.  Leave the device untouched and skip this BAR.
            if (index + 1 >= device.bar_count) {
                logs::error("bar %u at %u:%u.%u: 64-bit BAR without upper half", index,
                            device.bdf.bus, device.bdf.device, device.bdf.function);
                mark_bar_unusable(device, index);

                return true;
            }

            if (!read_dword(device.bdf, static_cast<u16>(offset + 4), original_high))
                return false;
        }

        const u16 command = device.command;

        if (!write_word_raw(device.bdf, command_status_offset,
                            command & ~(command_io | command_memory), false))
            return false;

        bool programmed = write_dword(device.bdf, offset, ~u32{0});

        if (programmed && result.is_64bit)
            programmed = write_dword(device.bdf, static_cast<u16>(offset + 4), ~u32{0});

        u32  mask      = 0;
        u32  mask_high = 0;
        bool sized     = programmed;

        if (sized)
            sized = read_dword(device.bdf, offset, mask);

        if (sized && result.is_64bit)
            sized = read_dword(device.bdf, static_cast<u16>(offset + 4), mask_high);

        if (!restore_bar(device.bdf, offset, result, original, original_high)) {
            mark_bar_unusable(device, index);
            logs::error("bar %u at %u:%u.%u: restore failed; decode left disabled", index,
                        device.bdf.bus, device.bdf.device, device.bdf.function);

            return false;
        }

        if (!restore_word(device.bdf, command_status_offset, command)) {
            mark_bar_unusable(device, index);
            logs::error("bar %u at %u:%u.%u: command restore failed", index,
                        device.bdf.bus, device.bdf.device, device.bdf.function);

            return false;
        }

        if (!sized)
            return false;

        // An unimplemented BAR reads back all ones; without this it would
        // look like a 16-byte resource.
        const bool all_ones =
            mask == ~u32{0} && (!result.is_64bit || mask_high == ~u32{0});

        if (result.io) {
            const u32 masked = mask & ~3u;

            result.address = original & ~3u;
            result.size    = all_ones || masked == 0 ? 0 : static_cast<u64>(~masked + 1u);
        }
        else {
            const u64 masked =
                static_cast<u64>(mask & ~0xfu) | (static_cast<u64>(mask_high) << 32);

            result.address = static_cast<u64>(original & ~0xfu) |
                             (static_cast<u64>(original_high) << 32);
            result.size = all_ones || masked == 0
                              ? 0
                              : (result.is_64bit ? 0ull - masked
                                                 : static_cast<u64>(0u - (mask & ~0xfu)));
        }

        result.present     = result.size != 0;
        device.bars[index] = result;

        return true;
    }

    bool pci_enable_memory(pci_device& device) {
        u16 command = 0;

        if (!read_word(device.bdf, command_status_offset, command))
            return false;

        if ((command & command_memory) != 0)
            return true;

        command = static_cast<u16>(command | command_memory);

        if (!write_word_raw(device.bdf, command_status_offset, command, false))
            return false;

        u16 observed = 0;

        if (!read_word(device.bdf, command_status_offset, observed) ||
            (observed & command_memory) == 0)
            return false;

        device.command        = observed;
        device.memory_enabled = true;

        return true;
    }

    bool pci_enable_bus_master(pci_device& device) {
        u16 command = 0;

        if (!read_word(device.bdf, command_status_offset, command))
            return false;

        command = static_cast<u16>(command | command_bus_master);

        if (!write_word_raw(device.bdf, command_status_offset, command, false))
            return false;

        u16 observed = 0;

        if (!read_word(device.bdf, command_status_offset, observed) ||
            (observed & command_bus_master) == 0)
            return false;

        device.command            = observed;
        device.bus_master_enabled = true;

        return true;
    }

    bool pci_disable_bus_master(pci_device& device) {
        u16 command = 0;

        if (!read_word(device.bdf, command_status_offset, command))
            return false;

        command = static_cast<u16>(command & ~command_bus_master);

        if (!write_word_raw(device.bdf, command_status_offset, command, false))
            return false;

        u16 observed = 0;

        if (!read_word(device.bdf, command_status_offset, observed) ||
            (observed & command_bus_master) != 0)
            return false;

        device.command            = observed;
        device.bus_master_enabled = false;

        return true;
    }

    bool pci_refresh_capabilities(pci_device& device) {
        pci_interrupt_info ignored{};

        return describe_caps(device, ignored);
    }

    pci_interrupt_capability pci_interrupt_capability_of(const pci_device& device) {
        if (!device.interrupt.present)
            return pci_interrupt_capability::none;

        return device.interrupt.msix ? pci_interrupt_capability::msix
                                     : pci_interrupt_capability::msi;
    }

    pci_interrupt_blocker pci_interrupt_status(const pci_device& device) {
        return device.interrupt_blocker;
    }

    bool pci_set_bar_validator(pci_bar_validate_fn validate) {
        astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

        bar_validate = validate;

        return true;
    }

    bool pci_set_mmio_mapper(pci_mmio_map_fn map, pci_mmio_unmap_fn unmap) {
        if (map == nullptr || unmap == nullptr)
            return false;

        astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

        pci_registry& registry = *di::current().resolve<pci_registry>();

        for (u32 i = 0; i < registry.count(); ++i) {
            const pci_device* device = registry.at(i);

            for (u8 bar = 0; device != nullptr && bar < device->bar_count &&
                             bar < resource_limits::abi::pci_bar_count;
                 ++bar) {
                if (device->bars[bar].mapped_valid)
                    return false;
            }
        }

        mmio_map   = map;
        mmio_unmap = unmap;

        return true;
    }

    bool pci_set_dma_mapper(pci_dma_map_fn map, pci_dma_unmap_fn unmap) {
        if (map == nullptr || unmap == nullptr)
            return false;

        astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

        dma_map   = map;
        dma_unmap = unmap;

        return true;
    }

    bool pci_dma_map(u64 physical, u64 size, u64& bus_address) {
        bus_address = physical;

        if (size == 0)
            return false;

        pci_dma_map_fn map = nullptr;

        {
            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            map = dma_map;
        }

        // No IOMMU: the device addresses memory directly.
        if (map == nullptr)
            return true;

        return map(physical, size, bus_address);
    }

    void pci_dma_unmap(u64 bus_address, u64 size) {
        pci_dma_unmap_fn unmap = nullptr;

        {
            astia::arch::interrupt_spinlock_guard guard(pci_state_lock);

            unmap = dma_unmap;
        }

        if (unmap != nullptr)
            unmap(bus_address, size);
    }

    bool pci_map_bar(pci_device& device, u8 index) {
        const pci_mmio_map_fn   map   = mmio_mapper();
        const pci_mmio_unmap_fn unmap = mmio_unmapper();

        if (index >= device.bar_count || index >= resource_limits::abi::pci_bar_count ||
            device.bars[index].io || !device.bars[index].present ||
            device.bars[index].probe_failed || device.bars[index].mapped_valid ||
            map == nullptr)
            return false;

        if (!reserve_resource(device, index))
            return false;

        arch::pci_mmio_mapping mapping{};

        if (!map(device.bars[index].address, device.bars[index].size,
                 device.bars[index].prefetchable, mapping)) {
            release_resource(device.bdf, index);

            return false;
        }

        // A mapped BAR is useless while memory decoding is off, but decode is
        // only enabled once the mapping is owned: a failure here rolls the
        // mapping back instead of leaving decode on with no BAR behind it.
        if (!pci_enable_memory(device)) {
            if (unmap != nullptr)
                unmap(mapping.virtual_address, mapping.size);

            release_resource(device.bdf, index);

            return false;
        }

        device.bars[index].mapped       = mapping.virtual_address;
        device.bars[index].mapped_valid = true;

        return true;
    }

    bool pci_unmap_bar(pci_device& device, u8 index) {
        const pci_mmio_unmap_fn unmap = mmio_unmapper();

        if (index >= device.bar_count || index >= resource_limits::abi::pci_bar_count ||
            !device.bars[index].mapped_valid || unmap == nullptr)
            return false;

        unmap(device.bars[index].mapped, device.bars[index].size);
        release_resource(device.bdf, index);

        device.bars[index].mapped       = 0;
        device.bars[index].mapped_valid = false;

        return true;
    }

    /// Late-phase step: enumerate the bus and bind drivers.  It runs after the
    /// scheduler and interrupts are up because a driver probe may wait on a
    /// completion.
    core::task<void> step_pci(init::context&) {
        auto enumerated = co_await pci_enumerate();
        if (!enumerated) {
            logs::error("PCI enumeration failed");

            co_return error_t::eio;
        }

        logs::info("enumerated %u function(s)", enumerated.value);

        co_return error_t::enone;
    }

    ASTIA_INIT_STEP(late, pci, astia::hw::step_pci)
} // namespace astia::hw
