#include "phy_init.hpp"

#include "phy_tables.hpp"
#include "registers.hpp"

namespace astia::rtl8188cu {
    namespace {
        // REG_RF_CTRL / REG_SYS_FUNC_EN bits (rtl8192ce/reg.h).
        constexpr u8 rf_en      = 1u << 0;
        constexpr u8 rf_rstb    = 1u << 1;
        constexpr u8 rf_sdmrstb = 1u << 2;

        constexpr u8 fen_bbrstb      = 1u << 0;
        constexpr u8 fen_bb_glb_rstn = 1u << 1;
        constexpr u8 fen_usba        = 1u << 2;
        constexpr u8 fen_usbd        = 1u << 4;

        /// Delay pseudo-registers embedded in the vendor tables
        /// (rtl_addr_delay): 0xf9..0xfe are commands, not register addresses.
        void address_delay(delay& wait, u32 address) {
            switch (address) {
            case 0xfe:
                wait.milliseconds(50);
                break;
            case 0xfd:
                wait.milliseconds(5);
                break;
            case 0xfc:
                wait.milliseconds(1);
                break;
            case 0xfb:
                wait.microseconds(75);
                break;
            case 0xfa:
                wait.microseconds(8);
                break;
            case 0xf9:
                wait.microseconds(2);
                break;
            default:
                break;
            }
        }

        /// Applies one generated table in order.  `byte_access` selects the
        /// MAC-style byte write versus the baseband 32-bit write.
        bool apply_table(register_io& io, delay& wait, const phy_reg_pair* table,
                         usz count, bool byte_access) {
            for (usz index = 0; index < count; ++index) {
                const phy_reg_pair& entry = table[index];

                if (entry.reg >= 0xf9 && entry.reg <= 0xfe) {
                    address_delay(wait, entry.reg);

                    continue;
                }

                if (byte_access) {
                    if (!write8(io, entry.reg, static_cast<u8>(entry.value)))
                        return false;
                }
                else if (!write32(io, entry.reg, entry.value)) {
                    return false;
                }

                wait.microseconds(1);
            }

            return true;
        }
    } // namespace

    bool init_phy_mac(register_io& io, delay& wait) {
        return apply_table(io, wait, mac_reg_array,
                           sizeof mac_reg_array / sizeof mac_reg_array[0], true);
    }

    bool init_phy_bb(register_io& io, delay& wait) {
        u16 value16 = 0;

        if (!read16(io, reg_sys_func_en, value16))
            return false;

        // Enable the baseband clock blocks (BIT(13) and the BB reset bits).
        if (!write16(io, reg_sys_func_en,
                     static_cast<u16>(value16 | (1u << 13) | (1u << 0) | (1u << 1))))
            return false;

        if (!write8(io, reg_afe_pll_ctrl, 0x83) ||
            !write8(io, reg_afe_pll_ctrl + 1, 0xdb))
            return false;

        if (!write8(io, reg_rf_ctrl, rf_en | rf_rstb | rf_sdmrstb))
            return false;

        if (!write8(io, reg_sys_func_en,
                    fen_usba | fen_usbd | fen_bb_glb_rstn | fen_bbrstb))
            return false;

        u32 value32 = 0;

        if (!read32(io, 0x87c, value32))
            return false;

        if (!write32(io, 0x87c, value32 & ~(1u << 31)))
            return false;

        if (!write8(io, reg_ldohci12_ctrl, 0x0f) ||
            !write8(io, reg_afe_xtal_ctrl + 1, 0x80))
            return false;

        if (!apply_table(io, wait, bb_reg_array,
                         sizeof bb_reg_array / sizeof bb_reg_array[0], false))
            return false;

        return apply_table(io, wait, agc_table_array,
                           sizeof agc_table_array / sizeof agc_table_array[0], false);
    }
} // namespace astia::rtl8188cu
