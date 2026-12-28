#include <astia/arch/entropy.hpp>
#include <astia/arch/exception_frame.hpp>
#include <astia/arch/hpet.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/io.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/pci_config.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/tls.hpp>
#include <astia/common.hpp>
#include <astia/dbg/panic_report.hpp>

#include "csr.hpp"
#include "pci_ecam.hpp"
#include "plic.hpp"
#include "sbi.hpp"

// Architecture port glue for the generic RISC-V 32-bit kernel.  The QEMU
// virt machine has no legacy port I/O, PCI config space or HPET; those entry
// points stay inert so generic drivers link.  Layout, panic reporting,
// interrupt registration and MMIO bookkeeping are implemented.

namespace astia::arch {
    namespace {
        constexpr u32 max_irq_lines         = 64;
        constexpr u32 max_vectors           = 64;
        constexpr u32 max_mmio_reservations = 16;
        constexpr u64 page_bytes            = 4096;

        struct irq_slot {
            irq_handler         handler         = nullptr;
            irq_context_handler context_handler = nullptr;
            void*               context         = nullptr;
            irq_callback_enter  enter           = nullptr;
            irq_callback_leave  leave           = nullptr;
            irq_callback*       callbacks       = nullptr;
            bool                claimed         = false;
        };

        struct vector_slot {
            interrupt_vector_handler handler = nullptr;
            void*                    context = nullptr;
            u32                      owner   = 0;
        };

        struct mmio_reservation {
            u64  base            = 0;
            u64  size            = 0;
            u64  virtual_address = 0;
            bool used            = false;
        };

        irq_slot         irq_lines[max_irq_lines]{};
        core::spinlock   irq_lines_lock;
        vector_slot      vectors[max_vectors]{};
        mmio_reservation reservations[max_mmio_reservations]{};
        u32              next_vector_owner = 1;

        // The FDT /chosen/rng-seed, handed over once by the boot stage.
        // Entropy gathering runs on first use, after the install; without a
        // seed the CSPRNG stays unseeded and callers get EAGAIN rather than
        // predictable bytes.
        constexpr u32 boot_seed_words = 8;

        // Boot-time handover only: install runs on one hart before entropy
        // gathering starts, so the seed needs no lock - but it is wiped once
        // consumed so it does not linger in memory.
        u64 boot_seed[boot_seed_words]{};
        u32 boot_seed_count = 0;

        /// Wipe seed slots through a volatile pointer so the stores are not
        /// dead-store eliminated.
        void wipe_seed(u32 from) {
            for (u32 index = from; index < boot_seed_words; ++index) {
                volatile u64* slot = &boot_seed[index];

                *slot = 0;
            }
        }

        void emit_text(dbg::sink_fn sink, void* context, const char* text) {
            u32 length = 0;

            while (text[length] != '\0') {
                ++length;
            }

            sink(context, text, length);
        }

        void emit_field(dbg::sink_fn sink, void* context, const char* label, u64 value) {
            char buffer[64]{};
            u32  used = 0;

            while (label[used] != '\0') {
                buffer[used] = label[used];

                ++used;
            }

            buffer[used++] = '0';
            buffer[used++] = 'x';

            for (u32 index = 0; index < 8; ++index) {
                const u32 shift = (7 - index) * 4;
                const u32 digit = static_cast<u32>((value >> shift) & 0xf);

                buffer[used++] =
                    static_cast<char>(digit < 10 ? '0' + digit : 'a' + (digit - 10));
            }

            sink(context, buffer, used);
        }

        [[nodiscard]] bool ranges_overlap(u64 first_base, u64 first_size, u64 second_base,
                                          u64 second_size) {
            return first_base < second_base + second_size &&
                   second_base < first_base + first_size;
        }
    } // namespace

    // Identity mapped: the direct map is the physical address itself.
    const u64 kernel_base      = 0;
    const u64 direct_map_base  = kernel_base;
    const u64 image_base       = 0x80200000;
    const u64 recursive_base   = 0;
    const u64 direct_map_limit = u64{1} << 32;

    bool direct_map_contains(u64 physical, u64 size) {
        return direct_map_range_fits(physical, size, direct_map_limit);
    }

    u8 pio::read8(u16) {
        return 0xff;
    }

    u16 pio::read16(u16) {
        return 0xffff;
    }

    u32 pio::read32(u16) {
        return 0xffffffff;
    }

    void pio::write8(u16, u8) {}

    void pio::write16(u16, u16) {}

    void pio::write32(u16, u32) {}

    namespace {
        // BAR windows mapped into the identity-mapped kernel space.
        u64 pci_mmio_base = 0;
        u64 pci_mmio_size = 0;

        [[nodiscard]] bool pci_extents_overlap(u64 first, u64 first_size, u64 second,
                                               u64 second_size) {
            if (first_size == 0 || second_size == 0)
                return false;

            if (first > ~u64{0} - first_size || second > ~u64{0} - second_size)
                return true;

            return first < second ? second - first < first_size
                                  : first - second < second_size;
        }
    } // namespace

    namespace riscv32 {
        // The ECAM window published by the boot stage.
        ecam_window pci_ecam{};
    } // namespace riscv32

    u32 pci_config_read32(pci_bdf address, u16 offset) {
        const u64 position = riscv32::ecam_offset(riscv32::pci_ecam, address, offset, 4);

        if (position == riscv32::invalid_offset)
            return ~u32{0};

        return *reinterpret_cast<volatile const u32*>(riscv32::pci_ecam.base + position);
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        const u64 position = riscv32::ecam_offset(riscv32::pci_ecam, address, offset, 4);

        if (position == riscv32::invalid_offset)
            return;

        *reinterpret_cast<volatile u32*>(riscv32::pci_ecam.base + position) = value;
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        const u64 position = riscv32::ecam_offset(riscv32::pci_ecam, address, offset, 1);

        if (position == riscv32::invalid_offset)
            return;

        reinterpret_cast<volatile u8*>(riscv32::pci_ecam.base + position)[offset & 3u] =
            value;
    }

    namespace platform {
        void debug_exit(u32 status) {
            (void) status;
            riscv32::sbi::shutdown();
        }
    } // namespace platform

    bool init_scheduler() {
        return true;
    }

    namespace hpet {
        bool initialize(u64 physical_base) {
            (void) physical_base;

            return false;
        }
    } // namespace hpet

    // No hardware RNG on this port: the loader seed is the one strong
    // source, and the cycle counter stays weak mixing material only.
    u32 hardware_random(u64* words, u32 capacity) {
        if (words == nullptr || capacity == 0)
            return 0;

        const u32 count = boot_seed_count < capacity ? boot_seed_count : capacity;

        for (u32 index = 0; index < count; ++index) {
            words[index] = boot_seed[index];
        }

        // Keep the seed words the caller had no room for: they are still
        // unguessable, so only the consumed ones leave the buffer.
        const u32 remaining = boot_seed_count - count;

        for (u32 index = 0; index < remaining; ++index) {
            boot_seed[index] = boot_seed[index + count];
        }

        wipe_seed(remaining);

        boot_seed_count = remaining;

        return count;
    }

    bool wall_clock(u64& stamp) {
        (void) stamp;

        return false;
    }

    bool set_wall_clock(u64 stamp) {
        (void) stamp;

        return false;
    }

    const char* panic_arch_name() {
        return "riscv32";
    }

    u64 panic_address_space_root() {
        return riscv32::csr::read_satp();
    }

    void panic_report_registers(dbg::sink_fn sink, void* context, const void* frame) {
        if (sink == nullptr)
            return;

        u64 sepc    = 0;
        u64 sstatus = 0;
        u64 scause  = 0;
        u64 stval   = 0;

        if (frame != nullptr) {
            const auto* saved = static_cast<const riscv32::exception_frame*>(frame);

            sepc    = saved->sepc;
            sstatus = saved->sstatus;
            scause  = saved->scause;
            stval   = saved->stval;
        }
        else {
            sepc    = riscv32::csr::read_sepc();
            sstatus = riscv32::csr::read_sstatus();
            scause  = riscv32::csr::read_scause();
            stval   = riscv32::csr::read_stval();
        }

        emit_field(sink, context, "riscv32: sepc=", sepc);
        emit_field(sink, context, "riscv32: sstatus=", sstatus);
        emit_field(sink, context, "riscv32: scause=", scause);
        emit_field(sink, context, "riscv32: stval=", stval);
        emit_field(sink, context, "riscv32: satp=", riscv32::csr::read_satp());
        emit_text(sink, context, "riscv32: stack trace unavailable");
    }

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        if (frame == nullptr)
            return 0;

        return frame->x[2];
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        frame->sepc  = static_cast<u32>(handler);
        frame->x[2]  = static_cast<u32>(stack);
        frame->x[10] = static_cast<u32>(signo);
        frame->x[11] = static_cast<u32>(info);
        frame->x[12] = static_cast<u32>(context);
        frame->x[1]  = static_cast<u32>(restorer);
        // Return to U-mode with interrupts enabled in the handler.
        frame->sstatus = (frame->sstatus & ~(u32{1} << 8)) | (u32{1} << 5);
    }

    bool register_irq_handler(u8 irq, irq_handler handler) {
        if (irq >= max_irq_lines || handler == nullptr)
            return false;

        core::spinlock_guard guard(irq_lines_lock);

        irq_slot& slot = irq_lines[irq];

        if (slot.claimed)
            return false;

        // Claim before enabling the source, and roll the claim back if the
        // PLIC cannot be programmed: a handler that is never delivered must
        // not stay recorded.
        slot         = irq_slot{};
        slot.handler = handler;
        slot.claimed = true;

        if (!riscv32::plic::route_irq(irq)) {
            slot = irq_slot{};

            return false;
        }

        return true;
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        if (irq >= max_irq_lines || handler == nullptr)
            return false;

        core::spinlock_guard guard(irq_lines_lock);

        irq_slot& slot = irq_lines[irq];

        if (slot.claimed)
            return false;

        slot         = irq_slot{};
        slot.handler = handler;
        slot.enter   = enter;
        slot.leave   = leave;
        slot.context = context;
        slot.claimed = true;

        if (!riscv32::plic::route_irq(irq)) {
            slot = irq_slot{};

            return false;
        }

        return true;
    }

    void reassert_irq_routes() {
        core::spinlock_guard guard(irq_lines_lock);

        for (u32 irq = 1; irq < max_irq_lines; ++irq) {
            if (irq_lines[irq].claimed)
                (void) riscv32::plic::route_irq(irq);
        }
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        if (irq >= max_irq_lines || !irq_lines[irq].claimed ||
            callback.handler == nullptr)
            return false;

        callback.next            = irq_lines[irq].callbacks;
        irq_lines[irq].callbacks = &callback;

        return true;
    }

    bool unregister_irq_callback(u8 irq, irq_callback& callback) {
        if (irq >= max_irq_lines)
            return false;

        irq_callback** link = &irq_lines[irq].callbacks;

        while (*link != nullptr) {
            if (*link == &callback) {
                *link         = callback.next;
                callback.next = nullptr;

                return true;
            }

            link = &(*link)->next;
        }

        return false;
    }

    bool route_gsi(u8 irq, u64 ioapic_base, u8 gsi) {
        (void) irq;
        (void) ioapic_base;
        (void) gsi;

        return false;
    }

    bool mask_irq_handler(u8 irq) {
        return irq < max_irq_lines && irq_lines[irq].claimed;
    }

    bool unmask_irq_handler(u8 irq) {
        return irq < max_irq_lines && irq_lines[irq].claimed;
    }

    bool unregister_irq_handler(u8 irq) {
        if (irq >= max_irq_lines || !irq_lines[irq].claimed)
            return false;

        irq_lines[irq] = irq_slot{};

        return true;
    }

    bool register_interrupt_vector(interrupt_vector_handler handler, void* context,
                                   interrupt_vector& route) {
        if (handler == nullptr)
            return false;

        for (u32 index = 1; index < max_vectors; ++index) {
            if (vectors[index].handler != nullptr)
                continue;

            vectors[index].handler = handler;
            vectors[index].context = context;
            vectors[index].owner   = next_vector_owner++;

            route.vector = index;
            route.owner  = vectors[index].owner;

            return true;
        }

        return false;
    }

    bool unregister_interrupt_vector(interrupt_vector route) {
        if (route.vector == 0 || route.vector >= max_vectors ||
            vectors[route.vector].owner != route.owner)
            return false;

        vectors[route.vector] = vector_slot{};

        return true;
    }

    bool mask_interrupt_vector(interrupt_vector route) {
        return route.vector != 0 && route.vector < max_vectors &&
               vectors[route.vector].owner == route.owner;
    }

    bool unmask_interrupt_vector(interrupt_vector route) {
        return mask_interrupt_vector(route);
    }

    bool interrupt_vector_message(interrupt_vector, msi_message& message) {
        message = msi_message{};

        return false;
    }

    namespace riscv32 {
        /// Publish the ECAM window the boot stage mapped.  `size` is the
        /// mapped window (bus 0 only), not the whole architectural ECAM.
        void set_pci_ecam(u64 base, u64 size, u8 bus_first, u8 bus_last) {
            pci_ecam = ecam_window{base, size, bus_first, bus_last};
        }

        void set_pci_mmio_window(u64 base, u64 size) {
            pci_mmio_base = base;
            pci_mmio_size = size;
        }

        /// A BAR may only live inside the MMIO window and must not alias the
        /// ECAM: both are identity-mapped device memory.
        bool pci_bar_window_valid(u64 base, u64 size) {
            if (size == 0 || pci_mmio_base == 0 || pci_mmio_size == 0 ||
                base < pci_mmio_base || base - pci_mmio_base > pci_mmio_size ||
                size > pci_mmio_size - (base - pci_mmio_base))
                return false;

            return !pci_extents_overlap(base, size, pci_ecam.base, pci_ecam.size);
        }
    } // namespace riscv32

    mmio_window_bounds mmio_window() {
        // PCIe 32-bit MMIO window on QEMU virt (the DTB's ranges entry).
        return {0x40000000ull, 0x80000000ull};
    }

    mmio_window_bounds pci_high_window() {
        return {0, 0};
    }

    bool write_combining_supported() {
        return false;
    }

    mmio_conflict_status mmio_conflict_status_of(u64 base, u64 mapped_bytes) {
        if (mapped_bytes == 0 || !direct_map_contains(base, mapped_bytes))
            return mmio_conflict_status::out_of_range;

        for (const mmio_reservation& reservation : reservations) {
            if (!reservation.used)
                continue;

            if (ranges_overlap(base, mapped_bytes, reservation.base, reservation.size))
                return mmio_conflict_status::generic_owned;
        }

        return mmio_conflict_status::direct_mapped;
    }

    mmio_reserve_result mmio_reserve_generic(u64 base, u64 mapped_bytes,
                                             u64 virtual_address) {
        if (mapped_bytes == 0 || (base & (page_bytes - 1)) != 0 ||
            (mapped_bytes & (page_bytes - 1)) != 0 ||
            (virtual_address & (page_bytes - 1)) != 0)
            return mmio_reserve_result::invalid;

        mmio_reservation* free_entry = nullptr;

        for (mmio_reservation& reservation : reservations) {
            if (!reservation.used) {
                if (free_entry == nullptr)
                    free_entry = &reservation;

                continue;
            }

            if (ranges_overlap(base, mapped_bytes, reservation.base, reservation.size) ||
                ranges_overlap(virtual_address, mapped_bytes, reservation.virtual_address,
                               reservation.size))
                return mmio_reserve_result::busy;
        }

        if (free_entry == nullptr)
            return mmio_reserve_result::full;

        free_entry->base            = base;
        free_entry->size            = mapped_bytes;
        free_entry->virtual_address = virtual_address;
        free_entry->used            = true;

        return mmio_reserve_result::ok;
    }

    bool mmio_release_generic(u64 virtual_address, u64 mapped_bytes) {
        for (mmio_reservation& reservation : reservations) {
            if (!reservation.used || reservation.virtual_address != virtual_address ||
                reservation.size != mapped_bytes)
                continue;

            reservation = mmio_reservation{};

            return true;
        }

        return false;
    }

    bool pci_mmio_map(u64 physical, u64 size, bool prefetchable,
                      pci_mmio_mapping& mapping) {
        (void) prefetchable;

        page_map* map = kernel_page_map();

        if (map == nullptr || size == 0 || !riscv32::pci_bar_window_valid(physical, size))
            return false;

        constexpr u64 page_bytes = 0x1000;

        constexpr page_flags device_flags = page_flags::present | page_flags::writable |
                                            page_flags::device | page_flags::no_execute;

        const u64 first = physical & ~(page_bytes - 1);
        const u64 last  = (physical + size + page_bytes - 1) & ~(page_bytes - 1);

        if (last < first || physical + size < physical)
            return false;

        // Identity mapped: the BAR is reachable at its physical address.
        for (u64 address = first; address < last; address += page_bytes) {
            if (map->translate(address) != page_map::invalid)
                continue;

            if (!map->map_4k(address, address, device_flags))
                return false;
        }

        mapping.physical        = physical;
        mapping.virtual_address = physical;
        mapping.mapped_base     = first;
        mapping.size            = last - first;

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        (void) virtual_address;
        (void) size;

        // Kernel device mappings are permanent shared windows: they are
        // cloned into every address space and must not be torn down here.
    }

    // RISC-V uses TLS variant I: tp points at the thread control block and
    // the static TLS image follows it.  Reserve the psABI TCB lead (two
    // pointer-sized words) so the toolchain's tp-relative offsets
    // (tp + lead + tprel) resolve.
    u64 tls_thread_pointer_offset() {
        return 16;
    }

    namespace riscv32 {
        void install_boot_random_seed(const u8* bytes, usz length) {
            if (bytes == nullptr || length == 0)
                return;

            constexpr usz bytes_per_word = sizeof(u64);

            wipe_seed(0);

            boot_seed_count = 0;

            // A trailing partial word is kept too: it is zero-padded, not
            // dropped.
            for (usz offset = 0; offset < length && boot_seed_count < boot_seed_words;) {
                const usz available = length - offset;
                const usz take = available < bytes_per_word ? available : bytes_per_word;

                u64 word = 0;

                for (usz byte = 0; byte < take; ++byte) {
                    word |= static_cast<u64>(bytes[offset + byte]) << (8 * byte);
                }

                boot_seed[boot_seed_count] = word;

                ++boot_seed_count;

                offset += take;
            }
        }
    } // namespace riscv32

    // AT_ASTIA_TLS_TP publishes the architectural register value.  The
    // process still stores the TCB base for cloning and context conversion.
    u64 tls_auxv_thread_pointer(u64 loader_tp) {
        return loader_tp + tls_thread_pointer_offset();
    }
} // namespace astia::arch
