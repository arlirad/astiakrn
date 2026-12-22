#pragma once

#include "registers.hpp"
#include "transport.hpp"

namespace astia::rtl8188cu::test {
    /// Byte-addressed register file with the MCUFWDL handshake the firmware
    /// loader polls, plus a capture of the downloaded image.
    class fake_register_io final : public register_io {
        public:
        static constexpr u32 register_max = 0x10000;

        u8  registers[register_max]{};
        u32 reads  = 0;
        u32 writes = 0;

        u8  firmware[fw_page_size * fw_page_max]{};
        u32 firmware_bytes = 0;

        bool report_checksum = true;
        bool report_ready    = true;

        /// Accesses covering this address fail, to exercise error paths.
        u32 fail_address = 0xffffffffu;

        /// Physical EFUSE content the EFUSE_CTRL read sequence returns.
        const u8* efuse_content = nullptr;
        usz       efuse_length  = 0;

        bool failing(u32 address, usz length) const {
            return address <= fail_address && fail_address < address + length;
        }

        struct write_record {
            u32 address;
            u32 value;
            u8  width;
        };

        static constexpr u32 log_max = 1024;

        write_record log[log_max]{};
        u32          log_count = 0;

        u32 count_writes(u32 address) const {
            u32 count = 0;

            for (u32 index = 0; index < log_count; ++index) {
                if (log[index].address == address)
                    ++count;
            }

            return count;
        }

        bool last_write(u32 address, u32& value) const {
            for (u32 index = log_count; index != 0; --index) {
                if (log[index - 1].address == address) {
                    value = log[index - 1].value;

                    return true;
                }
            }

            return false;
        }

        bool read(u32 address, void* data, usz length) override {
            ++reads;

            if (failing(address, length))
                return false;

            // The LLT engine finishes an entry write before the driver's
            // poll reads it back: the operation field always reads idle.
            if (address <= reg_llt_init && address + length > reg_llt_init)
                registers[reg_llt_init + 3] &= 0x3f;

            auto* out = static_cast<u8*>(data);

            for (usz index = 0; index < length; ++index) {
                const u32 at = address + static_cast<u32>(index);

                out[index] = at < register_max ? registers[at] : 0;
            }

            if (mcufwdl_touched(address, length)) {
                u32 value = read_u32(reg_mcufwdl);

                if (report_checksum)
                    value |= fwdl_chksum_rpt;

                if (_ready_requested && report_ready)
                    value |= wintini_rdy;

                write_u32(reg_mcufwdl, value);
            }

            return true;
        }

        bool write(u32 address, const void* data, usz length) override {
            ++writes;

            if (failing(address, length))
                return false;

            const auto* source = static_cast<const u8*>(data);

            if (log_count < log_max) {
                u32 value = 0;

                for (usz index = 0; index < length && index < 4; ++index) {
                    value |= static_cast<u32>(source[index]) << (index * 8);
                }

                log[log_count++] = {address, value, static_cast<u8>(length)};
            }

            for (usz index = 0; index < length; ++index) {
                const u32 at = address + static_cast<u32>(index);
                if (at < register_max)
                    registers[at] = source[index];

                if (at >= fw_start_address && at < fw_start_address + fw_page_size) {
                    // The data always streams to the fixed start address; the
                    // page register routes it, so the capture follows it.
                    const u32 destination =
                        (static_cast<u32>(registers[reg_mcufwdl + 2] & 0x07u) *
                         fw_page_size) +
                        (at - fw_start_address);

                    if (destination < sizeof firmware)
                        firmware[destination] = source[index];

                    if (destination + 1 > firmware_bytes)
                        firmware_bytes = destination + 1;
                }
            }

            // Model the EFUSE read handshake: once the driver clears bit 7
            // of EFUSE_CTRL+3, the addressed byte appears in EFUSE_CTRL and
            // the done bit reads back set.
            const bool touches_done =
                address <= reg_efuse_ctrl + 3 && address + length > reg_efuse_ctrl + 3;

            if (touches_done && (registers[reg_efuse_ctrl + 3] & 0x80u) == 0) {
                const u32 offset =
                    static_cast<u32>(registers[reg_efuse_ctrl + 1]) |
                    (static_cast<u32>(registers[reg_efuse_ctrl + 2] & 0x03u) << 8);

                registers[reg_efuse_ctrl] =
                    efuse_content != nullptr && offset < efuse_length
                        ? efuse_content[offset]
                        : 0xff;

                registers[reg_efuse_ctrl + 3] |= 0x80;
            }

            if (mcufwdl_touched(address, length) &&
                (read_u32(reg_mcufwdl) & mcufwdl_rdy) != 0)
                _ready_requested = true;

            return true;
        }

        u32 read_u32(u32 address) const {
            return static_cast<u32>(registers[address]) |
                   (static_cast<u32>(registers[address + 1]) << 8) |
                   (static_cast<u32>(registers[address + 2]) << 16) |
                   (static_cast<u32>(registers[address + 3]) << 24);
        }

        void write_u32(u32 address, u32 value) {
            registers[address]     = static_cast<u8>(value);
            registers[address + 1] = static_cast<u8>(value >> 8);
            registers[address + 2] = static_cast<u8>(value >> 16);
            registers[address + 3] = static_cast<u8>(value >> 24);
        }

        /// Page selected through REG_MCUFWDL bits 2:0 at the last write.
        u8 last_page() const {
            return static_cast<u8>(registers[reg_mcufwdl + 2] & 0x07u);
        }

        private:
        bool mcufwdl_touched(u32 address, usz length) const {
            return address <= reg_mcufwdl && address + length > reg_mcufwdl;
        }

        bool _ready_requested = false;
    };

    class fake_delay final : public delay {
        public:
        u32 calls    = 0;
        u32 total_ms = 0;
        u32 total_us = 0;

        void microseconds(u32 value) override {
            ++calls;
            total_us += value;
        }

        void milliseconds(u32 value) override {
            ++calls;
            total_ms += value;
        }
    };
} // namespace astia::rtl8188cu::test
