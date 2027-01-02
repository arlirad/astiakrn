#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/boot.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/memory.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "gdt.hpp"
#include "paging.hpp"

// Arch init steps for the generic i686 kernel.  M1 installs the kernel page
// map (identity, 4 KiB pages) and arms the PIC/PIT interrupt path; the TSS
// and ring-3 pieces follow with the userspace milestone.

extern "C" char __image_start[];
extern "C" char __kernel_end[];

namespace astia::arch::i686 {
    namespace {
        constexpr u64 block_2m = 2ull << 20;

        // Function-local so the kernel keeps no .init_array entry for the
        // destructor registration: the kernel page map lives for the whole
        // kernel.
        page_map& kernel_map() {
            static page_map value;

            return value;
        }

        bool map_heap_page(u64 virt, u64 phys) {
            return kernel_map().map(virt, phys, 1,
                                    page_flags::present | page_flags::writable);
        }

        u64 align_down_2m(u64 value) {
            return value & ~(block_2m - 1);
        }

        u64 align_up_2m(u64 value) {
            return (value + block_2m - 1) & ~(block_2m - 1);
        }

        // PCI BARs live above the RAM the identity map covers, so their
        // physical extent is mapped on demand at the same virtual address.
        // Every driver MMIO access then uses the BAR address unchanged.
        bool map_pci_mmio(u64 physical, u64 size, bool, arch::pci_mmio_mapping& mapping) {
            mapping = {};

            if (size == 0 || physical + size < physical)
                return false;

            const u64 first = physical & ~static_cast<u64>(mm::page_mask);
            const u64 last =
                (physical + size + mm::page_size - 1) & ~static_cast<u64>(mm::page_mask);

            constexpr page_flags flags = page_flags::present | page_flags::writable |
                                         page_flags::cache_disable |
                                         page_flags::no_execute;

            u64 page = first;

            for (; page < last; page += mm::page_size) {
                if (kernel_map().map(page, page, 1, flags))
                    continue;

                for (u64 undo = first; undo < page; undo += mm::page_size) {
                    (void) kernel_map().unmap(undo);
                }

                return false;
            }

            mapping.physical        = physical;
            mapping.virtual_address = physical;
            mapping.mapped_base     = first;
            mapping.size            = size;

            return true;
        }

        void unmap_pci_mmio(u64 virtual_address, u64 size) {
            const u64 first = virtual_address & ~static_cast<u64>(mm::page_mask);
            const u64 last  = (virtual_address + size + mm::page_size - 1) &
                             ~static_cast<u64>(mm::page_mask);

            for (u64 page = first; page < last; page += mm::page_size) {
                (void) kernel_map().unmap(page);
            }
        }

        core::task<void> step_paging(init::context& ctx) {
            if (ctx.info == nullptr)
                co_return error_t::eio;

            page_map map = page_map::create();

            if (!map.valid())
                co_return error_t::eio;

            u64 top = 0;

            if (!mm::usable_top(ctx.info->memory, top) || top == 0)
                co_return error_t::eio;

            // PAE spans the whole 32-bit virtual space, but the i686 direct
            // map is exactly [0, 4 GiB): the boot memory map is clipped there
            // already, and clamping again keeps this loop from wrapping a
            // >= 4 GiB identity address onto slot 0.
            if (top > direct_map_limit)
                top = direct_map_limit;

            top = align_up_2m(top);

            constexpr page_flags rw = page_flags::present | page_flags::writable;

            // Identity map every physical address the kernel may touch: the
            // image, the Multiboot structures, the frame bitmaps and the
            // direct map itself.
            for (u64 physical = 0; physical < top; physical += block_2m) {
                if (!map.map(physical, physical, block_2m / mm::page_size,
                             rw | page_flags::large))
                    co_return error_t::eio;
            }

            // The frame bitmap itself is parked after the image by the
            // allocator; its span is inside the identity map already.

            const u64 image_end = reinterpret_cast<u64>(__kernel_end);
            u64       heap_base = align_down_2m(image_end) + block_2m;

            // The frame allocator parks its bitmaps right after the image.  An
            // identity-mapped heap window must not overlap them, so start
            // above the metadata span and reserve the window in the frame pool.
            const u64 metadata_end = mm::kernel_frames().metadata_physical() +
                                     mm::kernel_frames().metadata_size();

            if (heap_base < metadata_end)
                heap_base = align_up_2m(metadata_end);

            mm::kernel_frames().reserve(heap_base, mm::heap::region_bytes);

            mm::heap::configure(reinterpret_cast<void*>(heap_base),
                                mm::heap::region_bytes, map_heap_page,
                                mm::heap::unmap_kernel_page);

            kernel_map() = static_cast<page_map&&>(map);

            kernel_map().activate();

            hw::pci_set_mmio_mapper(map_pci_mmio, unmap_pci_mmio);

            // The generic Multiboot entry starts with paging off (the early
            // bring-up stage owns the PSE identity map only in its own
            // image); installing the kernel page map is what turns it on.
            paging::enable();

            co_return error_t::enone;
        }

        core::task<void> step_gdt_tss(init::context&) {
            // M1 keeps the flat ring-0 GDT; the TSS and user segments arrive
            // with the ring-3 path.
            gdt::install();

            co_return error_t::enone;
        }

        core::task<void> step_interrupts(init::context&) {
            co_return init_interrupts() ? error_t::enone : error_t::eio;
        }

        core::task<void> step_smp(init::context&) {
            // Single CPU in M1: the boot CPU is online, nothing to start.
            cpu::note_online(0);

            co_return error_t::enone;
        }
    } // namespace
} // namespace astia::arch::i686

ASTIA_INIT_STEP(memory, paging, astia::arch::i686::step_paging, "frames")
ASTIA_INIT_STEP(devices, gdt_tss, astia::arch::i686::step_gdt_tss, "heap")
ASTIA_INIT_STEP(devices, interrupts, astia::arch::i686::step_interrupts, "paging",
                "gdt_tss")
ASTIA_INIT_STEP(devices, smp, astia::arch::i686::step_smp, "boot_info", "gdt_tss",
                "interrupts")
