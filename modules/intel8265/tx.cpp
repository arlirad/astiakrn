#include "tx.hpp"

#include "registers.hpp"

namespace astia::intel8265 {
    namespace {
        constexpr u32 window_size = 64;
        constexpr u32 frame_limit = 64;

        void clear(span<u8> data) {
            for (usz index = 0; index < data.size(); ++index) {
                data[index] = 0;
            }
        }
    } // namespace

    bool tx_queue::init() {
        span<u8> tfd_host;

        u64 tfd_device = 0;

        if (!_dma.region(region_tfd, slots * tfd_bytes, tfd_host, tfd_device))
            return false;

        span<u8> bc_host;

        u64 bc_device = 0;

        if (!_dma.region(region_bc, queue_count * bc_entries * bc_entry_bytes, bc_host,
                         bc_device))
            return false;

        clear(tfd_host);
        clear(bc_host);

        if (!_link.grab_nic_access())
            return false;

        // Tell the FH where the command queue's TFD ring lives.
        _link.write(fh_mem_cbbc_queue(queue_id), static_cast<u32>(tfd_device >> 8));

        const u32 scd_base = _link.read_prph(scd_sram_base_addr);

        _link.write_prph(scd_dram_base_addr, static_cast<u32>(bc_device >> 10));

        // Reset the scheduler context, TX status and translation tables.
        const u32 zero = 0;

        for (u32 offset = scd_context_mem_lower_bound;
             offset < scd_trans_tbl_offset_queue(queue_count); offset += 4) {
            (void) _link.write_mem(scd_base + offset, &zero, 1);
        }

        // Stop the queue and its aggregation before configuring it.
        _link.write_prph(scd_en_ctrl, 0);
        _link.write_prph(scd_queue_status_bits(queue_id),
                         1u << scd_queue_stts_pos_act_en);
        _link.write_prph(scd_aggr_sel, _link.read_prph(scd_aggr_sel) & ~(1u << queue_id));

        _link.write(hbus_targ_wrptr, 0);
        _link.write_prph(scd_queue_rdptr(queue_id), 0);

        (void) _link.write_mem(scd_base + scd_context_queue_offset(queue_id), &zero, 1);

        const u32 context = (window_size & 0x7f) | ((frame_limit & 0x7f) << 16);

        (void) _link.write_mem(scd_base + scd_context_queue_offset(queue_id) + 4,
                               &context, 1);

        _link.write_prph(scd_queue_status_bits(queue_id),
                         (1u << scd_queue_stts_pos_active) |
                             (fifo << scd_queue_stts_pos_txf) |
                             (1u << scd_queue_stts_pos_wsl) | scd_queue_stts_mask);

        _link.write_prph(scd_en_ctrl, 1u << queue_id);

        // Activate the FIFOs the queues map to.
        _link.write_prph(scd_txfact, 0xff);

        // Enable the TX DMA channels the scheduler feeds.
        for (u32 channel = 0; channel < 8; ++channel) {
            _link.write(fh_tcsr_chnl_tx_config(channel),
                        fh_tx_config_dma_enable | fh_tx_credit_enable);
        }

        _link.write(fh_tx_chicken_bits_reg,
                    _link.read(fh_tx_chicken_bits_reg) | fh_tx_chicken_scd_auto_retry);

        _link.release_nic_access();

        return true;
    }
} // namespace astia::intel8265
