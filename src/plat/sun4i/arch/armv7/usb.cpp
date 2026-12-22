#include <astia/arch/interrupts.hpp>

#include "board.hpp"
#include "sun4i_ccu.hpp"
#include "sun4i_intc.hpp"
#include "sun4i_usb.hpp"

// Sources: A10 User Manual "USB", mainline phy-sun4i-usb.c and the U-Boot
// driver it derives from (drivers/phy/allwinner/phy-sun4i-usb.c).
namespace astia::plat::sun4i::usb {
#if defined(ASTIA_SUN4I_USB) && ASTIA_SUN4I_USB
    namespace {
        // PHY control register at the PHY base + 0x04.  It is a shift
        // interface: bits 15:8 carry the target register address, bit 7 the
        // data bit, and bit (phy * 2) is the clock strobed for every bit.
        constexpr u32 phy_ctl            = 0x04;
        constexpr u32 phy_ctl_data       = 1u << 7;
        constexpr u32 phy_ctl_addr_shift = 8;

        // PHY tuning registers, shared by the three PHYs.
        constexpr u32 phy_tx_amplitude_tune = 0x20;
        constexpr u32 phy_tx_magnitude      = 1u << 2;
        constexpr u32 phy_tx_rate           = 1u << 4;
        constexpr u32 phy_discon_th_sel     = 0x2a;
        constexpr u32 phy_discon_thresh     = 3; // sun4i_a10_cfg disc_thresh

        // AHB pass-through bits in the per-PHY PMU register.  Without them the
        // controller's DMA bursts do not reach the PHY.
        constexpr u32 pmu_ichr8_en       = 1u << 10;
        constexpr u32 pmu_incr4_burst_en = 1u << 9;
        constexpr u32 pmu_incrx_align_en = 1u << 8;
        constexpr u32 pmu_ulpi_bypass_en = 1u << 0;

        // VBUS of usbc2 (the WiFi port) is switched by PH3, active high.
        constexpr u32 pio_bank_stride = 0x24;
        constexpr u32 pio_cfg_offset  = 0x00;
        constexpr u32 pio_data_offset = 0x10;
        constexpr u32 pio_bank_h      = 7;
        constexpr u32 vbus_pin        = 3;

        volatile u32* register_at(u64 base) {
            return reinterpret_cast<volatile u32*>(base);
        }

        void drive_wifi_vbus() {
            ccu::enable_pio();

            volatile u32* const cfg =
                register_at(pio_base + pio_bank_h * pio_bank_stride + pio_cfg_offset);

            const u32 shift = (vbus_pin & 7u) * 4u;

            *cfg = (*cfg & ~(0xfu << shift)) | (1u << shift); // GPIO output

            volatile u32* const data =
                register_at(pio_base + pio_bank_h * pio_bank_stride + pio_data_offset);

            *data |= 1u << vbus_pin;
        }

        /// Shift one bit into the PHY: present the address and data, then
        /// pulse the PHY's clock bit.  The uncached MMIO round trips are the
        /// interface timing; the vendor drivers add no delay either.
        void write_bit(u32 phy, u32 address, u32 value) {
            volatile u32* const reg = register_at(usb_phy_base + phy_ctl);

            u32 word = *reg;

            word &= ~(0xffu << phy_ctl_addr_shift);
            word |= address << phy_ctl_addr_shift;
            *reg = word;

            // The data bit and the clock strobe live in the register's low
            // byte.  Like the vendor driver, touch only that byte so the
            // address written above is never read back and rewritten.
            volatile u8* const low = reinterpret_cast<volatile u8*>(reg);

            u8 byte = *low;

            byte = value != 0 ? static_cast<u8>(byte | phy_ctl_data)
                              : static_cast<u8>(byte & ~phy_ctl_data);

            const u32 clock = 1u << (phy * 2);

            *low = static_cast<u8>(byte & ~clock);
            *low = static_cast<u8>(byte | clock);
            *low = static_cast<u8>(byte & ~clock);
        }

        /// The PHY register address advances with every data bit.
        void write(u32 phy, u32 address, u32 value, unsigned length) {
            for (unsigned bit = 0; bit < length; ++bit) {
                write_bit(phy, address + bit, (value >> bit) & 1u);
            }
        }

        /// Tune one PHY and enable the AHB pass-through the controller needs.
        void configure_phy(u32 phy, u64 pmu_base) {
            write(phy, phy_tx_amplitude_tune, phy_tx_magnitude | phy_tx_rate, 5);
            write(phy, phy_discon_th_sel, phy_discon_thresh, 2);

            *register_at(pmu_base) |= pmu_ichr8_en | pmu_incr4_burst_en |
                                      pmu_incrx_align_en | pmu_ulpi_bypass_en;
        }
    } // namespace

    void initialize() {
        ccu::enable_usb_host();

        // PHY1 belongs to the EHCI0/OHCI0 pair, PHY2 to EHCI1/OHCI1 (the
        // WiFi port).  PHY0 serves the OTG controller and stays untouched
        // until there is a MUSB port.  PHY0's 45 ohm calibration is
        // OTG-specific, so the host PHYs only need the shared tuning.
        // A/B on the tablet: with U-Boot's PHY state untouched the EHCI port
        // reports the WiFi module connected (PORTSC 0x1003), while rewriting
        // the tuning here drops it (0x1000).  Keep the loader's configuration
        // until the bit-bang sequence is validated against the vendor driver.
        constexpr bool retune_phys = false;
        if (retune_phys) {
            configure_phy(1, usb_pmu1_base);
            configure_phy(2, usb_pmu2_base);
        }

        // Power the WiFi port before the EHCI driver probes it: the port's
        // VBUS switch is PH3, active high.
        drive_wifi_vbus();
    }
#else
    void initialize() {}
#endif
} // namespace astia::plat::sun4i::usb

namespace astia::dev {
    bool otg_irq_attach(astia::arch::irq_handler handler) {
        if (handler == nullptr)
            return false;

        if (!astia::arch::register_irq_handler(
                static_cast<astia::u8>(astia::plat::sun4i::usb_otg_irq), handler))
            return false;

        astia::plat::sun4i::intc::enable(astia::plat::sun4i::usb_otg_irq);

        return true;
    }
} // namespace astia::dev
