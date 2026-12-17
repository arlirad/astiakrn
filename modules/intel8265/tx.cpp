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

    namespace {
        constexpr usz cmd_slot_bytes   = 256;
        constexpr usz cmd_buffer_bytes = tx_queue::slots * cmd_slot_bytes;
        constexpr u32 dma_hi_mask      = 0xf;
    } // namespace

    bool tx_queue::send(u8 cmd, u8 group, span<const u8> payload) {
        // Commands outside the legacy group use the wide header
        // (struct iwl_cmd_header_wide): cmd, group, sequence, payload length,
        // version, reserved.
        const bool wide        = group != 0;
        const usz  header_size = wide ? 8 : 4;

        if (_cmd_host.empty() || payload.size() + header_size > cmd_slot_bytes)
            return false;

        u8* header = _cmd_host.data() + _write_ptr * cmd_slot_bytes;

        header[0] = cmd;
        header[1] = group;

        const u16 sequence =
            static_cast<u16>((queue_id & 0x1f) << 8 | (_write_ptr & 0xff));

        header[2] = static_cast<u8>(sequence);
        header[3] = static_cast<u8>(sequence >> 8);

        if (wide) {
            const u16 payload_length = static_cast<u16>(payload.size());

            header[4] = static_cast<u8>(payload_length);
            header[5] = static_cast<u8>(payload_length >> 8);
            header[6] = 0;
            header[7] = 0;
        }

        for (usz index = 0; index < payload.size(); ++index) {
            _cmd_host[header_size + index] = payload[index];
        }

        u8* tfd = _tfd_host.data() + _write_ptr * tfd_bytes;

        for (usz index = 0; index < tfd_bytes; ++index) {
            tfd[index] = 0;
        }

        const usz length = payload.size() + header_size;

        // The scheduler reads the frame length from the byte-count table.
        // iwlwifi adds the CRC and delimiter and rounds up to a dword.
        const usz bc_index = queue_id * bc_entries + _write_ptr;
        const u16 bc_entry = static_cast<u16>((length + 8 + 3) & ~usz{3});

        _bc_host[bc_index * 4]     = static_cast<u8>(bc_entry);
        _bc_host[bc_index * 4 + 1] = static_cast<u8>(bc_entry >> 8);

        // The scheduler prefetches up to 64 TFDs; only the first 64 slots
        // have a duplicate entry (iwlwifi TFD_QUEUE_SIZE_BC_DUP).
        if (_write_ptr < 64) {
            const usz bc_dup = queue_id * bc_entries + 256 + _write_ptr;

            _bc_host[bc_dup * 4]     = static_cast<u8>(bc_entry);
            _bc_host[bc_dup * 4 + 1] = static_cast<u8>(bc_entry >> 8);
        }

        const u32 address = static_cast<u32>(_cmd_device + _write_ptr * cmd_slot_bytes);
        const u32 hi      = (static_cast<u32>(_cmd_device >> 32) & dma_hi_mask) |
                       (static_cast<u32>(length) << 4);

        tfd[3] = 1;
        tfd[4] = static_cast<u8>(address);
        tfd[5] = static_cast<u8>(address >> 8);
        tfd[6] = static_cast<u8>(address >> 16);
        tfd[7] = static_cast<u8>(address >> 24);
        tfd[8] = static_cast<u8>(hi);
        tfd[9] = static_cast<u8>(hi >> 8);

        _write_ptr = (_write_ptr + 1) & (slots - 1);

        _link.write(hbus_targ_wrptr, _write_ptr | (queue_id << 8));

        return true;
    }

    void tx_queue::reclaim() {
        // Free the TFD the firmware finished with, like iwl_txq_free_tfd().
        u8* tfd = _tfd_host.data() + _read_ptr * tfd_bytes;

        for (usz index = 0; index < tfd_bytes; ++index) {
            tfd[index] = 0;
        }

        // Drop the byte-count entries of the reclaimed TFD.  iwlwifi leaves
        // a one in them rather than zeroing them.
        const usz bc_index = queue_id * bc_entries + _read_ptr;

        _bc_host[bc_index * 4]     = 1;
        _bc_host[bc_index * 4 + 1] = 0;

        if (_read_ptr < 64) {
            const usz bc_dup = queue_id * bc_entries + 256 + _read_ptr;

            _bc_host[bc_dup * 4]     = 1;
            _bc_host[bc_dup * 4 + 1] = 0;
        }

        _read_ptr = (_read_ptr + 1) & (slots - 1);

        // The scheduler read pointer is hardware-owned; the driver only
        // tracks its own read index and clears the byte-count entries.
    }

    bool tx_queue::init() {
        span<u8> tfd_host;

        u64 tfd_device = 0;

        if (!_dma.region(region_tfd, slots * tfd_bytes, tfd_host, tfd_device))
            return false;

        span<u8> bc_host;

        if (!_dma.region(region_bc, queue_count * bc_entries * bc_entry_bytes, bc_host,
                         _bc_device))
            return false;

        clear(tfd_host);
        clear(bc_host);

        if (!_dma.region(region_cmd, cmd_buffer_bytes, _cmd_host, _cmd_device))
            return false;

        clear(_cmd_host);

        _tfd_host = tfd_host;
        _bc_host  = bc_host;

        if (!_link.grab_nic_access())
            return false;

        // Tell the FH where the command queue's TFD ring lives.
        _link.write(fh_mem_cbbc_queue(queue_id), static_cast<u32>(tfd_device >> 8));

        _scd_base_before = _link.read_prph(scd_sram_base_addr);

        _link.release_nic_access();

        return true;
    }

    bool tx_queue::start(u32 scd_base) {
        _write_ptr = 0;
        _read_ptr  = 0;

        if (!_link.grab_nic_access())
            return false;

        // The uCode reports the scheduler SRAM base in the ALIVE
        // notification; SCD_SRAM_BASE_ADDR itself reads back zero once the
        // firmware runs.
        _scd_base = scd_base != 0 ? scd_base : _scd_base_before;
        if (_scd_base == 0)
            _scd_base = _link.read_prph(scd_sram_base_addr);

        const u32 base = _scd_base;

        _link.write_prph(scd_dram_base_addr, static_cast<u32>(_bc_device >> 10));

        _link.write(hbus_targ_wrptr, 0);
        _link.write_prph(scd_queue_rdptr(queue_id), 0);

        // Deactivate the queue before reconfiguring it
        // (iwl_scd_txq_set_inactive), with the scheduler disabled as
        // iwl_trans_pcie_txq_enable does for the command queue.
        _link.write_prph(scd_en_ctrl, 0);
        _link.write_prph(scd_queue_status_bits(queue_id),
                         1u << scd_queue_stts_pos_act_en);

        const u32 context = (window_size & 0x7f) | ((frame_limit & 0x7f) << 16);
        const u32 credit  = 0;

        (void) _link.write_mem(base + scd_context_queue_offset(queue_id), &credit, 1);
        (void) _link.write_mem(base + scd_context_queue_offset(queue_id) + 4, &context,
                               1);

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
