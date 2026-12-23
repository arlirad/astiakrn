#pragma once

#include <astia/common.hpp>

// Allwinner A10 SD/MMC host controller (SDC0, the tablet's card slot).
//
// The controller is a simple FIFO engine: commands go through CMDR/CAGR and
// answers land in RESP0-3, data moves 32 bits at a time through the FIFO at
// 0x200.  This driver polls the raw interrupt status instead of taking the
// INTC line, which keeps it usable before interrupts are routed on a board.
// Register layout and flag values follow the A10 user manual and match
// U-Boot's drivers/mmc/sunxi_mmc.c and QEMU's allwinner-sdhost model.
namespace astia::plat::sun4i {
    class sun4i_mmc {
        public:
        /// 16-byte response as the controller stores it: words[0] is RESP0.
        /// Short responses live in words[0]; long (R2) responses occupy all
        /// four with words[0] least significant.
        struct response {
            u32 words[4]{};
        };

        explicit sun4i_mmc(u64 base) : base_(base) {}

        /// Soft-reset the controller and clear its FIFO.  The module clock
        /// is the caller's job (sun4i_ccu::enable_mmc0).
        bool initialize();

        /// Bring the card from idle to transfer state: CMD0/CMD8/ACMD41,
        /// CMD2/CMD3/CMD9/CMD7/CMD16.  Fills the geometry accessors.
        bool identify();

        bool read_blocks(u32 sector, void* buffer, u32 count);
        bool write_blocks(u32 sector, const void* buffer, u32 count);

        u32 block_size() const {
            return block_size_;
        }

        u64 sector_count() const {
            return sector_count_;
        }

        bool high_capacity() const {
            return high_capacity_;
        }

        private:
        u32  read(u32 offset) const;
        void write(u32 offset, u32 value) const;

        /// Send one command.  `extra` carries the CMDR flag bits (response
        /// kind, data direction); returns false on timeout or no-response
        /// when a response was required.
        bool command(u32 index, u32 argument, u32 extra, response* out);

        /// Clear the raw status bits a transfer is about to use.
        void clear_status();

        /// Run the controller's clock-update handshake after a clock change.
        bool update_clock();

        bool transfer_data(u32 sector, void* buffer, u32 count, bool to_card);

        u64 base_ = 0;

        u32  block_size_       = 512;
        u64  sector_count_     = 0;
        bool high_capacity_    = false;
        u32  relative_address_ = 0;
    };
} // namespace astia::plat::sun4i
