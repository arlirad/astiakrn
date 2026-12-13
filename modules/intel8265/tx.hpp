#pragma once

#include <astia/common.hpp>

#include "dma_regions.hpp"
#include "transport.hpp"

namespace astia::intel8265 {
    /// The command queue (iwlwifi's DQA queue 0 on FIFO 7): a TFD ring in
    /// DRAM plus the scheduler context the uCode needs to see it.
    class tx_queue {
        public:
        static constexpr usz region_tfd = 3;
        static constexpr usz region_bc  = 4;

        static constexpr u32 queue_id       = 0;
        static constexpr u32 fifo           = 7;
        static constexpr usz slots          = 32;
        static constexpr usz tfd_bytes      = 168;
        static constexpr usz bc_entry_bytes = 4;
        static constexpr usz queue_count    = 31;
        static constexpr usz bc_entries     = 256 + 64;

        tx_queue(transport& link, dma_regions& dma) : _link(link), _dma(dma) {}

        /// Allocate the ring and byte-count table, then program CBBC and the
        /// scheduler context for the command queue.
        bool init();

        private:
        transport&   _link;
        dma_regions& _dma;
    };
} // namespace astia::intel8265
