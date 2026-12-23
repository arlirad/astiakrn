#pragma once

#include <astia/common.hpp>

// Allwinner A10 MUSB (the USB0 OTG controller at 0x01c13000) in peripheral
// mode with a CDC-ACM function.
//
// The register map is the Allwinner variant of the Mentor MUSB core: the
// endpoint registers are indexed through MUSB_INDEX and the FIFO windows sit
// at the start of the window (see U-Boot's drivers/usb/musb-new/musb_regs.h,
// the CONFIG_ARCH_SUNXI branch, and musb_core.c / musb_gadget.c for the
// programming sequences).  The A10 OTG PHY is one of the three shared USB
// PHYs; PHY0 is routed between MUSB and the EHCI/OHCI0 pair by a bit in the
// PHY's OTG control register.
namespace astia::usb::musb {
    // ---- MUSB registers (bytes from the controller base) ----
    constexpr u32 reg_fifo       = 0x00; // FIFO window, 4 bytes per endpoint
    constexpr u32 reg_power      = 0x40;
    constexpr u32 reg_devctl     = 0x41;
    constexpr u32 reg_index      = 0x42;
    constexpr u32 reg_vendor0    = 0x43;
    constexpr u32 reg_intrtx     = 0x44;
    constexpr u32 reg_intrrx     = 0x46;
    constexpr u32 reg_intrtxe    = 0x48;
    constexpr u32 reg_intrrxe    = 0x4a;
    constexpr u32 reg_intrusb    = 0x4c;
    constexpr u32 reg_intrusbe   = 0x50;
    constexpr u32 reg_frame      = 0x54;
    constexpr u32 reg_epinfo     = 0x78;
    constexpr u32 reg_raminfo    = 0x79;
    constexpr u32 reg_txmaxp     = 0x80;
    constexpr u32 reg_txcsr      = 0x82;
    constexpr u32 reg_rxmaxp     = 0x84;
    constexpr u32 reg_rxcsr      = 0x86;
    constexpr u32 reg_rxcount    = 0x88;
    constexpr u32 reg_txtype     = 0x8c;
    constexpr u32 reg_txinterval = 0x8d;
    constexpr u32 reg_rxtype     = 0x8e;
    constexpr u32 reg_rxinterval = 0x8f;
    constexpr u32 reg_txfifosz   = 0x90;
    constexpr u32 reg_txfifoadd  = 0x92;
    constexpr u32 reg_rxfifosz   = 0x94;
    constexpr u32 reg_rxfifoadd  = 0x96;
    constexpr u32 reg_faddr      = 0x98;
    constexpr u32 reg_configdata = 0xc0; // 0x10 + MUSB_CONFIGDATA

    // ---- POWER ----
    constexpr u8 power_softconn = 0x40;
    constexpr u8 power_hsenab   = 0x20;

    // ---- DEVCTL ----
    constexpr u8 devctl_bdevice = 0x80;
    constexpr u8 devctl_fsdev   = 0x40;
    constexpr u8 devctl_vbus    = 0x18;
    constexpr u8 devctl_hm      = 0x04;
    constexpr u8 devctl_session = 0x01;

    // ---- INTRUSB ----
    constexpr u8 intr_suspend    = 0x01;
    constexpr u8 intr_resume     = 0x02;
    constexpr u8 intr_reset      = 0x04;
    constexpr u8 intr_sof        = 0x08;
    constexpr u8 intr_connect    = 0x10;
    constexpr u8 intr_disconnect = 0x20;
    constexpr u8 intr_sessreq    = 0x40;
    constexpr u8 intr_vbuserr    = 0x80;

    // ---- CSR0 / TXCSR / RXCSR ----
    constexpr u16 csr0_rxpktrdy    = 0x0001;
    constexpr u16 csr0_txpktrdy    = 0x0002;
    constexpr u16 csr0_sentstall   = 0x0004;
    constexpr u16 csr0_dataend     = 0x0008;
    constexpr u16 csr0_setupend    = 0x0010;
    constexpr u16 csr0_sendstall   = 0x0020;
    constexpr u16 csr0_svdrxpktrdy = 0x0040;
    constexpr u16 csr0_svdsetupend = 0x0080;
    constexpr u16 csr0_flushfifo   = 0x0100;

    constexpr u16 txcsr_txpktrdy     = 0x0001;
    constexpr u16 txcsr_fifonotempty = 0x0002;
    constexpr u16 txcsr_underrun     = 0x0004;
    constexpr u16 txcsr_flushfifo    = 0x0008;
    constexpr u16 txcsr_sendstall    = 0x0010;
    constexpr u16 txcsr_sentstall    = 0x0020;
    constexpr u16 txcsr_clrdatatog   = 0x0040;
    constexpr u16 txcsr_mode         = 0x2000;

    constexpr u16 rxcsr_rxpktrdy   = 0x0001;
    constexpr u16 rxcsr_fifofull   = 0x0002;
    constexpr u16 rxcsr_overrun    = 0x0004;
    constexpr u16 rxcsr_dataerror  = 0x0008;
    constexpr u16 rxcsr_flushfifo  = 0x0010;
    constexpr u16 rxcsr_sendstall  = 0x0020;
    constexpr u16 rxcsr_sentstall  = 0x0040;
    constexpr u16 rxcsr_clrdatatog = 0x0080;
    constexpr u16 rxcsr_incomprx   = 0x0100;
    constexpr u16 rxcsr_disnyet    = 0x1000;

    // Status bits in the peripheral CSRs that the driver writes back as one:
    // the MUSB programming guide's "preserve" mask.
    constexpr u16 txcsr_wzc = txcsr_underrun | txcsr_fifonotempty;
    constexpr u16 rxcsr_wzc =
        rxcsr_incomprx | rxcsr_overrun | rxcsr_dataerror | rxcsr_fifofull;

    // ---- endpoint type field ----
    constexpr u8 type_control   = 0;
    constexpr u8 type_bulk      = 2;
    constexpr u8 type_interrupt = 3;

    // ---- Allwinner OTG glue ----
    // ISCR sits inside the controller window; the PHY control registers at
    // the PHY base (0x01c13400).
    constexpr u32 reg_iscr         = 0x400;
    constexpr u32 iscr_dpdm_pullup = 1u << 16;
    constexpr u32 iscr_id_pullup   = 1u << 17;
    constexpr u32 iscr_force_id    = 14; // 2 bits: 3 = force ID high (B device)
    constexpr u32 iscr_force_vbus  = 12; // 2 bits: 3 = force VBUS valid
    constexpr u32 iscr_change_bits = (1u << 4) | (1u << 5) | (1u << 6);

    /// Bring up PHY0/the OTG clock, configure the MUSB core for the
    /// CDC-ACM gadget and connect to the host.  Returns false when the
    /// core does not report a usable configuration.
    bool start();

    /// Drain the controller's interrupt registers.  Runs from a timer
    /// callback, so it must not block.
    void service();

    /// Drop the D+ pull-up and stop driving the endpoints.
    void stop();

#if defined(ASTIA_MUSB_HOST_TEST)
    // Entry points for the host unit test, which supplies a simulated MUSB
    // register file instead of real MMIO.
    namespace test {
        /// Reset the gadget's software state between cases.
        void reset();

        /// Run one interrupt-service pass over the simulated hardware.
        void service();

        /// Re-drive the data endpoints, as the tty wake hook does.
        void pump();

        /// Whether the host has configured the gadget.
        bool configured();
    } // namespace test
#endif
} // namespace astia::usb::musb
