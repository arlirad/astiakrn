#include <astia/arch/page_map.hpp>
#include <astia/hw/uart16550.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "../../dev/console.hpp"
#include "board.hpp"
#include "boot_state.hpp"
#include "smp.hpp"

#include <new>

// The host <new> declares the sized deallocation forms only when the
// compiler advertises __cpp_sized_deallocation.  The kernel implements them
// unconditionally (src/mm/new.cpp), so declare them here as well: a
// freestanding libstdc++ build that hides them would otherwise fail to
// compile the heap-linkage probe below (astiakrn#1312).
void operator delete(void*, astia::usz) noexcept;
void operator delete[](void*, astia::usz) noexcept;

// Generic init steps the RISC-V port must register: the boot information
// handoff, the heap virtual window on top of the kernel page map, and the
// interrupt controller the early entry already armed.
namespace astia::boot::riscv64::virt::early {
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
        ctx.info = astia::boot::riscv64::virt::published_boot_info();

        co_return ctx.info != nullptr ? astia::error_t::enone : astia::error_t::eio;
    }

    core::task<void> step_paging(init::context&) {
        // Kernel low-half window (Sv39 slot 64), shared by every address
        // space through page_map::create(parent); the physical frames come
        // from the generic frame allocator.
        constexpr astia::u64 heap_base  = 0x0000001000000000ULL;
        constexpr astia::usz heap_bytes = 32_mib;

        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map, astia::mm::heap::unmap_kernel_page);

        // Each address space owns its page tables: a bounded create/map/
        // destroy cycle must return every frame to the allocator.  This is
        // the regression check for the arena -> frame allocator switchover.
        const astia::usz frames_before = astia::mm::kernel_frames().available_frames();

        for (astia::u32 round = 0; round < 32; ++round) {
            astia::arch::page_map map =
                astia::arch::page_map::create(astia::arch::kernel_page_map());

            if (!map.valid() ||
                !map.map_4k(0xFFFFFFC080000000ULL + round * 0x2000ULL, 0x88000000ULL,
                            astia::arch::page_flags::present |
                                astia::arch::page_flags::writable |
                                astia::arch::page_flags::user))
                co_return astia::error_t::eio;
        }

        if (astia::mm::kernel_frames().available_frames() != frames_before)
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

    namespace {
        /// Diagnostic console over the NS16550A MMIO block for platforms
        /// whose serial port is not exposed as a 16550 tty driver.
        class uart_console_backend final : public astia::dev::console_backend {
            public:
            bool write_byte(astia::u8 byte) override {
                const char text[2]{static_cast<char>(byte), '\0'};

                console_.write(text);

                return true;
            }

            private:
            astia::hw::uart16550 console_{astia::plat::riscv64_virt::uart_base};
        };

        uart_console_backend console_backend;
    } // namespace

    core::task<void> step_console_tty(init::context&) {
        co_return astia::dev::serial_console_init(&console_backend)
            ? astia::error_t::enone
            : astia::error_t::eio;
    }

    core::task<void> step_smp(init::context&) {
        co_return astia::arch::riscv64::smp::start_harts() ? astia::error_t::enone
                                                           : astia::error_t::eio;
    }

    core::task<void> step_interrupts(init::context&) {
        // stvec, the PLIC and the SBI timer are already armed by the early
        // entry before kmain_entry.
        co_return astia::error_t::enone;
    }
} // namespace astia::boot::riscv64::virt::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::riscv64::virt::early::step_boot_info)
ASTIA_INIT_STEP(memory, paging, astia::boot::riscv64::virt::early::step_paging, "frames")
ASTIA_INIT_STEP(memory, heap_linkage,
                astia::boot::riscv64::virt::early::step_heap_linkage, "heap")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::riscv64::virt::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, smp, astia::boot::riscv64::virt::early::step_smp, "boot_info",
                "interrupts")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::riscv64::virt::early::step_console_tty,
                "fs", "interrupts")
