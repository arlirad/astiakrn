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

#include "../../proc/scheduler.hpp"
#include "csr.hpp"
#include "plic.hpp"
#include "sbi.hpp"
#include "smp.hpp"
#include "virt_layout.hpp"

// Architecture port glue for the generic RISC-V kernel.  The QEMU virt
// machine has no legacy port I/O, PCI config space or HPET; those entry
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
            bool                masked          = false;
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
            bool pci_owned       = false;
        };

        irq_slot         irq_lines[max_irq_lines]{};
        u64              riscv_plic_base    = 0;
        u32              riscv_plic_context = 0;
        vector_slot      vectors[max_vectors]{};
        mmio_reservation reservations[max_mmio_reservations]{};
        core::spinlock   mmio_lock;
        u32              next_vector_owner = 1;
        u64              boot_entropy_seed[4]{};
        u32              boot_entropy_words = 0;

        [[maybe_unused]] user_fault_handler        fault_handler        = nullptr;
        [[maybe_unused]] user_fault_signal_handler fault_signal_handler = nullptr;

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

            for (u32 index = 0; index < 16; ++index) {
                const u32 shift = (15 - index) * 4;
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
    const u64 direct_map_limit = u64{1} << 39;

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
        /// ECAM dword for one configuration access, or nullptr when the
        /// bus/device/function/offset falls outside the mapped window.
        [[nodiscard]] volatile u32* pci_ecam_word(pci_bdf address, u16 offset) {
            if (!address.valid() || offset > 0xffcu)
                return nullptr;

            const u64 ecam_offset = (static_cast<u64>(address.bus) << 20) |
                                    (static_cast<u64>(address.device) << 15) |
                                    (static_cast<u64>(address.function) << 12) |
                                    (offset & 0xffcu);

            if (ecam_offset > riscv64::virt_layout::pci_ecam_size - 4)
                return nullptr;

            return reinterpret_cast<volatile u32*>(riscv64::virt_layout::pci_ecam_base +
                                                   ecam_offset);
        }
    } // namespace

    u32 pci_config_read32(pci_bdf address, u16 offset) {
        volatile u32* word = pci_ecam_word(address, offset);

        return word == nullptr ? 0xffffffffu : *word;
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        volatile u32* word = pci_ecam_word(address, offset);
        if (word != nullptr)
            *word = value;
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        volatile u32* word = pci_ecam_word(address, static_cast<u16>(offset & ~3u));
        if (word == nullptr)
            return;

        const u32 shift   = (offset & 3u) * 8;
        u32       current = *word;

        current = (current & ~(0xffu << shift)) | (static_cast<u32>(value) << shift);
        *word   = current;
    }

    namespace platform {
        void debug_exit(u32 status) {
            (void) status;
            riscv64::sbi::shutdown();
        }
    } // namespace platform

    bool init_scheduler() {
        // Secondary harts are already online (the SMP init step started
        // them); publish their scheduler state so a later slice can drop
        // them into their idle threads.  The boot hart is logical CPU 0.
        const u32 harts = riscv64::smp::hart_count();

        for (u32 index = 1; index < harts; ++index) {
            if (!proc::scheduler::init_cpu(index))
                return false;
        }

        riscv64::smp::note_scheduler_ready();

        return true;
    }

    namespace hpet {
        bool initialize(u64 physical_base) {
            (void) physical_base;

            return false;
        }
    } // namespace hpet

    void set_boot_entropy_seed(const u64* words, u32 count) {
        boot_entropy_words = 0;

        if (words == nullptr)
            return;

        const u32 copied = count < 4 ? count : 4;

        for (u32 index = 0; index < copied; ++index) {
            boot_entropy_seed[index] = words[index];
        }

        boot_entropy_words = copied;
    }

    u32 hardware_random(u64* words, u32 capacity) {
        if (words == nullptr || capacity == 0 || boot_entropy_words == 0)
            return 0;

        const u32 copied = capacity < boot_entropy_words ? capacity : boot_entropy_words;

        for (u32 index = 0; index < copied; ++index) {
            words[index]             = boot_entropy_seed[index];
            boot_entropy_seed[index] = 0;
        }

        boot_entropy_words = 0;

        return copied;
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
        return "riscv64";
    }

    u64 panic_address_space_root() {
        return riscv64::csr::read_satp();
    }

    void panic_report_registers(dbg::sink_fn sink, void* context, const void* frame) {
        if (sink == nullptr)
            return;

        u64 sepc    = 0;
        u64 sstatus = 0;
        u64 scause  = 0;
        u64 stval   = 0;

        if (frame != nullptr) {
            const auto* saved = static_cast<const riscv64::exception_frame*>(frame);

            sepc    = saved->sepc;
            sstatus = saved->sstatus;
            scause  = saved->scause;
            stval   = saved->stval;
        }
        else {
            sepc    = riscv64::csr::read_sepc();
            sstatus = riscv64::csr::read_sstatus();
            scause  = riscv64::csr::read_scause();
            stval   = riscv64::csr::read_stval();
        }

        emit_field(sink, context, "riscv64: sepc=", sepc);
        emit_field(sink, context, "riscv64: sstatus=", sstatus);
        emit_field(sink, context, "riscv64: scause=", scause);
        emit_field(sink, context, "riscv64: stval=", stval);
        emit_field(sink, context, "riscv64: satp=", riscv64::csr::read_satp());
        emit_text(sink, context, "riscv64: stack trace unavailable");
    }

    bool register_user_fault_handler(user_fault_handler handler) {
        fault_handler = handler;

        return true;
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        fault_signal_handler = handler;

        return true;
    }

    namespace riscv64 {
        void configure_plic_irq_context(u64 base, u32 context) {
            riscv_plic_base    = base;
            riscv_plic_context = context;
        }

        bool dispatch_irq(u32 irq) {
            if (irq >= max_irq_lines)
                return false;

            irq_slot& slot = irq_lines[irq];

            if (!slot.claimed || slot.masked || slot.handler == nullptr)
                return false;

            if (slot.enter != nullptr && !slot.enter(slot.context))
                return false;

            slot.handler();

            for (irq_callback* callback = slot.callbacks; callback != nullptr;
                 callback               = callback->next) {
                if (callback->handler != nullptr)
                    callback->handler(callback->context);
            }

            if (slot.leave != nullptr)
                slot.leave(slot.context);

            return true;
        }

        bool handle_user_fault(u64 cause, u64 address, u64* frame) {
            if (fault_handler != nullptr && fault_handler(address, cause == 15))
                return true;

            if (fault_signal_handler != nullptr) {
                auto* interrupt = reinterpret_cast<interrupt_frame*>(frame);

                if (fault_signal_handler(interrupt, address, cause))
                    return true;
            }

            return false;
        }
    } // namespace riscv64

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        if (frame == nullptr)
            return 0;

        return frame->x[2];
    }

    void interrupt_enter_signal(interrupt_frame* frame, u64 handler, u64 stack, u64 signo,
                                u64 info, u64 context, u64 restorer) {
        if (frame == nullptr)
            return;

        frame->sepc  = handler;
        frame->x[2]  = stack;
        frame->x[10] = signo;
        frame->x[11] = info;
        frame->x[12] = context;
        frame->x[1]  = restorer;
        // Return to U-mode with interrupts enabled in the handler.
        frame->sstatus = (frame->sstatus & ~(u64{1} << 8)) | (u64{1} << 5);
    }

    bool register_irq_handler(u8 irq, irq_handler handler) {
        if (irq >= max_irq_lines || handler == nullptr)
            return false;

        irq_slot& slot = irq_lines[irq];

        if (slot.claimed)
            return false;

        irq_callback* callbacks = slot.callbacks;

        slot           = irq_slot{};
        slot.callbacks = callbacks;
        slot.handler   = handler;
        slot.claimed   = true;
        slot.masked    = false;

        return true;
    }

    bool register_irq_handler(u8 irq, irq_handler handler, irq_callback_enter enter,
                              irq_callback_leave leave, void* context) {
        if (irq >= max_irq_lines || handler == nullptr)
            return false;

        irq_slot& slot = irq_lines[irq];

        if (slot.claimed)
            return false;

        irq_callback* callbacks = slot.callbacks;

        slot           = irq_slot{};
        slot.callbacks = callbacks;
        slot.handler   = handler;
        slot.enter     = enter;
        slot.leave     = leave;
        slot.context   = context;
        slot.claimed   = true;
        slot.masked    = false;

        return true;
    }

    bool register_irq_callback(u8 irq, irq_callback& callback) {
        if (irq >= max_irq_lines || callback.handler == nullptr)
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
        if (irq >= max_irq_lines || !irq_lines[irq].claimed)
            return false;

        irq_lines[irq].masked = true;

        riscv64::plic::disable(riscv_plic_base, riscv_plic_context, irq);

        return true;
    }

    bool unmask_irq_handler(u8 irq) {
        if (irq >= max_irq_lines || !irq_lines[irq].claimed)
            return false;

        riscv64::plic::enable(riscv_plic_base, riscv_plic_context, irq);

        irq_lines[irq].masked = false;

        return true;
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

    mmio_window_bounds mmio_window() {
        return {0, 0};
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
                return reservation.pci_owned ? mmio_conflict_status::pci_owned
                                             : mmio_conflict_status::generic_owned;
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
        free_entry->pci_owned       = false;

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

        mapping = pci_mmio_mapping{};

        if (size == 0 || physical > ~u64{0} - size)
            return false;

        const u64 window_end =
            riscv64::virt_layout::pci_mmio_base + riscv64::virt_layout::pci_mmio_size;
        const u64 mapped_base  = physical & ~(page_bytes - 1);
        const u64 physical_end = physical + size;

        if (mapped_base < riscv64::virt_layout::pci_mmio_base ||
            physical_end > window_end || physical_end > ~u64{0} - (page_bytes - 1))
            return false;

        const u64 mapped_end  = (physical_end + page_bytes - 1) & ~(page_bytes - 1);
        const u64 mapped_size = mapped_end - mapped_base;

        auto* map = kernel_page_map();

        if (map == nullptr || !map->valid())
            return false;

        astia::arch::interrupt_spinlock_guard guard(mmio_lock);

        mmio_reservation* free_entry = nullptr;

        for (mmio_reservation& reservation : reservations) {
            if (!reservation.used) {
                if (free_entry == nullptr)
                    free_entry = &reservation;

                continue;
            }

            if (ranges_overlap(mapped_base, mapped_size, reservation.base,
                               reservation.size))
                return false;
        }

        if (free_entry == nullptr)
            return false;

        for (u64 address = mapped_base; address < mapped_end; address += page_bytes) {
            if (map->translate(address) != address)
                return false;
        }

        *free_entry = {mapped_base, mapped_size, physical, true, true};
        mapping     = {physical, physical, mapped_base, size};

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        (void) size;

        astia::arch::interrupt_spinlock_guard guard(mmio_lock);

        for (mmio_reservation& reservation : reservations) {
            if (!reservation.used || !reservation.pci_owned ||
                reservation.virtual_address != virtual_address)
                continue;

            reservation = mmio_reservation{};

            return;
        }
    }

    // RISC-V uses TLS variant I: tp points at the thread control block and
    // the static TLS image follows it.  Reserve the psABI TCB lead (two
    // pointer-sized words) so the toolchain's tp-relative offsets
    // (tp + lead + tprel) resolve.
    u64 tls_thread_pointer_offset() {
        return 16;
    }

    // AT_ASTIA_TLS_TP publishes the architectural register value.  The
    // process still stores the TCB base for cloning and context conversion.
    u64 tls_auxv_thread_pointer(u64 loader_tp) {
        return loader_tp + tls_thread_pointer_offset();
    }
} // namespace astia::arch
