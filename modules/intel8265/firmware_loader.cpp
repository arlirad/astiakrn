#include "firmware_loader.hpp"

#include "registers.hpp"

namespace astia::intel8265 {
    namespace {
        /// Keeps MAC access for the duration of the upload.
        struct nic_access_guard {
            explicit nic_access_guard(transport& link) : _link(link) {
                held = _link.grab_nic_access();
            }

            ~nic_access_guard() {
                if (held)
                    _link.release_nic_access();
            }

            nic_access_guard(const nic_access_guard&)            = delete;
            nic_access_guard& operator=(const nic_access_guard&) = delete;

            bool held = false;

            private:
            transport& _link;
        };
    } // namespace

    bool firmware_loader::load(const firmware_image& image) {
        nic_access_guard access(_link);

        if (!access.held)
            return false;

        // Drop any stale FH TX completion so wait_fh_tx cannot mistake it
        // for the transfer just programmed.
        _link.write(csr_fh_int_status, fh_int_tx_mask);

        _link.write_prph(prph_wfpm_gp2, 0x01010101);
        _link.write_prph(prph_release_cpu_reset, release_cpu_reset_bit);

        usz first = 0;

        if (!load_cpu(image, 1, first))
            return false;

        _link.write(fh_ucode_load_status, 0xffff);

        if (!load_cpu(image, 2, first))
            return false;

        _link.write(fh_ucode_load_status, 0xffffffff);

        return true;
    }

    bool firmware_loader::load_cpu(const firmware_image& image, u32 cpu, usz& first) {
        u32 shift  = 0;
        u32 status = 0x1;

        if (cpu == 1) {
            shift = 0;
            first = 0;
        }
        else {
            shift = 16;

            ++first;
        }

        usz index = first;

        for (; index < image.count; ++index) {
            const firmware_section& section = image.sections[index];

            if (section.offset == cpu1_cpu2_separator ||
                section.offset == paging_separator)
                break;

            if (!load_section(section.offset, section.data))
                return false;

            _link.write(fh_ucode_load_status,
                        _link.read(fh_ucode_load_status) | (status << shift));

            status = (status << 1) | 1;
        }

        first = index;

        return true;
    }

    bool firmware_loader::load_section(u32 destination, span<const u8> data) {
        for (usz offset = 0; offset < data.size(); offset += fh_tb_max_length) {
            const usz remaining = data.size() - offset;
            const usz bytes = remaining < fh_tb_max_length ? remaining : fh_tb_max_length;

            span<u8> host;

            u64 device = 0;

            if (!_dma.allocate(bytes, host, device))
                return false;

            for (usz index = 0; index < bytes; ++index) {
                host[index] = data[offset + index];
            }

            _link.program_fh(destination + static_cast<u32>(offset), device,
                             static_cast<u32>(bytes));

            const bool complete = _link.wait_fh_tx();

            _dma.release();

            if (!complete)
                return false;
        }

        return true;
    }
} // namespace astia::intel8265
