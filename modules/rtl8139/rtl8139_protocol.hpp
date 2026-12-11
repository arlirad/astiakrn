#pragma once

#include <astia/common.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/regs.hpp>
#include <astia/net.hpp>

#include <stdint.h>

namespace astia::rtl8139 {
    constexpr u16 pci_vendor_id             = 0x10ec;
    constexpr u16 pci_device_id             = 0x8139;
    constexpr u8  pci_class_network         = 0x02;
    constexpr u8  pci_subclass_ethernet     = 0x00;
    constexpr u8  pci_programming_interface = 0x00;

    constexpr u32 rx_ring_size       = 8_kib;
    constexpr u32 rx_ring_allocation = rx_ring_size + 16u;
    constexpr u32 rx_ring_pages =
        (rx_ring_allocation + astia::mm::page_size - 1u) / astia::mm::page_size;
    constexpr u32      rx_header_size        = 4;
    constexpr u32      rx_crc_size           = 4;
    constexpr u32      rx_max_frame_with_crc = 4096;
    constexpr unsigned rx_drain_limit        = 32;
    constexpr u32      tx_descriptor_count   = 4;
    constexpr u32      tx_max_frame          = 1792;

    constexpr u8 command_reset              = 1u << 4;
    constexpr u8 command_receiver_enable    = 1u << 3;
    constexpr u8 command_transmitter_enable = 1u << 2;
    constexpr u8 command_buffer_empty       = 1u << 0;

    constexpr u16 interrupt_rx_ok         = 1u << 0;
    constexpr u16 interrupt_rx_error      = 1u << 1;
    constexpr u16 interrupt_tx_ok         = 1u << 2;
    constexpr u16 interrupt_tx_error      = 1u << 3;
    constexpr u16 interrupt_rx_overflow   = 1u << 4;
    constexpr u16 interrupt_link_change   = 1u << 5;
    constexpr u16 interrupt_fifo_overflow = 1u << 6;
    constexpr u16 interrupt_rx_tx =
        interrupt_rx_ok | interrupt_rx_error | interrupt_tx_ok | interrupt_tx_error |
        interrupt_rx_overflow | interrupt_link_change | interrupt_fifo_overflow;

    constexpr u16 rx_status_ok              = 1u << 0;
    constexpr u16 rx_status_frame_alignment = 1u << 1;
    constexpr u16 rx_status_crc             = 1u << 2;
    constexpr u16 rx_status_long            = 1u << 3;
    constexpr u16 rx_status_runt            = 1u << 4;

    constexpr u32 tx_status_ok       = 1u << 15;
    constexpr u32 tx_status_underrun = 1u << 14;
    constexpr u32 tx_status_own      = 1u << 13;
    constexpr u32 tx_status_abort    = 1u << 30;

    /// Named, zero-storage view of the register block: every register is an
    /// empty constexpr descriptor resolved by regs::operator[].
    class rtl8139_regs : public astia::hw::regs {
        public:
        using astia::hw::regs::regs;

        static constexpr astia::hw::reg_desc<0x00, u8>  id0{};
        static constexpr astia::hw::reg_desc<0x08, u32> multicast0{};
        static constexpr astia::hw::reg_desc<0x10, u32> tx_status0{};
        static constexpr astia::hw::reg_desc<0x20, u32> tx_address0{};
        static constexpr astia::hw::reg_desc<0x30, u32> rx_buffer_start{};
        static constexpr astia::hw::reg_desc<0x37, u8>  command{};
        static constexpr astia::hw::reg_desc<0x38, u16> current_address{};
        static constexpr astia::hw::reg_desc<0x3a, u16> current_buffer{};
        static constexpr astia::hw::reg_desc<0x3c, u16> interrupt_mask{};
        static constexpr astia::hw::reg_desc<0x3e, u16> interrupt_status{};
        static constexpr astia::hw::reg_desc<0x40, u32> tx_config{};
        static constexpr astia::hw::reg_desc<0x44, u32> rx_config{};
        static constexpr astia::hw::reg_desc<0xe0, u16> c_plus_command{};
    };

    static_assert(sizeof(rtl8139_regs) == sizeof(void*),
                  "the named register map adds no storage");

    /// Bounds-checked runtime-offset view used by the controller.  It is the
    /// named map plus the BAR size, so both spellings reach the same MMIO.
    class register_file final : public rtl8139_regs {
        u64 _size = 0;

        bool contains(usz offset, usz width) const {
            return base() != nullptr && offset <= _size && width <= _size - offset;
        }

        public:
        register_file() = default;

        register_file(volatile u8* base, u64 size) : rtl8139_regs(base), _size(size) {}

        bool valid() const {
            return base() != nullptr && _size >= 0x100;
        }

        template <typename T>
        T read(usz offset) const {
            if (!contains(offset, sizeof(T)))
                return static_cast<T>(~T{});

            return at<T>(offset);
        }

        template <typename T>
        void write(usz offset, T value) const {
            if (contains(offset, sizeof(T)))
                at<T>(offset) = value;
        }

        template <auto Offset, typename T>
        T read(astia::hw::reg_desc<Offset, T>) const {
            return read<T>(static_cast<usz>(Offset));
        }

        template <auto Offset, typename T, typename V>
        void write(astia::hw::reg_desc<Offset, T>, V value) const {
            write<T>(static_cast<usz>(Offset), static_cast<T>(value));
        }
    };

    inline bool pci_match(const astia::hw::pci_device* device) {
        return device != nullptr && device->vendor_id == pci_vendor_id &&
               device->device_id == pci_device_id &&
               device->class_code == pci_class_network &&
               device->subclass == pci_subclass_ethernet &&
               device->programming_interface == pci_programming_interface &&
               device->bar_count != 0;
    }

    struct packet_segment {
        const u8* data   = nullptr;
        u16       length = 0;
    };

    struct packet_view {
        packet_segment first{};
        packet_segment second{};
        u16            length      = 0;
        u16            wire_length = 0;
        u16            ring_offset = 0;
        u16            next_offset = 0;
        u16            status      = 0;

        constexpr unsigned segment_count() const {
            return second.length == 0 ? 1u : 2u;
        }
    };

    enum class rx_inspect_result : u8 { empty, ready, malformed };

    struct rx_packet {
        packet_view view{};
    };

    inline u16 ring_offset(u32 value) {
        return static_cast<u16>(value & (rx_ring_size - 1u));
    }

    inline u16 capr_for_cursor(u16 cursor) {
        return ring_offset(static_cast<u32>(cursor) + rx_ring_size - 16u);
    }

    inline u8 ring_byte(const u8* ring, u16 offset) {
        return ring[ring_offset(offset)];
    }

    inline u16 rx_header_status(const u8* ring, u16 cursor) {
        return static_cast<u16>(ring_byte(ring, cursor)) |
               static_cast<u16>(ring_byte(ring, cursor + 1) << 8);
    }

    inline u16 rx_header_length(const u8* ring, u16 cursor) {
        return static_cast<u16>(ring_byte(ring, cursor + 2)) |
               static_cast<u16>(ring_byte(ring, cursor + 3) << 8);
    }

    inline bool rx_length_usable(u16 wire_length) {
        return wire_length >= rx_crc_size && wire_length <= rx_max_frame_with_crc;
    }

    inline u16 rx_next_offset(u16 cursor, u16 wire_length) {
        return ring_offset(
            (static_cast<u32>(cursor) + rx_header_size + wire_length + 3u) & ~3u);
    }

    inline rx_inspect_result inspect_rx_packet(const u8* ring, u16 cursor,
                                               rx_packet& result) {
        result = {};

        if (ring == nullptr)
            return rx_inspect_result::malformed;

        const u16 status      = rx_header_status(ring, cursor);
        const u16 wire_length = rx_header_length(ring, cursor);

        if (status == 0 && wire_length == 0)
            return rx_inspect_result::empty;

        if ((status & rx_status_ok) == 0 || (status & rx_status_frame_alignment) != 0 ||
            !rx_length_usable(wire_length))
            return rx_inspect_result::malformed;

        const u16 payload_offset = ring_offset(static_cast<u32>(cursor) + rx_header_size);
        const u16 payload_length = static_cast<u16>(wire_length - rx_crc_size);
        const u16 first_length =
            static_cast<u16>(payload_length < rx_ring_size - payload_offset
                                 ? payload_length
                                 : rx_ring_size - payload_offset);

        result.view.first       = {ring + payload_offset, first_length};
        result.view.second      = {ring, static_cast<u16>(payload_length - first_length)};
        result.view.length      = payload_length;
        result.view.wire_length = wire_length;
        result.view.ring_offset = cursor;
        result.view.next_offset = rx_next_offset(cursor, wire_length);
        result.view.status      = status;

        return rx_inspect_result::ready;
    }

    enum class rx_recovery_result : u8 { stalled, skipped, reset };

    struct rx_recovery {
        u16                next_offset = 0;
        rx_recovery_result result      = rx_recovery_result::stalled;
    };

    /// Chooses the cursor for the entry at `cursor` after it was classified as
    /// malformed.  A usable wire length gives the exact next packet boundary;
    /// an unusable one resynchronizes to the device's write pointer, and the
    /// hardware-cursor-equals-cursor case falls back to skipping the header so
    /// the scan always makes progress.
    inline rx_recovery recover_rx_packet(const u8* ring, u16 cursor,
                                         u16 hardware_cursor) {
        if (ring != nullptr) {
            const u16 wire_length = rx_header_length(ring, cursor);

            if (rx_length_usable(wire_length))
                return {rx_next_offset(cursor, wire_length), rx_recovery_result::skipped};
        }

        const u16 normalized = ring_offset(hardware_cursor);
        if (normalized != cursor)
            return {normalized, rx_recovery_result::reset};

        return {ring_offset(static_cast<u32>(cursor) + rx_header_size),
                rx_recovery_result::reset};
    }

    class rx_ring final {
        u8* _data   = nullptr;
        u16 _cursor = 0;

        public:
        void initialize(u8* data = nullptr) {
            _data   = data;
            _cursor = 0;
        }

        void reset(u8* data, u16 cursor = 0) {
            _data   = data;
            _cursor = ring_offset(cursor);
        }

        u16 cursor() const {
            return _cursor;
        }

        bool pending(u16 hardware_cursor) const {
            return _data != nullptr && _cursor != ring_offset(hardware_cursor);
        }

        rx_inspect_result acquire(rx_packet& packet) const {
            return inspect_rx_packet(_data, _cursor, packet);
        }

        bool recycle(const rx_packet& packet) {
            if (_data == nullptr || packet.view.ring_offset != _cursor ||
                packet.view.next_offset == _cursor)
                return false;

            _cursor = packet.view.next_offset;

            return true;
        }

        rx_recovery_result recover_malformed(u16 hardware_cursor) {
            if (_data == nullptr)
                return rx_recovery_result::stalled;

            const rx_recovery recovery =
                recover_rx_packet(_data, _cursor, hardware_cursor);

            _cursor = recovery.next_offset;

            return recovery.result;
        }
    };

    /// Bounded receive drain shared by the IRQ and polling paths.  Every
    /// malformed entry moves the cursor before the next iteration, so the
    /// limit is the only bound needed to keep a corrupted ring from spinning.
    /// `progress` runs after every consumed entry with the new cursor and
    /// whether the entry was dropped, letting the driver publish CAPR.
    template <typename Deliver, typename Progress>
    unsigned drain_rx(rx_ring& ring, u16 hardware_cursor, unsigned limit,
                      Deliver&& deliver, Progress&& progress) {
        unsigned serviced = 0;

        rx_packet packet{};

        while (serviced < limit && ring.pending(hardware_cursor)) {
            const rx_inspect_result result = ring.acquire(packet);

            if (result == rx_inspect_result::empty)
                break;

            if (result == rx_inspect_result::malformed) {
                if (ring.recover_malformed(hardware_cursor) ==
                    rx_recovery_result::stalled)
                    break;

                progress(ring.cursor(), true);
            }
            else {
                deliver(packet);

                if (!ring.recycle(packet))
                    break;

                progress(ring.cursor(), false);
            }

            ++serviced;
        }

        return serviced;
    }

    using tx_request = astia::net::tx_request;

    struct tx_completion {
        tx_request request{};
        int        status = 0;
    };

    enum class tx_slot_state : u8 { free, device, completion };

    class tx_ring final {
        struct slot {
            tx_request    request{};
            tx_slot_state state = tx_slot_state::free;
        };

        slot _slots[tx_descriptor_count]{};

        public:
        void initialize() {
            for (slot& value : _slots) {
                value = {};
            }
        }

        int available() const {
            for (u32 index = 0; index < tx_descriptor_count; ++index) {
                if (_slots[index].state == tx_slot_state::free)
                    return static_cast<int>(index);
            }

            return -1;
        }

        bool claim(u32 index, const tx_request& request) {
            if (index >= tx_descriptor_count ||
                _slots[index].state != tx_slot_state::free)
                return false;

            _slots[index].request = request;
            _slots[index].state   = tx_slot_state::device;

            return true;
        }

        const tx_request* request(u32 index) const {
            return index < tx_descriptor_count &&
                           _slots[index].state != tx_slot_state::free
                       ? &_slots[index].request
                       : nullptr;
        }

        tx_slot_state state(u32 index) const {
            return index < tx_descriptor_count ? _slots[index].state
                                               : tx_slot_state::free;
        }

        bool complete(u32 index, tx_request& result) {
            if (index >= tx_descriptor_count ||
                _slots[index].state != tx_slot_state::device)
                return false;

            result              = _slots[index].request;
            _slots[index].state = tx_slot_state::completion;

            return true;
        }

        bool restore(u32 index) {
            if (index >= tx_descriptor_count ||
                _slots[index].state != tx_slot_state::completion)
                return false;

            _slots[index].state = tx_slot_state::device;

            return true;
        }

        bool release(u32 index) {
            if (index >= tx_descriptor_count ||
                _slots[index].state == tx_slot_state::free)
                return false;

            _slots[index] = {};

            return true;
        }
    };

    template <typename T, u32 Capacity>
    using bounded_mpsc_queue = astia::core::bounded_mpsc_queue<T, Capacity>;

    template <typename T, u32 Capacity>
    using bounded_spsc_queue = astia::core::bounded_spsc_queue<T, Capacity>;

    enum class device_state : u8 {
        detached,
        probed_no_irq,
        running,
        stopping,
        reset,
    };
} // namespace astia::rtl8139
