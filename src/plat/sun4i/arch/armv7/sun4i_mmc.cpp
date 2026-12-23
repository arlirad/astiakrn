#include "sun4i_mmc.hpp"

namespace astia::plat::sun4i {
    namespace {
        // Register offsets (A10 user manual "SD/MMC Controller").
        constexpr u32 reg_global_control = 0x000;
        constexpr u32 reg_clock          = 0x004;
        constexpr u32 reg_timeout        = 0x008;
        constexpr u32 reg_bus_width      = 0x00c;
        constexpr u32 reg_block_size     = 0x010;
        constexpr u32 reg_byte_count     = 0x014;
        constexpr u32 reg_command        = 0x018;
        constexpr u32 reg_command_arg    = 0x01c;
        constexpr u32 reg_response0      = 0x020;
        constexpr u32 reg_response1      = 0x024;
        constexpr u32 reg_response2      = 0x028;
        constexpr u32 reg_response3      = 0x02c;
        constexpr u32 reg_interrupt_mask = 0x030;
        constexpr u32 reg_interrupt_raw  = 0x038;
        constexpr u32 reg_status         = 0x03c;
        constexpr u32 reg_fifo           = 0x200;

        // Global control bits.
        constexpr u32 gctl_soft_reset    = 1u << 0;
        constexpr u32 gctl_fifo_reset    = 1u << 1;
        constexpr u32 gctl_access_by_ahb = 1u << 31;

        // Clock control: the card clock gate and the controller divider (the
        // module clock from the CCU is the source).
        constexpr u32 clk_enable = 1u << 16;

        // Command register bits.
        constexpr u32 cmdr_load          = 1u << 31;
        constexpr u32 cmdr_upclk_only    = 1u << 21;
        constexpr u32 cmdr_send_init_seq = 1u << 15;
        constexpr u32 cmdr_wait_pre_over = 1u << 13;
        constexpr u32 cmdr_auto_stop     = 1u << 12;
        constexpr u32 cmdr_write         = 1u << 10;
        constexpr u32 cmdr_data          = 1u << 9;
        constexpr u32 cmdr_response_long = 1u << 7;
        constexpr u32 cmdr_response      = 1u << 6;
        constexpr u32 cmdr_index_mask    = 0x3f;

        // Raw interrupt status bits.
        constexpr u32 risr_no_response      = 1u << 1;
        constexpr u32 risr_cmd_complete     = 1u << 2;
        constexpr u32 risr_data_complete    = 1u << 3;
        constexpr u32 risr_response_crc     = 1u << 6;
        constexpr u32 risr_data_crc         = 1u << 7;
        constexpr u32 risr_response_timeout = 1u << 8;
        constexpr u32 risr_data_timeout     = 1u << 9;
        constexpr u32 risr_fifo_run_error   = 1u << 11;
        constexpr u32 risr_hardware_locked  = 1u << 12;
        constexpr u32 risr_start_bit_error  = 1u << 13;
        constexpr u32 risr_end_bit_error    = 1u << 15;

        /// Every bit that means the transfer failed (Linux's
        /// SDXC_INTERRUPT_ERROR_BIT).
        constexpr u32 risr_error_bits =
            risr_no_response | risr_response_crc | risr_data_crc | risr_response_timeout |
            risr_data_timeout | risr_fifo_run_error | risr_hardware_locked |
            risr_start_bit_error | risr_end_bit_error;

        // Status register bits.
        constexpr u32 star_fifo_empty = 1u << 2;
        constexpr u32 star_fifo_full  = 1u << 3;

        // Command argument flags for ACMD41.
        constexpr u32 ocr_voltage_window = 0x00ff8000;
        constexpr u32 ocr_busy           = 1u << 31;
        constexpr u32 ocr_high_capacity  = 1u << 30;

        // CMD8 interface-condition argument: 2.7-3.6 V, check pattern 0xaa.
        constexpr u32 if_cond_argument = 0x1aa;
        constexpr u32 if_cond_mask     = 0xfff;

        constexpr u32 spin_limit       = 1u << 22;
        constexpr u32 identify_retries = 1000;

        // Busy-wait between ACMD41 retries: the driver has no clock of its
        // own, and a card needs time to finish power-up initialisation - a
        // tight retry loop alone would be over in microseconds.  One wait is
        // sub-millisecond; the retry loop repeats it as long as needed.
        constexpr u32 acmd41_delay_spins = 100000;

        constexpr u32 default_timeout = 0xffffff40;
    } // namespace

    u32 sun4i_mmc::read(u32 offset) const {
        return *reinterpret_cast<volatile u32*>(base_ + offset);
    }

    void sun4i_mmc::write(u32 offset, u32 value) const {
        *reinterpret_cast<volatile u32*>(base_ + offset) = value;
    }

    bool sun4i_mmc::initialize() {
        // Hold the controller in soft reset, then clear the FIFO.  The reset
        // bits self-clear when the controller is done.
        write(reg_global_control, gctl_soft_reset);

        for (u32 spin = 0; spin < spin_limit; ++spin) {
            if ((read(reg_global_control) & gctl_soft_reset) == 0)
                break;

            if (spin + 1 == spin_limit)
                return false;
        }

        write(reg_global_control, gctl_fifo_reset);

        for (u32 spin = 0; spin < spin_limit; ++spin) {
            if ((read(reg_global_control) & gctl_fifo_reset) == 0)
                break;

            if (spin + 1 == spin_limit)
                return false;
        }

        // Polled operation: interrupts stay masked, one-bit bus, longest
        // command/data timeout.  The FIFO is accessed by the CPU and the
        // card clock must be enabled (and its update handshake run) before
        // the first command.
        write(reg_global_control, gctl_access_by_ahb);
        write(reg_clock, clk_enable);

        if (!update_clock())
            return false;

        write(reg_interrupt_mask, 0);
        write(reg_timeout, default_timeout);
        write(reg_bus_width, 0);

        return true;
    }

    bool sun4i_mmc::update_clock() {
        // The controller latches a new clock setting only after this
        // special command completes: START | UPCLK_ONLY | WAIT_PRE_OVER.
        write(reg_command, cmdr_load | cmdr_upclk_only | cmdr_wait_pre_over);

        for (u32 spin = 0; spin < spin_limit; ++spin) {
            if ((read(reg_command) & cmdr_load) == 0)
                return true;
        }

        return false;
    }

    void sun4i_mmc::clear_status() {
        write(reg_interrupt_raw, 0xffffffffu);
    }

    bool sun4i_mmc::command(u32 index, u32 argument, u32 extra, response* out) {
        clear_status();
        write(reg_command_arg, argument);
        write(reg_command, cmdr_load | (index & cmdr_index_mask) | extra);

        for (u32 spin = 0; spin < spin_limit; ++spin) {
            const u32 raw = read(reg_interrupt_raw);

            if ((raw & risr_error_bits) != 0) {
                write(reg_interrupt_raw, raw);

                return false;
            }

            if ((raw & risr_cmd_complete) == 0)
                continue;

            if (out != nullptr) {
                out->words[0] = read(reg_response0);
                out->words[1] = read(reg_response1);
                out->words[2] = read(reg_response2);
                out->words[3] = read(reg_response3);
            }

            return true;
        }

        return false;
    }

    bool sun4i_mmc::identify() {
        // Idle the card, then probe the interface condition.  A card that
        // answers CMD8 is v2 (SDHC capable); one that does not is v1.
        // CMD0 also drives the 74+ initial clocks the card needs.
        if (!command(0, 0, cmdr_send_init_seq, nullptr))
            return false;

        response reply{};

        const bool version2 = command(8, if_cond_argument, cmdr_response, &reply) &&
                              (reply.words[0] & if_cond_mask) == if_cond_argument;

        // ACMD41 until the card leaves its power-up busy state.
        bool ready = false;

        for (u32 attempt = 0; attempt < identify_retries && !ready; ++attempt) {
            if (!command(55, 0, cmdr_response, nullptr))
                return false;

            u32 argument = ocr_voltage_window;

            if (version2)
                argument |= ocr_high_capacity;

            if (!command(41, argument, cmdr_response, &reply))
                return false;

            ready = (reply.words[0] & ocr_busy) != 0;

            // A card already powered still needs time to finish its
            // internal initialisation; QEMU answers at once, hardware
            // does not.
            for (u32 spin = 0; spin < acmd41_delay_spins; ++spin) {
                __asm__ volatile("" ::: "memory");
            }
        }

        if (!ready)
            return false;

        high_capacity_ = (reply.words[0] & ocr_high_capacity) != 0;

        // CID, relative address, CSD.
        if (!command(2, 0, cmdr_response | cmdr_response_long, &reply))
            return false;

        if (!command(3, 0, cmdr_response, &reply))
            return false;

        relative_address_ = reply.words[0] & 0xffff0000u;

        if (!command(9, relative_address_, cmdr_response | cmdr_response_long, &reply))
            return false;

        // CSD words as RESP0-3: words[0] is the least significant 32 bits.
        const u32 csd_high = reply.words[2];
        const u32 csd_mid  = reply.words[1];

        if (high_capacity_) {
            const u32 c_size = ((csd_high & 0x3f) << 16) | (csd_mid >> 16);

            // CSD v2: capacity = (C_SIZE + 1) * 512 KiB.
            sector_count_ = (static_cast<u64>(c_size) + 1) * 1024;
        }
        else {
            const u32 read_bl_len = (csd_high >> 16) & 0xf;
            const u32 c_size      = ((csd_high & 0x3ff) << 2) | (csd_mid >> 30);
            const u32 c_size_mult = (csd_mid >> 15) & 0x7;
            const u64 blocks = (static_cast<u64>(c_size) + 1) * (1u << (c_size_mult + 2));

            // Capacity is blocks of 1 << read_bl_len bytes; sector_count_ is
            // in 512-byte sectors.
            sector_count_ = read_bl_len >= 9 ? blocks << (read_bl_len - 9)
                                             : blocks >> (9 - read_bl_len);
        }

        // Select the card and fix the block length.
        if (!command(7, relative_address_, cmdr_response, &reply))
            return false;

        return command(16, block_size_, cmdr_response, &reply);
    }

    bool sun4i_mmc::transfer_data(u32 sector, void* buffer, u32 count, bool to_card) {
        if (count == 0)
            return false;

        const u32 bytes = count * block_size_;

        write(reg_block_size, block_size_);
        write(reg_byte_count, bytes);

        const u32 argument =
            high_capacity_ ? sector
                           : static_cast<u32>(static_cast<u64>(sector) * block_size_);
        const u32 index = to_card ? (count == 1 ? 24 : 25) : (count == 1 ? 17 : 18);

        u32 extra = cmdr_response | cmdr_data;

        if (to_card)
            extra |= cmdr_write;

        if (count > 1)
            extra |= cmdr_auto_stop;

        response reply{};

        if (!command(index, argument, extra, &reply))
            return false;

        if (to_card) {
            // R1 card status: bit 19 reports a card-side error, bit 8 says
            // the card is ready for the next data block.
            constexpr u32 r1_error = 1u << 19;
            constexpr u32 r1_ready = 1u << 8;

            if ((reply.words[0] & r1_error) != 0 || (reply.words[0] & r1_ready) == 0)
                return false;
        }

        auto* words = static_cast<u32*>(buffer);

        const u32 total = bytes / 4;

        for (u32 i = 0; i < total; ++i) {
            const u32 blocked = to_card ? star_fifo_full : star_fifo_empty;
            u32       spin    = 0;

            // Wait for the FIFO to have room (write) or data (read).
            while ((read(reg_status) & blocked) != 0) {
                const u32 raw = read(reg_interrupt_raw);

                if ((raw & risr_error_bits) != 0) {
                    write(reg_interrupt_raw, raw);

                    return false;
                }

                if (++spin == spin_limit)
                    return false;
            }

            if (to_card)
                write(reg_fifo, words[i]);
            else
                words[i] = read(reg_fifo);
        }

        for (u32 spin = 0; spin < spin_limit; ++spin) {
            const u32 raw = read(reg_interrupt_raw);

            if ((raw & risr_error_bits) != 0) {
                write(reg_interrupt_raw, raw);

                return false;
            }

            if ((raw & risr_data_complete) != 0)
                return true;
        }

        return false;
    }

    bool sun4i_mmc::read_blocks(u32 sector, void* buffer, u32 count) {
        return transfer_data(sector, buffer, count, false);
    }

    bool sun4i_mmc::write_blocks(u32 sector, const void* buffer, u32 count) {
        return transfer_data(sector, const_cast<void*>(buffer), count, true);
    }
} // namespace astia::plat::sun4i
