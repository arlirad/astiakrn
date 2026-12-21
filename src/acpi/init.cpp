#include <astia/acpi.hpp>
#include <astia/arch/hpet.hpp>
#include <astia/arch/io.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/pci_config.hpp>
#include <astia/boot.hpp>
#include <astia/hw/mmio.hpp>
#include <astia/hw/pci_ecam.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/memory.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/plat/firmware.hpp>
#include <astia/shutdown.hpp>

#include "aml.hpp"
#include "hpet.hpp"
#if defined(__x86_64__) || defined(__i386__)
#include "io.hpp"
#endif
#include "mcfg.hpp"
#include "physical.hpp"
#include "power.hpp"
#include "prt.hpp"
#include "tables.hpp"

extern "C" bool astia_acpi_test_override(const char*, astia::acpi::detail::memory_reader&,
                                         astia::u64&) __attribute__((weak));

namespace astia::acpi {
    namespace {
        using logs                    = astia::log::context<"acpi">;
        constexpr u64 identity_window = 1_gib;

        // Function-local so the kernel keeps no .init_array entry for the
        // destructor registration: the table set lives for the whole kernel.
        detail::table_set& tables() {
            static detail::table_set value{};

            return value;
        }

        detail::interpreter interpreter{};
        detail::s5_plan     s5{};
        detail::reset_plan  reset{};
        hpet_info           hpet_value{};
        u64                 validated_rsdp = 0;
        bool                s5_ready       = false;
        bool                reset_ready    = false;
        bool                prt_ready      = false;

        constexpr u32 madt_signature = detail::signature("APIC");
        constexpr u32 max_isos       = 16;

        u64 ioapic_address_value = 0;
        u32 ioapic_gsi_base      = 0;

        struct iso_entry {
            u8  source = 0;
            u32 gsi    = 0;
        };

        iso_entry isos[max_isos]{};
        u32       iso_count = 0;

        void parse_madt(const u8* data, u32 size) {
            for (u32 offset = 0; offset + 36 <= size;) {
                const u32 table_signature = detail::load_u32(data + offset);
                const u32 table_length    = detail::load_u32(data + offset + 4);

                if (table_length < 36 || table_length > size - offset)
                    return;

                if (table_signature == madt_signature) {
                    u32 entry = offset + 44;

                    while (entry + 2 <= offset + table_length) {
                        const u8 type   = data[entry];
                        const u8 length = data[entry + 1];

                        if (length < 2 || entry + length > offset + table_length)
                            break;

                        if (type == 1 && length >= 12 && ioapic_address_value == 0) {
                            ioapic_address_value = detail::load_u32(data + entry + 4);
                            ioapic_gsi_base      = detail::load_u32(data + entry + 8);
                        }
                        else if (type == 2 && length >= 10 && iso_count < max_isos) {
                            isos[iso_count].source = data[entry + 2];
                            isos[iso_count].gsi    = detail::load_u32(data + entry + 4);

                            ++iso_count;
                        }

                        entry += length;
                    }

                    logs::info("MADT: ioapic=%llx gsi_base=%u iso=%u",
                               static_cast<unsigned long long>(ioapic_address_value),
                               ioapic_gsi_base, iso_count);

                    return;
                }

                offset += table_length;
            }
        }

        bool gsi_for_irq_checked(u8 irq, u8& gsi) {
            for (u32 index = 0; index < iso_count; ++index) {
                if (isos[index].source != irq)
                    continue;

                if (isos[index].gsi > 0xfe)
                    return false;

                gsi = static_cast<u8>(isos[index].gsi);

                return true;
            }

            const u64 value = static_cast<u64>(ioapic_gsi_base) + irq;
            if (value > 0xfe)
                return false;

            gsi = static_cast<u8>(value);

            return true;
        }

        bool load_madt_from_platform() {
            u32 size = 0;

            if (!plat::acpi_tables_size(size) || size > 1_mib)
                return false;

            auto allocation = mm::heap::alloc(size);
            if (!allocation)
                return false;

            auto* data = static_cast<u8*>(allocation.value);

            const bool read = plat::acpi_tables_read(data, size);

            if (read)
                parse_madt(data, size);

            mm::heap::free(data);

            return read;
        }

        bool map_ecam(u64 physical, u64 size, u64& virtual_address) {
            arch::pci_mmio_mapping mapping{};

            if (!astia::arch::pci_mmio_map(physical, size, false, mapping))
                return false;

            virtual_address = mapping.virtual_address;

            return true;
        }

        void unmap_ecam(u64 virtual_address, u64 size) {
            astia::arch::pci_mmio_unmap(virtual_address, size);
        }

        void configure_ecam() {
            detail::table source{};

            if (!tables().find(detail::mcfg_signature, 0, source)) {
                logs::info("MCFG absent; PCI config uses legacy CF8/CFC");

                return;
            }

            detail::mcfg_table mcfg{};

            if (!detail::parse_mcfg(source, mcfg)) {
                logs::info("MCFG rejected (%s)", detail::mcfg_error_text(mcfg.error));

                return;
            }

            hw::pci_ecam_window windows[hw::pci_ecam_max_windows]{};

            usz count   = 0;
            usz skipped = 0;

            for (usz index = 0; index < mcfg.count; ++index) {
                const hw::pci_ecam_window& window = mcfg.windows[index];

                if (window.segment != 0) {
                    ++skipped;

                    continue;
                }

                windows[count++] = window;
            }

            if (count == 0) {
                logs::info("MCFG has no segment 0 window; "
                           "PCI config uses legacy CF8/CFC");

                return;
            }

            if (!hw::pci_ecam_configure(span<const hw::pci_ecam_window>(windows, count),
                                        map_ecam, unmap_ecam)) {
                logs::info("ECAM unavailable; PCI config uses legacy CF8/CFC");

                return;
            }

            logs::info("ECAM ready windows=%u skipped_segments=%u",
                       static_cast<u32>(count), static_cast<u32>(skipped));
        }

        void* heap_allocate(void*, usz bytes) {
            auto allocation = astia::mm::heap::alloc(bytes);

            return allocation ? static_cast<void*>(allocation.value) : nullptr;
        }

        void heap_release(void*, void* pointer) {
            astia::mm::heap::free(pointer);
        }

        bool read_io(void*, u16 port, u16& value) {
            value = astia::arch::pio::read16(port);

            return true;
        }

        bool pci_region_address(u64 address, astia::arch::pci_bdf& bdf, u16& offset) {
            const u64 device          = (address >> 32) & 0xFFFFu;
            const u64 function        = (address >> 16) & 0xFFFFu;
            const u64 register_offset = address & 0xFFFFu;

            if ((address >> 48) != 0 || device >= 32 || function >= 8 ||
                register_offset > 0xFFFu)
                return false;

            bdf    = {0, static_cast<u8>(device), static_cast<u8>(function)};
            offset = static_cast<u16>(register_offset);

            return true;
        }

        u8 read_pci_config_byte(const astia::arch::pci_bdf& bdf, u16 offset) {
            const u32 dword =
                astia::arch::pci_config_read32(bdf, static_cast<u16>(offset & ~3u));

            return static_cast<u8>(dword >> ((offset & 3u) * 8u));
        }

        bool read_region(void*, u8 space, u64 address, u8 width, u64& value) {
            if (width != 8 && width != 16 && width != 32)
                return false;

            if (space == detail::gas_system_io) {
                if (address > 0xFFFF || width / 8 > 0x10000 - address)
                    return false;

                switch (width) {
                case 8:
                    value = astia::arch::pio::read8(static_cast<u16>(address));

                    return true;
                case 16:
                    value = astia::arch::pio::read16(static_cast<u16>(address));

                    return true;
                case 32:
                    value = astia::arch::pio::read32(static_cast<u16>(address));

                    return true;
                default:
                    return false;
                }
            }

            if (space != detail::gas_pci_configuration)
                return false;

            astia::arch::pci_bdf bdf{};

            u16 offset = 0;

            if (!pci_region_address(address, bdf, offset) || offset + width / 8 > 0x100)
                return false;

            value = 0;

            for (u8 i = 0; i < width / 8; ++i) {
                value |= static_cast<u64>(
                             read_pci_config_byte(bdf, static_cast<u16>(offset + i)))
                         << (i * 8);
            }

            return true;
        }

        bool write_region(void*, u8 space, u64 address, u8 width, u64 value) {
            if (width != 8 && width != 16 && width != 32)
                return false;

            if (space == detail::gas_system_io) {
                if (address > 0xFFFF || width / 8 > 0x10000 - address)
                    return false;

                switch (width) {
                case 8:
                    astia::arch::pio::write8(static_cast<u16>(address),
                                             static_cast<u8>(value));

                    return true;
                case 16:
                    astia::arch::pio::write16(static_cast<u16>(address),
                                              static_cast<u16>(value));

                    return true;
                case 32:
                    astia::arch::pio::write32(static_cast<u16>(address),
                                              static_cast<u32>(value));

                    return true;
                default:
                    return false;
                }
            }

            if (space != detail::gas_pci_configuration)
                return false;

            astia::arch::pci_bdf bdf{};

            u16 offset = 0;

            if (!pci_region_address(address, bdf, offset) || offset + width / 8 > 0x100)
                return false;

            for (u8 i = 0; i < width / 8; ++i) {
                astia::arch::pci_config_write8(bdf, static_cast<u16>(offset + i),
                                               static_cast<u8>(value >> (i * 8)));
            }

            return true;
        }

        bool read_memory(void*, u64 physical, u16& value) {
            const u64 offset = physical & mm::page_mask;
            const u64 page   = physical - offset;

            auto mapping =
                astia::hw::mmio_mapping::map(page, static_cast<usz>(offset) + 2);

            if (!mapping)
                return false;

            auto* base = static_cast<volatile u8*>(mapping.value.base());

            value = *reinterpret_cast<volatile u16*>(base + offset);

            return true;
        }

        bool write_io(void*, u16 port, u16 value) {
            astia::arch::pio::write16(port, value);

            return true;
        }

        bool write_memory(void*, u64 physical, u16 value) {
            const u64 offset = physical & mm::page_mask;
            const u64 page   = physical - offset;

            auto mapping =
                astia::hw::mmio_mapping::map(page, static_cast<usz>(offset) + 2);

            if (!mapping)
                return false;

            auto* base = static_cast<volatile u8*>(mapping.value.base());

            *reinterpret_cast<volatile u16*>(base + offset) = value;

            return true;
        }

        bool write_io8(void*, u16 port, u8 value) {
            astia::arch::pio::write8(port, value);

            return true;
        }

        bool write_memory8(void*, u64 physical, u8 value) {
            const u64 offset = physical & mm::page_mask;
            const u64 page   = physical - offset;

            auto mapping =
                astia::hw::mmio_mapping::map(page, static_cast<usz>(offset) + 1);

            if (!mapping)
                return false;

            auto* base = static_cast<volatile u8*>(mapping.value.base());

            *(base + offset) = value;

            return true;
        }

        bool platform_s5(void*) {
            detail::power_error error = detail::power_error::none;

            if (!detail::execute_s5(
                    s5, {nullptr, read_io, write_io, read_memory, write_memory}, error)) {
                logs::error("S5 write failed (%s)", detail::power_error_text(error));

                return false;
            }

            logs::info("S5 requested");

            return true;
        }

        bool platform_reset(void*) {
            detail::power_error error = detail::power_error::none;

            if (!detail::execute_reset(reset, {nullptr, write_io8, write_memory8},
                                       error)) {
                logs::error("reset write failed (%s)", detail::power_error_text(error));

                return false;
            }

            logs::error("reset write returned without resetting");

            return false;
        }

        core::task<void> step_acpi(init::context& ctx) {
            if (ctx.info == nullptr)
                co_return astia::error_t::enone;

            detail::physical_reader reader{};

            if (!detail::kernel_physical_reader(ctx.info->memory, identity_window,
                                                reader)) {
                logs::error("unavailable: malformed memory map");

                co_return astia::error_t::enone;
            }

            detail::memory_reader access = detail::physical_memory_reader(reader);

            u64 rsdp_address = ctx.info->rsdp;

            if (astia_acpi_test_override != nullptr)
                astia_acpi_test_override(ctx.info->cmdline, access, rsdp_address);

            if (rsdp_address == 0) {
                if (!load_madt_from_platform())
                    logs::info("unavailable: no RSDP");

                co_return astia::error_t::enone;
            }

            if (!detail::discover(access, rsdp_address,
                                  {nullptr, heap_allocate, heap_release}, tables())) {
                if (tables().valid_rsdp)
                    validated_rsdp = rsdp_address;

                logs::info("rejected (%s)", detail::error_text(tables().error));

                co_return astia::error_t::enone;
            }

            validated_rsdp = rsdp_address;

            for (usz i = 0; i < tables().inventory_count; ++i) {
                const detail::inventory_entry& entry = tables().inventory[i];

                logs::info("table %c%c%c%c length=%u revision=%u",
                           static_cast<char>(entry.signature & 0xFF),
                           static_cast<char>((entry.signature >> 8) & 0xFF),
                           static_cast<char>((entry.signature >> 16) & 0xFF),
                           static_cast<char>((entry.signature >> 24) & 0xFF),
                           entry.length, static_cast<u32>(entry.revision));
            }

            detail::table hpet_table{};

            if (tables().find(detail::signature("HPET"), 0, hpet_table) &&
                detail::parse_hpet(hpet_table, hpet_value)) {
                logs::info("HPET base=%llx min_tick=%u revision=%u",
                           static_cast<unsigned long long>(hpet_value.base),
                           static_cast<u32>(hpet_value.minimum_tick),
                           static_cast<u32>(hpet_value.revision));

                (void) astia::arch::hpet::initialize(hpet_value.base);
            }
            else {
                logs::info("HPET absent");
            }

            configure_ecam();

            detail::power_error reset_error = detail::power_error::none;

            if (detail::build_reset_plan(tables(), reset, reset_error)) {
                reset_ready = true;

                logs::info("reset ready value=%u address=%llx",
                           static_cast<u32>(reset.value),
                           static_cast<unsigned long long>(reset.gas.address));
            }
            else {
                logs::info("reset unavailable (%s)",
                           detail::power_error_text(reset_error));
            }

            interpreter.set_region_io({nullptr, read_region, write_region});

            if (!interpreter.build(tables())) {
                logs::info("AML rejected (%s)",
                           detail::aml_error_text(interpreter.error()));

                co_return astia::error_t::enone;
            }

            prt_ready = true;

            detail::power_error error = detail::power_error::none;

            if (!detail::build_s5_plan(tables(), interpreter, s5, error)) {
                logs::info("S5 unavailable (%s)", detail::power_error_text(error));

                co_return astia::error_t::enone;
            }

            if (!astia::shutdown::register_handler(astia::shutdown::tier::final,
                                                   "acpi-s5", platform_s5)) {
                logs::error("shutdown handler registration failed");

                co_return astia::error_t::enone;
            }

            s5_ready = true;

            logs::info("S5 ready SLP_TYPa=%u SLP_TYPb=%u PM1a=%llx",
                       static_cast<u32>(s5.slp_typa), static_cast<u32>(s5.slp_typb),
                       static_cast<unsigned long long>(s5.pm1a.gas.address));

            co_return astia::error_t::enone;
        }

        /// Every table has been copied to the heap and the last physical-table
        /// consumer (the MADT read by the SMP step) has finished, so firmware
        /// ACPI reclaimable pages can go back to the frame allocator.  NVS is
        /// deliberately left alone: firmware may still use it at runtime.
        core::task<void> step_acpi_reclaim(init::context& ctx) {
            if (ctx.info == nullptr)
                co_return astia::error_t::enone;

            const usz before = astia::mm::kernel_frames().available_frames();

            for (const auto& region : ctx.info->memory) {
                if (region.type != astia::mm::memory_type::acpi_reclaimable)
                    continue;

                astia::mm::kernel_frames().release_range(region.base, region.size);
            }

            const usz released = astia::mm::kernel_frames().available_frames() - before;
            if (released != 0)
                logs::info("reclaimed %llu KiB reclaimable memory",
                           static_cast<unsigned long long>(
                               released * astia::mm::allocator::frame_size / 1024));

            co_return astia::error_t::enone;
        }
    } // namespace

    u64 rsdp() {
        return validated_rsdp;
    }

    u64 ioapic_base() {
        return ioapic_address_value;
    }

    const hpet_info& hpet() {
        return hpet_value;
    }

    u8 gsi_for_irq(u8 irq) {
        u8 gsi = 0xff;

        return gsi_for_irq_checked(irq, gsi) ? gsi : 0xff;
    }

    bool resolve_pci_route(u8 bus, u8 device, u8 function, u8 pin, pci_route& out) {
        out = pci_route{};

        if (!prt_ready)
            return false;

        detail::prt_route route{};
        detail::prt_error error = detail::prt_error::none;

        if (!detail::resolve_prt_route(interpreter, bus, device, function, pin, route,
                                       error)) {
            logs::info("PRT unavailable bdf=%u:%u.%u pin=%u (%s)", bus, device, function,
                       pin, detail::prt_error_text(error));

            return false;
        }

        u8 gsi = 0xff;

        if (route.direct) {
            if (route.gsi == 0 || route.gsi == 0xff)
                return false;

            gsi = route.gsi;
        }
        else if (!gsi_for_irq_checked(route.irq, gsi)) {
            return false;
        }

        if (route.irq > 15 || gsi == 0xff)
            return false;

        out.irq    = route.irq;
        out.gsi    = gsi;
        out.pin    = pin;
        out.direct = route.direct;
        out.valid  = true;

        logs::info("PRT bdf=%u:%u.%u pin=%u irq=%u gsi=%u source=%s", bus, device,
                   function, pin, route.irq, gsi, route.direct ? "gsi" : "link");

        return true;
    }

    bool shutdown_supported() {
        return s5_ready;
    }

    bool shutdown() {
        return astia::shutdown::initiate();
    }

    bool reboot_supported() {
        return reset_ready;
    }

    bool reboot() {
        if (!reset_ready)
            return false;

        return astia::shutdown::initiate(platform_reset, nullptr);
    }
} // namespace astia::acpi

extern "C" bool astia_acpi_test_override(const char*, astia::acpi::detail::memory_reader&,
                                         astia::u64&) __attribute__((weak));

ASTIA_INIT_STEP(memory, acpi, astia::acpi::step_acpi, "boot_info", "paging", "heap")
ASTIA_INIT_STEP(devices, acpi_reclaim, astia::acpi::step_acpi_reclaim, "acpi", "smp")
