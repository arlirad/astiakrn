#pragma once

#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/task.hpp>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/hw/pci.hpp>
#include <astia/mm/dma_buffer.hpp>

#include "ahci_protocol.hpp"

class ahci_controller;

class ahci_block final : public astia::dev::blk::blkdev {
    public:
    ahci_block(const astia::mm::shptr<ahci_controller>& owner, astia::u64 sectors,
               astia::u32 sector_size);

    protected:
    long read_blocks(void*, astia::u32, astia::u64) override;
    long write_blocks(const void*, astia::u32, astia::u64) override;
    long submit(astia::io::request& request) override;

    private:
    astia::mm::shptr<ahci_controller> _owner;
};

class ahci_controller final {
    public:
    ahci_controller() = default;
    ~ahci_controller();

    bool probe(astia::hw::pci_device& device);
    bool detach();
    bool identify_device(astia::u8 port);
    long read_blocks(void* buffer, astia::u32 length, astia::u64 offset);
    bool selftest();

    astia::u64 capacity_bytes() const {
        return _sectors * _sector_size;
    }

    astia::u64 sectors() const {
        return _sectors;
    }

    astia::u32 sector_size() const {
        return _sector_size;
    }

    astia::u8 port() const {
        return _port;
    }

    const char* serial() const {
        return _serial;
    }

    const char* path() const {
        return _path;
    }

    void set_path(const char* path);

    astia::mm::shptr<astia::dev::device> product() const {
        return _product;
    }

    astia::mm::shptr<astia::dev::device_file> file() const {
        return _file;
    }

    astia::fs::device_node_handle node() const {
        return _node;
    }

    void set_product(const astia::mm::shptr<astia::dev::device>& product) {
        _product = product;
    }

    void set_file(const astia::mm::shptr<astia::dev::device_file>& file) {
        _file = file;
    }

    void set_node(astia::fs::device_node_handle node) {
        _node = node;
    }

    void clear_node() {
        _node = {};
    }

    private:
    bool enable_dma(astia::hw::pci_device& device);
    bool initialize_port(astia::u8 port);
    bool stop_port(volatile astia::core::le<astia::u32>* command);
    bool wait_command_clear(volatile astia::core::le<astia::u32>* command,
                            astia::u32                            mask);
    volatile astia::core::le<astia::u32>* reg(astia::u32 offset) const;
    volatile astia::core::le<astia::u32>* port_reg(astia::u8  port,
                                                   astia::u32 offset) const;

    astia::hw::pci_device*                    _pci = nullptr;
    astia::hw::pci_mmio_region                _bar;
    astia::mm::dma_buffer                     _command_list;
    astia::mm::dma_buffer                     _received_fis;
    astia::mm::dma_buffer                     _command_table;
    astia::mm::dma_buffer                     _identify;
    astia::mm::shptr<astia::dev::device>      _product;
    astia::mm::shptr<astia::dev::device_file> _file;
    astia::fs::device_node_handle             _node{};
    astia::u8                                 _port        = 0xff;
    astia::u64                                _sectors     = 0;
    astia::u32                                _sector_size = 0;
    char                                      _serial[21]{};
    char                                      _path[32]{};
    bool                                      _dma_64     = false;
    bool                                      _bus_master = false;
    bool                                      _failed     = false;
    astia::core::spinlock                     _io_lock;
    astia::mm::dma_buffer                     _data;
};
