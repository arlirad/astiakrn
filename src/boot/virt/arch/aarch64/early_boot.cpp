#include "early_boot.hpp"

#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/boot/aarch64/fdt.hpp>
#include <astia/dev/tty_input.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "../../arch/aarch64/entropy.hpp"
#include "../../arch/aarch64/pci_config.hpp"
#include "../../arch/aarch64/pci_mmio.hpp"
#include "board.hpp"
#include "boot_handoff.hpp"
#include "console.hpp"
#include "serial/pl011.hpp"

extern "C" char __image_start[];
extern "C" char __image_end[];
extern "C" char __text_start[];
extern "C" char __text_end[];
extern "C" char __rodata_start[];
extern "C" char __rodata_end[];
extern "C" char __data_start[];
extern "C" char __stack_bottom[];
extern "C" char __stack_top[];
extern "C" char __vector_table[];

namespace astia::boot::aarch64::virt::early {
    namespace {
        using namespace astia::plat::aarch64_virt;
        using astia::hw::pl011::pl011_uart;

        // TTBR1 window for the kernel direct map (TCR_EL1.T1SZ = 16).
        u64 direct_map_base() {
            return astia::arch::direct_map_base;
        }

        using astia::arch::page_flags;
        using astia::arch::page_map;

        constexpr u64 page_size = 4096;
        constexpr u64 block_2m  = 2_mib;
        // Bound one IRQ's FIFO drain so a stuck RXFE bit cannot wedge the
        // handler; the PL011 FIFO holds 16 bytes, the margin covers refills.
        constexpr u32 receive_drain_limit = 64;

        constexpr page_flags ram_flags =
            page_flags::present | page_flags::writable | page_flags::no_execute;
        constexpr page_flags text_flags = page_flags::present;
        constexpr page_flags stack_flags =
            page_flags::present | page_flags::writable | page_flags::no_execute;
        constexpr page_flags read_only_flags =
            page_flags::present | page_flags::no_execute;
        constexpr page_flags device_flags =
            page_flags::present | page_flags::writable | page_flags::device;

        struct state {
            page_map               map;
            boot_info              parsed;
            astia::boot::boot_info generic;
        };

        state& boot_state() {
            static state value{};

            return value;
        }

        class pl011_console_backend final : public astia::dev::console_backend {
            public:
            void set_base(u64 base) {
                uart_ = pl011_uart{base};
            }

            bool write_byte(astia::u8 byte) override {
                return uart_.write_byte(byte);
            }

            /// Drain the receive FIFO into the virtual terminal input path
            /// and drop the level-sensitive interrupt sources afterwards.
            void handle_interrupt() {
                const astia::u32 status = uart_.interrupt_status();

                if ((status & pl011_uart::receive_interrupt_bits) == 0)
                    return;

                for (astia::u32 drained = 0;
                     drained < receive_drain_limit && !uart_.receive_empty(); ++drained) {
                    (void) astia::dev::tty_input_write(uart_.read_byte());
                }

                uart_.clear_interrupts(pl011_uart::receive_interrupt_bits);
            }

            void enable_receive() {
                uart_.enable_receive_interrupt();
            }

            private:
            pl011_uart uart_{0};
        };

        pl011_console_backend console_backend{};

        [[nodiscard]] bool align_up(u64 value, u64 alignment, u64& result) {
            const u64 mask = alignment - 1;

            if (value > ~u64{0} - mask)
                return false;

            result = (value + mask) & ~mask;

            return true;
        }

        [[nodiscard]] u64 align_down(u64 value, u64 alignment) {
            return value & ~(alignment - 1);
        }

        /// Map [base, base+size) a second time in the TTBR1 high half with
        /// 2 MiB blocks where possible and 4 KiB pages at the edges.  The
        /// kernel reaches physical memory through this alias so a user
        /// mapping can never shadow the frame it is touching.
        [[nodiscard]] bool map_direct_region(page_map& map, u64 base, u64 size,
                                             page_flags flags) {
            if (size == 0)
                return true;

            const u64 start = align_down(base, page_size);
            u64       end   = 0;

            u64 raw_end = 0;

            if (!mm::range_end(base, size, raw_end) ||
                !align_up(raw_end, page_size, end) || end <= start)
                return false;

            u64 address = start;

            while (address < end && (address & (block_2m - 1)) != 0) {
                if (!map.map(direct_map_base() + address, address, 1, flags))
                    return false;

                address += page_size;
            }

            while (end - address >= block_2m) {
                if (!map.map(direct_map_base() + address, address,
                             block_2m / mm::page_size, flags | page_flags::large))
                    return false;

                address += block_2m;
            }

            while (address < end) {
                if (!map.map(direct_map_base() + address, address, 1, flags))
                    return false;

                address += page_size;
            }

            return true;
        }

        void* direct_access(u64 physical) {
            return reinterpret_cast<void*>(direct_map_base() + physical);
        }

        u64 direct_physical(const void* address) {
            const u64 value = reinterpret_cast<u64>(address);

            // Kernel code and boot data stay at their low identity address;
            // only direct-map pointers need the high-half translation undone.
            return value >= direct_map_base() ? value - direct_map_base() : value;
        }

        /// Identity-map [base, base+size) with 2 MiB blocks where possible and
        /// 4 KiB pages at the edges.  `flags` selects RAM versus device policy.
        [[nodiscard]] bool map_region(page_map& map, u64 base, u64 size,
                                      page_flags flags) {
            if (size == 0)
                return true;

            const u64 start = align_down(base, page_size);
            u64       end   = 0;

            if (!align_up(base + size, page_size, end) || end <= start)
                return false;

            u64 address = start;

            while (address < end && (address & (block_2m - 1)) != 0) {
                if (!map.map(address, address, 1, flags))
                    return false;

                address += page_size;
            }

            while (end - address >= block_2m) {
                if (!map.map(address, address, block_2m / mm::page_size,
                             flags | page_flags::large))
                    return false;

                address += block_2m;
            }

            while (address < end) {
                if (!map.map(address, address, 1, flags))
                    return false;

                address += page_size;
            }

            return true;
        }

        /// Map exactly [base, base+size) page by page, overriding whichever
        /// block mapping covered it before.
        [[nodiscard]] bool map_pages(page_map& map, u64 base, u64 size,
                                     page_flags flags) {
            if (size == 0)
                return true;

            const u64 start = align_down(base, page_size);
            u64       end   = 0;

            if (!align_up(base + size, page_size, end) || end <= start)
                return false;

            for (u64 address = start; address < end; address += page_size) {
                if (!map.map(address, address, 1, flags))
                    return false;
            }

            return true;
        }

        constexpr u64 dtb_magic = 0xd00dfeedull;

        /// A boot protocol may hand over the FDT pointer in x0; trust it only
        /// when the magic says it really is an FDT.
        auto fdt_at = [](u64 address) {
            // Only RAM can hold the blob; a stale or non-RAM pointer must not
            // be dereferenced before the MMU is up.
            if (address == 0 || (address & 7u) != 0 || address < ram_base ||
                address >= ram_base + 0x80000000ull)
                return false;

            const auto* bytes = reinterpret_cast<const u8*>(address);

            const u64 magic = (static_cast<u64>(bytes[0]) << 24) |
                              (static_cast<u64>(bytes[1]) << 16) |
                              (static_cast<u64>(bytes[2]) << 8) | bytes[3];

            return magic == dtb_magic;
        };
    } // namespace

    bool prepare(u64 dtb_hint) {
        state& st = boot_state();

        const u64 dtb_base = fdt_at(dtb_hint) ? dtb_hint : dtb_address;

        const fdt::error parse_error =
            fdt::parse(reinterpret_cast<const u8*>(dtb_base), dtb_window_size,
                       fdt::console_policy{pl011_base, pl011_size}, st.parsed);

        if (parse_error != fdt::error::none)
            return false;

        // Publish the host bridge windows and the ECAM backend before any
        // BAR or config access: the mapper accepts a BAR only inside a
        // window, and PCI config needs the ECAM base.
        if (st.parsed.pci.present) {
            astia::arch::aarch64::set_pci_mmio_windows(st.parsed.pci.mmio,
                                                       st.parsed.pci.mmio_count);

            astia::arch::aarch64::set_pci_ecam(st.parsed.pci.base, st.parsed.pci.size,
                                               st.parsed.pci.bus_start,
                                               st.parsed.pci.bus_end);
        }

        pl011_uart console{st.parsed.console.base != 0 ? st.parsed.console.base
                                                       : pl011_base};

        console.initialize(st.parsed.console.clock_hz);

        st.map = page_map::create();

        if (!st.map.valid())
            return false;

        astia::arch::aarch64::install_boot_random_seed(st.parsed.rng_seed,
                                                       st.parsed.rng_seed_length);

        for (usz index = 0; index < st.parsed.memory.count(); ++index) {
            const mm::memory_region& region = st.parsed.memory[index];

            if (region.type != mm::memory_type::usable)
                continue;

            if (!map_region(st.map, region.base, region.size, ram_flags))
                return false;
        }

        const u64 image_start =
            align_down(reinterpret_cast<u64>(__image_start), page_size);
        u64 image_end = 0;

        if (!align_up(reinterpret_cast<u64>(__image_end), page_size, image_end) ||
            image_end <= image_start)
            return false;

        const u64 image_size = image_end - image_start;

        const u64 text_start   = reinterpret_cast<u64>(__text_start);
        const u64 text_end     = reinterpret_cast<u64>(__text_end);
        const u64 rodata_start = reinterpret_cast<u64>(__rodata_start);
        const u64 rodata_end   = reinterpret_cast<u64>(__rodata_end);
        const u64 data_start   = reinterpret_cast<u64>(__data_start);

        // The image is mapped by permission: text read-only executable,
        // rodata read-only non-executable, data/bss/stack writable
        // non-executable.
        if (!map_pages(st.map, text_start, text_end - text_start, text_flags) ||
            !map_pages(st.map, rodata_start, rodata_end - rodata_start,
                       read_only_flags) ||
            !map_pages(st.map, data_start, image_end - data_start, stack_flags))
            return false;

        const u64 stack_start =
            align_down(reinterpret_cast<u64>(__stack_bottom), page_size);
        u64 stack_end = 0;

        if (!align_up(reinterpret_cast<u64>(__stack_top), page_size, stack_end) ||
            stack_end <= stack_start)
            return false;

        if (!map_region(st.map, stack_start, stack_end - stack_start, stack_flags))
            return false;

        u64 dtb_size = 0;

        if (!align_up(st.parsed.dtb_size, page_size, dtb_size) || dtb_size == 0)
            return false;

        if (!map_region(st.map, dtb_base, dtb_size, read_only_flags))
            return false;

        if (!map_region(st.map, st.parsed.console.base, pl011_size, device_flags))
            return false;

        if (st.parsed.rtc.present) {
            if (st.parsed.rtc.size == 0 ||
                !map_region(st.map, st.parsed.rtc.base, st.parsed.rtc.size, device_flags))
                return false;

            astia::arch::aarch64::install_wall_clock(st.parsed.rtc.base);
        }

        if (st.parsed.gic.present) {
            if (!map_region(st.map, st.parsed.gic.distributor_base,
                            st.parsed.gic.distributor_size, device_flags) ||
                !map_region(st.map, st.parsed.gic.redistributor_base,
                            st.parsed.gic.redistributor_size, device_flags))
                return false;
        }

        for (u32 index = 0; index < st.parsed.virtio_mmio_count; ++index) {
            const virtio_mmio_info& device = st.parsed.virtio_mmio[index];

            if (!map_region(st.map, device.base, device.size, device_flags))
                return false;
        }

        if (st.parsed.pci.present) {
            if (!map_region(st.map, st.parsed.pci.base, st.parsed.pci.size, device_flags))
                return false;
        }

        *astia::arch::kernel_page_map() = static_cast<page_map&&>(st.map);

        astia::arch::kernel_page_map()->activate();

        // The identity map shares the low half with user address spaces, so
        // a user mapping can shadow the kernel's view of a physical frame.
        // Map usable RAM again in the TTBR1 high half and point the frame
        // allocator's accessors at it: frame zeroing, DMA buffers and page
        // tables then never touch a user-visible virtual address.
        {
            page_map& direct = *astia::arch::kernel_direct_map();

            direct = page_map::create();

            if (!direct.valid())
                return false;

            for (usz index = 0; index < st.parsed.memory.count(); ++index) {
                const mm::memory_region& region = st.parsed.memory[index];

                if (region.type != mm::memory_type::usable)
                    continue;

                if (!map_direct_region(direct, region.base, region.size, ram_flags))
                    return false;
            }

            // Loader-owned RAM may be described outside /memory, so it is not
            // guaranteed to have a usable-region alias. Keep the initrd and
            // DTB reachable through the same high map before the generic
            // frame accessors start returning direct-map pointers.
            if (st.parsed.initrd_end > st.parsed.initrd_start &&
                !map_direct_region(direct, st.parsed.initrd_start,
                                   st.parsed.initrd_end - st.parsed.initrd_start,
                                   ram_flags))
                return false;

            if (!map_direct_region(direct, dtb_base, dtb_size, ram_flags))
                return false;

            astia::arch::set_kernel_direct_map(direct.root(), direct_map_base());
            astia::arch::kernel_page_map()->activate();

            mm::kernel_frames().configure_access(direct_access, direct_physical);
        }

        // The PCI ECAM window is identity mapped above; hand it to the
        // config-space accessors so drivers can enumerate the bus.
        if (st.parsed.pci.present)
            astia::arch::aarch64::set_pci_ecam(st.parsed.pci.base, st.parsed.pci.size,
                                               st.parsed.pci.bus_start,
                                               st.parsed.pci.bus_end);

        if (!fill_boot_info(st.parsed, st.generic))
            return false;

        (void) st.generic.memory.try_add(image_start, image_size,
                                         mm::memory_type::reserved);
        (void) st.generic.memory.try_add(dtb_base, dtb_size, mm::memory_type::reserved);

        // The frame allocator reserves `boot_data` plus the kernel image; mark
        // the DTB there so the heap's backing frames never zero a read-only
        // DTB page.
        st.generic.boot_data.paddr = dtb_base;
        st.generic.boot_data.size  = dtb_size;

        console_backend.set_base(st.parsed.console.base);
        (void) astia::dev::register_console("/dev/ttyS0", &console_backend);

        // Enable FP/SIMD at EL1 and EL0.  The compiler may emit NEON for
        // library code (memset/memcpy and struct copies) even with no float
        // in the source; leaving CPACR_EL1.FPEN clear traps those
        // instructions as undefined.
        u64 cpacr = 0;

        __asm__ volatile("mrs %0, cpacr_el1" : "=r"(cpacr));

        cpacr |= 3ull << 20;

        __asm__ volatile("msr cpacr_el1, %0" : : "r"(cpacr) : "memory");
        __asm__ volatile("isb" : : : "memory");

        __asm__ volatile("msr vbar_el1, %0" : : "r"(__vector_table) : "memory");
        __asm__ volatile("isb" : : : "memory");

        return true;
    }

    const astia::boot::boot_info& info() {
        return boot_state().generic;
    }

    const astia::boot::aarch64::virt::boot_info& platform_info() {
        return boot_state().parsed;
    }

    astia::dev::console_backend* serial_console_backend() {
        return &console_backend;
    }

    bool serial_console_enable_receive() {
        console_backend.enable_receive();

        return true;
    }

    void serial_console_irq(void*) {
        console_backend.handle_interrupt();
    }
} // namespace astia::boot::aarch64::virt::early
