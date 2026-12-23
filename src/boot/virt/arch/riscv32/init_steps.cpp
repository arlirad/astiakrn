#include <astia/arch/page_map.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/heap.hpp>

#include "board.hpp"
#include "boot_state.hpp"

#include <new>

// The host <new> declares the sized deallocation forms only when the
// compiler advertises __cpp_sized_deallocation.  The kernel implements them
// unconditionally (src/mm/new.cpp), so declare them here as well: a
// freestanding libstdc++ build that hides them would otherwise fail to
// compile the heap-linkage probe below (astiakrn#1312).
void operator delete(void*, astia::usz) noexcept;
void operator delete[](void*, astia::usz) noexcept;

namespace astia::arch::riscv32 {
    /// True when a BAR may be mapped: inside the MMIO window and never
    /// aliasing ECAM (port.cpp).
    bool pci_bar_window_valid(astia::u64 base, astia::u64 size);
} // namespace astia::arch::riscv32

// Generic init steps the RISC-V 32-bit port must register: the boot
// information handoff, the heap virtual window on top of the kernel page map,
// and the interrupt controller the early entry already armed.
namespace astia::boot::riscv32::virt::early {
    namespace {
        /// Heap backing pages are freshly allocated frames mapped into the
        /// kernel identity map at their physical address.
        bool heap_map(astia::u64 virt, astia::u64 phys) {
            return astia::arch::kernel_page_map()->map_4k(
                virt, phys,
                astia::arch::page_flags::present | astia::arch::page_flags::writable |
                    astia::arch::page_flags::no_execute);
        }
    } // namespace

    core::task<void> step_boot_info(init::context& ctx) {
        ctx.info = astia::boot::riscv32::virt::published_boot_info();

        co_return ctx.info != nullptr ? astia::error_t::enone : astia::error_t::eio;
    }

    core::task<void> step_paging(init::context&) {
        // Reserved virtual window below the user image base; the physical
        // frames come from the generic frame allocator.
        constexpr astia::u64 heap_base  = 0x20000000ULL;
        constexpr astia::usz heap_bytes = 32_mib;

        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map, astia::mm::heap::unmap_kernel_page);

        // The window sits in the Sv32 low half, where every child keeps a
        // private copy of the top-level table: a heap page mapped after a
        // child exists would never reach it, and publishing the slot would
        // clobber that child's user mappings.  Back the whole window now,
        // before any address space is created, so children snapshot final
        // page-table entries.  The generic heap step is a no-op afterwards.
        if (!astia::mm::heap::init())
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }

    /// The arch library used to carry inert global operator delete stubs for
    /// the heap-less bring-up image.  Those stubs were strong while the real
    /// allocator in mm/new.cpp is weak, so every image that linked the arch
    /// library resolved deallocations to the inert copy: each deallocation was
    /// dropped and the heap grew without bound.  Probe both deallocation forms
    /// the image emits - unsized and sized - instead of trusting the link: one
    /// allocation through the global operators must leave the heap exactly
    /// where it started.
    core::task<void> step_heap_linkage(init::context&) {
        const usz baseline = astia::mm::heap::used();

        void* unsized = ::operator new(512);
        if (unsized == nullptr)
            co_return astia::error_t::enomem;

        const usz unsized_allocated = astia::mm::heap::used();

        ::operator delete(unsized);

        const usz unsized_released = astia::mm::heap::used();

        if (unsized_allocated <= baseline || unsized_released != baseline) {
            astia::log::context<"mm">::error(
                "global unsized delete does not release heap memory: baseline=%u "
                "allocated=%u released=%u",
                static_cast<unsigned>(baseline), static_cast<unsigned>(unsized_allocated),
                static_cast<unsigned>(unsized_released));

            co_return astia::error_t::eio;
        }

        constexpr usz sized_size = 768;

        void* sized = ::operator new(sized_size);
        if (sized == nullptr)
            co_return astia::error_t::enomem;

        const usz sized_allocated = astia::mm::heap::used();

        ::operator delete(sized, sized_size);

        const usz sized_released = astia::mm::heap::used();

        if (sized_allocated <= baseline || sized_released != baseline) {
            astia::log::context<"mm">::error(
                "global sized delete does not release heap memory: baseline=%u "
                "allocated=%u released=%u",
                static_cast<unsigned>(baseline), static_cast<unsigned>(sized_allocated),
                static_cast<unsigned>(sized_released));

            co_return astia::error_t::eio;
        }

        co_return astia::error_t::enone;
    }

    core::task<void> step_smp(init::context&) {
        // Single-hart bring-up: the other harts are parked in the entry stub.
        co_return astia::error_t::enone;
    }

    /// Publish the PCIe host bridge memory window so the generic PCI core
    /// can assign BARs: on a -kernel boot no firmware programmed them.
    core::task<void> step_pci_window(init::context&) {
        // The board and the user layout describe the same kernel windows
        // from two layers: keep them numerically tied.
        static_assert(astia::plat::riscv32_virt::pci_mmio_base ==
                          astia::arch::riscv32::user_layout_policy::pci_mmio_base,
                      "PCI MMIO base must match the user layout's kernel window");
        static_assert(astia::plat::riscv32_virt::pci_mmio_size ==
                          astia::arch::riscv32::user_layout_policy::pci_mmio_bytes,
                      "PCI MMIO size must match the user layout's kernel window");
        static_assert(astia::plat::riscv32_virt::ecam_base ==
                          astia::arch::riscv32::user_layout_policy::pci_ecam_base,
                      "ECAM base must match the user layout's kernel window");
        static_assert(astia::plat::riscv32_virt::ecam_bus_bytes ==
                          astia::arch::riscv32::user_layout_policy::pci_ecam_bytes,
                      "ECAM window must match the user layout's kernel window");

        const bool added = astia::hw::pci_add_bar_window(
            astia::hw::pci_bar_window{astia::plat::riscv32_virt::pci_mmio_base,
                                      astia::plat::riscv32_virt::pci_mmio_base +
                                          astia::plat::riscv32_virt::pci_mmio_size,
                                      false});

        co_return added ? astia::error_t::enone : astia::error_t::eio;
    }

    /// Publish the PCI BAR mapper before the late PCI enumeration binds
    /// drivers: a driver's BAR acquire goes through this hook.
    core::task<void> step_pci_mmio(init::context&) {
        const bool registered = astia::hw::pci_set_mmio_mapper(
            astia::arch::pci_mmio_map, astia::arch::pci_mmio_unmap);

        // Reject a BAR that leaves the MMIO window or aliases ECAM before the
        // driver ever touches it.
        const bool validated =
            astia::hw::pci_set_bar_validator(astia::arch::riscv32::pci_bar_window_valid);

        co_return registered&& validated ? astia::error_t::enone : astia::error_t::eio;
    }

    core::task<void> step_interrupts(init::context&) {
        // stvec, the PLIC and the SBI timer are already armed by the early
        // entry before kmain_entry.
        co_return astia::error_t::enone;
    }
} // namespace astia::boot::riscv32::virt::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::riscv32::virt::early::step_boot_info)
ASTIA_INIT_STEP(memory, paging, astia::boot::riscv32::virt::early::step_paging, "frames")
ASTIA_INIT_STEP(memory, heap_linkage,
                astia::boot::riscv32::virt::early::step_heap_linkage, "heap")
ASTIA_INIT_STEP(devices, pci_window, astia::boot::riscv32::virt::early::step_pci_window,
                "boot_info")
ASTIA_INIT_STEP(devices, pci_mmio, astia::boot::riscv32::virt::early::step_pci_mmio,
                "pci_window")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::riscv32::virt::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, smp, astia::boot::riscv32::virt::early::step_smp, "boot_info",
                "interrupts")
