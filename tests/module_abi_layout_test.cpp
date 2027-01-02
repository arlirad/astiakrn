#include "support/test.hpp"

#include <cstddef>

#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif

#define private public
#define protected public
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/pci_irq.hpp>
#include <astia/fs/file.hpp>
#include <astia/hw/pci.hpp>
#undef protected
#undef private

namespace {
#if defined(__x86_64__) && defined(__GNUC__)
    template <typename T>
    unsigned long vtable_slot(T pointer) {
        static_assert(sizeof(pointer) == 2 * sizeof(unsigned long),
                      "expected Itanium member-function pointer layout");

        unsigned long words[2]{};

        __builtin_memcpy(words, &pointer, sizeof pointer);

        return (words[0] - 1) / sizeof(void*);
    }

    struct file_vtable_probe : astia::fs::file {
        virtual void probe_virtual_method() {}
    };

    struct blkdev_vtable_probe : astia::dev::blk::blkdev {
        virtual void probe_virtual_method() {}

        protected:
        long read_blocks(void*, astia::u32, astia::u64) override {
            return 0;
        }
    };
#endif
} // namespace

ASTIA_TEST(module_abi_layout_pins_published_vtable_slots) {
#if defined(__x86_64__) && defined(__GNUC__)
    ASTIA_CHECK(vtable_slot(&astia::fs::file::as_readable) == 6);
    ASTIA_CHECK(vtable_slot(&astia::fs::file::as_io_target) == 13);
    ASTIA_CHECK(vtable_slot(&astia::fs::file::size) == 15);
    ASTIA_CHECK(vtable_slot(&astia::fs::file::block_size) == 16);
    ASTIA_CHECK(vtable_slot(&astia::fs::file::inode) == 17);
    ASTIA_CHECK(vtable_slot(&astia::fs::file::device_name) == 37);
    ASTIA_CHECK(vtable_slot(&file_vtable_probe::probe_virtual_method) == 40);

    ASTIA_CHECK(vtable_slot(&astia::dev::blk::blkdev::submit) == 4);
    ASTIA_CHECK(vtable_slot(&astia::dev::blk::blkdev::flush) == 6);
    ASTIA_CHECK(vtable_slot(&astia::dev::blk::blkdev::locate) == 9);
    ASTIA_CHECK(vtable_slot(&blkdev_vtable_probe::probe_virtual_method) == 12);

    ASTIA_CHECK(sizeof(astia::fs::file) == 56);
    ASTIA_CHECK(__builtin_offsetof(astia::fs::file, _pending) == 8);
    ASTIA_CHECK(__builtin_offsetof(astia::fs::file, _self) == 40);
    ASTIA_CHECK(__builtin_offsetof(astia::fs::file, _self_lock) == 48);
    ASTIA_CHECK(sizeof(astia::dev::blk::blkdev) == 64);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::blk::blkdev, _size_bytes) == 48);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::blk::blkdev, _block_size) == 56);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::blk::blkdev, _has_partitions) == 60);
#endif
}

ASTIA_TEST(module_abi_layout_pins_published_pci_offsets) {
#if defined(__x86_64__)
    ASTIA_CHECK(sizeof(astia::hw::pci_device) == 704);
    ASTIA_CHECK(__builtin_offsetof(astia::hw::pci_device, interrupt) == 672);
    ASTIA_CHECK(__builtin_offsetof(astia::hw::pci_device, interrupt_blocker) == 696);
    ASTIA_CHECK(__builtin_offsetof(astia::hw::pci_device_info, value_) == 312);
    ASTIA_CHECK(__builtin_offsetof(astia::hw::pci_device_info, _driver_data) == 1016);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _device_ref) == 16);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _device) == 24);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _route) == 32);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _callback) == 64);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _polled) == 88);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _listeners) == 112);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _line) == 148);
    ASTIA_CHECK(__builtin_offsetof(astia::dev::pci_irq, _active) == 161);
#endif
}
