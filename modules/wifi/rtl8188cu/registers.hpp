#pragma once

#include <astia/common.hpp>

/// Register map and bit fields for the RTL8188CU/RTL8192CU USB family.
///
/// Values follow the vendor and Linux rtl8192cu sources (rtl8192ce/reg.h and
/// def.h); this file only carries what the driver touches.
namespace astia::rtl8188cu {
    // ---- system registers ----
    constexpr u32 reg_sys_iso_ctrl    = 0x0000;
    constexpr u32 reg_sys_func_en     = 0x0002;
    constexpr u32 reg_sys_clkr        = 0x0008;
    constexpr u32 reg_efuse_access    = 0x00cf;
    constexpr u32 reg_efuse_test      = 0x0034;
    constexpr u32 reg_rf_ctrl         = 0x001f;
    constexpr u32 reg_rf_hssi_para2   = 0x0824;
    constexpr u32 reg_rf_lssi         = 0x0840;
    constexpr u32 reg_rf_interface_oe = 0x0860;
    constexpr u32 reg_rf_interface_sw = 0x0870;
    constexpr u32 reg_ldohci12_ctrl   = 0x0022;
    constexpr u32 reg_afe_xtal_ctrl   = 0x0024;
    constexpr u32 reg_afe_pll_ctrl    = 0x0028;
    constexpr u32 reg_aps_fsmco       = 0x0004;
    constexpr u32 reg_9346cr          = 0x000a;
    constexpr u32 reg_sps0_ctrl       = 0x0011;
    constexpr u32 reg_rsv_ctrl        = 0x001c;
    constexpr u32 reg_ldov12d_ctrl    = 0x0021;
    constexpr u32 reg_efuse_ctrl      = 0x0030;
    constexpr u32 reg_mcufwdl         = 0x0080;
    constexpr u32 reg_hpon_fsm        = 0x00ec;
    constexpr u32 reg_sys_cfg         = 0x00f0;
    constexpr u32 reg_cr              = 0x0100;
    constexpr u32 reg_apsd_ctrl       = 0x0600;
    constexpr u32 reg_macid           = 0x0610;

    // ---- REG_SYS_ISO_CTRL ----
    constexpr u32 iso_md2pp = 1u << 0;
    constexpr u32 iso_dior  = 1u << 9;

    // ---- REG_APS_FSMCO ----
    constexpr u32 pfm_aldn   = 1u << 1;
    constexpr u32 apfm_onmac = 1u << 8;

    // ---- REG_LDOV12D_CTRL ----
    constexpr u32 ldv12_en = 1u << 0;

    // ---- REG_MCUFWDL ----
    constexpr u32 mcufwdl_en      = 1u << 0;
    constexpr u32 mcufwdl_rdy     = 1u << 1;
    constexpr u32 fwdl_chksum_rpt = 1u << 2;
    constexpr u32 wintini_rdy     = 1u << 6;

    // ---- REG_CR ----
    constexpr u32 hci_txdma_en = 1u << 0;
    constexpr u32 hci_rxdma_en = 1u << 1;
    constexpr u32 txdma_en     = 1u << 2;
    constexpr u32 rxdma_en     = 1u << 3;
    constexpr u32 protocol_en  = 1u << 4;
    constexpr u32 schedule_en  = 1u << 5;
    constexpr u32 mactxen      = 1u << 6;
    constexpr u32 macrxen      = 1u << 7;
    constexpr u32 ensec        = 1u << 9;

    // ---- REG_SYS_CFG chip identification ----
    constexpr u32 type_id           = 1u << 27; // set on the 2T2R RTL8192CU
    constexpr u32 vendor_id_bit     = 1u << 19; // set on UMC parts
    constexpr u32 trp_vaux_en       = 1u << 23; // test chip
    constexpr u32 chip_ver_rtl_mask = 0xf000u;  // nonzero => UMC B-cut

    // ---- USB vendor register access ----
    // The vendor driver reaches the register file through control request
    // 0x05: wValue is the register address, wIndex 0, and the payload is the
    // register value in wire (little-endian) order.
    constexpr u8  usb_vendor_request    = 0x05;
    constexpr u8  usb_vendor_read_type  = 0xc0;
    constexpr u8  usb_vendor_write_type = 0x40;
    constexpr u16 usb_vendor_index      = 0x0000;

    // ---- MAC bring-up ----
    constexpr u32 reg_pbp                     = 0x0104;
    constexpr u32 reg_trxdma_ctrl             = 0x010c;
    constexpr u32 reg_trxff_bndy              = 0x0114;
    constexpr u32 reg_himr                    = 0x0120;
    constexpr u32 reg_himre                   = 0x0128;
    constexpr u32 reg_llt_init                = 0x01e0;
    constexpr u32 reg_rqpn                    = 0x0200;
    constexpr u32 reg_tdectrl                 = 0x0208;
    constexpr u32 reg_rqpn_npq                = 0x0214;
    constexpr u32 reg_fwhw_txq_ctrl           = 0x0420;
    constexpr u32 reg_txpktbuf_bcnq_bdny      = 0x0424;
    constexpr u32 reg_txpktbuf_mgq_bdny       = 0x0425;
    constexpr u32 reg_spec_sifs               = 0x0428;
    constexpr u32 reg_rl                      = 0x042a;
    constexpr u32 reg_darfrc                  = 0x0430;
    constexpr u32 reg_rarfrc                  = 0x0438;
    constexpr u32 reg_rrsr                    = 0x0440;
    constexpr u32 reg_agglen_lmt              = 0x0458;
    constexpr u32 reg_ampdu_min_space         = 0x045c;
    constexpr u32 reg_txpktbuf_wmac_lbk_bf_hd = 0x045d;
    constexpr u32 reg_prot_mode_ctrl          = 0x04c8;
    constexpr u32 reg_bar_mode_ctrl           = 0x04cc;
    constexpr u32 reg_edca_vo_param           = 0x0500;
    constexpr u32 reg_edca_vi_param           = 0x0504;
    constexpr u32 reg_edca_be_param           = 0x0508;
    constexpr u32 reg_edca_bk_param           = 0x050c;
    constexpr u32 reg_bcntcfg                 = 0x0510;
    constexpr u32 reg_pifs                    = 0x0512;
    constexpr u32 reg_sifs_cck                = 0x0514;
    constexpr u32 reg_sifs_ofdm               = 0x0516;
    constexpr u32 reg_aggr_break_time         = 0x051a;
    constexpr u32 reg_rd_ctrl                 = 0x0524;
    constexpr u32 reg_tbtt_prohibit           = 0x0540;
    constexpr u32 reg_nav_prot_len            = 0x0546;
    constexpr u32 reg_bcn_ctrl                = 0x0550;
    constexpr u32 reg_drverlyint              = 0x0558;
    constexpr u32 reg_bcndmatim               = 0x0559;
    constexpr u32 reg_atimwnd                 = 0x055a;
    constexpr u32 reg_bcn_max_err             = 0x055d;
    constexpr u32 reg_rcr                     = 0x0608;
    constexpr u32 reg_rx_drvinfo_sz           = 0x060f;
    constexpr u32 reg_mar                     = 0x0620;
    constexpr u32 reg_ackto                   = 0x0640;
    constexpr u32 reg_rxfltmap0               = 0x06a0;
    constexpr u32 reg_rxfltmap1               = 0x06a2;
    constexpr u32 reg_rxfltmap2               = 0x06a4;

    /// Media status register sits in the upper half of REG_CR.
    constexpr u32 msr = reg_cr + 2;

    // ---- firmware download ----
    constexpr u32 fw_start_address    = 0x1000;
    constexpr u32 fw_page_size        = 4096;
    constexpr u32 fw_page_max         = 4;
    constexpr u32 fw_size_max         = 0x3000;
    constexpr u32 fw_polling_delay_ms = 5;
    constexpr u32 fw_polling_timeout  = 100;
} // namespace astia::rtl8188cu
