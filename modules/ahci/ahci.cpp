#include "ahci.hpp"

#include <astia/error.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>

namespace {
    using ahci_logs = astia::log::context<"ahci">;
}

ahci_block::ahci_block(const astia::mm::shptr<ahci_controller>& owner, astia::u64 sectors,
                       astia::u32 sector_size)
    : blkdev("ahci", sectors * sector_size, sector_size), _owner(owner) {}

void ahci_controller::set_path(const char* path) {
    astia::u32 index = 0;

    while (index + 1 < sizeof _path && path != nullptr && path[index] != '\0') {
        _path[index] = path[index];

        ++index;
    }

    _path[index] = '\0';
}

long ahci_block::read_blocks(void* buffer, astia::u32 length, astia::u64 offset) {
    return _owner ? _owner->read_blocks(buffer, length, offset) : -ENODEV;
}

long ahci_block::write_blocks(const void*, astia::u32, astia::u64) {
    return -EROFS;
}

long ahci_block::submit(astia::io::request& request) {
    if (!request.uncached())
        return blkdev::submit(request);

    const long result =
        request.direction() == astia::io::direction::input
            ? read_blocks(request.buffer(), request.length(), request.offset())
            : write_blocks(request.buffer(), request.length(), request.offset());
    if (result >= 0)
        request.complete(true);

    return result;
}

volatile astia::core::le<astia::u32>* ahci_controller::reg(astia::u32 offset) const {
    return reinterpret_cast<volatile astia::core::le<astia::u32>*>(
        reinterpret_cast<volatile astia::u8*>(_bar.base()) + offset);
}

volatile astia::core::le<astia::u32>* ahci_controller::port_reg(astia::u8  port,
                                                                astia::u32 offset) const {
    return reg(astia::ahci::port_offset(port, offset));
}

bool ahci_controller::wait_command_clear(volatile astia::core::le<astia::u32>* command,
                                         astia::u32                            mask) {
    for (astia::u32 spin = 0; spin < 1000000; ++spin) {
        if ((*command & mask) == 0)
            return true;
    }

    return false;
}

bool ahci_controller::stop_port(volatile astia::core::le<astia::u32>* command) {
    *command = static_cast<astia::u32>(*command) & ~astia::ahci::port_cmd_st;

    if (!wait_command_clear(command, astia::ahci::port_cmd_cr))
        return false;

    *command = static_cast<astia::u32>(*command) & ~astia::ahci::port_cmd_fre;

    return wait_command_clear(command, astia::ahci::port_cmd_fr);
}

bool ahci_controller::enable_dma(astia::hw::pci_device& device) {
    if (!astia::hw::pci_enable_bus_master(&device))
        return false;

    _pci        = &device;
    _bus_master = true;

    return true;
}

bool ahci_controller::initialize_port(astia::u8 port) {
    auto* command = port_reg(port, astia::ahci::port_cmd);
    auto* ci      = port_reg(port, astia::ahci::port_ci);

    if (!stop_port(command))
        return false;

    if ((*port_reg(port, astia::ahci::port_tfd) &
         (astia::ahci::port_tfd_bsy | astia::ahci::port_tfd_drq)) != 0)
        return false;

    if (*ci != 0)
        return false;

    const astia::u64 physical_limit =
        _dma_64 ? astia::mm::dma_buffer::no_physical_limit : UINT32_MAX;

    if (!_command_list.allocate(1, true, physical_limit) ||
        !_received_fis.allocate(1, true, physical_limit) ||
        !_command_table.allocate(1, true, physical_limit) ||
        !_identify.allocate(1, true, physical_limit) ||
        !_data.allocate(1, true, physical_limit))
        return false;

    *port_reg(port, astia::ahci::port_clb) =
        static_cast<astia::u32>(_command_list.physical());
    *port_reg(port, astia::ahci::port_clbu) =
        static_cast<astia::u32>(_command_list.physical() >> 32);
    *port_reg(port, astia::ahci::port_fb) =
        static_cast<astia::u32>(_received_fis.physical());
    *port_reg(port, astia::ahci::port_fbu) =
        static_cast<astia::u32>(_received_fis.physical() >> 32);
    *port_reg(port, astia::ahci::port_is)   = ~astia::u32{};
    *port_reg(port, astia::ahci::port_serr) = ~astia::u32{};
    *port_reg(port, astia::ahci::port_ie)   = 0;

    auto* header = static_cast<astia::ahci::command_header*>(_command_list.data());

    header[0]               = {};
    header[0].flags         = 5u | (1u << 16);
    header[0].command_table = static_cast<astia::u32>(_command_table.physical());
    header[0].command_table_upper =
        static_cast<astia::u32>(_command_table.physical() >> 32);

    auto* table = static_cast<astia::ahci::command_table*>(_command_table.data());

    table[0]                      = {};
    table[0].data_base            = static_cast<astia::u32>(_identify.physical());
    table[0].data_base_upper      = static_cast<astia::u32>(_identify.physical() >> 32);
    table[0].byte_count_interrupt = 511u | (1u << 31);

    auto* fis = table[0].command_fis;

    fis[0] = astia::ahci::fis_type_reg_h2d;
    fis[1] = 0x80;
    fis[2] = astia::ahci::ata_identify_device;

    if ((*port_reg(port, astia::ahci::port_tfd) &
         (astia::ahci::port_tfd_bsy | astia::ahci::port_tfd_drq)) != 0 ||
        *ci != 0)
        return false;

    *command = static_cast<astia::u32>(*command) | astia::ahci::port_cmd_fre |
               astia::ahci::port_cmd_st;

    _port = port;

    if (identify_device(port))
        return true;

    if (!stop_port(command))
        return false;

    *port_reg(port, astia::ahci::port_clb)  = 0;
    *port_reg(port, astia::ahci::port_clbu) = 0;
    *port_reg(port, astia::ahci::port_fb)   = 0;
    *port_reg(port, astia::ahci::port_fbu)  = 0;

    _identify.release();
    _data.release();
    _command_table.release();
    _received_fis.release();
    _command_list.release();

    _port = 0xff;

    return false;
}

bool ahci_controller::identify_device(astia::u8 port) {
    auto* ci = port_reg(port, astia::ahci::port_ci);

    *port_reg(port, astia::ahci::port_is) = ~astia::u32{};

    bool ready = false;

    for (astia::u32 spin = 0; spin < 1000000; ++spin) {
        if ((*port_reg(port, astia::ahci::port_tfd) &
             (astia::ahci::port_tfd_bsy | astia::ahci::port_tfd_drq)) == 0) {
            ready = true;

            break;
        }

        asm volatile("pause");
    }

    if (!ready)
        return false;

    *ci = static_cast<astia::u32>(*ci) | 1u;

    for (astia::u32 spin = 0; spin < 1000000; ++spin) {
        const astia::u32 status    = *port_reg(port, astia::ahci::port_is);
        const astia::u32 task_file = *port_reg(port, astia::ahci::port_tfd);

        if ((status & (astia::ahci::port_is_hbfs | astia::ahci::port_is_hbds |
                       astia::ahci::port_is_ifs | astia::ahci::port_is_tfes)) != 0 ||
            (task_file & astia::ahci::port_tfd_err) != 0)
            return false;

        if ((*ci & 1u) == 0) {
            astia::ahci::identify_geometry geometry{};

            if (!astia::ahci::identify_geometry_of(
                    static_cast<const astia::u16*>(_identify.data()), geometry))
                return false;

            _sectors     = geometry.sectors;
            _sector_size = geometry.sector_size;

            astia::ahci::identify_serial_of(
                static_cast<const astia::u16*>(_identify.data()), _serial);

            *port_reg(port, astia::ahci::port_is) = ~astia::u32{};

            return true;
        }

        asm volatile("pause");
    }

    return false;
}

long ahci_controller::read_blocks(void* buffer, astia::u32 length, astia::u64 offset) {
    astia::arch::interrupt_spinlock_guard guard(_io_lock);

    if (!_bar)
        return -ENODEV;

    if (_failed)
        return -EIO;

    if (buffer == nullptr || length == 0 || length > astia::mm::page_size ||
        _sector_size == 0 || offset % _sector_size != 0 || length % _sector_size != 0 ||
        offset > capacity_bytes() || length > capacity_bytes() - offset)
        return -EINVAL;

    auto* command = port_reg(_port, astia::ahci::port_cmd);
    auto* ci      = port_reg(_port, astia::ahci::port_ci);
    auto* status  = port_reg(_port, astia::ahci::port_is);
    auto* tfd     = port_reg(_port, astia::ahci::port_tfd);

    if (*ci != 0 || (*tfd & (astia::ahci::port_tfd_bsy | astia::ahci::port_tfd_drq)) != 0)
        return -EBUSY;

    auto* header = static_cast<astia::ahci::command_header*>(_command_list.data());
    auto* table  = static_cast<astia::ahci::command_table*>(_command_table.data());

    header[0]               = {};
    header[0].flags         = 5u | (1u << 16);
    header[0].command_table = static_cast<astia::u32>(_command_table.physical());
    header[0].command_table_upper =
        static_cast<astia::u32>(_command_table.physical() >> 32);
    table[0]                      = {};
    table[0].data_base            = static_cast<astia::u32>(_data.physical());
    table[0].data_base_upper      = static_cast<astia::u32>(_data.physical() >> 32);
    table[0].byte_count_interrupt = (length - 1u) | (1u << 31);

    auto* fis = table[0].command_fis;

    fis[0] = astia::ahci::fis_type_reg_h2d;
    fis[1] = 0x80;
    fis[2] = astia::ahci::ata_read_dma_ext;

    const astia::u64 lba = offset / _sector_size;

    fis[4]  = static_cast<astia::u8>(lba);
    fis[5]  = static_cast<astia::u8>(lba >> 8);
    fis[6]  = static_cast<astia::u8>(lba >> 16);
    fis[8]  = static_cast<astia::u8>(lba >> 24);
    fis[9]  = static_cast<astia::u8>(lba >> 32);
    fis[10] = static_cast<astia::u8>(lba >> 40);
    fis[7]  = astia::ahci::fis_device_lba;

    const astia::u16 count = static_cast<astia::u16>(length / _sector_size);

    fis[12] = static_cast<astia::u8>(count);
    fis[13] = static_cast<astia::u8>(count >> 8);

    if ((*tfd & (astia::ahci::port_tfd_bsy | astia::ahci::port_tfd_drq)) != 0 || *ci != 0)
        return -EBUSY;

    *status  = ~astia::u32{};
    *command = static_cast<astia::u32>(*command) | astia::ahci::port_cmd_fre |
               astia::ahci::port_cmd_st;
    *ci = static_cast<astia::u32>(*ci) | 1u;

    for (astia::u32 spin = 0; spin < 1000000; ++spin) {
        const astia::u32 port_status = *status;

        if ((port_status & (astia::ahci::port_is_hbfs | astia::ahci::port_is_hbds |
                            astia::ahci::port_is_ifs | astia::ahci::port_is_tfes)) != 0 ||
            (*tfd & astia::ahci::port_tfd_err) != 0) {
            _failed = true;

            ahci_logs::warning("read error is=%x tfd=%x ci=%x", port_status,
                               static_cast<astia::u32>(*tfd),
                               static_cast<astia::u32>(*ci));

            return -EIO;
        }

        if ((*ci & 1u) == 0) {
            if (header[0].byte_count != length) {
                _failed = true;

                ahci_logs::warning("read byte_count=%u expected=%u", header[0].byte_count,
                                   length);

                return -EIO;
            }

            const auto* source = static_cast<const astia::u8*>(_data.data());
            auto*       target = static_cast<astia::u8*>(buffer);

            for (astia::u32 index = 0; index < length; ++index) {
                target[index] = source[index];
            }

            *status = ~astia::u32{};

            return static_cast<long>(length);
        }

        asm volatile("pause");
    }

    _failed = true;

    return -ETIMEDOUT;
}

bool ahci_controller::selftest() {
    astia::u8 sector[512]{};

    if (read_blocks(sector, sizeof sector, 0) != sizeof sector) {
        ahci_logs::warning("%s", "read selftest command failed");

        return false;
    }

    static constexpr char marker[] = "ASTIA_AHCI_READ";

    for (astia::u32 index = 0; index < sizeof marker - 1; ++index) {
        if (sector[index] != static_cast<astia::u8>(marker[index])) {
            ahci_logs::warning("read marker mismatch index=%u value=%x", index,
                               sector[index]);

            return false;
        }
    }

    return true;
}

bool ahci_controller::probe(astia::hw::pci_device& device) {
    if (!astia::ahci::pci_match(&device) || !enable_dma(device) ||
        !_bar.acquire(device, 5))
        return false;

    const astia::u32 capabilities = *reg(astia::ahci::hba_cap);

    _dma_64 = (capabilities & (1u << 31)) != 0;
    *reg(astia::ahci::hba_ghc) =
        (static_cast<astia::u32>(*reg(astia::ahci::hba_ghc)) | astia::ahci::ghc_ae) &
        ~astia::ahci::ghc_ie;

    const astia::u32 implemented = *reg(astia::ahci::hba_pi);

    *reg(astia::ahci::hba_is) = ~astia::u32{};

    for (astia::u8 port = 0; port < 32; ++port) {
        if ((implemented & (1u << port)) == 0)
            continue;

        *port_reg(port, astia::ahci::port_ie) = 0;
        *port_reg(port, astia::ahci::port_is) = ~astia::u32{};

        const astia::u32 status = *port_reg(port, astia::ahci::port_ssts);

        if ((status & 0x0f) != 3 || ((status >> 8) & 0x0f) == 0)
            continue;

        if (*port_reg(port, astia::ahci::port_sig) != astia::ahci::sata_device_signature)
            continue;

        return initialize_port(port);
    }

    return false;
}

bool ahci_controller::detach() {
    astia::arch::interrupt_spinlock_guard io_guard(_io_lock);

    bool result = true;

    if (_port != 0xff && _bar) {
        auto* command = port_reg(_port, astia::ahci::port_cmd);

        if (!stop_port(command))
            result = false;

        *port_reg(_port, astia::ahci::port_ie)   = 0;
        *port_reg(_port, astia::ahci::port_clb)  = 0;
        *port_reg(_port, astia::ahci::port_clbu) = 0;
        *port_reg(_port, astia::ahci::port_fb)   = 0;
        *port_reg(_port, astia::ahci::port_fbu)  = 0;
    }

    if (_bus_master && _pci != nullptr) {
        if (!astia::hw::pci_disable_bus_master(_pci))
            result = false;
        else
            _bus_master = false;
    }

    if (!_bus_master) {
        _data.release();
        _identify.release();
        _command_table.release();
        _received_fis.release();
        _command_list.release();

        _port = 0xff;
    }

    if (_bar && !_bus_master && !_bar.release())
        result = false;

    if (!_bar && !_bus_master)
        _pci = nullptr;

    return result && !_bus_master && !_bar;
}

ahci_controller::~ahci_controller() {
    (void) detach();
}
