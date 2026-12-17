#include "rx.hpp"

#include "registers.hpp"

namespace astia::intel8265 {
    namespace {
        void write_le32(span<u8> data, usz offset, u32 value) {
            data[offset]     = static_cast<u8>(value);
            data[offset + 1] = static_cast<u8>(value >> 8);
            data[offset + 2] = static_cast<u8>(value >> 16);
            data[offset + 3] = static_cast<u8>(value >> 24);
        }

        u32 read_le32(const u8* data) {
            return static_cast<u32>(data[0]) | (static_cast<u32>(data[1]) << 8) |
                   (static_cast<u32>(data[2]) << 16) | (static_cast<u32>(data[3]) << 24);
        }

        u16 read_le16(const u8* data) {
            return static_cast<u16>(data[0]) | (static_cast<u16>(data[1]) << 8);
        }

        // RBD entries carry the buffer address shifted right by 8.
        u32 rbd_pointer(u64 address) {
            return static_cast<u32>(address >> 8);
        }

        constexpr usz queue_size_log = 8;
    } // namespace

    bool rx_queue::init() {
        if (!allocate())
            return false;

        fill_rbds();

        if (!program_hardware())
            return false;

        _read     = 0;
        _read_seq = 0;

        // One RBD stays reserved so empty and full rings differ, exactly
        // like iwl_rxq_space() in iwlwifi: 255 buffers are available and the
        // device sees the write pointer rounded down to a multiple of 8.
        _write = rx_queue_size - 1;

        return publish_write_pointer();
    }

    bool rx_queue::publish_write_pointer() {
        if (!_link.grab_nic_access())
            return false;

        _link.write(fh_rscsr_chnl0_wptr, _write & ~u32{7});
        _link.release_nic_access();

        return true;
    }

    bool rx_queue::next(rx_packet& packet) {
        const u32 closed = read_le16(_status_host.data()) & 0xfff;
        if (closed == _read)
            return false;

        const u8* buffer = _buffers_host.data() + _read * rx_buffer_bytes;

        const u32 length = read_le32(buffer) & fh_frame_size_mask;

        // The length field counts the command header and payload, not itself
        // (iwlwifi: iwl_rx_packet_payload_len() = len - sizeof(hdr)).
        if (length < 4 || length + 4 > rx_buffer_bytes)
            return false;

        packet.cmd            = buffer[4];
        packet.group          = buffer[5];
        packet.length         = static_cast<u16>(length);
        packet.payload        = buffer + 8;
        packet.payload_length = length - 4;

        return true;
    }

    u32 rx_queue::closed_index() const {
        return read_le16(_status_host.data()) & 0xfff;
    }

    u32 rx_queue::buffer_word(usz index) const {
        return read_le32(_buffers_host.data() + index * rx_buffer_bytes);
    }

    void rx_queue::release() {
        advance();
    }

    void rx_queue::advance() {
        _read     = (_read + 1) % rx_queue_size;
        _read_seq = (_read_seq + 1) & 0xfff;
        _write    = (_write + 1) % rx_queue_size;

        _link.write(fh_rscsr_chnl0_wptr, _write & ~u32{7});
    }

    bool rx_queue::next_frame(span<u8> out, rx_packet& packet) {
        // The firmware's closed counter is 12 bits and monotonic; compare it
        // with our own sequence counter so a wrapped ring cannot look like a
        // huge backlog.
        const u32 closed    = read_le16(_status_host.data()) & 0xfff;
        const u32 available = (closed - _read_seq) & 0xfff;

        const auto record = [this, closed](rx_event_kind kind, u32 length, u16 needed) {
            if (_event_count != 0) {
                const rx_event& last = _events[_event_count - 1];

                if (last.kind == kind && last.read == _read_seq &&
                    last.closed == closed && last.length == length)
                    return;
            }

            if (_event_count == event_max)
                return;

            rx_event& event = _events[_event_count++];

            event.read   = _read_seq;
            event.closed = closed;
            event.length = length;
            event.needed = needed;
            event.kind   = kind;
        };

        if (available == 0) {
            record(rx_event_kind::empty, 0, 0);

            return false;
        }

        const u8* first = _buffers_host.data() + _read * rx_buffer_bytes;

        const u32 length      = read_le32(first) & fh_frame_size_mask;
        const u32 frame_bytes = length + sizeof(u32);

        if (length < sizeof(u32) || frame_bytes > out.size()) {
            record(rx_event_kind::invalid, length, 0);

            return false;
        }

        // Do not start consuming RBs the firmware has not closed yet: a frame
        // arrives asynchronously across its buffers.  The length field counts
        // the command header and payload, but not itself.
        const usz needed = (frame_bytes + rx_buffer_bytes - 1) / rx_buffer_bytes;

        if (available < needed) {
            record(rx_event_kind::waiting, length, static_cast<u16>(needed));

            return false;
        }

        record(rx_event_kind::consumed, length, static_cast<u16>(needed));

        usz copied = 0;

        while (copied < frame_bytes) {
            const u8* buffer = _buffers_host.data() + _read * rx_buffer_bytes;

            const usz remaining = frame_bytes - copied;
            const usz chunk = remaining < rx_buffer_bytes ? remaining : rx_buffer_bytes;

            for (usz index = 0; index < chunk; ++index) {
                out[copied + index] = buffer[index];
            }

            copied += chunk;

            advance();
        }

        packet.cmd            = out[4];
        packet.group          = out[5];
        packet.length         = static_cast<u16>(length);
        packet.payload        = out.data() + 8;
        packet.payload_length = length - sizeof(u32);

        return true;
    }

    bool rx_queue::allocate() {
        if (!_dma.region(region_rbd, rx_queue_size * sizeof(u32), _rbd_host,
                         _rbd_device) ||
            !_dma.region(region_status, status_bytes, _status_host, _status_device) ||
            !_dma.region(region_buffers, rx_queue_size * rx_buffer_bytes, _buffers_host,
                         _buffers_device))
            return false;

        return true;
    }

    void rx_queue::fill_rbds() {
        for (usz index = 0; index < rx_queue_size; ++index) {
            write_le32(_rbd_host, index * sizeof(u32),
                       rbd_pointer(_buffers_device + index * rx_buffer_bytes));
        }

        for (usz index = 0; index < status_bytes; ++index) {
            _status_host[index] = 0;
        }
    }

    bool rx_queue::program_hardware() {
        if (!_link.grab_nic_access())
            return false;

        // Stop RX DMA and reset the pointers before programming the ring.
        _link.write(fh_mem_rcsr_chnl0_config, 0);
        _link.write(fh_mem_rcsr_chnl0_rbdcb_wptr, 0);
        _link.write(fh_mem_rcsr_chnl0_flush_rb, 0);
        _link.write(fh_rscsr_chnl0_rdptr, 0);
        _link.write(fh_rscsr_chnl0_wptr, 0);

        _link.write(fh_rscsr_chnl0_rbdcb_base, rbd_pointer(_rbd_device));
        _link.write(fh_rscsr_chnl0_stts_wptr, static_cast<u32>(_status_device >> 4));

        _link.write(fh_mem_rcsr_chnl0_config,
                    fh_rcsr_rx_config_chnl_enable | fh_rcsr_chnl0_rx_ignore_rxf_empty |
                        fh_rcsr_chnl0_rx_irq_dest_host | fh_rcsr_rx_config_rb_size_4k |
                        (rx_rb_timeout << fh_rcsr_rx_config_irq_rbth_pos) |
                        (queue_size_log << fh_rcsr_rx_config_rbdcb_size_pos));

        _link.release_nic_access();

        return true;
    }
} // namespace astia::intel8265
