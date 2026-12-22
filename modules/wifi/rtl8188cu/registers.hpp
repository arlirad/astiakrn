#pragma once

#include <astia/common.hpp>

/// Register map and bit fields for the RTL8188CU/RTL8192CU USB family.
///
/// Values follow the vendor and Linux rtl8192cu sources (rtl8192ce/reg.h and
/// def.h); this file only carries what the driver touches.
namespace astia::rtl8188cu {
    // ---- system registers ----
    constexpr u32 reg_sys_iso_ctrl = 0x0000;
    constexpr u32 reg_sys_func_en  = 0x0002;
    constexpr u32 reg_aps_fsmco    = 0x0004;
    constexpr u32 reg_9346cr       = 0x000a;
    constexpr u32 reg_sps0_ctrl    = 0x0011;
    constexpr u32 reg_rsv_ctrl     = 0x001c;
    constexpr u32 reg_ldov12d_ctrl = 0x0021;
    constexpr u32 reg_efuse_ctrl   = 0x0030;
    constexpr u32 reg_mcufwdl      = 0x0080;
    constexpr u32 reg_hpon_fsm     = 0x00ec;
    constexpr u32 reg_sys_cfg      = 0x00f0;
    constexpr u32 reg_cr           = 0x0100;
    constexpr u32 reg_apsd_ctrl    = 0x0600;
    constexpr u32 reg_macid        = 0x0610;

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

    // ---- firmware download ----
    constexpr u32 fw_start_address    = 0x1000;
    constexpr u32 fw_page_size        = 4096;
    constexpr u32 fw_page_max         = 4;
    constexpr u32 fw_size_max         = 0x3000;
    constexpr u32 fw_polling_delay_ms = 5;
    constexpr u32 fw_polling_timeout  = 100;
} // namespace astia::rtl8188cu
