#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

#include "dma_regions.hpp"
#include "transport.hpp"

namespace astia::intel8265 {
    inline constexpr usz rx_queue_size   = 256;
    inline constexpr usz rx_buffer_bytes = 4096;

    /// One frame handed up by the RX ring.
    struct rx_packet {
        u8        cmd            = 0;
        u8        group          = 0;
        u16       length         = 0;
        const u8* payload        = nullptr;
        usz       payload_length = 0;
    };

    /// One recorded call of rx_queue::next_frame(), for bring-up logs.
    enum class rx_event_kind : u8 {
        empty,
        invalid,
        waiting,
        consumed,
    };

    struct rx_event {
        u32           read   = 0;
        u32           closed = 0;
        u32           length = 0;
        u16           needed = 0;
        rx_event_kind kind   = rx_event_kind::empty;
    };

    /// The 8000-family receive queue: one RBD ring, one status block and a
    /// pool of receive buffers, all in device-visible memory.  This mirrors
    /// iwl_pcie_rx_init() for devices without multi-queue RX.
    class rx_queue {
        public:
        static constexpr usz region_rbd     = 0;
        static constexpr usz region_status  = 1;
        static constexpr usz region_buffers = 2;

        static constexpr usz status_bytes = 16;

        rx_queue(transport& link, dma_regions& dma) : _link(link), _dma(dma) {}

        /// Allocate the regions, fill the RBD ring and start RX DMA.
        bool init();

        /// Describe the next received frame without consuming it.  False when
        /// the ring is empty.
        bool next(rx_packet& packet);

        /// Copy the next frame into `out`, following it across as many RBs as
        /// its length needs, and consume those RBs.  `packet.payload` points
        /// into `out`.
        bool next_frame(span<u8> out, rx_packet& packet);

        /// Return the buffer described by the last next() to the ring.
        void release();

        /// Diagnostics: the index the firmware last closed and one word of a
        /// receive buffer.
        u32 closed_index() const;

        static constexpr usz event_max = 32;

        const rx_event* events() const {
            return _events;
        }

        usz event_count() const {
            return _event_count;
        }

        void reset_events() {
            _event_count = 0;
        }

        u32 read_index() const {
            return _read;
        }

        u32 buffer_word(usz index) const;

        u64 rbd_address() const {
            return _rbd_device;
        }

        u64 status_address() const {
            return _status_device;
        }

        u64 buffers_address() const {
            return _buffers_device;
        }

        private:
        bool allocate();
        void advance();
        void fill_rbds();
        bool program_hardware();
        bool publish_write_pointer();

        transport&   _link;
        dma_regions& _dma;

        span<u8> _rbd_host;
        u64      _rbd_device = 0;
        span<u8> _status_host;
        u64      _status_device = 0;
        span<u8> _buffers_host;
        u64      _buffers_device = 0;
        u32      _read           = 0;
        u32      _read_seq       = 0;
        u32      _write          = 0;
        rx_event _events[event_max]{};
        usz      _event_count = 0;
    };
} // namespace astia::intel8265
