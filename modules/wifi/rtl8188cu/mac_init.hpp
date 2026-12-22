#pragma once

#include <astia/common.hpp>

#include "chip.hpp"
#include "transport.hpp"

namespace astia::rtl8188cu {
    /// TX queue selection mask (REG_TRXDMA_CTRL mapping).
    constexpr u8 tx_sele_hq = 1u << 0;
    constexpr u8 tx_sele_lq = 1u << 1;
    constexpr u8 tx_sele_nq = 1u << 2;

    /// Inputs the pre-firmware MAC init needs: the chip variant and the USB
    /// interface's TX layout.
    struct mac_options {
        chip_version chip{};
        /// Bulk OUT endpoints of the interface; decides how the TX page
        /// pool is split between queues.
        u8 out_endpoint_count = 2;
        /// tx_sele_* mask matching the endpoint layout.
        u8 queue_select = tx_sele_hq | tx_sele_lq;
    };

    /// One pre-firmware MAC initialisation in the vendor order
    /// (_rtl92cu_init_mac in the Realtek driver): LLT table, TX/RX buffer
    /// boundaries, queue page split and priority, WMAC filters, EDCA and
    /// the timing/retry registers.  Interrupts are explicitly masked: the
    /// USB class driver polls its transfers.
    bool init_mac(register_io& io, const mac_options& options);
} // namespace astia::rtl8188cu
