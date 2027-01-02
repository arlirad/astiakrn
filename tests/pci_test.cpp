#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/pci_config.hpp>
#include <astia/dev/driver.hpp>
#include <astia/dev/mmio.hpp>
#include <astia/di/context.hpp>
#include <astia/hw/mmio_window.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/pci_ecam.hpp>
#include <astia/log.hpp>
#include <astia/mm/address_space.hpp>

#include "task_host.hpp"
#include "test.hpp"

#include <cstdio>
using astia::operator""_mib;

namespace {
    constexpr astia::u64 default_mmio_window_base  = 0xFFFFC00000000000ull;
    constexpr astia::u64 default_mmio_window_limit = 0xFFFFF00000000000ull;

    bool                              fake_page_map_ready   = false;
    astia::u32                        fake_unmap_count      = 0;
    astia::u32                        fake_map_calls        = 0;
    astia::u32                        fake_reserve_calls    = 0;
    astia::u32                        fake_release_calls    = 0;
    astia::u32                        fake_invalid_release  = 0;
    astia::u32                        fake_map_fail_on_call = ~astia::u32{0};
    astia::u32                        fake_pci_map_calls    = 0;
    astia::u32                        fake_pci_unmap_calls  = 0;
    bool                              fake_pci_map_result   = true;
    bool                              fake_pci_malformed_va = false;
    bool                              fake_release_result   = true;
    astia::u64                        fake_last_map_va      = 0;
    astia::u64                        fake_window_base      = default_mmio_window_base;
    astia::u64                        fake_window_limit     = default_mmio_window_limit;
    astia::arch::mmio_conflict_status fake_conflict_status =
        astia::arch::mmio_conflict_status::absent;
    astia::arch::mmio_reserve_result fake_reserve_result =
        astia::arch::mmio_reserve_result::ok;
    astia::arch::page_map fake_page_map;

    struct fake_owner {
        astia::u64 first = 0;
        astia::u64 last  = 0;
        astia::u64 va    = 0;
        astia::u64 size  = 0;
        bool       pci   = false;
        bool       used  = false;
    };

    constexpr astia::usz fake_owner_limit = 8;
    fake_owner           fake_owners[fake_owner_limit]{};

    void reset_fake_owners() {
        for (auto& owner : fake_owners) {
            owner = {};
        }

        fake_page_map_ready   = false;
        fake_unmap_count      = 0;
        fake_map_calls        = 0;
        fake_reserve_calls    = 0;
        fake_release_calls    = 0;
        fake_invalid_release  = 0;
        fake_map_fail_on_call = ~astia::u32{0};
        fake_conflict_status  = astia::arch::mmio_conflict_status::absent;
        fake_reserve_result   = astia::arch::mmio_reserve_result::ok;
        fake_pci_map_calls    = 0;
        fake_pci_unmap_calls  = 0;
        fake_pci_map_result   = true;
        fake_pci_malformed_va = false;
        fake_release_result   = true;
        fake_last_map_va      = 0;
        fake_window_base      = default_mmio_window_base;
        fake_window_limit     = default_mmio_window_limit;

        astia::di::current().resolve<astia::hw::mmio_window_allocator>()->configure(
            fake_window_base, fake_window_limit);
    }

    void use_mmio_window(astia::u64 pages) {
        fake_window_limit = fake_window_base + pages * astia::mm::page_size;

        astia::di::current().resolve<astia::hw::mmio_window_allocator>()->configure(
            fake_window_base, fake_window_limit);
    }

    astia::hw::mmio_window_allocator& window() {
        return *astia::di::current().resolve<astia::hw::mmio_window_allocator>();
    }

    bool fake_overlap(astia::u64 first, astia::u64 last, astia::u64 other_first,
                      astia::u64 other_last) {
        return first <= other_last && other_first <= last;
    }

    struct fake_pci {
        astia::u16 command    = 0;
        bool       probe_low  = false;
        bool       probe_high = false;

        bool selected(astia::arch::pci_bdf address) const {
            return address.bus == 0 && address.device == 1 && address.function == 0;
        }

        astia::u32 bar(astia::u8 offset) const {
            switch (offset) {
            case 0x10:
                return probe_low ? 0xfffff000u : 0x80000000u;
            case 0x14:
                return probe_low ? 0xffffffe1u : 0x0000c001u;
            case 0x18:
                return probe_low ? 0xfffff004u : 0x00000004u;
            case 0x1c:
                return probe_high ? 0xffffffffu : 0x00000001u;
            default:
                return 0;
            }
        }

        astia::u32 read(astia::arch::pci_bdf address, astia::u8 offset) const {
            if (!selected(address))
                return ~astia::u32{0};

            switch (offset) {
            case 0x00:
                return 0x56781234u;
            case 0x04:
                return command;
            case 0x08:
                return 0x01060201u;
            case 0x10:
            case 0x14:
            case 0x18:
            case 0x1c:
                return bar(offset);
            default:
                return 0;
            }
        }

        void write(astia::arch::pci_bdf address, astia::u8 offset, astia::u32 value) {
            if (!selected(address))
                return;

            if (offset == 0x10 || offset == 0x14 || offset == 0x18)
                probe_low = value == ~astia::u32{0};

            if (offset == 0x1c)
                probe_high = value == ~astia::u32{0};

            if (offset == 0x04)
                command = static_cast<astia::u16>(value);
        }
    };

    fake_pci state;
    unsigned mmio_maps   = 0;
    unsigned mmio_unmaps = 0;

    // A configurable multi-function host bridge: real BAR sizing semantics
    // (write all ones, read the mask, restore the value) so the assignment
    // path is exercised through the same probe code as hardware.
    constexpr astia::u32 fake_function_limit = 8;
    constexpr astia::u32 fake_slot_limit     = 6;

    struct fake_bar_slot {
        astia::u32 value   = 0;
        astia::u32 mask    = 0;
        bool       probing = false;
    };

    struct fake_function {
        astia::arch::pci_bdf bdf{};
        astia::u16           vendor_id = 0x1234;
        astia::u16           device_id = 0x5678;
        astia::u8            header    = 0;
        astia::u16           command   = 0;
        fake_bar_slot        bars[fake_slot_limit];
    };

    struct fake_host_bridge {
        fake_function functions[fake_function_limit]{};
        astia::u32    count = 0;

        fake_function& add(astia::u8 device, astia::u8 function) {
            fake_function& value = functions[count++];

            value.bdf = {0, device, function};

            return value;
        }

        fake_function* find(astia::arch::pci_bdf address) {
            for (astia::u32 index = 0; index < count; ++index) {
                if (functions[index].bdf.bus == address.bus &&
                    functions[index].bdf.device == address.device &&
                    functions[index].bdf.function == address.function)
                    return &functions[index];
            }

            return nullptr;
        }
    };

    fake_host_bridge host_bridge;

    void reset_host_bridge() {
        host_bridge = {};

        astia::di::current().resolve<astia::hw::pci_registry>()->clear();
        astia::hw::pci_reset_bar_windows();
        astia::hw::pci_reset_config_backend();
    }

    void add_memory_bar(fake_function& function, astia::u8 index, astia::u32 size,
                        bool is_64bit = false, bool prefetchable = false) {
        function.bars[index].mask  = ~(size - 1u) & 0xfffffff0u;
        function.bars[index].value = (is_64bit ? 0x4u : 0u) | (prefetchable ? 0x8u : 0u);

        if (is_64bit)
            function.bars[index + 1].mask = 0xffffffffu;
    }

    void add_io_bar(fake_function& function, astia::u8 index, astia::u32 size) {
        function.bars[index].mask  = (~(size - 1u) & 0xfffffffcu) | 1u;
        function.bars[index].value = 1u;
    }

    astia::u32 host_bridge_read(astia::arch::pci_bdf address, astia::u16 offset) {
        fake_function* function = host_bridge.find(address);

        if (function == nullptr || offset > 0xffcu || (offset & 3u) != 0)
            return ~astia::u32{0};

        switch (offset) {
        case 0x00:
            return static_cast<astia::u32>(function->vendor_id) |
                   (static_cast<astia::u32>(function->device_id) << 16);
        case 0x04:
            return function->command;
        case 0x08:
            return 0x01060201u;
        case 0x0c:
            return static_cast<astia::u32>(function->header) << 16;
        case 0x3c:
            return 0xffu;
        default:
            break;
        }

        if (offset >= 0x10 && offset < 0x10 + fake_slot_limit * 4) {
            const fake_bar_slot& bar = function->bars[(offset - 0x10) / 4];

            return bar.probing ? bar.mask : bar.value;
        }

        return 0;
    }

    void host_bridge_write(astia::arch::pci_bdf address, astia::u16 offset,
                           astia::u32 value) {
        fake_function* function = host_bridge.find(address);

        if (function == nullptr || offset > 0xffcu || (offset & 3u) != 0)
            return;

        if (offset == 0x04) {
            function->command = static_cast<astia::u16>(value & 0xffffu);

            return;
        }

        if (offset < 0x10 || offset >= 0x10 + fake_slot_limit * 4)
            return;

        fake_bar_slot& bar = function->bars[(offset - 0x10) / 4];

        if (value == ~astia::u32{0}) {
            bar.probing = true;
        }
        else {
            bar.probing = false;
            bar.value   = value;
        }
    }

    bool enumerate_host_bridge(astia::u32 expected) {
        if (!astia::hw::pci_set_config_backend({host_bridge_read, host_bridge_write}))
            return false;

        astia::u32 count = 0;

        return astia_test::run_task(astia::hw::pci_enumerate(), count) &&
               count == expected;
    }

    class capture_driver final : public astia::hw::driver {
        public:
        const char* name() const override {
            return "capture";
        }

        bool match(const astia::hw::device_info&) const override {
            return true;
        }

        astia::core::task<astia::i64>
        probe(const astia::hw::device_info& value) override {
            const auto* pci = astia::hw::pci_device_info::get(value);
            if (pci != nullptr)
                captured = pci->device();
            co_return pci != nullptr ? 0 : -ENODEV;
        }

        astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
            co_return 0;
        }

        astia::core::task<void> stop(const astia::hw::device_info&) override {
            co_return astia::error_t::enone;
        }

        astia::core::task<void> remove(const astia::hw::device_info&) override {
            co_return astia::error_t::enone;
        }

        astia::hw::pci_device captured{};
    };

    capture_driver capture;

    bool map_mmio(astia::u64, astia::u64, bool, astia::arch::pci_mmio_mapping& mapping) {
        ++mmio_maps;

        mapping.mapped_base     = 0xffffc00000001000ull;
        mapping.virtual_address = 0xffffc00000001000ull;

        return true;
    }

    void unmap_mmio(astia::u64, astia::u64) {
        ++mmio_unmaps;
    }

    alignas(astia::mm::page_size) astia::u8 ecam_memory[2_mib]{};
    astia::u32 ecam_map_calls       = 0;
    astia::u32 ecam_unmap_calls     = 0;
    astia::u32 ecam_map_fail_at     = 0;
    astia::u32 ecam_invalid_va_at   = 0;
    astia::u8  ecam_invalid_va_mode = 0;
    astia::u64 ecam_unmap_va        = 0;

    bool map_ecam(astia::u64, astia::u64 size, astia::u64& virtual_address) {
        ++ecam_map_calls;

        if ((ecam_map_fail_at != 0 && ecam_map_calls >= ecam_map_fail_at) ||
            size > sizeof(ecam_memory))
            return false;

        virtual_address = reinterpret_cast<astia::u64>(ecam_memory);

        if (ecam_invalid_va_at != 0 && ecam_map_calls == ecam_invalid_va_at) {
            switch (ecam_invalid_va_mode) {
            case 1:
                virtual_address = 0;

                break;
            case 2:
                ++virtual_address;

                break;
            case 3:
                virtual_address = ~astia::u64{0};

                break;
            default:
                break;
            }
        }

        return true;
    }

    void unmap_ecam(astia::u64 virtual_address, astia::u64) {
        ++ecam_unmap_calls;

        ecam_unmap_va = virtual_address;
    }

    void reset_ecam_fixture() {
        astia::hw::pci_ecam_reset();

        for (auto& byte : ecam_memory) {
            byte = 0;
        }

        ecam_map_calls       = 0;
        ecam_unmap_calls     = 0;
        ecam_map_fail_at     = 0;
        ecam_invalid_va_at   = 0;
        ecam_invalid_va_mode = 0;
        ecam_unmap_va        = 0;
    }

    /// Stand-in for a driver that owns one generic MMIO mapping per BAR: the
    /// set must be released together when the driver goes away.
    class fake_mmio_device {
        public:
        static constexpr astia::usz capacity = 4;

        bool attach(astia::u64 physical) {
            if (_count == capacity)
                return false;

            auto mapping = astia::hw::mmio_mapping::map(physical, astia::mm::page_size);
            if (!mapping)
                return false;

            _bars[_count++] = static_cast<astia::hw::mmio_mapping&&>(mapping.value);

            return true;
        }

        void release_all() {
            for (astia::usz i = 0; i < _count; ++i) {
                (void) _bars[i].release();
            }

            _count = 0;
        }

        astia::usz count() const {
            return _count;
        }

        astia::usz live() const {
            astia::usz released = 0;

            for (astia::usz i = 0; i < _count; ++i) {
                released += _bars[i].valid() ? 1 : 0;
            }

            return released;
        }

        private:
        astia::hw::mmio_mapping _bars[capacity]{};
        astia::usz              _count = 0;
    };
} // namespace

namespace astia::arch {
    const u64 kernel_base = 0xFFFF800000000000ull;

    mmio_window_bounds mmio_window() {
        return {fake_window_base, fake_window_limit};
    }

    u32 pci_config_read32(pci_bdf address, u16 offset) {
        if (offset > 0xfcu || (offset & 3u) != 0)
            return ~u32{0};

        return state.read(address, static_cast<u8>(offset));
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        if (offset > 0xfcu || (offset & 3u) != 0)
            return;

        state.write(address, static_cast<u8>(offset), value);
    }

    mmio_conflict_status mmio_conflict_status_of(u64 base, u64 mapped_bytes) {
        if (fake_conflict_status != mmio_conflict_status::absent)
            return fake_conflict_status;

        if (mapped_bytes == 0)
            return mmio_conflict_status::absent;

        const u64 first = base & ~static_cast<u64>(mm::page_mask);
        const u64 last  = (base + mapped_bytes - 1) & ~static_cast<u64>(mm::page_mask);

        for (const auto& owner : fake_owners) {
            if (owner.used && fake_overlap(first, last, owner.first, owner.last))
                return owner.pci ? mmio_conflict_status::pci_owned
                                 : mmio_conflict_status::generic_owned;
        }

        return mmio_conflict_status::absent;
    }

    mmio_reserve_result mmio_reserve_generic(u64 base, u64 mapped_bytes,
                                             u64 virtual_address) {
        ++fake_reserve_calls;

        if (fake_reserve_result != mmio_reserve_result::ok)
            return fake_reserve_result;

        const u64 first = base & ~static_cast<u64>(mm::page_mask);
        const u64 last  = (base + mapped_bytes - 1) & ~static_cast<u64>(mm::page_mask);

        for (const auto& owner : fake_owners) {
            if (owner.used && fake_overlap(first, last, owner.first, owner.last))
                return mmio_reserve_result::busy;
        }

        for (auto& owner : fake_owners) {
            if (owner.used)
                continue;

            owner = {first, last, virtual_address, mapped_bytes, false, true};

            return mmio_reserve_result::ok;
        }

        return mmio_reserve_result::full;
    }

    bool mmio_release_generic(u64 virtual_address, u64 mapped_bytes) {
        ++fake_release_calls;

        if (mapped_bytes == 0)
            ++fake_invalid_release;

        if (!fake_release_result)
            return false;

        for (auto& owner : fake_owners) {
            if (owner.used && !owner.pci && owner.va == virtual_address &&
                owner.size == mapped_bytes) {
                owner = {};

                return true;
            }
        }

        return false;
    }

    bool pci_mmio_map(u64 physical, u64, bool, arch::pci_mmio_mapping& mapping) {
        ++fake_pci_map_calls;

        mapping = {};

        if (!fake_pci_map_result)
            return false;

        if (fake_pci_malformed_va)
            return true;

        mapping.physical    = physical;
        mapping.mapped_base = kernel_base + (physical & ~static_cast<u64>(mm::page_mask));
        mapping.virtual_address = kernel_base + physical;

        return true;
    }

    void pci_mmio_unmap(u64, u64) {
        ++fake_pci_unmap_calls;
    }

    page_map* kernel_page_map() {
        return fake_page_map_ready ? &fake_page_map : nullptr;
    }

    page_map::~page_map() {}

    bool cpu::check_interrupts() {
        return false;
    }

    void cpu::nointerrupts() {}

    void cpu::interrupts() {}

    u32 cpu::current_index() {
        return 0;
    }

    void cpu::request_local_reschedule() {}

    void cpu::relax() noexcept {}

    bool page_map::map_base_page(vaddr_t virt, paddr_t, page_flags) {
        ++fake_map_calls;

        fake_last_map_va = virt;

        return fake_page_map_ready && fake_map_calls < fake_map_fail_on_call;
    }

    bool page_map::map(vaddr_t virt, paddr_t phys, usz pages, page_flags flags) {
        if (pages != 1)
            return false;

        return map_base_page(virt, phys, flags);
    }

    bool page_map::unmap(vaddr_t) {
        ++fake_unmap_count;

        return fake_page_map_ready;
    }
} // namespace astia::arch

namespace astia::mm {
    address_space::~address_space() = default;

    address_space address_space::kernel() {
        return address_space(astia::arch::kernel_page_map(), false);
    }

    bool address_space::attached() const {
        return _native != nullptr;
    }

    bool address_space::valid() const {
        return attached();
    }

    bool address_space::map(vaddr_t virt, paddr_t phys, usz count, mapping_flags flags) {
        return valid() &&
               static_cast<astia::arch::page_map*>(_native)->map(
                   virt, phys, count,
                   static_cast<astia::arch::page_flags>(static_cast<u64>(flags)));
    }

    bool address_space::unmap(vaddr_t virt) {
        return valid() && static_cast<astia::arch::page_map*>(_native)->unmap(virt);
    }
} // namespace astia::mm

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, astia::u32) {}

    void emit(level, const char*, astia::u32) {}
}

ASTIA_TEST(pci_enumeration_discovers_bar_geometry) {
    astia::hw::driver_handle capture_handle{};

    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
            capture, capture_handle, astia::hw::kernel_owner,
            astia::hw::driver_resource_mmio) == 0);

    astia::u32 enumerated = 0;

    ASTIA_CHECK(astia_test::run_task(astia::hw::pci_enumerate(), enumerated));
    ASTIA_CHECK(enumerated == 1);

    const auto& first = capture.captured.bars[0];

    ASTIA_CHECK(first.address == 0x80000000ull);
    ASTIA_CHECK(first.size == 0x1000ull);
    ASTIA_CHECK(!first.io);
    ASTIA_CHECK(first.address_bits == 32);

    const auto& io = capture.captured.bars[1];

    std::fprintf(stderr, "bar sizes: %llx %llx %llx\n",
                 static_cast<unsigned long long>(first.size),
                 static_cast<unsigned long long>(io.size),
                 static_cast<unsigned long long>(capture.captured.bars[2].size));
    ASTIA_CHECK(io.address == 0xc000ull);
    ASTIA_CHECK(io.size == 0x20ull);
    ASTIA_CHECK(io.io);

    const auto& wide = capture.captured.bars[2];

    ASTIA_CHECK(wide.address == 0x100000000ull);
    ASTIA_CHECK(wide.size == 0x1000ull);
    ASTIA_CHECK(wide.address_bits == 64);
}

ASTIA_TEST(mmio_mapping_rejects_unavailable_kernel_paging) {
    auto invalid = astia::dev::mmio_mapping::map(0, 0);

    ASTIA_CHECK(!invalid);
    ASTIA_CHECK(invalid.error == astia::error_t::einval);

    auto unavailable = astia::dev::mmio_mapping::map(0x1000, 4);

    ASTIA_CHECK(!unavailable);
    ASTIA_CHECK(unavailable.error == astia::error_t::enosys);
}

ASTIA_TEST(pci_bar_public_map_routes_through_pci_mapper) {
    reset_fake_owners();

    astia::hw::pci_bar bar{};

    bar.address = 0x1'0000'0000ull;
    bar.size    = 0x1000;
    bar.present = true;

    auto mapping = bar.map();

    ASTIA_CHECK(mapping);

    if (mapping) {
        ASTIA_CHECK(mapping.value.valid());
        ASTIA_CHECK(mapping.value.base() == reinterpret_cast<volatile void*>(
                                                astia::arch::kernel_base + bar.address));
        mapping.value.release();
    }

    ASTIA_CHECK(fake_pci_map_calls == 1);
    ASTIA_CHECK(fake_pci_unmap_calls == 1);
    ASTIA_CHECK(fake_map_calls == 0);
    ASTIA_CHECK(fake_unmap_count == 0);
    ASTIA_CHECK(fake_reserve_calls == 0);
    ASTIA_CHECK(fake_release_calls == 0);
}

ASTIA_TEST(pci_bar_public_map_malformed_va_rolls_back) {
    reset_fake_owners();

    fake_pci_malformed_va = true;

    astia::hw::pci_bar bar{};

    bar.address = 0x1'0000'0000ull;
    bar.size    = 0x1000;
    bar.present = true;

    auto mapping = bar.map();

    ASTIA_CHECK(!mapping);
    ASTIA_CHECK(mapping.error == astia::error_t::erange);
    ASTIA_CHECK(fake_pci_map_calls == 1);

    // The arch mapper owns mapping failure cleanup; the wrapper must not
    // guess an address to unmap.
    ASTIA_CHECK(fake_pci_unmap_calls == 0);
}

ASTIA_TEST(pci_bar_public_map_below_floor_is_busy) {
    reset_fake_owners();

    fake_pci_map_result = false;

    astia::hw::pci_bar bar{};

    bar.address = 0x1000;
    bar.size    = 0x1000;
    bar.present = true;

    auto mapping = bar.map();

    ASTIA_CHECK(!mapping);
    ASTIA_CHECK(mapping.error == astia::error_t::ebusy);
    ASTIA_CHECK(fake_pci_map_calls == 1);
    ASTIA_CHECK(fake_map_calls == 0);
    ASTIA_CHECK(fake_reserve_calls == 0);
}

ASTIA_TEST(pci_bar_public_map_high_address_is_busy) {
    reset_fake_owners();

    fake_pci_map_result = false;

    astia::hw::pci_bar bar{};

    bar.address = 0x8000000000ull;
    bar.size    = 0x1000;
    bar.present = true;

    auto mapping = bar.map();

    ASTIA_CHECK(!mapping);
    ASTIA_CHECK(mapping.error == astia::error_t::ebusy);
    ASTIA_CHECK(fake_pci_map_calls == 1);
    ASTIA_CHECK(fake_map_calls == 0);
    ASTIA_CHECK(fake_reserve_calls == 0);
}

ASTIA_TEST(mmio_mapping_aliased_conflict_is_busy) {
    reset_fake_owners();

    fake_conflict_status = astia::arch::mmio_conflict_status::aliased;
    fake_page_map_ready  = true;

    auto mapping = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(!mapping);
    ASTIA_CHECK(mapping.error == astia::error_t::ebusy);
    ASTIA_CHECK(fake_map_calls == 0);
    ASTIA_CHECK(fake_reserve_calls == 0);
}

ASTIA_TEST(mmio_mapping_out_of_range_uses_generic_window) {
    reset_fake_owners();

    fake_conflict_status = astia::arch::mmio_conflict_status::out_of_range;
    fake_page_map_ready  = true;

    auto mapping = astia::dev::mmio_mapping::map(0x1'0000'0000'0000ull, 0x2000);

    // Outside the direct map is not a conflict: the generic window maps it.
    ASTIA_CHECK(mapping);
    ASTIA_CHECK(fake_map_calls == 2);
    ASTIA_CHECK(fake_reserve_calls == 1);

    if (mapping)
        mapping.value.release();
}

ASTIA_TEST(mmio_mapping_generic_success_and_release) {
    reset_fake_owners();

    fake_page_map_ready = true;

    auto mapping = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(mapping);

    if (mapping) {
        ASTIA_CHECK(mapping.value.valid());
        mapping.value.release();
    }

    ASTIA_CHECK(fake_map_calls == 1);
    ASTIA_CHECK(fake_unmap_count == 1);
    ASTIA_CHECK(fake_reserve_calls == 1);
    ASTIA_CHECK(fake_release_calls == 1);

    for (const auto& owner : fake_owners) {
        ASTIA_CHECK(!owner.used);
    }
}

ASTIA_TEST(mmio_mapping_direct_mapped_range_owns_its_mapping) {
    reset_fake_owners();

    fake_conflict_status = astia::arch::mmio_conflict_status::direct_mapped;
    fake_page_map_ready  = true;

    auto mapping = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(mapping);

    if (mapping) {
        ASTIA_CHECK(mapping.value.valid());
        mapping.value.release();
    }

    // A direct-mapped range is not borrowed any more: the mapping owns its
    // window and release tears it down.
    ASTIA_CHECK(fake_map_calls == 1);
    ASTIA_CHECK(fake_unmap_count == 1);
    ASTIA_CHECK(fake_reserve_calls == 1);
    ASTIA_CHECK(fake_release_calls == 1);
}

ASTIA_TEST(mmio_mapping_pci_overlap_is_busy) {
    reset_fake_owners();

    fake_owners[0] = {
        0x1'0000'0000ull, 0x1'0000'0000ull, 0xffffc00000001000ull, 0x1000, true, true};
    fake_page_map_ready = true;

    auto mapping = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(!mapping);
    ASTIA_CHECK(mapping.error == astia::error_t::ebusy);
    ASTIA_CHECK(fake_map_calls == 0);
    ASTIA_CHECK(fake_reserve_calls == 0);
}

ASTIA_TEST(mmio_mapping_partial_failure_rolls_back) {
    reset_fake_owners();

    fake_page_map_ready   = true;
    fake_map_fail_on_call = 2;

    auto mapping = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x2000);

    ASTIA_CHECK(!mapping);
    ASTIA_CHECK(mapping.error == astia::error_t::enomem);
    ASTIA_CHECK(fake_map_calls == 2);
    ASTIA_CHECK(fake_unmap_count == 1);
    ASTIA_CHECK(fake_reserve_calls == 1);
    ASTIA_CHECK(fake_release_calls == 1);
    ASTIA_CHECK(window().live_extents() == 0);

    for (const auto& owner : fake_owners) {
        ASTIA_CHECK(!owner.used);
    }
}

ASTIA_TEST(mmio_mapping_repeated_failure_reuses_window_range) {
    reset_fake_owners();

    fake_page_map_ready   = true;
    fake_map_fail_on_call = 1;

    auto first = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(!first);

    const astia::u64 first_va = fake_last_map_va;

    auto second = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(!second);
    ASTIA_CHECK(fake_last_map_va == first_va);
    ASTIA_CHECK(fake_release_calls == 2);
    ASTIA_CHECK(window().live_extents() == 0);

    for (const auto& owner : fake_owners) {
        ASTIA_CHECK(!owner.used);
    }
}

ASTIA_TEST(mmio_window_allocator_reuses_released_ranges) {
    astia::hw::mmio_window_allocator allocator;

    const astia::u64 base = 0x1'0000'0000ull;
    const astia::u64 page = astia::mm::page_size;

    allocator.configure(base, base + 4 * page);

    const auto first  = allocator.allocate(page);
    const auto second = allocator.allocate(2 * page);
    const auto third  = allocator.allocate(page);

    ASTIA_CHECK(first && second && third);
    ASTIA_CHECK(first.value == base);
    ASTIA_CHECK(second.value == base + page);
    ASTIA_CHECK(third.value == base + 3 * page);
    ASTIA_CHECK(allocator.live_extents() == 3);
    ASTIA_CHECK(allocator.allocated_bytes() == 4 * page);

    const auto full = allocator.allocate(page);

    ASTIA_CHECK(!full);
    ASTIA_CHECK(full.error == astia::error_t::enomem);
    ASTIA_CHECK(allocator.release(second.value, 2 * page));
    ASTIA_CHECK(!allocator.holds(second.value, 2 * page));
    ASTIA_CHECK(allocator.allocated_bytes() == 2 * page);

    const auto reused = allocator.allocate(2 * page);

    ASTIA_CHECK(reused);
    ASTIA_CHECK(reused.value == second.value);
    ASTIA_CHECK(allocator.live_extents() == 3);
    ASTIA_CHECK(allocator.allocated_bytes() == 4 * page);
}

ASTIA_TEST(mmio_window_allocator_refuses_stale_release) {
    astia::hw::mmio_window_allocator allocator;

    const astia::u64 base = 0x1'0000'0000ull;
    const astia::u64 page = astia::mm::page_size;

    allocator.configure(base, base + 4 * page);

    const auto live = allocator.allocate(page);

    ASTIA_CHECK(live && live.value == base);

    // A live extent stays allocated until its exact base and length free it.
    ASTIA_CHECK(!allocator.release(base, 2 * page));
    ASTIA_CHECK(!allocator.release(base + page, page));
    ASTIA_CHECK(allocator.holds(base, page));
    ASTIA_CHECK(allocator.allocated_bytes() == page);

    ASTIA_CHECK(allocator.release(base, page));
    ASTIA_CHECK(!allocator.release(base, page));
    ASTIA_CHECK(allocator.live_extents() == 0);

    const auto reused = allocator.allocate(page);

    ASTIA_CHECK(reused && reused.value == base);
}

ASTIA_TEST(mmio_mapping_release_returns_range_to_window) {
    reset_fake_owners();

    fake_page_map_ready = true;

    use_mmio_window(2);

    auto mapping = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(mapping);

    const astia::u64 va = fake_last_map_va;

    ASTIA_CHECK(va == fake_window_base);
    ASTIA_CHECK(window().holds(va, 0x1000));
    ASTIA_CHECK(window().allocated_bytes() == 0x1000);
    ASTIA_CHECK(mapping.value.release());
    ASTIA_CHECK(!window().holds(va, 0x1000));
    ASTIA_CHECK(window().live_extents() == 0);
    ASTIA_CHECK(window().allocated_bytes() == 0);

    auto reused = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(reused);
    ASTIA_CHECK(fake_last_map_va == va);
    ASTIA_CHECK(window().holds(va, 0x1000));
}

ASTIA_TEST(mmio_mapping_double_release_is_idempotent) {
    reset_fake_owners();

    fake_page_map_ready = true;

    use_mmio_window(2);

    auto mapping = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(mapping);

    const astia::u64 va = fake_last_map_va;

    ASTIA_CHECK(mapping.value.release());
    ASTIA_CHECK(mapping.value.release());
    ASTIA_CHECK(!mapping.value.valid());
    ASTIA_CHECK(fake_unmap_count == 1);
    ASTIA_CHECK(fake_release_calls == 1);
    ASTIA_CHECK(!window().holds(va, 0x1000));

    // The range was returned exactly once: a stale release cannot free it again.
    ASTIA_CHECK(!window().release(va, 0x1000));
}

ASTIA_TEST(mmio_mapping_release_of_referenced_range_fails_cleanly) {
    reset_fake_owners();

    fake_page_map_ready = true;

    use_mmio_window(2);

    auto first = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(first);

    const astia::u64 first_va = fake_last_map_va;

    fake_release_result = false;

    ASTIA_CHECK(!first.value.release());
    ASTIA_CHECK(first.value.valid());
    ASTIA_CHECK(window().holds(first_va, 0x1000));

    // A refused release must not recycle the range: the next map takes the tail.
    auto second = astia::dev::mmio_mapping::map(0x1'0000'1000ull, 0x1000);

    ASTIA_CHECK(second);
    ASTIA_CHECK(fake_last_map_va == first_va + 0x1000);

    fake_release_result = true;

    ASTIA_CHECK(second.value.release());
    ASTIA_CHECK(first.value.release());
    ASTIA_CHECK(window().live_extents() == 0);
}

ASTIA_TEST(mmio_mapping_cycles_do_not_exhaust_window) {
    reset_fake_owners();

    fake_page_map_ready = true;

    use_mmio_window(2);

    constexpr astia::u32 cycles = 8;

    for (astia::u32 i = 0; i < cycles; ++i) {
        auto mapping = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

        ASTIA_CHECK(mapping);
        ASTIA_CHECK(fake_last_map_va == fake_window_base);
        ASTIA_CHECK(mapping.value.release());
        ASTIA_CHECK(window().live_extents() == 0);
    }

    ASTIA_CHECK(fake_reserve_calls == cycles);
    ASTIA_CHECK(fake_release_calls == cycles);
    ASTIA_CHECK(window().allocated_bytes() == 0);
}

ASTIA_TEST(mmio_mapping_driver_set_releases_whole_window) {
    reset_fake_owners();

    fake_page_map_ready = true;

    use_mmio_window(fake_mmio_device::capacity);

    fake_mmio_device device;

    for (astia::usz i = 0; i < fake_mmio_device::capacity; ++i) {
        ASTIA_CHECK(device.attach(0x1'0000'0000ull + i * astia::mm::page_size));
    }

    ASTIA_CHECK(device.count() == fake_mmio_device::capacity);
    ASTIA_CHECK(device.live() == fake_mmio_device::capacity);
    ASTIA_CHECK(window().live_extents() == fake_mmio_device::capacity);

    const auto exhausted = astia::dev::mmio_mapping::map(0x2'0000'0000ull, 0x1000);

    ASTIA_CHECK(!exhausted);
    ASTIA_CHECK(exhausted.error == astia::error_t::enomem);

    device.release_all();

    ASTIA_CHECK(device.live() == 0);
    ASTIA_CHECK(window().live_extents() == 0);
    ASTIA_CHECK(window().allocated_bytes() == 0);

    for (astia::usz i = 0; i < fake_mmio_device::capacity; ++i) {
        ASTIA_CHECK(device.attach(0x1'0000'0000ull + i * astia::mm::page_size));
    }

    ASTIA_CHECK(window().live_extents() == fake_mmio_device::capacity);

    device.release_all();

    ASTIA_CHECK(window().live_extents() == 0);
}

ASTIA_TEST(mmio_mapping_release_preserves_pci_owner) {
    reset_fake_owners();

    fake_page_map_ready = true;

    fake_owners[0] = {0x1000, 0x1000, 0xffffc00000000000ull, 0x1000, true, true};

    auto first = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(first);

    if (first)
        first.value.release();

    ASTIA_CHECK(fake_owners[0].used);
    ASTIA_CHECK(fake_owners[0].pci);

    auto second = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(second);

    fake_owners[0] = {};

    if (second)
        second.value.release();

    for (const auto& owner : fake_owners) {
        ASTIA_CHECK(!owner.used);
    }
}

ASTIA_TEST(mmio_mapping_page_sharing_conflict_is_busy) {
    reset_fake_owners();

    fake_page_map_ready = true;

    auto first = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(first);

    auto second = astia::dev::mmio_mapping::map(0x1'0000'0000ull, 0x1000);

    ASTIA_CHECK(!second);
    ASTIA_CHECK(second.error == astia::error_t::ebusy);
    ASTIA_CHECK(fake_map_calls == 1);
    ASTIA_CHECK(fake_reserve_calls == 1);

    if (first)
        first.value.release();

    ASTIA_CHECK(fake_release_calls == 1);
}

ASTIA_TEST(pci_resource_rollback_supports_reprobe) {
    astia::hw::pci_device device{};

    device.bdf             = {0, 1, 0};
    device.bar_count       = 1;
    device.bars[0].present = true;
    device.bars[0].size    = 0x1000;
    device.bars[0].address = 0x90000000;

    ASTIA_CHECK(astia::hw::pci_set_mmio_mapper(map_mmio, unmap_mmio));
    ASTIA_CHECK(astia::hw::pci_enable_bus_master(device));
    ASTIA_CHECK((device.command & 4u) != 0);
    ASTIA_CHECK(astia::hw::pci_map_bar(device, 0));
    ASTIA_CHECK(!astia::hw::pci_map_bar(device, 0));
    ASTIA_CHECK(device.bars[0].mapped_valid);
    ASTIA_CHECK(astia::hw::pci_unmap_bar(device, 0));
    ASTIA_CHECK(!device.bars[0].mapped_valid);
    ASTIA_CHECK(astia::hw::pci_map_bar(device, 0));
    ASTIA_CHECK(astia::hw::pci_unmap_bar(device, 0));
    ASTIA_CHECK(astia::hw::pci_disable_bus_master(device));
    ASTIA_CHECK((device.command & 4u) == 0);
    ASTIA_CHECK(mmio_maps == 2);
    ASTIA_CHECK(mmio_unmaps == 2);
}

ASTIA_TEST(pci_assigns_memory_bar_from_window) {
    reset_host_bridge();

    fake_function& function = host_bridge.add(1, 0);

    add_memory_bar(function, 0, 0x1000);
    add_io_bar(function, 1, 0x20);

    ASTIA_CHECK(astia::hw::pci_add_bar_window({0x10000000, 0x10010000, false}));
    ASTIA_CHECK(enumerate_host_bridge(1));

    const astia::hw::pci_device* device =
        astia::di::current().resolve<astia::hw::pci_registry>()->at(0);

    ASTIA_CHECK(device != nullptr);

    if (device != nullptr) {
        ASTIA_CHECK(device->bars[0].address == 0x10000000);
        ASTIA_CHECK(device->bars[0].present);
        ASTIA_CHECK(device->memory_enabled);
    }

    ASTIA_CHECK(function.bars[0].value == 0x10000000);
    ASTIA_CHECK((function.command & 0x2u) != 0);
    // No I/O window is advertised, so the I/O BAR stays untouched.
    ASTIA_CHECK(function.bars[1].value == 1u);

    reset_host_bridge();
}

ASTIA_TEST(pci_bar_allocations_are_disjoint) {
    reset_host_bridge();

    fake_function& first  = host_bridge.add(1, 0);
    fake_function& second = host_bridge.add(2, 0);

    add_memory_bar(first, 0, 0x1000);
    add_memory_bar(second, 0, 0x2000);

    ASTIA_CHECK(astia::hw::pci_add_bar_window({0x10000000, 0x10010000, false}));
    ASTIA_CHECK(enumerate_host_bridge(2));

    ASTIA_CHECK(first.bars[0].value == 0x10000000);
    ASTIA_CHECK(second.bars[0].value == 0x10002000);
    ASTIA_CHECK(first.bars[0].value + 0x1000 <= second.bars[0].value);

    reset_host_bridge();
}

ASTIA_TEST(pci_assigns_64bit_bar_pair_and_skips_upper_slot) {
    reset_host_bridge();

    fake_function& function = host_bridge.add(1, 0);

    add_memory_bar(function, 0, 0x2000, true, true);
    add_memory_bar(function, 2, 0x1000);

    ASTIA_CHECK(astia::hw::pci_add_bar_window({0x10000000, 0x10010000, false}));
    ASTIA_CHECK(astia::hw::pci_add_bar_window({0x200000000ull, 0x200010000ull, true}));
    ASTIA_CHECK(enumerate_host_bridge(1));

    const astia::hw::pci_device* device =
        astia::di::current().resolve<astia::hw::pci_registry>()->at(0);

    ASTIA_CHECK(device != nullptr);

    if (device != nullptr) {
        ASTIA_CHECK(device->bars[0].address == 0x200000000ull);
        ASTIA_CHECK(device->bars[0].is_64bit);
        // The upper dword is part of the pair, not a BAR slot.
        ASTIA_CHECK(!device->bars[1].present);
        ASTIA_CHECK(device->bars[2].address == 0x10000000);
        ASTIA_CHECK(device->memory_enabled);
    }

    // The low dword keeps the 64-bit and prefetchable flag bits.
    ASTIA_CHECK(function.bars[0].value == 0xcu);
    ASTIA_CHECK(function.bars[1].value == 0x2u);
    ASTIA_CHECK(function.bars[2].value == 0x10000000);

    reset_host_bridge();
}

ASTIA_TEST(pci_without_window_leaves_bars_unassigned) {
    reset_host_bridge();

    // An empty base and an inverted range are not windows.
    ASTIA_CHECK(!astia::hw::pci_add_bar_window({0, 0x1000, false}));
    ASTIA_CHECK(!astia::hw::pci_add_bar_window({0x1000, 0x1000, false}));

    fake_function& function = host_bridge.add(1, 0);

    add_memory_bar(function, 0, 0x1000);

    ASTIA_CHECK(enumerate_host_bridge(1));

    const astia::hw::pci_device* device =
        astia::di::current().resolve<astia::hw::pci_registry>()->at(0);

    ASTIA_CHECK(device != nullptr);

    if (device != nullptr) {
        ASTIA_CHECK(device->bars[0].address == 0);
        ASTIA_CHECK(device->bars[0].present);
        ASTIA_CHECK(!device->memory_enabled);
    }

    ASTIA_CHECK(function.bars[0].value == 0);
    ASTIA_CHECK((function.command & 0x2u) == 0);

    reset_host_bridge();
}

ASTIA_TEST(pci_window_too_small_leaves_device_clean) {
    reset_host_bridge();

    fake_function& function = host_bridge.add(1, 0);

    add_memory_bar(function, 0, 0x2000);

    ASTIA_CHECK(astia::hw::pci_add_bar_window({0x10000000, 0x10001000, false}));
    ASTIA_CHECK(enumerate_host_bridge(1));

    const astia::hw::pci_device* device =
        astia::di::current().resolve<astia::hw::pci_registry>()->at(0);

    ASTIA_CHECK(device != nullptr);

    if (device != nullptr) {
        ASTIA_CHECK(device->bars[0].address == 0);
        ASTIA_CHECK(!device->bars[0].present);
        ASTIA_CHECK(device->bars[0].probe_failed);
        ASTIA_CHECK(!device->memory_enabled);
    }

    ASTIA_CHECK(function.bars[0].value == 0);
    ASTIA_CHECK((function.command & 0x2u) == 0);

    reset_host_bridge();
}

ASTIA_TEST(pci_multi_bar_failure_rolls_back_programmed_bars) {
    reset_host_bridge();

    fake_function& first  = host_bridge.add(1, 0);
    fake_function& second = host_bridge.add(2, 0);

    add_memory_bar(first, 0, 0x1000);
    add_memory_bar(first, 2, 0x2000);
    add_memory_bar(second, 0, 0x1000);

    // Room for one 4 KiB BAR only: the first BAR of the first device fits,
    // its 8 KiB BAR does not, so the whole device must roll back.
    ASTIA_CHECK(astia::hw::pci_add_bar_window({0x10000000, 0x10002000, false}));
    ASTIA_CHECK(enumerate_host_bridge(2));

    ASTIA_CHECK(first.bars[0].value == 0);
    ASTIA_CHECK(first.bars[2].value == 0);
    ASTIA_CHECK((first.command & 0x2u) == 0);

    const astia::hw::pci_device* failed =
        astia::di::current().resolve<astia::hw::pci_registry>()->at(0);

    ASTIA_CHECK(failed != nullptr);

    if (failed != nullptr) {
        ASTIA_CHECK(!failed->bars[0].present);
        ASTIA_CHECK(failed->bars[0].probe_failed);
        ASTIA_CHECK(!failed->bars[2].present);
        ASTIA_CHECK(failed->bars[2].probe_failed);
        ASTIA_CHECK(!failed->memory_enabled);
    }

    // The rolled-back reservation is free for the next device.
    ASTIA_CHECK(second.bars[0].value == 0x10000000);

    reset_host_bridge();
}

ASTIA_TEST(pci_firmware_bar_is_preserved_and_reserved_idempotently) {
    reset_host_bridge();

    fake_function& function = host_bridge.add(1, 0);

    add_memory_bar(function, 0, 0x1000);

    function.bars[0].value = 0x80000000;

    ASTIA_CHECK(astia::hw::pci_add_bar_window({0x10000000, 0x10010000, false}));
    ASTIA_CHECK(enumerate_host_bridge(1));

    ASTIA_CHECK(function.bars[0].value == 0x80000000);
    ASTIA_CHECK((function.command & 0x2u) != 0);

    astia::hw::pci_device* device =
        astia::di::current().resolve<astia::hw::pci_registry>()->at(0);

    ASTIA_CHECK(device != nullptr);

    if (device != nullptr) {
        ASTIA_CHECK(device->bars[0].address == 0x80000000);

        // Mapping an already assigned BAR must not conflict with the
        // reservation made during enumeration.
        ASTIA_CHECK(astia::hw::pci_set_mmio_mapper(map_mmio, unmap_mmio));
        ASTIA_CHECK(astia::hw::pci_map_bar(*device, 0));
        ASTIA_CHECK(astia::hw::pci_unmap_bar(*device, 0));
    }

    reset_host_bridge();
}

ASTIA_TEST(pci_firmware_bar_conflict_fails_device_cleanly) {
    reset_host_bridge();

    fake_function& first  = host_bridge.add(1, 0);
    fake_function& second = host_bridge.add(2, 0);

    add_memory_bar(first, 0, 0x1000);
    add_memory_bar(second, 0, 0x1000);

    first.bars[0].value  = 0x80000000;
    second.bars[0].value = 0x80000000;

    ASTIA_CHECK(astia::hw::pci_add_bar_window({0x10000000, 0x10010000, false}));
    // The second device cannot reserve the range the first already owns and
    // is not registered at all.
    ASTIA_CHECK(enumerate_host_bridge(1));
    ASTIA_CHECK(astia::di::current().resolve<astia::hw::pci_registry>()->count() == 1);

    // The first device owns the firmware range.
    ASTIA_CHECK(first.bars[0].value == 0x80000000);
    ASTIA_CHECK((first.command & 0x2u) != 0);

    // The second is left untouched: no partial reservation, no decode.
    ASTIA_CHECK(second.bars[0].value == 0x80000000);
    ASTIA_CHECK((second.command & 0x2u) == 0);

    reset_host_bridge();
}

ASTIA_TEST(pci_32bit_bar_needs_a_32bit_window) {
    reset_host_bridge();

    fake_function& function = host_bridge.add(1, 0);

    add_memory_bar(function, 0, 0x1000);

    // A 32-bit BAR cannot live in a >4 GiB window.
    ASTIA_CHECK(!astia::hw::pci_add_bar_window({0x100000000ull, 0x100010000ull, false}));
    ASTIA_CHECK(astia::hw::pci_add_bar_window({0x200000000ull, 0x200010000ull, true}));
    ASTIA_CHECK(enumerate_host_bridge(1));

    ASTIA_CHECK(function.bars[0].value == 0);
    ASTIA_CHECK((function.command & 0x2u) == 0);

    const astia::hw::pci_device* device =
        astia::di::current().resolve<astia::hw::pci_registry>()->at(0);

    ASTIA_CHECK(device != nullptr);

    if (device != nullptr) {
        ASTIA_CHECK(!device->bars[0].present);
        ASTIA_CHECK(device->bars[0].probe_failed);
        ASTIA_CHECK(!device->memory_enabled);
    }

    reset_host_bridge();
}

ASTIA_TEST(pci_64bit_bar_falls_back_to_32bit_window) {
    reset_host_bridge();

    fake_function& function = host_bridge.add(1, 0);

    add_memory_bar(function, 0, 0x1000, true);

    ASTIA_CHECK(astia::hw::pci_add_bar_window({0x10000000, 0x10010000, false}));
    ASTIA_CHECK(enumerate_host_bridge(1));

    const astia::hw::pci_device* device =
        astia::di::current().resolve<astia::hw::pci_registry>()->at(0);

    ASTIA_CHECK(device != nullptr);

    if (device != nullptr) {
        ASTIA_CHECK(device->bars[0].address == 0x10000000);
        ASTIA_CHECK(device->bars[0].is_64bit);
        ASTIA_CHECK(!device->bars[1].present);
        ASTIA_CHECK(device->memory_enabled);
    }

    ASTIA_CHECK(function.bars[0].value == 0x10000004u);
    ASTIA_CHECK(function.bars[1].value == 0);

    reset_host_bridge();
}

ASTIA_TEST(pci_unaligned_window_aligns_and_exhausts) {
    reset_host_bridge();

    fake_function& first  = host_bridge.add(1, 0);
    fake_function& second = host_bridge.add(2, 0);

    add_memory_bar(first, 0, 0x1000);
    add_memory_bar(second, 0, 0x1000);

    // The first aligned 4 KiB slot is 0x10001000; the window then ends
    // exactly there, so the second device finds no room.
    ASTIA_CHECK(astia::hw::pci_add_bar_window({0x10000123, 0x10002000, false}));
    ASTIA_CHECK(enumerate_host_bridge(2));

    ASTIA_CHECK(first.bars[0].value == 0x10001000);
    ASTIA_CHECK(second.bars[0].value == 0);
    ASTIA_CHECK((second.command & 0x2u) == 0);

    const astia::hw::pci_device* exhausted =
        astia::di::current().resolve<astia::hw::pci_registry>()->at(1);

    ASTIA_CHECK(exhausted != nullptr);

    if (exhausted != nullptr) {
        ASTIA_CHECK(!exhausted->bars[0].present);
        ASTIA_CHECK(exhausted->bars[0].probe_failed);
        ASTIA_CHECK(!exhausted->memory_enabled);
    }

    reset_host_bridge();
}

ASTIA_TEST(pci_ecam_reads_and_writes_checked_widths) {
    reset_ecam_fixture();

    const astia::hw::pci_ecam_window window{0xE0000000ull, 0, 0, 1};

    ASTIA_CHECK(astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(&window, 1), map_ecam, unmap_ecam));
    ASTIA_CHECK(astia::hw::pci_ecam_active());
    ASTIA_CHECK(ecam_map_calls == 1);

    const astia::arch::pci_bdf address{1, 2, 3};
    const astia::u64           delta = (1ull << 20) + (2ull << 15) + (3ull << 12);

    astia::u32 value = 0;

    ecam_memory[delta + 0x20] = 0x5a;

    ASTIA_CHECK(astia::hw::pci_ecam_read(0, address, 0x20, 1, value));
    ASTIA_CHECK(value == 0x5a);

    ASTIA_CHECK(astia::hw::pci_ecam_write(0, address, 0x20, 1, 0xa5));
    ASTIA_CHECK(ecam_memory[delta + 0x20] == 0xa5);

    ecam_memory[delta + 0x22] = 0x34;
    ecam_memory[delta + 0x23] = 0x12;

    ASTIA_CHECK(astia::hw::pci_ecam_read(0, address, 0x22, 2, value));
    ASTIA_CHECK(value == 0x1234);

    ASTIA_CHECK(astia::hw::pci_ecam_write(0, address, 0x22, 2, 0xbeef));
    ASTIA_CHECK(ecam_memory[delta + 0x22] == 0xef);
    ASTIA_CHECK(ecam_memory[delta + 0x23] == 0xbe);

    ASTIA_CHECK(astia::hw::pci_ecam_write32(address, 0x24, 0x11223344));
    ASTIA_CHECK(astia::hw::pci_ecam_read32(address, 0x24, value));
    ASTIA_CHECK(value == 0x11223344);
    ASTIA_CHECK(ecam_memory[delta + 0x24] == 0x44);
    ASTIA_CHECK(ecam_memory[delta + 0x25] == 0x33);
    ASTIA_CHECK(ecam_memory[delta + 0x26] == 0x22);
    ASTIA_CHECK(ecam_memory[delta + 0x27] == 0x11);

    for (astia::u32 index = 0; index < 64; ++index) {
        ASTIA_CHECK(astia::hw::pci_ecam_read32(address, 0x24, value));
    }

    ASTIA_CHECK(ecam_map_calls == 1);

    astia::hw::pci_ecam_reset();

    ASTIA_CHECK(!astia::hw::pci_ecam_active());
    ASTIA_CHECK(ecam_unmap_calls == 1);
    ASTIA_CHECK(ecam_unmap_va == reinterpret_cast<astia::u64>(ecam_memory));
    ASTIA_CHECK(!astia::hw::pci_ecam_read32(address, 0x24, value));
}

ASTIA_TEST(pci_ecam_rejects_out_of_window_and_misaligned_access) {
    reset_ecam_fixture();

    const astia::hw::pci_ecam_window window{0xA0000000ull, 0, 0x20, 0x21};

    ASTIA_CHECK(astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(&window, 1), map_ecam, unmap_ecam));

    astia::u64 delta = 0;

    ASTIA_CHECK(astia::hw::pci_ecam_offset(window, {0x21, 31, 7}, 0xffc, 4, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x21, 31, 7}, 0xffd, 4, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x21, 31, 7}, 0x1000, 1, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x21, 31, 7}, 0x100, 3, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x1f, 0, 0}, 0, 4, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x22, 0, 0}, 0, 4, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x20, 32, 0}, 0, 4, delta));
    ASTIA_CHECK(!astia::hw::pci_ecam_offset(window, {0x20, 0, 8}, 0, 4, delta));

    astia::u32 value = 0;

    ASTIA_CHECK(!astia::hw::pci_ecam_read32({0x1f, 0, 0}, 0, value));
    ASTIA_CHECK(!astia::hw::pci_ecam_read32({0x22, 0, 0}, 0, value));
    ASTIA_CHECK(astia::hw::pci_ecam_read32({0x20, 31, 7}, 0xffc, value));

    astia::hw::pci_ecam_reset();
}

ASTIA_TEST(pci_ecam_preferred_over_legacy_and_falls_back) {
    reset_ecam_fixture();
    astia::hw::pci_reset_config_backend();

    const astia::hw::pci_ecam_window window{0xE0000000ull, 0, 1, 1};

    ASTIA_CHECK(astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(&window, 1), map_ecam, unmap_ecam));

    ecam_memory[0] = 0x44;
    ecam_memory[1] = 0x33;
    ecam_memory[2] = 0x22;
    ecam_memory[3] = 0x11;

    astia::u32 value = 0;

    ASTIA_CHECK(astia::hw::pci_config_read32({1, 0, 0}, 0, value));
    ASTIA_CHECK(value == 0x11223344);

    ASTIA_CHECK(astia::hw::pci_config_read32({0, 1, 0}, 0, value));
    ASTIA_CHECK(value == 0x56781234);

    astia::hw::pci_ecam_reset();

    ASTIA_CHECK(astia::hw::pci_config_read32({1, 0, 0}, 0, value));
    ASTIA_CHECK(value == 0xffffffffu);

    astia::hw::pci_reset_config_backend();
}

ASTIA_TEST(pci_ecam_configure_rejects_malformed_and_rolls_back) {
    reset_ecam_fixture();

    astia::span<const astia::hw::pci_ecam_window> empty{};

    ASTIA_CHECK(!astia::hw::pci_ecam_configure(empty, map_ecam, unmap_ecam));

    const astia::hw::pci_ecam_window valid{0xE0000000ull, 0, 0, 0};

    ASTIA_CHECK(!astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(&valid, 1), nullptr, unmap_ecam));

    const astia::hw::pci_ecam_window bad_range{0xE0000000ull, 0, 2, 1};

    ASTIA_CHECK(!astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(&bad_range, 1), map_ecam,
        unmap_ecam));

    const astia::hw::pci_ecam_window bad_alignment{0xE0001000ull, 0, 0, 0};

    ASTIA_CHECK(!astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(&bad_alignment, 1), map_ecam,
        unmap_ecam));

    const astia::hw::pci_ecam_window overlap[2] = {
        {0xE0000000ull, 0, 0, 0},
        {0xE0000000ull, 1, 0, 0},
    };

    ASTIA_CHECK(!astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(overlap, 2), map_ecam, unmap_ecam));

    reset_ecam_fixture();

    const astia::hw::pci_ecam_window map_failure[2] = {
        {0xE0000000ull, 0, 0, 0},
        {0xF0000000ull, 1, 0, 0},
    };

    ecam_map_fail_at = 2;

    ASTIA_CHECK(!astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(map_failure, 2), map_ecam,
        unmap_ecam));
    ASTIA_CHECK(ecam_map_calls == 2);
    ASTIA_CHECK(ecam_unmap_calls == 1);
    ASTIA_CHECK(!astia::hw::pci_ecam_active());

    reset_ecam_fixture();

    ecam_invalid_va_at   = 1;
    ecam_invalid_va_mode = 1;

    ASTIA_CHECK(!astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(&valid, 1), map_ecam, unmap_ecam));
    ASTIA_CHECK(ecam_map_calls == 1);
    ASTIA_CHECK(ecam_unmap_calls == 1);
    ASTIA_CHECK(ecam_unmap_va == 0);
    ASTIA_CHECK(!astia::hw::pci_ecam_active());

    reset_ecam_fixture();

    ecam_invalid_va_at   = 1;
    ecam_invalid_va_mode = 2;

    ASTIA_CHECK(!astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(&valid, 1), map_ecam, unmap_ecam));
    ASTIA_CHECK(ecam_map_calls == 1);
    ASTIA_CHECK(ecam_unmap_calls == 1);
    ASTIA_CHECK(ecam_unmap_va == reinterpret_cast<astia::u64>(ecam_memory) + 1);
    ASTIA_CHECK(!astia::hw::pci_ecam_active());

    reset_ecam_fixture();

    ecam_invalid_va_at   = 1;
    ecam_invalid_va_mode = 3;

    ASTIA_CHECK(!astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(&valid, 1), map_ecam, unmap_ecam));
    ASTIA_CHECK(ecam_map_calls == 1);
    ASTIA_CHECK(ecam_unmap_calls == 1);
    ASTIA_CHECK(ecam_unmap_va == ~astia::u64{0});
    ASTIA_CHECK(!astia::hw::pci_ecam_active());

    reset_ecam_fixture();

    const astia::hw::pci_ecam_window invalid_second[2] = {
        {0xE0000000ull, 0, 0, 0},
        {0xF0000000ull, 0, 1, 1},
    };

    ecam_invalid_va_at   = 2;
    ecam_invalid_va_mode = 2;

    ASTIA_CHECK(!astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(invalid_second, 2), map_ecam,
        unmap_ecam));
    ASTIA_CHECK(ecam_map_calls == 2);
    ASTIA_CHECK(ecam_unmap_calls == 2);
    ASTIA_CHECK(!astia::hw::pci_ecam_active());

    reset_ecam_fixture();

    ASTIA_CHECK(astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(&valid, 1), map_ecam, unmap_ecam));
    ASTIA_CHECK(astia::hw::pci_ecam_active());
    ASTIA_CHECK(ecam_map_calls == 1);

    astia::hw::pci_ecam_reset();

    ASTIA_CHECK(!astia::hw::pci_ecam_active());
    ASTIA_CHECK(ecam_unmap_calls == 1);
}

ASTIA_TEST(pci_extended_capability_chain_with_bad_pointer_keeps_device) {
    reset_ecam_fixture();
    astia::hw::pci_reset_config_backend();

    const astia::hw::pci_ecam_window window{0xE0000000ull, 0, 0, 0};

    ASTIA_CHECK(astia::hw::pci_ecam_configure(
        astia::span<const astia::hw::pci_ecam_window>(&window, 1), map_ecam, unmap_ecam));

    // Absent functions read all ones, as the real ECAM decode does; the
    // zeroed fixture memory would otherwise look like a bus of devices.
    for (auto& byte : ecam_memory) {
        byte = 0xff;
    }

    const astia::u64 delta = 1ull << 15; // device 1, function 0

    for (unsigned offset = 0; offset < 0x40; ++offset) {
        ecam_memory[delta + offset] = 0;
    }

    ecam_memory[delta + 0x0e] = 0x80; // multifunction header

    const auto store = [&](astia::u16 offset, astia::u32 value) {
        for (unsigned index = 0; index < 4; ++index) {
            ecam_memory[delta + offset + index] =
                static_cast<astia::u8>(value >> (index * 8));
        }
    };

    store(0x00, 0xa0ed8086u); // vendor 8086, device a0ed (xHCI)
    store(0x04, 0x00100000u); // status: capability list bit, command 0
    store(0x08, 0x0c033000u); // class 0c:03:30

    // The extended capability chain: AER at 0x100 -> L1SS at 0x200 ->
    // 0x942, an unaligned pointer no header can legally hold.  A malformed
    // informational chain must not drop the device.
    store(0x100, 0x20010001u);
    store(0x200, 0x9421001cu);

    astia::u32 enumerated = 0;

    ASTIA_CHECK(astia_test::run_task(astia::hw::pci_enumerate(), enumerated));
    ASTIA_CHECK(enumerated == 1);

    const astia::hw::pci_device* device =
        astia::di::current().resolve<astia::hw::pci_registry>()->at(0);

    ASTIA_CHECK(device != nullptr);
    ASTIA_CHECK(device->extended_count == 2);
    ASTIA_CHECK(device->extended_capabilities[0].offset == 0x100);
    ASTIA_CHECK(device->extended_capabilities[1].offset == 0x200);

    astia::hw::pci_ecam_reset();
}
