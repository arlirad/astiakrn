// Generic kernel entry for the PSP.
//
// The IPL loader (kbooti on jpcsp's --reboot path) copies the image to
// 0x88000000 and jumps to _start with nothing useful in the argument
// registers, so the memory layout is fixed here, and the initrd is found by a
// header that scripts/psp/mkkbooti.py places right after the image.
#include "generic_boot.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/syscall_image.hpp>
#include <astia/boot.hpp>
#include <astia/common.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "../../../../proc/proc.hpp"
#include "board.hpp"
#include "console.hpp"
#include "cpu.hpp"
#include "exception.hpp"
#include "nommu.hpp"
#include "psp_console.hpp"
#include "psp_fb.hpp"
#include "psp_intc.hpp"
#include "psp_uart.hpp"
#include "timer.hpp"

using logs = astia::log::context<"boot">::child<"mips">;

namespace astia::arch {
    void syscall_entry_capture(syscall_return&, const u64*, u64, u64, u64, const u64*,
                               u64, u64, u64, u64, const u64*, u64, u64);
    void syscall_entry_return(syscall_return&, u64*, u64&, u64&, u64&, u64*, u64&, u64&,
                              u64&, u64&, u64*, u64&, u64&, i64);
} // namespace astia::arch

extern "C" astia::i64 astia_syscall_dispatch(astia::u64, astia::u64, astia::u64,
                                             astia::u64, astia::u64, astia::u64,
                                             astia::u64, astia::arch::syscall_return*);

extern "C" char __image_end[];

namespace astia::boot::mips::psp {
    u64 heap_physical = 0;
    u64 heap_bytes    = 0;
    u64 heap_virtual  = 0;

    namespace {
        boot_info storage{};

        struct initrd_header {
            char magic[8];
            u32  size;
            u32  reserved;
        };

        bool initrd_present(const initrd_header& header) {
            constexpr char magic[8] = {'A', 'S', 'T', 'I', 'A', 'I', 'R', 'D'};

            for (usz index = 0; index < sizeof magic; ++index) {
                if (header.magic[index] != magic[index])
                    return false;
            }

            return header.size != 0 && header.size <= initrd_max_bytes;
        }

        void fill_boot_info() {
            storage = boot_info{};

            const u64 image_end_physical =
                static_cast<u64>(reinterpret_cast<usz>(__image_end)) -
                astia::arch::kernel_base;
            const u64 initrd_header_physical =
                (image_end_physical + initrd_alignment - 1) & ~(initrd_alignment - 1);

            const auto& header = *reinterpret_cast<const initrd_header*>(
                static_cast<usz>(astia::arch::kernel_base + initrd_header_physical));

            u64 kernel_end = image_end_physical;

            if (initrd_present(header)) {
                storage.initrd.paddr = initrd_header_physical + sizeof(initrd_header);
                storage.initrd.size  = header.size;

                kernel_end = storage.initrd.paddr + header.size;
            }

            // The whole first 8 MiB stays reserved: the swap pager treats
            // frames below the user window as kernel memory. Frames come
            // from above the heap.
            heap_physical = heap_base;
            heap_bytes    = heap_size;
            heap_virtual  = astia::arch::kernel_base + heap_physical;

            if (kernel_end > kernel_region_end)
                storage.initrd = {};

            (void) storage.memory.try_add(ram_physical, ram_bytes,
                                          mm::memory_type::usable);
            (void) storage.memory.try_add(ram_physical, kernel_region_end - ram_physical,
                                          mm::memory_type::reserved);
            (void) storage.memory.try_add(heap_physical, heap_bytes,
                                          mm::memory_type::reserved);
            (void) storage.memory.try_add(user_window_physical, user_window_bytes,
                                          mm::memory_type::reserved);

            storage.cmdline = "";
        }
    } // namespace

    const boot_info& info() {
        return storage;
    }
} // namespace astia::boot::mips::psp

extern "C" void kmain_entry(void* start_info);

namespace {
    /// Read one word of the calling process's memory without trusting it.
    bool read_user_word(astia::proc::process* process, astia::u64 address,
                        astia::u32& out) {
        if (process == nullptr)
            return false;

        astia::mm::address_space* space = process->address_space();
        if (space == nullptr)
            return false;

        if (!space->valid_user_range(address, sizeof(out)) ||
            !space->validate(address, sizeof(out), astia::mm::access::read))
            return false;

        const astia::u64 page = address & ~astia::mm::page_mask;

        if (!space->user_accessible(page))
            return false;

        const astia::usz within = static_cast<astia::usz>(address - page);

        if (within > astia::mm::page_size - sizeof(out))
            return false;

        const astia::paddr_t frame = space->translate(page);

        if (frame == astia::mm::address_space::invalid)
            return false;

        const auto* bytes =
            static_cast<const astia::u8*>(astia::mm::kernel_frames().to_virt(frame));
        if (bytes == nullptr)
            return false;

        __builtin_memcpy(&out, bytes + within, sizeof(out));

        return true;
    }

    void report_frame(const char* what, astia::u32 code,
                      const astia::arch::interrupt_frame& frame) {
        using namespace astia::plat::psp;

        uart::write(what);
        uart::write(" code=0x");
        uart::write_hex(code, 2);
        uart::write(" epc=0x");
        uart::write_hex(frame.epc, 8);
        uart::write(" cause=0x");
        uart::write_hex(frame.cause, 8);
        uart::write(" status=0x");
        uart::write_hex(frame.status, 8);
        uart::write(" badvaddr=0x");
        uart::write_hex(frame.badvaddr, 8);
        uart::write(" ra=0x");
        uart::write_hex(frame.ra, 8);
        uart::write_line("");
    }

    void handle_interrupt(astia::arch::interrupt_frame* frame) {
        using namespace astia::plat::psp;
        namespace timer = astia::arch::mips::timer;

        astia::arch::cpu::interrupt_enter();

        // Bounded: a source whose handler doesn't ack it would otherwise
        // keep the loop spinning with interrupts off.
        for (astia::u32 round = 0; round < intc::line_count; ++round) {
            const astia::u32 line = intc::next_pending();

            if (line >= intc::line_count)
                break;

            if (line == irq_systimer0) {
                timer::rearm();
                timer::note_tick();
                timer::notify_tick_hook(false);

                continue;
            }

            if (astia::arch::irq_line_masked(static_cast<astia::u8>(line))) {
                intc::set_enabled(line, false);

                continue;
            }

            astia::arch::dispatch_irq(static_cast<astia::u8>(line));
        }

        (void) frame;

        astia::arch::cpu::interrupt_exit();

        (void) astia::arch::cpu::consume_should_yield();
    }

    void handle_syscall(astia::arch::interrupt_frame* frame, astia::u32 cause) {
        using namespace astia;

        arch::syscall_return image{};

        u64 args[6] = {frame->a0, frame->a1, frame->a2, frame->a3, 0, 0};

        // O32 passes arguments 5 and 6 on the caller's stack.
        proc::process* process = proc::current_process();

        u32 stack_args[2] = {0, 0};

        for (u32 index = 0; index < 2; ++index) {
            (void) read_user_word(process, static_cast<u64>(frame->sp) + 16 + index * 4,
                                  stack_args[index]);
        }

        args[4] = stack_args[0];
        args[5] = stack_args[1];

        const u64 callee[8] = {frame->s0, frame->s1, frame->s2, frame->s3,
                               frame->s4, frame->s5, frame->s6, frame->s7};

        const u64 temporaries[10] = {frame->t0, frame->t1, frame->t2, frame->t3,
                                     frame->t4, frame->t5, frame->t6, frame->t7,
                                     frame->t8, frame->t9};

        arch::syscall_entry_capture(image, args, frame->epc, frame->status, frame->sp,
                                    callee, frame->fp, frame->ra, frame->gp, frame->at,
                                    temporaries, frame->hi, frame->lo);

        const i64 result = astia_syscall_dispatch(frame->v0, args[0], args[1], args[2],
                                                  args[3], args[4], args[5], &image);

        u64 out_callee[8]{};
        u64 out_args[6]{};
        u64 out_temporaries[10]{};
        u64 epc = frame->epc, status = frame->status, sp = frame->sp, fp = frame->fp,
            ra = frame->ra, gp = frame->gp, at = frame->at, hi = frame->hi,
            lo = frame->lo;

        arch::syscall_entry_return(image, out_args, epc, status, sp, out_callee, fp, ra,
                                   gp, at, out_temporaries, hi, lo, result);

        // Allegrex reports EPC at the syscall instruction itself, like
        // MIPS32, so an ordinary return steps over it.
        frame->v0  = static_cast<u32>(out_args[0]);
        frame->v1  = 0;
        frame->a0  = static_cast<u32>(out_args[1]);
        frame->a1  = static_cast<u32>(out_args[2]);
        frame->a2  = static_cast<u32>(out_args[3]);
        frame->a3  = static_cast<u32>(out_args[4]);
        frame->epc = static_cast<u32>(
            image.mode() == arch::return_mode::ordinary
                ? epc + (arch::mips::exception::cause_has_branch_delay(cause) ? 8u : 4u)
                : epc);
        frame->status = static_cast<u32>(status);
        frame->sp     = static_cast<u32>(sp);
        frame->fp     = static_cast<u32>(fp);
        frame->ra     = static_cast<u32>(ra);
        frame->gp     = static_cast<u32>(gp);
        frame->s0     = static_cast<u32>(out_callee[0]);
        frame->s1     = static_cast<u32>(out_callee[1]);
        frame->s2     = static_cast<u32>(out_callee[2]);
        frame->s3     = static_cast<u32>(out_callee[3]);
        frame->s4     = static_cast<u32>(out_callee[4]);
        frame->s5     = static_cast<u32>(out_callee[5]);
        frame->s6     = static_cast<u32>(out_callee[6]);
        frame->s7     = static_cast<u32>(out_callee[7]);
        frame->hi     = static_cast<u32>(hi);
        frame->lo     = static_cast<u32>(lo);
        frame->at     = static_cast<u32>(at);
        frame->t0     = static_cast<u32>(out_temporaries[0]);
        frame->t1     = static_cast<u32>(out_temporaries[1]);
        frame->t2     = static_cast<u32>(out_temporaries[2]);
        frame->t3     = static_cast<u32>(out_temporaries[3]);
        frame->t4     = static_cast<u32>(out_temporaries[4]);
        frame->t5     = static_cast<u32>(out_temporaries[5]);
        frame->t6     = static_cast<u32>(out_temporaries[6]);
        frame->t7     = static_cast<u32>(out_temporaries[7]);
        frame->t8     = static_cast<u32>(out_temporaries[8]);
        frame->t9     = static_cast<u32>(out_temporaries[9]);

        // The O32 PIC prologue of a signal handler derives the GOT from $t9.
        if (image.mode() == arch::return_mode::signal)
            frame->t9 = static_cast<u32>(epc);
    }

    bool user_mode(const astia::arch::interrupt_frame& frame) {
        return frame.epc < 0x80000000u && (frame.status & 0x18u) != 0;
    }

    /// Syncs kernel-backed user pages across the user/kernel boundary.
    /// Runs its exit half after kernel_stack_guard_scope's check (declared
    /// first, destroyed last), on whatever frame the thread returns with.
    struct user_boundary_scope {
        astia::arch::interrupt_frame* frame;

        explicit user_boundary_scope(astia::arch::interrupt_frame* value) : frame(value) {
            if (user_mode(*frame))
                astia::arch::mips::nommu_user_entry();
        }

        ~user_boundary_scope() {
            if (user_mode(*frame))
                astia::arch::mips::nommu_user_exit();
        }
    };

    struct kernel_stack_guard_scope {
        ~kernel_stack_guard_scope() {
            if (auto* current = astia::proc::current_thread(); current != nullptr)
                current->check_kernel_stack_guard();
        }
    };
} // namespace

extern "C" void astia_mips_early_main(astia::u32, char**, char**) {
    using namespace astia::boot::mips::psp;
    namespace fb   = astia::plat::psp::fb;
    namespace uart = astia::plat::psp::uart;

    (void) fb::initialize();

    uart::write_line("ASTIA PSP GENERIC BOOT: EARLY");
    fb::write("ASTIA PSP GENERIC BOOT: EARLY\n");

    (void) astia::dev::register_console("/dev/console",
                                        astia::plat::psp::console_backend());

    fill_boot_info();

    // Install the vector now so a fault inside the generic kernel is
    // reported instead of running into whatever the IPL left at EBase.
    astia::arch::load_interrupts();

    logs::info("psp ram=[%llx,+%llx) heap=[%llx,+%llx) initrd=[%llx,+%llx)",
               static_cast<unsigned long long>(ram_physical),
               static_cast<unsigned long long>(ram_bytes),
               static_cast<unsigned long long>(heap_physical),
               static_cast<unsigned long long>(heap_bytes),
               static_cast<unsigned long long>(info().initrd.paddr),
               static_cast<unsigned long long>(info().initrd.size));

    kmain_entry(&storage);

    while (true) {
        astia::arch::cpu::halt();
    }
}

extern "C" [[noreturn]] void astia_mips_exception_stack_overflow() {
    astia::plat::psp::uart::write_line("PANIC: MIPS exception stack guard overwritten");
    astia::plat::psp::uart::debug_exit(1);
}

extern "C" void astia_mips_exception_dispatch(astia::arch::interrupt_frame* frame) {
    using namespace astia::arch::mips::exception;

    if (frame == nullptr)
        return;

    const user_boundary_scope      boundary(frame);
    const kernel_stack_guard_scope stack_guard;

    const astia::u32 cause = frame->cause;
    const astia::u32 code  = exception_code(cause);

    if (code == exception_code_interrupt) {
        handle_interrupt(frame);

        return;
    }

    if (code == exception_code_syscall) {
        handle_syscall(frame, cause);

        return;
    }

    // jpcsp raises no address-error or TLB exceptions, so anything else is
    // unexpected (break, a reserved instruction on hardware). Report it on
    // the UART first: the log path may be what faulted.
    report_frame("EXC", code, *frame);

    if (user_mode(*frame) && astia::arch::offer_user_fault(frame)) {
        astia::proc::terminate_current_if_killed();

        return;
    }

    logs::error("mips fault code=%u epc=%08x cause=%08x status=%08x badvaddr=%08x", code,
                frame->epc, frame->cause, frame->status, frame->badvaddr);
    astia::log::flush();

    astia::arch::platform::debug_exit(1);
}

namespace astia::arch::platform {
    void debug_exit(u32 status) {
        u32 caller = 0;

        __asm__ volatile("move %0, $31" : "=r"(caller));

        astia::plat::psp::uart::write("DEBUG_EXIT status=0x");
        astia::plat::psp::uart::write_hex(status, 8);
        astia::plat::psp::uart::write(" caller=0x");
        astia::plat::psp::uart::write_hex(caller, 8);
        astia::plat::psp::uart::write_line("");

        astia::plat::psp::uart::debug_exit(status);
    }
} // namespace astia::arch::platform
