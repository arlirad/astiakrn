#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/boot.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/memory.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/memory_map.hpp>

#include "gdt.hpp"
#include "image_map.hpp"
#include "io.hpp"
#include "pci_mmio_owner.hpp"
#include "smp.hpp"

// Kernel image bounds from the linker script; both are *physical* addresses
// (see cmake/linker/virt-x86_64.ld): the frame allocator reserves
// [__kernel_start, __kernel_end) and parks its bitmap right after it.
extern "C" char __kernel_start[];
extern "C" char __kernel_end[];
extern "C" char __image_boot_headers_start[];
extern "C" char __image_boot_headers_end[];
extern "C" char __image_boot_text_start[];
extern "C" char __image_boot_text_end[];
extern "C" char __image_boot_rodata_start[];
extern "C" char __image_boot_rodata_end[];
extern "C" char __image_boot_bss_start[];
extern "C" char __image_boot_bss_end[];
extern "C" char __image_text_start[];
extern "C" char __image_text_end[];
extern "C" char __image_rodata_start[];
extern "C" char __image_rodata_end[];
extern "C" char __image_tables_start[];
extern "C" char __image_tables_end[];
extern "C" char __image_data_start[];

namespace astia::arch {
    namespace {
        /// The kernel's own address space, built once by the paging step.
        /// Function-local: a namespace-scope page_map would register its
        /// destructor in .init_array, and the x86_64 entry runs no static
        /// constructors (astiakrn#419/#1255).  First use is single-threaded
        /// (the paging step), and the kernel builds with
        /// -fno-threadsafe-statics, so the .bss guard needs no lock.
        page_map& kernel_map_storage() {
            static page_map value;

            return value;
        }

        bool kernel_map_live = false;

        /// Page-mapper handed to mm::heap, so heap growth can create
        /// virtual->physical mappings without mm ever seeing a page_map.
        /// The window is prepared first, so this is a leaf-only install: no
        /// lock and no TLB shootdown, safe from interrupt context.
        bool map_heap_page(u64 virt, u64 phys) {
            return kernel_map_storage().install_leaf(
                       virt, phys, page_flags::present | page_flags::writable) ==
                   page_map::leaf_install::installed;
        }

        bool prepare_heap_window(u64 virt, usz pages) {
            return kernel_map_storage().prepare_window(virt, pages);
        }

        void* direct_access(u64 physical) {
            return reinterpret_cast<void*>(kernel_base + physical);
        }

        u64 direct_physical(const void* address) {
            return reinterpret_cast<u64>(address) - kernel_base;
        }
    } // namespace

    page_map* kernel_page_map() {
        return kernel_map_live ? &kernel_map_storage() : nullptr;
    }
} // namespace astia::arch

namespace astia::arch::x86_64 {
    namespace {
        void enable_execute_disable() {
            constexpr u64 msr_efer = 0xC0000080;
            constexpr u64 efer_nxe = 1ull << 11;

            wrmsr(msr_efer, rdmsr(msr_efer) | efer_nxe);
        }

        void enable_write_protect() {
            constexpr u64 cr0_wp = 1ull << 16;

            u64 value = 0;

            asm volatile("mov %%cr0, %0" : "=r"(value));

            value |= cr0_wp;

            asm volatile("mov %0, %%cr0" : : "r"(value) : "memory");
        }

        kernel_image_segment image_span(char* start, char* end, page_flags flags) {
            const u64 first = reinterpret_cast<u64>(start);
            const u64 last  = reinterpret_cast<u64>(end);

            return {first, last - first, flags};
        }
    } // namespace

    static core::task<void> step_paging(init::context& ctx) {
        if (!ctx.info)
            co_return astia::error_t::eio;

        enable_execute_disable();

        page_map map = page_map::create();

        if (!map.valid())
            co_return astia::error_t::eio;

        constexpr u64 two_m = 2ull << 20;

        constexpr page_flags rw = page_flags::present | page_flags::writable;

        // Identity window [0, 1 GiB), mirroring what boot.S established:
        // everything still points into physical memory — the boot stack,
        // the frame bitmap, loaded modules, the loader's start info, and
        // the page-table frames themselves (page_map writes tables through
        // this window).
        for (u64 v = 0; v < pci_identity_window_size; v += two_m) {
            if (!map.map(v, v, two_m / mm::page_size, rw | page_flags::large))
                co_return astia::error_t::eio;
        }

        // Direct physical map: kernel_base + p -> p for every firmware-
        // described range below the usable-RAM top, except explicitly
        // unusable or disabled address space.  Undescribed holes stay
        // unmapped: the PCI MMIO hole must remain free so a BAR placed there
        // can be mapped uncached, and mapping the hole write-back is what
        // made 4 GiB guests reject their NIC.  Region ends are clipped to the
        // old contiguous extent so high reserved MMIO is not mapped.  The
        // 2 MiB rounding can map a page shared with a hole; a BAR there is
        // then refused by the alias check.
        u64 usable_top = 0;

        if (!mm::usable_top(ctx.info->memory, usable_top))
            co_return astia::error_t::eio;

        const u64 top = align_up(usable_top, two_m);

        for (const auto& region : ctx.info->memory) {
            // Direct-map only memory the kernel may hand out: usable RAM and
            // ACPI reclaimable (released to the frame allocator later).
            // Device MMIO is reached through its own uncached mappings, and
            // leaving reserved ranges out means a BAR can never alias a
            // write-back direct-map page.
            if (region.type != mm::memory_type::usable &&
                region.type != mm::memory_type::acpi_reclaimable)
                continue;

            u64 end = 0;

            if (!mm::region_end(region, end))
                co_return astia::error_t::eio;

            const u64 first = region.base & ~(two_m - 1);
            const u64 last  = align_up(end, two_m);
            const u64 stop  = last < top ? last : top;

            for (u64 p = first; p < stop; p += two_m) {
                if (!map.map(kernel_base + p, p, two_m / mm::page_size,
                             rw | page_flags::large))
                    co_return astia::error_t::eio;
            }
        }

        // The firmware may place the boot image in memory it does not report
        // as usable: the UKI is an EFI allocation, and the initrd (with every
        // boot module) lives inside it.  The kernel reads that image through
        // the direct map, so map its range explicitly.  It is RAM the kernel
        // owns during boot, never device MMIO.
        if (ctx.info->initrd.paddr != 0 && ctx.info->initrd.size != 0) {
            const u64 base = ctx.info->initrd.paddr;

            if (base > ~u64{0} - ctx.info->initrd.size)
                co_return astia::error_t::eio;

            const u64 first = base & ~mm::page_mask;
            const u64 end =
                align_up(base + ctx.info->initrd.size, static_cast<u64>(mm::page_size));

            if (end < first)
                co_return astia::error_t::eio;

            for (u64 p = first; p < end; p += mm::page_size) {
                if (!map.map(kernel_base + p, p, 1, rw))
                    co_return astia::error_t::eio;
            }
        }

        if (ctx.info->framebuffer.valid()) {
            const u64 length = static_cast<u64>(ctx.info->framebuffer.pitch) *
                               ctx.info->framebuffer.height;

            if (length == 0 || length > ~u64{0} - ctx.info->framebuffer.physical_address)
                co_return astia::error_t::eio;

            const u64 first = ctx.info->framebuffer.physical_address & ~mm::page_mask;
            const u64 end   = align_up(ctx.info->framebuffer.physical_address + length,
                                       static_cast<u64>(mm::page_size));
            if (end < first)
                co_return astia::error_t::eio;

            for (u64 p = first; p < end; p += mm::page_size) {
                if (!map.map(kernel_base + p, p, 1, rw | page_flags::cache_disable))
                    co_return astia::error_t::eio;
            }
        }

        // The kernel image is split into permission classes from the
        // linker-provided boundaries, then mapped twice: at image_base (where
        // the kernel links) and at its identity address (the boot window the
        // loader and the boot stack still use).
        const u64 phys_end = reinterpret_cast<u64>(__kernel_end);

        const kernel_image_segment segments[] = {
            image_span(__image_boot_headers_start, __image_boot_headers_end,
                       kernel_image_rodata_flags),
            image_span(__image_boot_text_start, __image_boot_text_end,
                       kernel_image_text_flags),
            image_span(__image_boot_rodata_start, __image_boot_rodata_end,
                       kernel_image_rodata_flags),
            image_span(__image_boot_bss_start, __image_boot_bss_end,
                       kernel_image_data_flags),
            image_span(__image_text_start, __image_text_end, kernel_image_text_flags),
            image_span(__image_rodata_start, __image_rodata_end,
                       kernel_image_rodata_flags),
            image_span(__image_tables_start, __image_tables_end,
                       kernel_image_table_flags),
            image_span(__image_data_start, __kernel_end, kernel_image_data_flags),
        };

        constexpr usz segment_count = sizeof(segments) / sizeof(segments[0]);

        if (!map_kernel_image_segments(map, image_base, segments, segment_count))
            co_return astia::error_t::eio;

        if (!map_kernel_image_segments(map, 0, segments, segment_count))
            co_return astia::error_t::eio;

        // kernel_base + physical aliases the same frames; leaving it writable
        // (or executable) would make the image window's W^X cosmetic.
        if (!protect_kernel_image_direct_map(map, kernel_base, segments, segment_count))
            co_return astia::error_t::eio;

        // Publish the heap window: it starts right after the image in the
        // image window and gets its frames + mappings in the heap step.
        const u64 heap_base = image_base + align_up(phys_end, mm::page_size);

        mm::heap::configure(reinterpret_cast<void*>(heap_base), mm::heap::region_bytes,
                            map_heap_page, mm::heap::unmap_kernel_page,
                            prepare_heap_window);

        kernel_map_storage() = static_cast<page_map&&>(map);
        kernel_map_live      = true;

        kernel_map_storage().activate();
        enable_write_protect();
        mm::kernel_frames().configure_access(direct_access, direct_physical);
        // The boot identity window is always write-back; everything else is
        // checked page by page against the live page map.
        pci_mmio_owner_configure(pci_identity_window_size,
                                 pci_mmio_va_limits_for(kernel_base, direct_map_limit,
                                                        mmio_window().base,
                                                        recursive_base, image_base));
        hw::pci_set_mmio_mapper(pci_mmio_owner_map, pci_mmio_owner_unmap);

        co_return astia::error_t::enone;
    }

    /// Arm the IDT, remap the PICs and start the PIT tick. Runs after
    /// paging (the IDT and handler stubs live in the kernel image, which
    /// the paging step maps) and leaves interrupts masked — kmain opens
    /// the gate once its selftest has proven the dispatch path works.
    static core::task<void> step_interrupts(init::context&) {
        co_return (init_interrupts()) ? astia::error_t::enone : astia::error_t::eio;
    }

    static core::task<void> step_gdt_tss(init::context&) {
        co_return (init_gdt_tss()) ? astia::error_t::enone : astia::error_t::eio;
    }

    static core::task<void> step_smp(init::context& ctx) {
        co_return (ctx.info != nullptr && smp::init(*ctx.info)) ? astia::error_t::enone
                                                                : astia::error_t::eio;
    }
} // namespace astia::arch::x86_64

namespace astia::arch {
    bool init_scheduler() {
        return x86_64::smp::init_scheduler();
    }

    mmio_conflict_status mmio_conflict_status_of(u64 base, u64 mapped_bytes) {
        return x86_64::pci_mmio_owner_conflict_status(base, mapped_bytes);
    }

    mmio_reserve_result mmio_reserve_generic(u64 base, u64 mapped_bytes,
                                             u64 virtual_address) {
        return x86_64::pci_mmio_owner_reserve_generic(base, mapped_bytes,
                                                      virtual_address);
    }

    bool mmio_release_generic(u64 virtual_address, u64 mapped_bytes) {
        return x86_64::pci_mmio_owner_release_generic(virtual_address, mapped_bytes);
    }

    bool pci_mmio_map(u64 physical, u64 size, bool prefetchable,
                      pci_mmio_mapping& mapping) {
        return x86_64::pci_mmio_owner_map(physical, size, prefetchable, mapping);
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        x86_64::pci_mmio_owner_unmap(virtual_address, size);
    }
} // namespace astia::arch

ASTIA_INIT_STEP(memory, paging, astia::arch::x86_64::step_paging, "frames")
ASTIA_INIT_STEP(devices, gdt_tss, astia::arch::x86_64::step_gdt_tss, "heap")
ASTIA_INIT_STEP(devices, interrupts, astia::arch::x86_64::step_interrupts, "paging",
                "gdt_tss")
ASTIA_INIT_STEP(devices, smp, astia::arch::x86_64::step_smp, "boot_info", "gdt_tss",
                "interrupts")
