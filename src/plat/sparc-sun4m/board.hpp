#pragma once

#include <astia/common.hpp>

// Trusted physical layout of the QEMU SS-5 (sun4m) target, from QEMU
// hw/sparc/sun4m.c and hw/sparc/sun4m_iommu.c.  The firmware handoff is
// parsed for the values the stage uses, and each parsed value is checked
// against these platform bounds before it is touched.
namespace astia::plat::sparc_sun4m {
    inline constexpr u32 ram_base = 0x00000000;
    /// Default QEMU RAM size for the SS-5; the boot info carries the real one.
    inline constexpr u32 ram_window = 0x08000000;

    inline constexpr u32 prom_base   = 0x70000000;
    inline constexpr u32 prom_window = 0x01000000;
    /// PROM-mapped address space handed to the client starts here.
    inline constexpr u32 prom_client_base   = 0xfd000000;
    inline constexpr u32 prom_client_window = 0x03000000;

    /// On-board I/O window on the SS-5.
    inline constexpr u32 obio_base   = 0x71000000;
    inline constexpr u32 obio_window = 0x01000000;
    /// Zilog 8530 (ESCC) ttya: control at +4, data at +6.
    inline constexpr u32 escc_ttya_base       = 0x71100000;
    inline constexpr u32 escc_ttya_control    = 0x04;
    inline constexpr u32 escc_ttya_data       = 0x06;
    inline constexpr u32 escc_register_stride = 0x04;

    /// Slavio system counter/timer (timer 0) and the per-CPU timer bank.
    inline constexpr u32 system_timer_base = 0x71d10000;
    inline constexpr u32 cpu_timer_base    = 0x71d00000;
    /// Slavio interrupt controllers: master and the per-CPU slave.
    inline constexpr u32 interrupt_master_base = 0x71e10000;
    inline constexpr u32 interrupt_cpu_base    = 0x71e00000;
    inline constexpr u32 interrupt_window      = 0x10;

    /// Slavio power-down register used to stop QEMU.
    inline constexpr u32 powerdown_base = 0x71910000;

    /// IOMMU (STP2000 MBus-to-SBus DVMA) register window on the SS-5.
    inline constexpr u32 iommu_base = 0x10000000;

    /// SBus DMA controller ("ledma") and the Lance Ethernet controller.
    /// QEMU's SS-5 definition places the DMA block at 0x78400000 (the
    /// LEDMA registers are the 32-bit words at +0x10) and the Lance
    /// register pair at 0x78c00000; the Lance DMA request is Slavio
    /// interrupt source 16, routed to CPU interrupt level 6.
    inline constexpr u32 sbus_dma_base         = 0x78400000;
    inline constexpr u32 ledma_register_offset = 0x10;
    inline constexpr u32 lance_base            = 0x78c00000;
    inline constexpr u32 lance_irq_source      = 16;
    inline constexpr u32 lance_irq_level       = 6;

    /// Mostek M48T08 timekeeper/NVRAM (IDPROM and time-of-day clock).
    /// The clock registers are the last eight bytes of the 8 KiB part.
    inline constexpr u32 nvram_base       = 0x71200000;
    inline constexpr u32 nvram_tod_offset = 0x1ff8;
    /// Sun timekeepers count their two BCD year digits from 1968.
    inline constexpr i32 nvram_base_year = 1968;

    /// System timer interrupt bit in the Slavio master interrupt register.
    inline constexpr u32 timer_irq_bit = 19;
    /// CPU interrupt level the timer bit is routed to.
    inline constexpr u32 timer_pil = 10;

    /// Counter period: the 31-bit counter advances by 512 every 500 ns.
    inline constexpr u32 timer_period_shift = 9;
    inline constexpr u32 timer_period_ns    = 500;
} // namespace astia::plat::sparc_sun4m
