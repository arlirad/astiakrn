#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/ppc64/mmu.hpp>
#include <astia/arch/ppc64/page_map.hpp>
#include <astia/arch/ppc64/pci.hpp>
#include <astia/arch/ppc64/timer.hpp>
#include <astia/arch/ppc64/user_layout.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/task.hpp>
#include <astia/di/context.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/memory.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/phys_window.hpp>
#include <astia/net/control.hpp>
#include <astia/net/registry.hpp>

#include "../../proc/proc.hpp"
#include "../../proc/scheduler.hpp"
#include "arch/ppc64/console.hpp"
#include "boot_handoff.hpp"
#include "context.hpp"
#include "generic_console.hpp"

#include <new>

namespace astia::boot::pseries::early {
    namespace {
        constexpr u64 heap_base  = 0x20000000ULL;
        constexpr usz heap_bytes = 32ULL * 1024 * 1024;

        /// Heap backing pages are arbitrary frames mapped into the kernel
        /// page map at their heap virtual address.
        alignas(4096) astia::u8 user_code_page[4096];
        alignas(4096) astia::u8 user_stack_page[4096];
        alignas(16) astia::u8 syscall_stack[8192];

        /// Stage a tiny ppc64 user image (li r0,0; sc; b .) and switch to it.
        /// The user ABI marker is the syscall entry's own report; there is no
        /// synchronous write syscall in the Astia ABI yet.
        [[maybe_unused]] void enter_staged_user() {
            auto* code = reinterpret_cast<astia::u32*>(user_code_page);

            code[0] = 0x38000000; // li r0, 0
            code[1] = 0x44000002; // sc
            code[2] = 0x48000000; // b .

            const astia::u64 kernel_stack =
                reinterpret_cast<astia::u64>(syscall_stack + sizeof syscall_stack);

            astia::arch::cpu::set_kernel_stack(kernel_stack);

            const astia::u64 stack_top = kernel_stack;

            astia::arch::page_map user_map =
                astia::arch::page_map::create(astia::arch::kernel_page_map());

            if (!user_map.valid())
                return;

            auto* map = &user_map;

            using astia::arch::page_flags;

            constexpr astia::u64 user_code =
                astia::arch::ppc64::user_layout_policy::image_base;
            constexpr astia::u64 user_stack = user_code + 0x1000;
            constexpr astia::u64 user_top   = user_code + 0x2000;

            if (!map->map(user_code, reinterpret_cast<astia::u64>(user_code_page), 1,
                          page_flags::present | page_flags::user))
                return;

            if (!map->map(user_stack, reinterpret_cast<astia::u64>(user_stack_page), 1,
                          page_flags::present | page_flags::user | page_flags::writable |
                              page_flags::no_execute))
                return;

            user_map.activate();

            astia::arch::context* next = astia::arch::context_create();
            if (next == nullptr)
                return;

            if (!astia::arch::context_prepare_user_start(next, stack_top, user_top,
                                                         user_code, 0, 0, 0))
                return;

            static astia::arch::context previous;

            astia::arch::context_switch(&previous, next);
        }

        bool heap_map(u64 virt, u64 phys) {
            static u32 mapped = 0;

            ++mapped;

            if (mapped == 1 || (mapped % 2048) == 0) {
                astia::plat::pseries::console output{0};

                output.write("ppc64-init: heap-map pages=");
                output.write_hex(mapped, 8);
                output.write_line("");
            }

            const bool mapped_ok = astia::arch::kernel_page_map()->map(
                virt, phys, 1,
                astia::arch::page_flags::present | astia::arch::page_flags::writable |
                    astia::arch::page_flags::no_execute);
            if (!mapped_ok) {
                astia::plat::pseries::console output{0};

                output.write("ppc64-init: heap-map FAILED virt=0x");
                output.write_hex(virt, 16);
                output.write(" phys=0x");
                output.write_hex(phys, 16);
                output.write(" h-enter=0x");
                output.write_hex(astia::arch::ppc64::last_hash_error(), 16);
                output.write_line("");
            }

            return mapped_ok;
        }
    } // namespace

    core::task<void> step_boot(init::context& ctx) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step boot_info");

        ctx.info = &published_boot_info();

        co_return astia::error_t::enone;
    }

    core::task<void> step_paging(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step paging");
        astia::mm::heap::configure(reinterpret_cast<void*>(heap_base), heap_bytes,
                                   heap_map, astia::mm::heap::unmap_kernel_page);

        // Regression for the kernel-half gap: a child address space created
        // before a kernel segment exists must still reach it after activation.
        {
            alignas(4096) static astia::u8 probe_page[4096];
            constexpr astia::u64           probe_ea = 0x30000000; // fresh 256 MiB segment

            astia::arch::page_map child =
                astia::arch::page_map::create(astia::arch::kernel_page_map());

            const bool mapped = astia::arch::kernel_page_map()->map(
                probe_ea, reinterpret_cast<astia::u64>(probe_page), 1,
                astia::arch::page_flags::present | astia::arch::page_flags::writable);

            bool reachable = false;

            if (mapped && child.valid()) {
                // The mapping call also installed the SLB entry; drop it so the
                // child's activation must propagate the segment itself.
                asm volatile("slbie %0" : : "r"(probe_ea) : "memory");
                asm volatile("isync" : : : "memory");

                child.activate();

                volatile astia::u64* probe =
                    reinterpret_cast<volatile astia::u64*>(probe_ea);

                probe[0]  = 0x5a5a5a5a;
                reachable = probe[0] == 0x5a5a5a5a;

                astia::arch::kernel_page_map()->activate();
            }

            astia::plat::pseries::console{0}.write_line(
                reachable ? "ppc64-init: kernel-half child check=ok"
                          : "ppc64-init: kernel-half child check=FAIL");
        }

        co_return astia::error_t::enone;
    }

    /// Arm the decrementer as the periodic tick source.  The ppc64 handler
    /// re-arms a 32-bit interval and the budget is effectively unbounded for
    /// the running system.
    core::task<void> step_interrupts(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step interrupts");

        u64 interval = astia::arch::ppc64::timebase_frequency() / 100;
        if (interval == 0)
            interval = 10000000;

        if (interval > 0x7fffffffull)
            interval = 0x7fffffffull;

        astia::arch::ppc64::decrementer_start(static_cast<astia::u32>(interval),
                                              0xffffffffu);
        astia::arch::ppc64::interrupts_enable();

        co_return astia::error_t::enone;
    }

    /// The arch library used to carry inert global operator delete stubs for
    /// the heap-less bring-up image.  Both those stubs and the real allocator
    /// in mm/new.cpp are weak, so link order decided which one the generic
    /// kernel got: when the stubs won, every deallocation was dropped and the
    /// heap grew without bound.  Probe the linked definitions instead of
    /// trusting the link: both the sized and the unsized form must return the
    /// heap to where it started.
    core::task<void> step_heap_linkage(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step heap_linkage");

        const usz baseline = astia::mm::heap::used();

        void* unsized_probe = ::operator new(512);
        void* sized_probe   = ::operator new(512);

        if (unsized_probe == nullptr || sized_probe == nullptr)
            co_return astia::error_t::enomem;

        const usz allocated = astia::mm::heap::used();

        ::operator delete(unsized_probe);

        const usz after_unsized = astia::mm::heap::used();

        ::operator delete(sized_probe, 512);

        const usz after_sized = astia::mm::heap::used();

        if (allocated <= baseline || after_unsized >= allocated ||
            after_sized != baseline) {
            astia::log::context<"mm">::error(
                "global delete does not release heap memory: baseline=%u allocated=%u "
                "unsized=%u sized=%u",
                static_cast<unsigned>(baseline), static_cast<unsigned>(allocated),
                static_cast<unsigned>(after_unsized), static_cast<unsigned>(after_sized));

            co_return astia::error_t::eio;
        }

        co_return astia::error_t::enone;
    }

    /// Publish the RTAS configuration-space backend: the instantiated firmware
    /// entry point, the config token pair and the PHB BUID/bus range.
    core::task<void> step_pci_rtas(init::context&) {
        astia::plat::pseries::console output{0};

        const boot_info& platform = platform_information();

        if (platform.pci_node_count == 0) {
            output.write_line("ppc64-init: pci-rtas no host bridge");

            co_return astia::error_t::enone;
        }

        const boot_info::pci_node& node = platform.pci_nodes[0];

        const u64 buid      = (static_cast<u64>(node.cells[0]) << 32) | node.cells[1];
        const u32 first_bus = node.bus_first;
        const u32 last_bus  = node.has_bus_range ? node.bus_last : node.bus_first;

        const bool configured = astia::arch::ppc64::set_pci_rtas(
            platform.rtas_entry, platform.rtas_read_pci_config_token,
            platform.rtas_write_pci_config_token, buid, first_bus, last_bus);

        astia::arch::ppc64::pci_window windows[boot_info::max_pci_ranges]{};

        u32 window_count = 0;

        for (u32 index = 0; index < node.range_count; ++index) {
            windows[window_count++] = {
                node.ranges[index].flags, node.ranges[index].pci_address,
                node.ranges[index].cpu_address, node.ranges[index].size};
        }

        const bool windows_configured =
            astia::arch::ppc64::set_pci_windows(windows, window_count);

        // The default DMA window is hypervisor-owned: the property names its
        // LIOBN and the I/O bus range the PE may use.  Without it the arch
        // DMA mapper refuses every buffer instead of programming a device
        // with a CPU address the PHB cannot translate.
        const bool dma_configured =
            node.has_dma_window &&
            astia::arch::ppc64::set_pci_dma_window(node.dma_liobn, node.dma_bus_base,
                                                   node.dma_size, node.dma_page_shift);

        if (node.has_ddw)
            astia::arch::ppc64::set_pci_ddw_tokens(node.ddw_tokens[0], node.ddw_tokens[1],
                                                   node.ddw_tokens[2]);

        output.write("ppc64-init: pci-rtas entry=0x");
        output.write_hex(platform.rtas_entry, 16);
        output.write(" buid=0x");
        output.write_hex(buid, 16);
        output.write(" bus=");
        output.write_hex(first_bus, 4);
        output.write("..");
        output.write_hex(last_bus, 4);
        output.write(" ranges=");
        output.write_hex(window_count, 4);
        output.write_line(configured && windows_configured ? " status=ok"
                                                           : " status=FAILED");

        output.write("ppc64-init: dma-window liobn=0x");
        output.write_hex(node.dma_liobn, 8);
        output.write(" bus=0x");
        output.write_hex(node.dma_bus_base, 16);
        output.write(" size=0x");
        output.write_hex(node.dma_size, 16);
        output.write(" pages=");
        output.write_hex(
            node.dma_page_shift == 0 ? 0 : node.dma_size >> node.dma_page_shift, 8);
        output.write(" ddw=");
        output.write_hex(node.has_ddw ? 3 : 0, 1);
        output.write_line(dma_configured ? " status=ok" : " status=FAILED");

        // PCI is a device subsystem: an unusable host bridge must not stop
        // the kernel, but the boot log records it.
        co_return astia::error_t::enone;
    }

    /// Register the ppc64 PCI MMIO mapper before the late enumeration binds
    /// drivers: a driver's BAR acquire goes through this hook.
    core::task<void> step_pci_mmio(init::context&) {
        const bool registered = astia::hw::pci_set_mmio_mapper(
            astia::arch::pci_mmio_map, astia::arch::pci_mmio_unmap);

        astia::plat::pseries::console{0}.write_line(
            registered ? "ppc64-init: pci mmio mapper registered"
                       : "ppc64-init: pci mmio mapper registration FAILED");

        // The TCE mapper is registered even when no window was published: it
        // then refuses every DMA buffer, which keeps the failure at attach
        // instead of letting a device DMA to an untranslated address.
        const bool dma_registered =
            astia::hw::pci_set_dma_mapper(astia::arch::ppc64::pci_dma_window_map,
                                          astia::arch::ppc64::pci_dma_window_unmap);

        astia::plat::pseries::console{0}.write_line(
            dma_registered ? "ppc64-init: pci dma mapper registered"
                           : "ppc64-init: pci dma mapper registration FAILED");

        co_return astia::error_t::enone;
    }

    /// Late diagnostic: dump the enumerated functions with their
    /// configuration identity and probed BARs.  The ppc64 boot log then
    /// proves that RTAS configuration access reached the devices and that
    /// BARs are readable, without depending on a driver probe.
    core::task<void> step_pci_report(init::context& ctx) {
        astia::plat::pseries::console output{0};

        astia::hw::pci_registry& registry = *ctx.resolve<astia::hw::pci_registry>();
        const boot_info&         platform = platform_information();

        const boot_info::pci_node* phb =
            platform.pci_node_count == 0 ? nullptr : &platform.pci_nodes[0];

        output.write("ppc64-pci: functions=");
        output.write_hex(registry.count(), 8);
        output.write_line("");

        for (astia::u32 index = 0; index < registry.count(); ++index) {
            const astia::hw::pci_device* device = registry.at(index);
            if (device == nullptr)
                continue;

            output.write("ppc64-pci: ");
            output.write_hex(device->bdf.bus, 2);
            output.write(":");
            output.write_hex(device->bdf.device, 2);
            output.write(".");
            output.write_hex(device->bdf.function, 1);
            output.write(" vendor=0x");
            output.write_hex(device->vendor_id, 4);
            output.write(" device=0x");
            output.write_hex(device->device_id, 4);
            output.write(" class=0x");
            output.write_hex(device->class_code, 2);
            output.write_hex(device->subclass, 2);
            output.write_line("");

            // Dynamic DMA Window capability of this function's PE.  The
            // default window is what a 32-bit DMA master uses; this only
            // reports what RTAS could additionally hand out.
            astia::arch::ppc64::dma_window_query query{};

            if (astia::arch::ppc64::pci_dma_query_window(device->bdf, query)) {
                output.write("ppc64-pci:   ddw windows=");
                output.write_hex(query.windows_available, 8);
                output.write(" tces=0x");
                output.write_hex(query.pe_tces, 16);
                output.write(" pages=0x");
                output.write_hex(query.io_page_sizes, 8);
                output.write_line("");
            }

            for (astia::u8 bar = 0; bar < device->bar_count; ++bar) {
                const astia::hw::pci_bar& value = device->bars[bar];

                if (!value.present)
                    continue;

                output.write("ppc64-pci:   bar");
                output.write_hex(bar, 1);
                output.write(" address=0x");
                output.write_hex(value.address, 16);
                output.write(" size=0x");
                output.write_hex(value.size, 16);
                output.write(value.io ? " io" : " mem");

                if (!value.io && phb != nullptr) {
                    for (u32 range = 0; range < phb->range_count; ++range) {
                        const boot_info::pci_range& window = phb->ranges[range];

                        const u32 space = window.flags >> 24;

                        if ((space != 0x02 && space != 0x03) ||
                            value.address < window.pci_address ||
                            value.address - window.pci_address >= window.size)
                            continue;

                        output.write(" cpu=0x");
                        output.write_hex(window.cpu_address +
                                             (value.address - window.pci_address),
                                         16);

                        break;
                    }
                }

                output.write_line(value.probe_failed ? " probe-failed" : "");
            }
        }

        co_return astia::error_t::enone;
    }

    /// The resident network stack is loaded before PCI enumeration, so the
    /// QEMU user-net address it assigns early lands on the loopback device.
    /// Once the NIC driver has attached, give the ethernet interface the same
    /// address so slirp's ARP requests (and forwarded TCP) reach it.
    core::task<void> step_net_address(init::context&) {
        astia::net::registry::reader view{
            *astia::di::current().resolve<astia::net::registry>()};

        u32 configured = 0;

        for (u32 index = 0; index < view.count(); ++index) {
            astia::net::netdev* device = view.at(index);

            if (device == nullptr || device->kind() != astia::net::link_kind::ethernet ||
                astia::net::has_address(*device, astia::net::protocol_id::ipv4))
                continue;

            const u8 address[] = {10, 0, 2, 15};

            (void) astia::net::set_admin_up(*device, true);

            if (astia::net::set_address(*device, astia::net::protocol_id::ipv4,
                                        astia::span<const u8>(address, sizeof address),
                                        24) == 0)
                ++configured;
        }

        astia::plat::pseries::console{0}.write("ppc64-init: net ipv4 interfaces=");
        astia::plat::pseries::console{0}.write_hex(configured, 8);
        astia::plat::pseries::console{0}.write_line("");

        co_return astia::error_t::enone;
    }

    core::task<void> step_console(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step console_tty");

        const bool registered = astia::dev::serial_console_init(
            astia::plat::pseries::serial_console_backend());

        astia::plat::pseries::console{0}.write_line(
            registered ? "ppc64-init: console registered"
                       : "ppc64-init: console registration FAILED");

        if (!registered)
            co_return astia::error_t::eio;

        co_return astia::error_t::enone;
    }

    core::task<void> step_smp(init::context&) {
        astia::plat::pseries::console{0}.write_line("ppc64-init: step smp");
        astia::plat::pseries::console{0}.write_line("ppc64-init: init steps complete");

        co_return astia::error_t::enone;
    }

    /// Prove the frame allocator's direct map reaches physical memory past the
    /// early 64 MiB identity window.  A contiguous block is allocated (zeroed,
    /// which itself writes every page through the direct map), the first page
    /// at or above the identity limit is written and read back, and the block
    /// is returned.  Machines where no block spans the limit only log a note.
    core::task<void> step_direct_map_probe(init::context&) {
        using astia::mm::allocator;
        using astia::mm::frame_flags;

        constexpr astia::u64 probe_value = 0x6469726563746d61ull;

        astia::usz pages = 16384;
        astia::u64 base  = allocator::invalid_frame;

        for (; pages >= 256; pages /= 2) {
            base = astia::mm::kernel_frames().alloc(pages, frame_flags::zeroed);

            if (base != allocator::invalid_frame)
                break;
        }

        astia::plat::pseries::console output{0};

        if (base == allocator::invalid_frame) {
            output.write_line("ppc64-init: direct-map probe skipped (no block)");

            co_return astia::error_t::enone;
        }

        const astia::u64 size = pages * astia::mm::page_size;

        astia::u64 offset = 0;

        if (base < astia::arch::ppc64::early_identity_bytes)
            offset = astia::align_up(astia::arch::ppc64::early_identity_bytes - base,
                                     astia::mm::page_size);

        if (offset >= size) {
            output.write("ppc64-init: direct-map probe base=0x");
            output.write_hex(base, 16);
            output.write_line(" status=skipped (block below the identity limit)");
            astia::mm::kernel_frames().release(base, pages);

            co_return astia::error_t::enone;
        }

        astia::mm::phys_window window;

        if (!window.map(base + offset, sizeof(astia::u64))) {
            astia::mm::kernel_frames().release(base, pages);

            co_return astia::error_t::eio;
        }

        volatile astia::u64* probe =
            static_cast<volatile astia::u64*>(window.mapped_address());

        *probe = probe_value;

        const bool ok = *probe == probe_value;

        output.write("ppc64-init: direct-map probe base=0x");
        output.write_hex(base, 16);
        output.write(" pages=");
        output.write_hex(pages, 8);
        output.write(" test-ea=0x");
        output.write_hex(base + offset, 16);
        output.write_line(ok ? " status=ok" : " status=FAIL");

        astia::mm::kernel_frames().release(base, pages);

        co_return ok ? astia::error_t::enone : astia::error_t::eio;
    }

#if defined(ASTIA_PPC64_SPAWN_SMOKE)
    namespace {
        // Concurrent-spawn smoke: threads are created (context_create), run
        // across timer preemption/yield and are destroyed (context_destroy)
        // in a tight loop.  A crossed context shows up as two live workers
        // reporting the same context address, a lost stack canary, or a
        // context whose magic changed while its owner still runs.
        constexpr astia::u32 smoke_workers = 3;
        constexpr astia::u32 smoke_rounds  = 16;
        constexpr astia::u32 smoke_yields  = 64;

        struct spawn_smoke_worker {
            astia::u32                id = 0;
            astia::atomic<astia::u32> finished{0};
            astia::atomic<astia::u32> failures{0};
            astia::atomic<astia::u64> context_address{0};
        };

        spawn_smoke_worker spawn_smoke_state[smoke_workers]{};

        void spawn_smoke_entry(void* argument) {
            auto& worker = *static_cast<spawn_smoke_worker*>(argument);

            astia::proc::thread*  self = astia::proc::current_thread();
            astia::arch::context* own  = self == nullptr ? nullptr : self->context();

            if (own != nullptr)
                worker.context_address.store(reinterpret_cast<astia::u64>(own),
                                             astia::memory_order::release);
            else
                (void) worker.failures.fetch_add(1, astia::memory_order::relaxed);

            const astia::u64 cookie = 0x5050433634310000ull ^
                                      (static_cast<astia::u64>(worker.id) << 8) ^
                                      reinterpret_cast<astia::u64>(self);

            volatile astia::u64 canary = cookie;

            for (astia::u32 round = 0; round < smoke_yields; ++round) {
                if (canary != cookie || self == nullptr || own == nullptr ||
                    own->magic != astia::arch::context::live_magic ||
                    own->generation == 0 || astia::proc::current_thread() != self ||
                    own != astia::proc::current_thread()->context()) {
                    (void) worker.failures.fetch_add(1, astia::memory_order::relaxed);
                    break;
                }

                astia::proc::scheduler::yield();

                if (canary != cookie)
                    (void) worker.failures.fetch_add(1, astia::memory_order::relaxed);
            }

            (void) worker.finished.fetch_add(1, astia::memory_order::release);
        }
    } // namespace

    core::task<void> step_spawn_smoke(init::context&) {
        using astia::arch::timer_ns;
        using astia::proc::scheduler::spawn_kernel;

        astia::plat::pseries::console{0}.write_line("ppc64-spawn-smoke: start");

        astia::plat::pseries::console{0}.write("ppc64-spawn-smoke: rounds=");
        astia::plat::pseries::console{0}.write_hex(smoke_rounds, 8);
        astia::plat::pseries::console{0}.write(" workers=");
        astia::plat::pseries::console{0}.write_hex(smoke_workers, 8);
        astia::plat::pseries::console{0}.write_line("");

        astia::u32 failures        = 0;
        astia::u32 unique_contexts = 0;
        astia::u32 distinct_rounds = 0;

        // Exercise the TLB invalidate path on an unused segment: under the
        // pseries hash MMU a global tlbie is hypervisor-privileged and traps,
        // so this must be the local tlbiel form.  The address is nonzero,
        // not a segment base, and not page aligned: the recorded operand has
        // to be the requested page, not a masked segment.
        constexpr astia::u64 smoke_invalidate = 0x0f001234;

        astia::arch::kernel_page_map()->invalidate(smoke_invalidate);

        if (astia::arch::ppc64::last_tlb_invalidate_ea() !=
            (smoke_invalidate & ~astia::mm::page_mask))
            ++failures;

        for (astia::u32 round = 0; round < smoke_rounds; ++round) {
            for (astia::u32 index = 0; index < smoke_workers; ++index) {
                spawn_smoke_state[index].id = index;

                spawn_smoke_state[index].finished.store(0, astia::memory_order::release);
                spawn_smoke_state[index].failures.store(0, astia::memory_order::release);
                spawn_smoke_state[index].context_address.store(
                    0, astia::memory_order::release);

                if (!spawn_kernel(spawn_smoke_entry, &spawn_smoke_state[index]))
                    ++failures;
            }

            const astia::u64 deadline = timer_ns() + 2000000000ull;

            while (true) {
                astia::u32 finished = 0;

                for (const spawn_smoke_worker& worker : spawn_smoke_state) {
                    if (worker.finished.load(astia::memory_order::acquire) != 0)
                        ++finished;
                }

                if (finished == smoke_workers)
                    break;

                if (timer_ns() >= deadline) {
                    astia::plat::pseries::console{0}.write_line(
                        "ppc64-spawn-smoke: FAIL timeout");

                    co_return astia::error_t::eio;
                }

                astia::proc::scheduler::yield();
            }

            astia::u32 distinct = 0;

            for (astia::u32 index = 0; index < smoke_workers; ++index) {
                failures +=
                    spawn_smoke_state[index].failures.load(astia::memory_order::acquire);

                const astia::u64 address = spawn_smoke_state[index].context_address.load(
                    astia::memory_order::acquire);

                bool unique = address != 0;

                for (astia::u32 other = 0; other < index; ++other) {
                    if (spawn_smoke_state[other].context_address.load(
                            astia::memory_order::acquire) == address)
                        unique = false;
                }

                if (unique)
                    ++distinct;
            }

            unique_contexts += distinct;

            if (distinct == smoke_workers)
                ++distinct_rounds;
            else
                ++failures;
        }

        if (failures != 0 || distinct_rounds != smoke_rounds) {
            astia::plat::pseries::console{0}.write_line("ppc64-spawn-smoke: FAIL");
            astia::plat::pseries::console{0}.write("ppc64-spawn-smoke: failures=");
            astia::plat::pseries::console{0}.write_hex(failures, 8);
            astia::plat::pseries::console{0}.write_line("");

            co_return astia::error_t::eio;
        }

        astia::plat::pseries::console{0}.write_line(
            "ppc64-spawn-smoke: PASS canaries=ok contexts-unique=ok");
        astia::plat::pseries::console{0}.write("ppc64-spawn-smoke: unique-contexts=");
        astia::plat::pseries::console{0}.write_hex(unique_contexts, 8);
        astia::plat::pseries::console{0}.write_line("");

        co_return astia::error_t::enone;
    }
#endif
} // namespace astia::boot::pseries::early

ASTIA_INIT_STEP(early, boot_info, astia::boot::pseries::early::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::pseries::early::step_paging, "frames")
/* "heap" (src/mm/heap/api.cpp) depends on paging and publishes the heap as
   ready; the linkage probe allocates, so it must run after that step. */
ASTIA_INIT_STEP(memory, heap_linkage, astia::boot::pseries::early::step_heap_linkage,
                "heap")
ASTIA_INIT_STEP(devices, pci_rtas, astia::boot::pseries::early::step_pci_rtas,
                "boot_info", "paging")
ASTIA_INIT_STEP(devices, pci_mmio, astia::boot::pseries::early::step_pci_mmio, "paging")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::pseries::early::step_interrupts,
                "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::pseries::early::step_console, "fs",
                "interrupts")
ASTIA_INIT_STEP(devices, smp, astia::boot::pseries::early::step_smp, "boot_info",
                "interrupts")
ASTIA_INIT_STEP(late, ppc64_pci_report, astia::boot::pseries::early::step_pci_report,
                "pci")
ASTIA_INIT_STEP(late, ppc64_net_address, astia::boot::pseries::early::step_net_address,
                "pci")
ASTIA_INIT_STEP(late, ppc64_direct_map_probe,
                astia::boot::pseries::early::step_direct_map_probe, "paging")
#if defined(ASTIA_PPC64_SPAWN_SMOKE)
ASTIA_INIT_STEP(subsystems, ppc64_spawn_smoke,
                astia::boot::pseries::early::step_spawn_smoke, "scheduler_arch")
#endif
