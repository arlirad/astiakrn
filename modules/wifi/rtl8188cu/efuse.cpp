#include "efuse.hpp"

#include "registers.hpp"

// The logical-map walk below is a port of read_efuse() from rtlwifi/efuse.c
// (Linux rtl8192cu), which in turn follows Efuse_ReadAllMap in the Realtek
// vendor driver.  The register-level read primitive is the vendor
// ReadEFuseByte sequence.

namespace astia::rtl8188cu {
    namespace {
        // RTL8192C EFUSE geometry (rtl8192ce/reg.h, efuse.h).
        constexpr u16 efuse_real_content_len = 512;
        constexpr u16 efuse_max_section      = 16;
        constexpr u8  efuse_max_word_unit    = 4;

        // EEPROM id and logical-map offsets (rtlwifi efuse.h / wifi.h).
        constexpr u16 eeprom_id       = 0x8129;
        constexpr u16 offset_channel  = 0x28;
        constexpr u16 offset_version  = 0x30;
        constexpr u16 offset_customer = 0x31;
        constexpr u16 offset_vid      = 0x49;
        constexpr u16 offset_did      = 0x4b;
        constexpr u16 offset_svid     = 0x4d;
        constexpr u16 offset_smid     = 0x4f;
        constexpr u16 offset_mac      = 0x67;

        // REG_9346CR autoload straps.
        constexpr u8 boot_from_eeprom = 1u << 4;
        constexpr u8 eeprom_en        = 1u << 5;

        // REG_SYS_FUNC_EN / REG_SYS_CLKR efuse bits.
        constexpr u16 fen_eldr      = 1u << 12;
        constexpr u16 loader_clk_en = 1u << 5;
        constexpr u16 efuse_ana8m   = 1u << 1;

        u16 le16(const u8* data) {
            return static_cast<u16>(static_cast<u16>(data[0]) |
                                    static_cast<u16>(static_cast<u16>(data[1]) << 8));
        }

        /// efuse_power_switch for the USB part: route the EFUSE block to the
        /// host, enable its loader clock, and on writes set the 2.5 V level.
        bool efuse_power(register_io& io, bool on) {
            if (on) {
                if (!write8(io, reg_efuse_access, 0x69))
                    return false;

                u16 value = 0;

                if (!read16(io, reg_sys_func_en, value))
                    return false;

                if ((value & fen_eldr) == 0 &&
                    !write16(io, reg_sys_func_en, static_cast<u16>(value | fen_eldr)))
                    return false;

                if (!read16(io, reg_sys_clkr, value))
                    return false;

                constexpr u16 clock_bits = loader_clk_en | efuse_ana8m;

                if ((value & clock_bits) != clock_bits &&
                    !write16(io, reg_sys_clkr, static_cast<u16>(value | clock_bits)))
                    return false;

                return true;
            }

            return write8(io, reg_efuse_access, 0);
        }

        /// read_efuse_byte: one byte of the physical EFUSE content.
        bool read_efuse_byte(register_io& io, delay& wait, u16 offset, u8& value) {
            value = 0xff;

            if (!write8(io, reg_efuse_ctrl + 1, static_cast<u8>(offset & 0xff)))
                return false;

            u8 high = 0;

            if (!read8(io, reg_efuse_ctrl + 2, high))
                return false;

            if (!write8(io, reg_efuse_ctrl + 2,
                        static_cast<u8>(((offset >> 8) & 0x03u) | (high & 0xfc))))
                return false;

            u8 control = 0;

            if (!read8(io, reg_efuse_ctrl + 3, control))
                return false;

            if (!write8(io, reg_efuse_ctrl + 3, static_cast<u8>(control & 0x7f)))
                return false;

            // USB transfers are slow, the vendor stack retries only 10 times.
            constexpr u32 attempts = 10;

            u32 value32 = 0;

            if (!read32(io, reg_efuse_ctrl, value32))
                return false;

            u32 retry = 0;

            while ((((value32 >> 24) & 0xffu) & 0x80u) == 0 && retry < attempts) {
                if (!read32(io, reg_efuse_ctrl, value32))
                    return false;

                ++retry;
            }

            wait.microseconds(50);

            if (!read32(io, reg_efuse_ctrl, value32))
                return false;

            value = static_cast<u8>(value32 & 0xff);

            return true;
        }
    } // namespace

    bool read_efuse_map(register_io& io, delay& wait, u8* map, usz length) {
        if (map == nullptr || length == 0 || length > efuse_map_bytes)
            return false;

        // One 16-bit word per (word unit, section), as the vendor walk builds.
        u16 words[efuse_max_word_unit][efuse_max_section]{};

        for (auto& unit : words) {
            for (u16& word : unit) {
                word = 0xffff;
            }
        }

        u16 address = 0;
        u8  header  = 0;

        if (!read_efuse_byte(io, wait, address, header))
            return false;

        if (header != 0xff)
            ++address;

        while (header != 0xff && address < efuse_real_content_len) {
            u8 offset      = 0;
            u8 word_enable = 0;

            if ((header & 0x1fu) == 0x0fu) {
                // Extended header: the section number continues in bits 7:5.
                const u8 extended = static_cast<u8>((header & 0xe0u) >> 5);

                if (!read_efuse_byte(io, wait, address, header))
                    return false;

                if ((header & 0x0fu) == 0x0fu) {
                    ++address;

                    if (!read_efuse_byte(io, wait, address, header))
                        return false;

                    if (header != 0xff && address < efuse_real_content_len)
                        ++address;

                    continue;
                }

                offset      = static_cast<u8>(((header & 0xf0u) >> 1) | extended);
                word_enable = header & 0x0fu;

                ++address;
            }
            else {
                offset      = static_cast<u8>((header >> 4) & 0x0fu);
                word_enable = header & 0x0fu;
            }

            if (offset < efuse_max_section) {
                for (u8 unit = 0; unit < efuse_max_word_unit; ++unit) {
                    if ((word_enable & 0x01u) == 0) {
                        u8 low = 0;

                        if (!read_efuse_byte(io, wait, address, low))
                            return false;

                        ++address;

                        if (address >= efuse_real_content_len)
                            break;

                        u8 high = 0;

                        if (!read_efuse_byte(io, wait, address, high))
                            return false;

                        ++address;

                        words[unit][offset] =
                            static_cast<u16>(low | (static_cast<u16>(high) << 8));

                        if (address >= efuse_real_content_len)
                            break;
                    }

                    word_enable >>= 1;
                }
            }

            if (address >= efuse_real_content_len)
                break;

            if (!read_efuse_byte(io, wait, address, header))
                return false;

            if (header != 0xff)
                ++address;
        }

        // Flatten to the logical map the driver reads fields from.
        u8 logical[efuse_map_bytes]{};

        for (u16 section = 0; section < efuse_max_section; ++section) {
            for (u8 unit = 0; unit < efuse_max_word_unit; ++unit) {
                const u16 word = words[unit][section];

                logical[section * 8 + unit * 2]     = static_cast<u8>(word & 0xff);
                logical[section * 8 + unit * 2 + 1] = static_cast<u8>(word >> 8);
            }
        }

        for (usz index = 0; index < length; ++index) {
            map[index] = logical[index];
        }

        return true;
    }

    bool read_efuse_info(register_io& io, delay& wait, efuse_info& out) {
        out = {};

        u8 autoload = 0;

        if (!read8(io, reg_9346cr, autoload))
            return false;

        // The chip straps whether it booted from EFUSE and whether the
        // autoload finished.
        const bool from_eeprom = (autoload & boot_from_eeprom) != 0;

        out.autoload_failed = (autoload & eeprom_en) == 0;

        if (from_eeprom) {
            // The 93C46 path is not wired: leave the identity unread rather
            // than parse a map that does not exist.
            out.autoload_failed = true;

            return true;
        }

        u8 map[efuse_map_bytes]{};

        if (out.autoload_failed) {
            for (u8& byte : map) {
                byte = 0xff;
            }
        }
        else {
            if (!efuse_power(io, true))
                return false;

            const bool mapped = read_efuse_map(io, wait, map, sizeof map);

            (void) efuse_power(io, false);

            if (!mapped)
                return false;
        }

        if (le16(map) != eeprom_id) {
            out.autoload_failed = true;

            return true;
        }

        out.autoload_failed  = false;
        out.vendor_id        = le16(map + offset_vid);
        out.device_id        = le16(map + offset_did);
        out.subsystem_vendor = le16(map + offset_svid);
        out.subsystem_device = le16(map + offset_smid);
        out.channel_plan     = map[offset_channel];
        out.version          = le16(map + offset_version);
        out.customer_id      = map[offset_customer];

        for (usz index = 0; index < sizeof out.mac; ++index) {
            out.mac[index] = map[offset_mac + index];
        }

        return true;
    }

    bool valid_mac(const u8 mac[6]) {
        if ((mac[0] & 0x01u) != 0) // multicast
            return false;

        bool all_zero = true;
        bool all_ones = true;

        for (usz index = 0; index < 6; ++index) {
            if (mac[index] != 0x00)
                all_zero = false;

            if (mac[index] != 0xff)
                all_ones = false;
        }

        return !all_zero && !all_ones;
    }
} // namespace astia::rtl8188cu
