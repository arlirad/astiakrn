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

        /// Register field update: read, clear `mask`, or in `data << shift`.
        bool set_bbreg(register_io& io, u32 address, u32 mask, u32 data) {
            u32 value = 0;

            if (!read32(io, address, value))
                return false;

            u32 shift = 0;

            while (shift < 32 && ((mask >> shift) & 1u) == 0) {
                ++shift;
            }

            value = (value & ~mask) | ((data << shift) & mask);

            return write32(io, address, value);
        }

        /// RF register write through the 3-wire LSSI interface: the 6-bit
        /// register address and 20-bit data go out as one write to the path's
        /// LSSI parameter register (_rtl92c_phy_rf_serial_write).
        bool rf_serial_write(register_io& io, u32 offset, u32 data) {
            const u32 value = ((offset & 0x3f) << 20) | (data & 0xfffff);

            return write32(io, reg_rf_lssi, value);
        }

        /// rtl_rfreg_delay: pseudo addresses are delay commands, everything
        /// else is one RF write followed by the vendor's 1 us pause.
        bool rfreg_delay(register_io& io, delay& wait, u32 offset, u32 data) {
            if (offset >= 0xf9 && offset <= 0xfe) {
                address_delay(wait, offset);

                return true;
            }

            if (!rf_serial_write(io, offset, data))
                return false;

            wait.microseconds(1);

            return true;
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

    bool init_phy_rf(register_io& io, delay& wait) {
        // Path A interface select, stored and restored around the table
        // write (RF90_PATH_A branches of _rtl92c_phy_rf6052_config_parafile).
        u32 saved = 0;

        if (!read32(io, reg_rf_interface_sw, saved))
            return false;

        constexpr u32 rfenv = 0x10;

        // The vendor reads the field with rtl_get_bbreg(), which returns the
        // bit shifted down; set_bbreg() shifts it back up.  Keep 0/1 here.
        saved = (saved & rfenv) != 0 ? 1u : 0u;

        if (!set_bbreg(io, reg_rf_interface_oe, rfenv << 16, 0x1))
            return false;

        wait.microseconds(1);

        if (!set_bbreg(io, reg_rf_interface_oe, rfenv, 0x1))
            return false;

        wait.microseconds(1);

        // 3-wire address and data lengths.
        if (!set_bbreg(io, reg_rf_hssi_para2, 0x400, 0x0))
            return false;

        wait.microseconds(1);

        if (!set_bbreg(io, reg_rf_hssi_para2, 0x800, 0x0))
            return false;

        wait.microseconds(1);

        for (usz index = 0; index < sizeof rf_reg_array / sizeof rf_reg_array[0];
             ++index) {
            const phy_reg_pair& entry = rf_reg_array[index];

            if (!rfreg_delay(io, wait, entry.reg, entry.value))
                return false;
        }

        return set_bbreg(io, reg_rf_interface_sw, rfenv, saved);
    }
} // namespace astia::rtl8188cu
