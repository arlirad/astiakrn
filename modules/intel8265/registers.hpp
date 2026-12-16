#pragma once

#include <astia/common.hpp>

namespace astia::intel8265 {
    /*
     * BAR0 register offsets and bits used by the 8265 bring-up.
     * Values follow the Linux iwlwifi definitions (iwl-csr.h, iwl-prph.h).
     */

    // Control and status registers.
    inline constexpr u32 csr_hw_if_config      = 0x000;
    inline constexpr u32 csr_reset             = 0x020;
    inline constexpr u32 csr_gp_cntrl          = 0x024;
    inline constexpr u32 csr_hw_rev            = 0x028;
    inline constexpr u32 csr_gio               = 0x03c;
    inline constexpr u32 csr_mbox_set          = 0x088;
    inline constexpr u32 csr_gio_chicken_bits  = 0x100;
    inline constexpr u32 csr_dbg_hpet_mem      = 0x240;
    inline constexpr u32 csr_dbg_link_pwr_mgmt = 0x250;

    // Indirect (peripheral) access registers.
    inline constexpr u32 hbus_targ_prph_waddr = 0x444;
    inline constexpr u32 hbus_targ_prph_raddr = 0x448;
    inline constexpr u32 hbus_targ_prph_wdat  = 0x44c;
    inline constexpr u32 hbus_targ_prph_rdat  = 0x450;

    // CSR_GP_CNTRL bits.
    inline constexpr u32 gp_cntrl_mac_clock_ready = 0x00000001;
    inline constexpr u32 gp_cntrl_init_done       = 0x00000004;
    inline constexpr u32 gp_cntrl_mac_access_req  = 0x00000008;
    inline constexpr u32 gp_cntrl_going_to_sleep  = 0x00000010;

    // CSR_RESET bits.
    inline constexpr u32 reset_sw_reset        = 0x00000080;
    inline constexpr u32 reset_master_disabled = 0x00000100;
    inline constexpr u32 reset_stop_master     = 0x00000200;

    // CSR_HW_IF_CONFIG_REG bits.
    inline constexpr u32 hw_if_config_hap_wake = 0x00080000;
    inline constexpr u32 hw_if_config_pci_own  = 0x00400000;
    inline constexpr u32 hw_if_config_wake_me  = 0x08000000;

    // CSR_GIO_REG / CSR_GIO_CHICKEN_BITS.
    inline constexpr u32 gio_l0s_disabled          = 0x00000002;
    inline constexpr u32 gio_chicken_l1a_no_l0s_rx = 0x00800000;

    // CSR_DBG_HPET_MEM_REG / CSR_DBG_LINK_PWR_MGMT_REG.
    inline constexpr u32 dbg_hpet_mem_val       = 0xffff0000;
    inline constexpr u32 link_pwr_mgmt_disabled = 0x80000000;

    // CSR_MBOX_SET_REG.
    inline constexpr u32 mbox_set_os_alive = 0x00000020;

    // The 8000 family decodes 20 bits of peripheral address.
    inline constexpr u32 prph_address_mask = 0x000fffff;
    inline constexpr u32 prph_command      = 0x03000000;

    // Timeouts and poll interval, in microseconds.
    inline constexpr u32 poll_interval_us          = 10;
    inline constexpr u32 hw_ready_timeout_us       = 50;
    inline constexpr u32 nic_access_timeout_us     = 15000;
    inline constexpr u32 nic_ready_timeout_us      = 25000;
    inline constexpr u32 master_disable_timeout_us = 100;
    inline constexpr u32 fh_tx_timeout_us          = 500000;

    // Flow-handler (FH) DMA registers, BAR0 offsets (iwl-fh.h).
    inline constexpr u32 fh_mem_lower_bound   = 0x1000;
    inline constexpr u32 fh_tfdib_lower_bound = fh_mem_lower_bound + 0x900;
    inline constexpr u32 fh_srvc_lower_bound  = fh_mem_lower_bound + 0x9c8;
    inline constexpr u32 fh_tcsr_lower_bound  = fh_mem_lower_bound + 0xd00;
    inline constexpr u32 fh_srvc_chnl         = 9;
    inline constexpr u32 fh_ucode_load_status = 0x1af0;

    constexpr u32 fh_tfdib_ctrl0(u32 channel) {
        return fh_tfdib_lower_bound + 0x8 * channel;
    }

    constexpr u32 fh_tfdib_ctrl1(u32 channel) {
        return fh_tfdib_lower_bound + 0x8 * channel + 0x4;
    }

    constexpr u32 fh_srvc_chnl_sram_addr(u32 channel) {
        return fh_srvc_lower_bound + (channel - fh_srvc_chnl) * 4;
    }

    constexpr u32 fh_tcsr_chnl_tx_config(u32 channel) {
        return fh_tcsr_lower_bound + 0x20 * channel;
    }

    constexpr u32 fh_tcsr_chnl_tx_buf_sts(u32 channel) {
        return fh_tcsr_lower_bound + 0x20 * channel + 0x8;
    }

    inline constexpr u32 fh_tx_config_dma_pause        = 0x00000000;
    inline constexpr u32 fh_tx_config_dma_enable       = 0x80000000;
    inline constexpr u32 fh_tx_config_dma_credit_off   = 0x00000000;
    inline constexpr u32 fh_tx_config_cirq_host_endtfd = 0x00100000;
    inline constexpr u32 fh_tx_buf_sts_tfdb_valid      = 0x00000003;
    inline constexpr u32 fh_tx_buf_sts_pos_tb_num      = 20;
    inline constexpr u32 fh_tx_buf_sts_pos_tb_idx      = 12;
    inline constexpr u32 fh_tfdib_dram_addr_lsb_mask   = 0xffffffff;
    inline constexpr u32 fh_tfdib_reg1_addr_bitshift   = 28;
    inline constexpr usz fh_tb_max_length              = 0x00020000;

    // FH interrupt status (BAR0) and its uCode-load TX bits.
    inline constexpr u32 csr_fh_int_status = 0x010;
    inline constexpr u32 fh_int_tx_mask    = 0x00000003;

    // Interrupt status/mask, the uCode mailboxes and DRAM window.
    inline constexpr u32 csr_int               = 0x008;
    inline constexpr u32 csr_int_mask          = 0x00c;
    inline constexpr u32 csr_int_bit_alive     = 0x00000001;
    inline constexpr u32 csr_int_bit_fh_tx     = 0x08000000;
    inline constexpr u32 csr_ucode_drv_gp1     = 0x054;
    inline constexpr u32 csr_ucode_drv_gp1_clr = 0x05c;
    inline constexpr u32 csr_ucode_drv_gp2     = 0x060;
    inline constexpr u32 ucode_sw_bit_rfkill   = 0x00000002;
    inline constexpr u32 hbus_targ_mem_raddr   = 0x40c;
    inline constexpr u32 hbus_targ_mem_waddr   = 0x410;
    inline constexpr u32 hbus_targ_mem_wdat    = 0x418;
    inline constexpr u32 hbus_targ_mem_rdat    = 0x41c;
    inline constexpr u32 hbus_targ_wrptr       = 0x460;
    inline constexpr u32 alive_timeout_us      = 500000;

    // Peripheral registers touched while loading uCode.
    inline constexpr u32 prph_wfpm_gp2          = 0xa030b4;
    inline constexpr u32 prph_wfmp_mac_addr_0   = 0xa03080;
    inline constexpr u32 prph_wfmp_mac_addr_1   = 0xa03084;
    inline constexpr u32 prph_release_cpu_reset = 0x300c;
    inline constexpr u32 prph_apmg_clk_ctrl     = 0x3000;
    inline constexpr u32 prph_apmg_clk_en       = 0x3004;
    inline constexpr u32 prph_apmg_clk_dis      = 0x3008;
    inline constexpr u32 prph_apmg_pcidev_stt   = 0x3010;
    inline constexpr u32 prph_sb_cpu1_status    = 0xa01e30;
    inline constexpr u32 prph_sb_cpu2_status    = 0xa01e34;
    inline constexpr u32 prph_arc1_pd_status    = 0xa03044;
    inline constexpr u32 prph_lmac1_pd_status   = 0xa0338c;
    inline constexpr u32 prph_lmac2_pd_status   = 0xa033cc;
    inline constexpr u32 prph_secondary_state   = 0xa03404;
    inline constexpr u32 release_cpu_reset_bit  = 0x01000000;

    // Keep-warm buffer and the scheduler's global control register.
    inline constexpr u32 fh_kw_mem_addr     = fh_mem_lower_bound + 0x97c;
    inline constexpr u32 scd_gp_ctrl        = 0xa02da8;
    inline constexpr u32 scd_dram_base_addr = 0xa02c08;
    inline constexpr u32 scd_sram_base_addr = 0xa02c00;
    inline constexpr u32 scd_txfact         = 0xa02c10;
    inline constexpr u32 scd_active         = 0xa02c14;
    inline constexpr u32 scd_aggr_sel       = 0xa02e48;
    inline constexpr u32 scd_en_ctrl        = 0xa02e54;

    inline constexpr u32 scd_context_mem_lower_bound = 0x600;
    inline constexpr u32 scd_queue_stts_pos_txf      = 0;
    inline constexpr u32 scd_queue_stts_pos_active   = 3;
    inline constexpr u32 scd_queue_stts_pos_wsl      = 4;
    inline constexpr u32 scd_queue_stts_pos_act_en   = 19;
    inline constexpr u32 scd_queue_stts_mask         = 0x017f0000;

    constexpr u32 scd_context_queue_offset(u32 queue) {
        return scd_context_mem_lower_bound + queue * 8;
    }

    constexpr u32 scd_trans_tbl_offset_queue(u32 queue) {
        return (0x7e0 + queue * 2) & 0xfffc;
    }

    constexpr u32 scd_queue_rdptr(u32 channel) {
        return channel < 20 ? scd_sram_base_addr + 0x68 + channel * 4
                            : scd_sram_base_addr + 0x2b4 + (channel - 20) * 4;
    }

    constexpr u32 scd_queue_wrptr(u32 channel) {
        return channel < 20 ? scd_sram_base_addr + 0x18 + channel * 4
                            : scd_sram_base_addr + 0x284 + (channel - 20) * 4;
    }

    constexpr u32 scd_queue_status_bits(u32 channel) {
        return channel < 20 ? scd_sram_base_addr + 0x10c + channel * 4
                            : scd_sram_base_addr + 0x334 + (channel - 20) * 4;
    }

    constexpr u32 fh_mem_cbbc_queue(u32 channel) {
        return channel < 16   ? fh_mem_lower_bound + 0x9d0 + 4 * channel
               : channel < 20 ? fh_mem_lower_bound + 0xbf0 + 4 * (channel - 16)
                              : fh_mem_lower_bound + 0xb20 + 4 * (channel - 20);
    }

    inline constexpr u32 fh_tx_chicken_bits_reg       = fh_mem_lower_bound + 0xe98;
    inline constexpr u32 fh_tssr_tx_status_reg        = fh_mem_lower_bound + 0xeb0;
    inline constexpr u32 fh_tssr_tx_error_reg         = fh_mem_lower_bound + 0xeb8;
    inline constexpr u32 fh_tx_chicken_scd_auto_retry = 0x00000002;
    inline constexpr u32 fh_tx_credit_enable          = 0x00000008;
    inline constexpr u32 scd_gp_ctrl_auto_active      = 0x00040000;
    inline constexpr u32 scd_gp_ctrl_enable_31q       = 0x00000001;

    // RX DMA registers (iwl-fh.h), BAR0 offsets.
    inline constexpr u32 fh_mem_rssr_rx_status_reg = 0x1c44;
    inline constexpr u32 fh_frame_size_mask        = 0x00003fff;

    // Legacy host commands used during INIT.
    inline constexpr u8  hcmd_nvm_access    = 0x88;
    inline constexpr u8  hcmd_echo          = 0x03;
    inline constexpr u16 nvm_section_sw     = 1;
    inline constexpr u32 fh_mem_rscsr_chnl0 = fh_mem_lower_bound + 0xbc0;
    inline constexpr u32 fh_mem_rcsr_chnl0  = fh_mem_lower_bound + 0xc00;

    inline constexpr u32 fh_rscsr_chnl0_stts_wptr  = fh_mem_rscsr_chnl0;
    inline constexpr u32 fh_rscsr_chnl0_rbdcb_base = fh_mem_rscsr_chnl0 + 0x004;
    inline constexpr u32 fh_rscsr_chnl0_wptr       = fh_mem_rscsr_chnl0 + 0x008;
    inline constexpr u32 fh_rscsr_chnl0_rdptr      = fh_mem_rscsr_chnl0 + 0x00c;

    inline constexpr u32 fh_mem_rcsr_chnl0_config     = fh_mem_rcsr_chnl0;
    inline constexpr u32 fh_mem_rcsr_chnl0_rbdcb_wptr = fh_mem_rcsr_chnl0 + 0x8;
    inline constexpr u32 fh_mem_rcsr_chnl0_flush_rb   = fh_mem_rcsr_chnl0 + 0x10;

    inline constexpr u32 fh_rcsr_rx_config_chnl_enable     = 0x80000000;
    inline constexpr u32 fh_rcsr_chnl0_rx_ignore_rxf_empty = 0x00000004;
    inline constexpr u32 fh_rcsr_chnl0_rx_irq_dest_host    = 0x00001000;
    inline constexpr u32 fh_rcsr_rx_config_rb_size_4k      = 0x00000000;
    inline constexpr u32 fh_rcsr_rx_config_irq_rbth_pos    = 4;
    inline constexpr u32 fh_rcsr_rx_config_rbdcb_size_pos  = 20;
    inline constexpr u32 rx_rb_timeout                     = 0x11;

    // Section offsets that delimit CPU passes inside one image.
    inline constexpr u32 cpu1_cpu2_separator = 0xffffcccc;
    inline constexpr u32 paging_separator    = 0xaaaabbbb;
} // namespace astia::intel8265
