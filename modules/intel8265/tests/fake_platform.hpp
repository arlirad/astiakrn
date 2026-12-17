#pragma once

#include "platform.hpp"
#include "registers.hpp"

namespace astia::intel8265::test {
    /// Models just enough of the 8265 to exercise the transport and the
    /// firmware loader: a BAR0 window, the MAC clock handshake, the
    /// master-disable ack, PRPH storage, and FH DMA completion.
    class fake_platform final : public platform {
        public:
        static constexpr astia::u32 register_count = 0x2000 / 4;
        static constexpr astia::usz prph_max       = 64;

        struct prph_entry {
            astia::u32 address;
            astia::u32 value;
        };

        astia::u32 registers[register_count]{};
        astia::u32 delay_us      = 0;
        bool       respond_ready = true;
        bool       complete_fh   = true;

        astia::u32 status_log[16]{};
        astia::usz status_log_count = 0;

        prph_entry prph[prph_max]{};
        astia::usz prph_count   = 0;
        astia::u32 pending_prph = 0;

        prph_entry mem[128]{};
        astia::usz mem_count   = 0;
        astia::u32 pending_mem = 0;

        astia::u32 read32(astia::u32 offset) override {
            if (!respond_ready && offset == csr_hw_if_config)
                registers[offset / 4] &= ~hw_if_config_pci_own;

            return registers[offset / 4];
        }

        void write32(astia::u32 offset, astia::u32 value) override {
            // CSR_INT and CSR_FH_INT_STATUS are write-one-to-clear.
            if (offset == csr_int || offset == csr_fh_int_status)
                registers[offset / 4] &= ~value;
            else
                registers[offset / 4] = value;

            if (offset == fh_ucode_load_status && status_log_count < 16)
                status_log[status_log_count++] = value;

            if (offset == hbus_targ_prph_waddr || offset == hbus_targ_prph_raddr) {
                pending_prph = value & prph_address_mask;

                return;
            }

            if (offset == hbus_targ_prph_wdat) {
                record_prph(pending_prph, value);

                return;
            }

            if (offset == hbus_targ_mem_waddr) {
                pending_mem = value;

                return;
            }

            if (offset == hbus_targ_mem_wdat) {
                record_mem(pending_mem, value);

                return;
            }

            if (!respond_ready)
                return;

            astia::u32& gp_cntrl = registers[csr_gp_cntrl / 4];

            if (gp_cntrl & (gp_cntrl_mac_access_req | gp_cntrl_init_done))
                gp_cntrl |= gp_cntrl_mac_clock_ready;

            astia::u32& reset = registers[csr_reset / 4];

            if (reset & reset_stop_master)
                reset |= reset_master_disabled;

            if (complete_fh && offset == fh_tcsr_chnl_tx_config(fh_srvc_chnl) &&
                (value & fh_tx_config_dma_enable) != 0)
                registers[csr_fh_int_status / 4] |= fh_int_tx_mask;
        }

        void udelay(astia::u32 microseconds) override {
            delay_us += microseconds;
        }

        astia::u32 mem_value(astia::u32 address) const {
            for (astia::usz index = 0; index < mem_count; ++index) {
                if (mem[index].address == address)
                    return mem[index].value;
            }

            return 0;
        }

        astia::u32 prph_value(astia::u32 address) const {
            address &= prph_address_mask;

            for (astia::usz index = 0; index < prph_count; ++index) {
                if (prph[index].address == address)
                    return prph[index].value;
            }

            return 0;
        }

        private:
        void record_mem(astia::u32 address, astia::u32 value) {
            for (astia::usz index = 0; index < mem_count; ++index) {
                if (mem[index].address == address) {
                    mem[index].value = value;

                    return;
                }
            }

            if (mem_count < 128)
                mem[mem_count++] = {address, value};
        }

        void record_prph(astia::u32 address, astia::u32 value) {
            for (astia::usz index = 0; index < prph_count; ++index) {
                if (prph[index].address == address) {
                    prph[index].value = value;

                    return;
                }
            }

            if (prph_count < prph_max)
                prph[prph_count++] = {address, value};
        }
    };
} // namespace astia::intel8265::test
