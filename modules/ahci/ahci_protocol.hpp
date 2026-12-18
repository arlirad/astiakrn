#pragma once

#include <astia/common.hpp>
#include <astia/core/endian.hpp>
#include <astia/hw/pci.hpp>
#include <astia/mm/dma_buffer.hpp>

namespace astia::ahci {
    constexpr u8 pci_class_mass_storage = 0x01;
    constexpr u8 pci_subclass_sata      = 0x06;
    constexpr u8 pci_programming_ahci   = 0x01;

    constexpr u32 hba_port_base = 0x100;
    constexpr u32 hba_port_size = 0x80;

    constexpr u32 hba_cap = 0x00;
    constexpr u32 hba_ghc = 0x04;
    constexpr u32 hba_is  = 0x08;
    constexpr u32 hba_pi  = 0x0c;

    constexpr u32 port_clb  = 0x00;
    constexpr u32 port_clbu = 0x04;
    constexpr u32 port_fb   = 0x08;
    constexpr u32 port_fbu  = 0x0c;
    constexpr u32 port_is   = 0x10;
    constexpr u32 port_ie   = 0x14;
    constexpr u32 port_cmd  = 0x18;
    constexpr u32 port_tfd  = 0x20;
    constexpr u32 port_sig  = 0x24;
    constexpr u32 port_ssts = 0x28;
    constexpr u32 port_serr = 0x30;
    constexpr u32 port_ci   = 0x38;

    constexpr u32 ghc_ae = 1u << 31;
    constexpr u32 ghc_ie = 1u << 1;

    constexpr u32 port_cmd_st  = 1u << 0;
    constexpr u32 port_cmd_fre = 1u << 4;
    constexpr u32 port_cmd_fr  = 1u << 14;
    constexpr u32 port_cmd_cr  = 1u << 15;

    constexpr u32 port_tfd_bsy = 1u << 7;
    constexpr u32 port_tfd_drq = 1u << 3;
    constexpr u32 port_tfd_err = 1u << 0;

    constexpr u32 port_is_dhrs = 1u << 0;
    constexpr u32 port_is_pss  = 1u << 1;
    constexpr u32 port_is_dps  = 1u << 5;
    constexpr u32 port_is_hbfs = 1u << 29;
    constexpr u32 port_is_hbds = 1u << 28;
    constexpr u32 port_is_ifs  = 1u << 27;
    constexpr u32 port_is_tfes = 1u << 30;

    constexpr u32 sata_device_signature = 0x00000101;
    constexpr u8  fis_type_reg_h2d      = 0x27;
    constexpr u8  ata_identify_device   = 0xec;
    constexpr u8  ata_read_dma_ext      = 0x25;
    constexpr u8  fis_device_lba        = 0x40;

    struct alignas(32) command_header {
        u32 flags               = 0;
        u32 byte_count          = 0;
        u32 command_table       = 0;
        u32 command_table_upper = 0;
        u32 reserved[4]{};
    };
    static_assert(sizeof(command_header) == 32);

    struct alignas(256) received_fis {
        u8 bytes[256]{};
    };
    static_assert(sizeof(received_fis) == 256);

    struct alignas(128) command_table {
        u8  command_fis[64]{};
        u8  atapi[16]{};
        u8  reserved[48]{};
        u32 data_base            = 0;
        u32 data_base_upper      = 0;
        u32 reserved_prd         = 0;
        u32 byte_count_interrupt = 0;
        u8  reserved_tail[240]{};
    };
    static_assert(sizeof(command_table) == 384);

    struct identify_geometry {
        u64 sectors     = 0;
        u32 sector_size = 512;
    };

    inline u32 port_offset(u8 port, u32 offset) {
        return hba_port_base + static_cast<u32>(port) * hba_port_size + offset;
    }

    inline bool pci_match(const hw::pci_device* device) {
        return device != nullptr && device->class_code == pci_class_mass_storage &&
               device->subclass == pci_subclass_sata &&
               device->programming_interface == pci_programming_ahci &&
               device->bar_count > 5 && device->bars[5].present && !device->bars[5].io;
    }

    inline u32 identify_word(const u16* words, u32 index) {
        return words[index];
    }

    inline bool identify_geometry_of(const u16* words, identify_geometry& geometry) {
        if (words == nullptr)
            return false;

        geometry = {};

        const u16 words_per_sector = words[106];

        if ((words_per_sector & (1u << 14)) != 0 &&
            (words_per_sector & (1u << 15)) == 0 &&
            (words_per_sector & (1u << 12)) != 0) {
            const u32 logical_words =
                static_cast<u32>(words[117]) | (static_cast<u32>(words[118]) << 16);
            if (logical_words != 0)
                geometry.sector_size = logical_words * 2u;
        }

        const bool lba48_valid     = (words[83] & 0xc000u) == 0x4000u;
        const bool lba48_supported = (words[83] & (1u << 10)) != 0;

        if (lba48_valid && lba48_supported)
            geometry.sectors = static_cast<u64>(words[100]) |
                               (static_cast<u64>(words[101]) << 16) |
                               (static_cast<u64>(words[102]) << 32) |
                               (static_cast<u64>(words[103]) << 48);

        if (geometry.sectors == 0)
            geometry.sectors =
                static_cast<u64>(words[60]) | (static_cast<u64>(words[61]) << 16);

        return geometry.sectors != 0 && geometry.sector_size >= 512 &&
               (geometry.sector_size & (geometry.sector_size - 1u)) == 0;
    }

    inline void identify_serial_of(const u16* words, char (&serial)[21]) {
        for (u32 index = 0; index < 10; ++index) {
            const u16 word = words[10 + index];

            serial[index * 2]     = static_cast<char>(word >> 8);
            serial[index * 2 + 1] = static_cast<char>(word & 0xff);
        }

        serial[20] = '\0';

        for (u32 index = 19; index != 0 && serial[index] == ' '; --index) {
            serial[index] = '\0';
        }
    }
} // namespace astia::ahci
