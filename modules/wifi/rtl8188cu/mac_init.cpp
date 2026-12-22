#include "mac_init.hpp"

#include "registers.hpp"

/// Port of the Realtek 8192CU MAC bring-up.  Every block names the vendor
/// function it follows so it can be checked against the reference driver
/// (rtlwifi/rtl8192cu/hw.c and mac.c).
namespace astia::rtl8188cu {
    namespace {
        // LLT: one entry per 128-byte TX page.
        constexpr u32 llt_last_entry        = 255;
        constexpr u32 llt_polling_threshold = 20;

        // TX packet buffer geometry.
        constexpr u32 tx_total_page_number = 0xf8;
        constexpr u32 tx_page_boundary     = tx_total_page_number + 1;
        constexpr u32 chip_b_page_num_pubq = 0xe7;
        constexpr u32 chip_a_page_num_pubq = 0x7e;

        // REG_PBP page size.
        constexpr u8 pbp_128                = 0x1;
        constexpr u8 rx_page_size_reg_value = pbp_128;

        // TX queue -> USB endpoint mapping values (REG_TRXDMA_CTRL).
        constexpr u16 queue_low    = 1;
        constexpr u16 queue_normal = 2;
        constexpr u16 queue_high   = 3;

        // REG_RCR bits.
        constexpr u32 rcr_apm          = 1u << 1;
        constexpr u32 rcr_am           = 1u << 2;
        constexpr u32 rcr_ab           = 1u << 3;
        constexpr u32 rcr_acrc32       = 1u << 8;
        constexpr u32 rcr_adf          = 1u << 11;
        constexpr u32 rcr_amf          = 1u << 13;
        constexpr u32 rcr_htc_loc_ctrl = 1u << 14;
        constexpr u32 rcr_app_physts   = 1u << 28;
        constexpr u32 rcr_app_icv      = 1u << 29;
        constexpr u32 rcr_app_mic      = 1u << 30;
        constexpr u32 rcr_appfcs       = 1u << 31;

        // REG_RD_CTRL.
        constexpr u16 dis_edca_cnt_dwn = 1u << 11;

        constexpr u8 max_mss_density_1t = 0x0a;
        constexpr u8 max_mss_density_2t = 0x13;

        constexpr u8 driver_early_int_time  = 0x05;
        constexpr u8 bcn_dma_atime_int_time = 0x02;
        constexpr u8 driver_info_size       = 4;

        /// One LLT entry write; polls the operation field back to idle.
        bool llt_write(register_io& io, u32 address, u32 data) {
            const u32 value = ((address & 0xffu) << 8) | (data & 0xffu) | (1u << 30);

            if (!write32(io, reg_llt_init, value))
                return false;

            for (u32 poll = 0; poll <= llt_polling_threshold; ++poll) {
                u32 status = 0;

                if (!read32(io, reg_llt_init, status))
                    return false;

                if (((status >> 30) & 0x3u) == 0)
                    return true;
            }

            return false;
        }

        /// rtl92c_init_llt_table: the TX buffer is a linked list of pages;
        /// the first `boundary` pages are the normal ring, the rest is a
        /// ring buffer used as beacon/local-loopback storage.
        bool init_llt_table(register_io& io, u32 boundary) {
            for (u32 index = 0; index + 1 < boundary; ++index) {
                if (!llt_write(io, index, index + 1))
                    return false;
            }

            if (!llt_write(io, boundary - 1, 0xff))
                return false;

            for (u32 index = boundary; index < llt_last_entry; ++index) {
                if (!llt_write(io, index, index + 1))
                    return false;
            }

            return llt_write(io, llt_last_entry, boundary);
        }

        /// _rtl92c_init_trx_buffer: TX/RX FIFO boundaries and packet page
        /// size.
        bool init_trx_buffer(register_io& io) {
            const auto boundary = static_cast<u8>(tx_page_boundary);

            if (!write8(io, reg_txpktbuf_bcnq_bdny, boundary) ||
                !write8(io, reg_txpktbuf_mgq_bdny, boundary) ||
                !write8(io, reg_txpktbuf_wmac_lbk_bf_hd, boundary) ||
                !write8(io, reg_trxff_bndy, boundary) ||
                !write8(io, reg_tdectrl + 1, boundary))
                return false;

            if (!write16(io, reg_trxff_bndy + 2, 0x27ff))
                return false;

            return write8(io, reg_pbp,
                          static_cast<u8>(rx_page_size_reg_value | (pbp_128 << 4)));
        }

        /// _rtl92cu_init_queue_reserved_page: split the TX page pool between
        /// the public queue and the per-endpoint queues.
        bool init_queue_reserved_page(register_io& io, const mac_options& options,
                                      bool normal_chip) {
            const u32 public_queue =
                normal_chip ? chip_b_page_num_pubq : chip_a_page_num_pubq;
            const u32 endpoints =
                options.out_endpoint_count == 0 ? 1u : options.out_endpoint_count;
            const u32 txq_pages = tx_total_page_number - public_queue;
            const u32 page_unit = txq_pages / endpoints;
            const u32 remainder = txq_pages % endpoints;

            u32 high   = 0;
            u32 low    = 0;
            u32 normal = 0;

            if ((options.queue_select & tx_sele_hq) != 0)
                high = page_unit;

            if ((options.queue_select & tx_sele_lq) != 0)
                low = page_unit;

            // A second endpoint always gets the remainder pages on the high
            // queue, matching the vendor driver.
            if (endpoints > 1 && remainder != 0)
                high += remainder;

            if ((options.queue_select & tx_sele_nq) != 0)
                normal = page_unit;

            if (!write8(io, reg_rqpn_npq, static_cast<u8>(normal)))
                return false;

            const u32 value = (high & 0xffu) | ((low & 0xffu) << 8) |
                              ((public_queue & 0xffu) << 16) | (1u << 31);

            return write32(io, reg_rqpn, value);
        }

        /// _rtl92c_init_chipn_reg_priority: map the six MAC queues onto the
        /// USB TX endpoints.
        bool init_reg_priority(register_io& io, u16 beq, u16 bkq, u16 viq, u16 voq,
                               u16 mgtq, u16 hiq) {
            u16 value = 0;

            if (!read16(io, reg_trxdma_ctrl, value))
                return false;

            value = static_cast<u16>((value & 0x7u) | ((beq & 0x3u) << 8) |
                                     ((bkq & 0x3u) << 10) | ((viq & 0x3u) << 6) |
                                     ((voq & 0x3u) << 4) | ((mgtq & 0x3u) << 12) |
                                     ((hiq & 0x3u) << 14));

            return write16(io, reg_trxdma_ctrl, value);
        }

        /// _rtl92cu_init_chipn_queue_priority.
        bool init_queue_priority(register_io& io, const mac_options& options) {
            switch (options.out_endpoint_count) {
            case 1: {
                u16 value = 0;

                switch (options.queue_select) {
                case tx_sele_hq:
                    value = queue_high;

                    break;
                case tx_sele_lq:
                    value = queue_low;

                    break;
                case tx_sele_nq:
                    value = queue_normal;

                    break;
                default:
                    return false;
                }

                return init_reg_priority(io, value, value, value, value, value, value);
            }
            case 2: {
                u16 high = queue_high;
                u16 low  = queue_low;

                switch (options.queue_select) {
                case tx_sele_hq | tx_sele_lq:
                    break;
                case tx_sele_nq | tx_sele_lq:
                    high = queue_normal;

                    break;
                case tx_sele_hq | tx_sele_nq:
                    low = queue_normal;

                    break;
                default:
                    // The vendor driver warns and falls back to HQ|LQ.
                    break;
                }

                return init_reg_priority(io, low, low, high, high, high, high);
            }
            case 3:
                return init_reg_priority(io, queue_low, queue_low, queue_normal,
                                         queue_high, queue_high, queue_high);
            default:
                return false;
            }
        }

        /// _rtl92cu_init_wmac_setting: accept management/data frames,
        /// multicast and CRC-error frames, and drop control frames.
        bool init_wmac_setting(register_io& io) {
            const u32 rcr = rcr_apm | rcr_am | rcr_adf | rcr_ab | rcr_appfcs |
                            rcr_app_icv | rcr_amf | rcr_htc_loc_ctrl | rcr_app_mic |
                            rcr_app_physts | rcr_acrc32;

            if (!write32(io, reg_rcr, rcr))
                return false;

            if (!write32(io, reg_mar, 0xffffffffu) ||
                !write32(io, reg_mar + 4, 0xffffffffu))
                return false;

            return write16(io, reg_rxfltmap0, 0xffff) &&
                   write16(io, reg_rxfltmap1, 0x0000) &&
                   write16(io, reg_rxfltmap2, 0xffff);
        }

        /// _rtl92cu_init_beacon_parameters.
        bool init_beacon_parameters(register_io& io, bool normal_chip) {
            if (!write16(io, reg_bcn_ctrl, 0x1010) ||
                !write16(io, reg_tbtt_prohibit, 0x6404) ||
                !write8(io, reg_drverlyint, driver_early_int_time) ||
                !write8(io, reg_bcndmatim, bcn_dma_atime_int_time))
                return false;

            return write16(io, reg_bcntcfg, normal_chip ? 0x660f : 0x66ff);
        }

        /// rtl92c_init_adaptive_ctrl: response rate, SIFS and retry limits.
        bool init_adaptive_ctrl(register_io& io) {
            u32 rate = 0;

            if (!read32(io, reg_rrsr, rate))
                return false;

            rate &= ~0xfffffu; // RATE_BITMAP_ALL
            rate |= 0xffff1u;  // RATE_RRSR_CCK_ONLY_1M

            if (!write32(io, reg_rrsr, rate))
                return false;

            if (!write16(io, reg_spec_sifs, 0x1010))
                return false;

            return write32(io, reg_rl, 0x3030); // _LRL(0x30) | _SRL(0x30)
        }

        /// rtl92c_init_rate_fallback.
        bool init_rate_fallback(register_io& io) {
            return write32(io, reg_darfrc, 0x00000000u) &&
                   write32(io, reg_darfrc + 4, 0x10080404u) &&
                   write32(io, reg_rarfrc, 0x04030201u) &&
                   write32(io, reg_rarfrc + 4, 0x08070605u);
        }

        /// rtl92c_init_edca.
        bool init_edca(register_io& io) {
            u16 value = 0;

            if (!read16(io, reg_rd_ctrl, value))
                return false;

            if (!write16(io, reg_rd_ctrl, static_cast<u16>(value | dis_edca_cnt_dwn)))
                return false;

            if (!write8(io, reg_sifs_cck, 0x0a) || !write8(io, reg_sifs_cck + 1, 0x0a) ||
                !write8(io, reg_sifs_ofdm, 0x0e) || !write8(io, reg_sifs_ofdm + 1, 0x0e))
                return false;

            if (!write16(io, reg_sifs_cck, 0x0a0a) ||
                !write16(io, reg_sifs_ofdm, 0x1010) ||
                !write16(io, reg_prot_mode_ctrl, 0x0204) ||
                !write32(io, reg_bar_mode_ctrl, 0x014004u))
                return false;

            if (!write32(io, reg_edca_be_param, 0x005ea42bu) ||
                !write32(io, reg_edca_bk_param, 0x0000a44fu) ||
                !write32(io, reg_edca_vi_param, 0x005ea324u) ||
                !write32(io, reg_edca_vo_param, 0x002fa226u))
                return false;

            return write8(io, reg_pifs, 0x1c) && write8(io, reg_aggr_break_time, 0x16) &&
                   write16(io, reg_nav_prot_len, 0x0040) &&
                   write8(io, reg_bcndmatim, 0x02) && write8(io, reg_atimwnd, 0x02);
        }

        /// rtl92c_init_ampdu_aggregation.
        bool init_ampdu_aggregation(register_io& io) {
            return write32(io, reg_agglen_lmt, 0x99997631u) &&
                   write8(io, reg_aggr_break_time, 0x16) && write16(io, 0x04ca, 0x0708);
        }

        /// rtl92c_init_retry_function.
        bool init_retry_function(register_io& io) {
            u8 value = 0;

            if (!read8(io, reg_fwhw_txq_ctrl, value))
                return false;

            if (!write8(io, reg_fwhw_txq_ctrl, static_cast<u8>(value | 0x80)))
                return false;

            return write8(io, reg_ackto, 0x40);
        }
    } // namespace

    bool init_mac(register_io& io, const mac_options& options) {
        const bool normal_chip = !options.chip.test_chip;

        // Order follows _rtl92cu_init_mac.
        if (!init_llt_table(io, tx_page_boundary))
            return false;

        if (!init_queue_reserved_page(io, options, normal_chip))
            return false;

        if (!init_trx_buffer(io))
            return false;

        if (normal_chip) {
            if (!init_queue_priority(io, options))
                return false;
        }

        if (!write8(io, reg_rx_drvinfo_sz, driver_info_size))
            return false;

        // No IRQ handler: keep the controller quiet and poll.
        if (!write32(io, reg_himr, 0) || !write32(io, reg_himre, 0))
            return false;

        if (!write8(io, msr, 0x00)) // NO LINK
            return false;

        if (!init_wmac_setting(io))
            return false;

        if (!init_adaptive_ctrl(io))
            return false;

        if (!init_edca(io))
            return false;

        if (!init_rate_fallback(io))
            return false;

        if (!init_retry_function(io))
            return false;

        if (!write8(io, reg_ampdu_min_space,
                    options.chip.is_92c() ? max_mss_density_2t : max_mss_density_1t))
            return false;

        if (!init_beacon_parameters(io, normal_chip))
            return false;

        if (!init_ampdu_aggregation(io))
            return false;

        return write8(io, reg_bcn_max_err, 0xff);
    }
} // namespace astia::rtl8188cu
