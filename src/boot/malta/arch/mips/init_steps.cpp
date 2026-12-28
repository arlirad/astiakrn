// Init steps for the generic MIPS32 Malta kernel graph.
#include <astia/arch/cpu.hpp>
#include <astia/arch/entropy.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mips/cp0.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/pci_intx.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "console.hpp"
#include "cpu.hpp"
#include "generic_boot.hpp"
#include "malta_console.hpp"
#include "malta_intx.hpp"
#include "malta_pic.hpp"

using logs = astia::log::context<"boot">::child<"mips">;

namespace astia::boot::mips::malta {
    // The heap window is a reserved physical arena seen through the KSEG0
    // direct map (heap_virtual = kernel_base + heap_physical).  It is already
    // mapped, and keeping it TLB-free means exception context can touch
    // kernel heap objects (locks, signal state) without a nested TLB fault.
    bool heap_map(astia::u64 virt, astia::u64) {
        return virt >= heap_virtual && virt < heap_virtual + heap_bytes;
    }

    /// Frames are reachable in KSEG0: physical p is at kernel_base + p.  The
    /// frame allocator places its metadata by physical address and then
    /// dereferences it, so configure this before the frames step runs (the
    /// generic identity access would use the unmapped USEG address).
    void* direct_access(astia::u64 physical) {
        return reinterpret_cast<void*>(
            static_cast<astia::usz>(astia::arch::kernel_base + physical));
    }

    astia::u64 direct_physical(const void* address) {
        return reinterpret_cast<astia::u64>(address) - astia::arch::kernel_base;
    }

    astia::core::task<void> step_boot(astia::init::context& ctx) {
        ctx.info = &info();

        astia::mm::kernel_frames().configure_access(direct_access, direct_physical);

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_paging(astia::init::context&) {
        // Direct-mapped KSEG0 window: the mapper is a no-op, so there is
        // no unmap hook.  A failed init leaves the heap unpublished
        // and the frames leaked on purpose (the boot is fatal anyway).
        astia::mm::heap::configure(reinterpret_cast<void*>(heap_virtual), heap_bytes,
                                   heap_map);

        co_return astia::error_t::enone;
    }

    astia::core::task<void> step_interrupts(astia::init::context&) {
        astia::plat::mips_malta::pic::remap();
        astia::plat::mips_malta::install_pci_intx();

        co_return astia::arch::init_interrupts() ? astia::error_t::enone
                                                 : astia::error_t::eio;
    }

    astia::core::task<void> step_console(astia::init::context&) {
        co_return astia::dev::serial_console_init(
            astia::plat::mips_malta::console_backend())
            ? astia::error_t::enone
            : astia::error_t::eio;
    }

    /// M1 is uniprocessor.  The step exists because later steps name it as a
    /// dependency; SMP bring-up is a separate milestone.
    astia::core::task<void> step_smp(astia::init::context&) {
        co_return astia::error_t::enone;
    }

    /// Publish Malta's PCI memory window and BAR mapper before the late PCI
    /// enumeration binds drivers: with a -kernel boot no firmware assigns
    /// BARs, and the generic assignment path is a no-op without a window.
    astia::core::task<void> step_pci_resources(astia::init::context&) {
        // GT64120 PCI0 memory window as programmed by QEMU's bootloader.
        const bool window =
            astia::hw::pci_add_bar_window({0x10000000ull, 0x18000000ull, false});
        const bool mapper = astia::hw::pci_set_mmio_mapper(astia::arch::pci_mmio_map,
                                                           astia::arch::pci_mmio_unmap);

        co_return window&& mapper ? astia::error_t::enone : astia::error_t::eio;
    }

    /// Exercise the device-line dispatch path with a software interrupt:
    /// Cause.IP1 is writable and no device owns line 1, so both the masked
    /// skip and a real exception-path dispatch can be proven without
    /// hardware.  Runs in the late phase, when interrupts are open.
    namespace {
        constexpr astia::u8 selftest_line = 1;

        volatile bool selftest_ran                = false;
        volatile bool selftest_unregister_refused = false;

        void selftest_handler() {
            // Ack the software interrupt before returning, or the pending
            // line re-enters the handler forever.
            astia::arch::mips::cpu::write_cause(astia::arch::mips::cpu::read_cause() &
                                                ~(1u << (8 + selftest_line)));

            // A dispatch is in flight: unregistering must be refused.
            selftest_unregister_refused =
                !astia::arch::unregister_irq_handler(selftest_line);
            selftest_ran = true;
        }

        void raise_selftest_line(bool pending) {
            astia::u32 cause = astia::arch::mips::cpu::read_cause();

            if (pending)
                cause |= 1u << (8 + selftest_line);
            else
                cause &= ~(1u << (8 + selftest_line));

            astia::arch::mips::cpu::write_cause(cause);
        }
    } // namespace

    astia::core::task<void> step_irq_dispatch(astia::init::context&) {
        if (!astia::arch::register_irq_handler(selftest_line, selftest_handler))
            co_return astia::error_t::eio;

        const astia::u32 status = astia::arch::mips::cp0::read_status();

        astia::arch::mips::cp0::write_status(
            status | astia::arch::mips::cp0::status_im(selftest_line) | 1u);

        // A masked line is skipped even when dispatched.
        (void) astia::arch::mask_irq_handler(selftest_line);
        astia::arch::dispatch_irq(selftest_line);

        const bool skipped = !selftest_ran;

        // The mask also clears the CPU interrupt bit, so a pending line does
        // not re-enter the vector while its handler is skipped.
        raise_selftest_line(true);

        for (astia::u32 spin = 0; spin < 100000 && !selftest_ran; ++spin) {
        }

        const bool held = !selftest_ran;

        raise_selftest_line(false);

        // Unmasked: the same raise is taken for real and dispatched through
        // the exception vector, the path a device line uses.
        (void) astia::arch::unmask_irq_handler(selftest_line);
        raise_selftest_line(true);

        for (astia::u32 spin = 0; spin < 100000 && !selftest_ran; ++spin) {
        }

        const bool dispatched = selftest_ran;
        const bool refused    = selftest_unregister_refused;

        raise_selftest_line(false);
        astia::arch::mips::cp0::write_status(status);
        (void) astia::arch::unregister_irq_handler(selftest_line);

        logs::info("irq dispatch selftest masked_skip=%d masked_held=%d dispatched=%d "
                   "unregister_refused=%d",
                   skipped, held, dispatched, refused);

        co_return skipped&& held&& dispatched&& refused ? astia::error_t::enone
                                                        : astia::error_t::eio;
    }

    /// Exercise the 64-bit atomic runtime (support.cpp) end to end: on a
    /// 32-bit MIPS target the compiler lowers these to the 64-bit atomic
    /// runtime entry points in support.cpp, so a wrong two-word sequence
    /// shows up as a value mismatch here.
    astia::core::task<void> step_atomic64(astia::init::context&) {
        alignas(8) astia::u64 cell = 0;

        astia::atomic_ref<astia::u64> value(cell);

        bool ok = value.load(astia::memory_order::acquire) == 0;

        value.store(0x1122334455667788ull, astia::memory_order::release);

        ok = ok && value.load(astia::memory_order::acquire) == 0x1122334455667788ull;

        ok = ok && value.exchange(0x8877665544332211ull, astia::memory_order::acq_rel) ==
                       0x1122334455667788ull;

        astia::u64 expected = 0x8877665544332211ull;

        ok = ok && value.compare_exchange_strong(expected, 0x0102030405060708ull,
                                                 astia::memory_order::acq_rel,
                                                 astia::memory_order::acquire);

        expected = 0;
        ok       = ok &&
             !value.compare_exchange_strong(expected, 0, astia::memory_order::acq_rel,
                                            astia::memory_order::acquire) &&
             expected == 0x0102030405060708ull;

        ok = ok &&
             value.fetch_add(2, astia::memory_order::acq_rel) == 0x0102030405060708ull &&
             value.load(astia::memory_order::acquire) == 0x010203040506070aull;

        logs::info(
            "atomic64 selftest ok=%d value=%llx", ok,
            static_cast<unsigned long long>(value.load(astia::memory_order::acquire)));

        co_return ok ? astia::error_t::enone : astia::error_t::eio;
    }

    /// Exercise the ISA path end to end: PIIX4 8259 output on IP2 ->
    /// dispatch -> line 4 handler.  COM1 is the ISA UART at 0x3f8, not the
    /// CBUS console UART, so no other driver owns it.
    namespace {
        constexpr astia::u8  com1_irq    = 4;
        constexpr astia::u64 isa_io_base = 0xb8000000ull; // KSEG1 of 0x18000000.
        constexpr astia::u16 com1_base   = 0x3f8;

        astia::u8 in8(astia::u16 port) {
            return *reinterpret_cast<volatile astia::u8*>(isa_io_base + port);
        }

        void out8(astia::u16 port, astia::u8 value) {
            *reinterpret_cast<volatile astia::u8*>(isa_io_base + port) = value;
        }

        volatile bool com1_served = false;

        void com1_handler() {
            // THRE stays asserted while the transmitter is empty and enabled:
            // disable the UART interrupt to ack it.
            const astia::u8 iir = in8(com1_base + 2);

            if ((iir & 1u) != 0)
                return; // No interrupt pending.

            switch ((iir >> 1) & 7u) {
            case 1: // Transmitter holding register empty.
                out8(com1_base + 1, 0);

                com1_served = true;

                break;
            default:
                (void) in8(com1_base + 5); // LSR: clear the line-status cause.
                break;
            }
        }
    } // namespace

    astia::core::task<void> step_isa_irq(astia::init::context&) {
        // 115200 8n1, FIFO on, modem control asserted.
        out8(com1_base + 1, 0);
        out8(com1_base + 3, 0x80);
        out8(com1_base + 0, 1);
        out8(com1_base + 1, 0);
        out8(com1_base + 3, 0x03);
        out8(com1_base + 2, 0x01);
        out8(com1_base + 4, 0x03);

        if (!astia::arch::register_irq_handler(com1_irq, com1_handler))
            co_return astia::error_t::eio;

        astia::plat::mips_malta::pic::unmask(com1_irq);

        const astia::u32 status = astia::arch::mips::cp0::read_status();

        astia::arch::mips::cp0::write_status(status |
                                             astia::arch::mips::cp0::status_im(2));

        out8(com1_base + 1, 0x02); // IER: transmitter empty.

        for (astia::u32 spin = 0; spin < 100000 && !com1_served; ++spin) {
        }

        const bool served = com1_served;

        out8(com1_base + 1, 0);
        astia::plat::mips_malta::pic::mask(com1_irq);
        astia::arch::mips::cp0::write_status(status);
        (void) astia::arch::unregister_irq_handler(com1_irq);

        logs::info("isa irq selftest served=%d", served);

        co_return served ? astia::error_t::enone : astia::error_t::eio;
    }

    /// Resolve, route and release one real PCI INTx: the PIIX4 USB function
    /// (0:a.2) always exists on Malta.  QEMU's Malta swizzle sends slot 10 to
    /// PIRQ D, and the PIIX4 route registers read back as A/B=11, C/D=10, so
    /// the line is ISA IRQ 10.
    astia::core::task<void> step_intx_route(astia::init::context& ctx) {
        astia::u8  line    = 0;
        astia::u32 intid   = 0;
        astia::u32 trigger = 0;

        bool resolved = false;

        astia::hw::pci_registry& registry = *ctx.resolve<astia::hw::pci_registry>();

        for (astia::u32 index = 0; index < registry.count(); ++index) {
            const astia::hw::pci_device* device = registry.at(index);

            if (device->interrupt_pin == 0 || device->device != 10 ||
                device->function != 2)
                continue;

            resolved = astia::arch::resolve_pci_intx(
                device->bus, device->device, device->function, device->interrupt_pin,
                line, intid, trigger);

            break;
        }

        const bool routed = resolved && astia::arch::route_pci_intx(line, intid, trigger);
        const bool claimed = routed && astia::arch::mask_irq_handler(line);

        astia::u32 remaining = 0;

        const bool released =
            routed && astia::arch::release_pci_intx(line, intid, remaining);

        logs::info("pci intx selftest resolved=%d line=%u routed=%d claimed=%d "
                   "released=%d remaining=%u",
                   resolved, static_cast<unsigned>(line), routed, claimed, released,
                   static_cast<unsigned>(remaining));

        co_return resolved&& routed&& claimed&& released ? astia::error_t::enone
                                                         : astia::error_t::eio;
    }

    /// The CSPRNG needs a strong source before sshd/login can run
    /// (arc4random aborts unseeded): the PIIX4 RTC is the only one on Malta.
    astia::core::task<void> step_wall_clock(astia::init::context&) {
        astia::u64 stamp = 0;

        const bool readable = astia::arch::wall_clock(stamp);

        logs::info("wall clock selftest readable=%d stamp=%llu", readable,
                   static_cast<unsigned long long>(stamp));

        co_return readable ? astia::error_t::enone : astia::error_t::eio;
    }
} // namespace astia::boot::mips::malta

ASTIA_INIT_STEP(early, boot_info, astia::boot::mips::malta::step_boot)
ASTIA_INIT_STEP(memory, paging, astia::boot::mips::malta::step_paging, "frames")
ASTIA_INIT_STEP(devices, interrupts, astia::boot::mips::malta::step_interrupts, "paging")
ASTIA_INIT_STEP(devices, console_tty, astia::boot::mips::malta::step_console, "fs",
                "interrupts")
ASTIA_INIT_STEP(devices, smp, astia::boot::mips::malta::step_smp, "boot_info",
                "interrupts")
ASTIA_INIT_STEP(devices, pci_resources, astia::boot::mips::malta::step_pci_resources,
                "boot_info")
ASTIA_INIT_STEP(late, irq_dispatch, astia::boot::mips::malta::step_irq_dispatch, "smp")
ASTIA_INIT_STEP(late, atomic64, astia::boot::mips::malta::step_atomic64, "smp")
ASTIA_INIT_STEP(late, isa_irq, astia::boot::mips::malta::step_isa_irq, "smp")
ASTIA_INIT_STEP(late, intx_route, astia::boot::mips::malta::step_intx_route, "pci")
ASTIA_INIT_STEP(late, wall_clock, astia::boot::mips::malta::step_wall_clock, "smp")
