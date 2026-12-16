#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

#include "firmware.hpp"
#include "transport.hpp"

namespace astia::intel8265 {
    /// Device-visible memory used to hand one firmware chunk to the FH DMA.
    class dma_allocator {
        public:
        virtual ~dma_allocator() = default;

        /// Allocate `bytes`; on success `host` is the CPU view and `device`
        /// the address the device sees.  One allocation is live at a time.
        virtual bool allocate(usz bytes, span<u8>& host, u64& device) = 0;
        virtual void release()                                        = 0;
    };

    /// Uploads a parsed uCode image through the FH service channel,
    /// following iwlwifi's iwl_pcie_load_given_ucode_8000.  The 8265 is not
    /// gen2, so the per-CPU status lives in FH_UCODE_LOAD_STATUS.
    class firmware_loader {
        public:
        firmware_loader(transport& link, dma_allocator& dma) : _link(link), _dma(dma) {}

        /// Upload one image.  Holds MAC access for the whole transfer.
        bool load(const firmware_image& image);

        private:
        bool load_section(u32 destination, span<const u8> data);
        bool load_cpu(const firmware_image& image, u32 cpu, usz& first);

        transport&     _link;
        dma_allocator& _dma;
    };
} // namespace astia::intel8265
