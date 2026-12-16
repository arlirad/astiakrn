#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

#include "dma_regions.hpp"
#include "transport.hpp"

namespace astia::intel8265 {
    /// The command queue (iwlwifi's DQA queue 0 on FIFO 7): a TFD ring in
    /// DRAM plus the scheduler context the uCode needs to see it.
    class tx_queue {
        public:
        static constexpr usz region_tfd = 3;
        static constexpr usz region_bc  = 4;
        static constexpr usz region_cmd = 5;

        static constexpr u32 queue_id       = 0;
        static constexpr u32 fifo           = 7;
        static constexpr usz slots          = 256;
        static constexpr usz tfd_bytes      = 128;
        static constexpr usz bc_entry_bytes = 4;
        static constexpr usz queue_count    = 31;
        static constexpr usz bc_entries     = 256 + 64;

        tx_queue(transport& link, dma_regions& dma) : _link(link), _dma(dma) {}

        /// Allocate the ring and byte-count table and program CBBC.
        bool init();

        /// Program the scheduler after the uCode is alive (iwl_pcie_tx_start).
        /// `scd_base` comes from the ALIVE notification.
        bool start(u32 scd_base);

        u32 scd_base() const {
            return _scd_base;
        }

        u32 scd_base_before() const {
            return _scd_base_before;
        }

        /// Place one host command at the next TFD and kick the scheduler.
        /// `payload` follows the 4-byte command header in the buffer.
        bool send(u8 cmd, u8 group, span<const u8> payload);

        /// Release the TFD the firmware has finished with.
        void reclaim();

        private:
        transport&   _link;
        dma_regions& _dma;
        u32          _write_ptr       = 0;
        u32          _read_ptr        = 0;
        u32          _scd_base        = 0;
        u32          _scd_base_before = 0;
        span<u8>     _tfd_host;
        span<u8>     _bc_host;
        u64          _bc_device = 0;
        span<u8>     _cmd_host;
        u64          _cmd_device = 0;
    };
} // namespace astia::intel8265
