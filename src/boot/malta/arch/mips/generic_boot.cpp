// Generic MIPS32 Malta boot entry.
//
// QEMU's Malta firmware (the YAMON-compatible prom) hands the kernel:
//   a0 = argc, a1 = KSEG0 pointer to a NULL-terminated char* table,
//   a2 = a1 + 8, a3 = RAM size in bytes.
// The table and its strings live in the low 64 KiB of RAM (physical 0x2000
// and 0x2040 + index * 256).  This file translates that handoff into the
// bootloader-agnostic astia::boot::boot_info and enters the generic kernel.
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
#include <astia/mm/phys_window.hpp>

#include "../../proc/proc.hpp"

using logs = astia::log::context<"boot">::child<"mips">;

namespace astia::arch {
    void syscall_entry_capture(syscall_return&, const u64*, u64, u64, u64, const u64*,
                               u64, u64, u64, u64, const u64*, u64, u64);
    void syscall_entry_return(syscall_return&, u64*, u64&, u64&, u64&, u64*, u64&, u64&,
                              u64&, u64&, u64*, u64&, u64&, i64);
}

extern "C" astia::i64          astia_syscall_dispatch(astia::u64, astia::u64, astia::u64,
                                                      astia::u64, astia::u64, astia::u64,
                                                      astia::u64, astia::arch::syscall_return*);
extern "C" volatile astia::u32 astia_mips_prepare_snapshot[4];
extern "C" volatile astia::u32 astia_mips_eret_snapshot[6];
extern "C" volatile astia::u32 astia_mips_thread_prepare_snapshot[5];
extern "C" volatile astia::u32 astia_mips_bootstrap_entered;
extern "C" volatile astia::u32 astia_mips_switch_target[3];

#include <astia/arch/mips/cp0.hpp>

#include "board.hpp"
#include "console.hpp"
#include "cpu.hpp"
#include "generic_boot.hpp"
#include "malta_console.hpp"
#include "malta_pic.hpp"
#include "malta_uart.hpp"
#include "timer.hpp"

extern "C" char __image_end[];

namespace astia::boot::mips::malta {
    namespace {
        constexpr u32 prom_entries_max = 64;
        constexpr u64 prom_block_base  = 0x2000;
        constexpr u64 prom_block_size  = 0x2000;
        constexpr u64 default_ram_size = 0x08000000; // 128 MiB.

        boot_info storage{};

        bool starts_with(const char* text, const char* prefix) {
            while (*prefix != '\0') {
                if (*text != *prefix)
                    return false;

                ++text;
                ++prefix;
            }

            return true;
        }

        u64 parse_number(const char* text) {
            if (text == nullptr)
                return 0;

            u32 base = 10;

            if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
                text += 2;
                base = 16;
            }
            else {
                // A bare token with hex digits is YAMON-style hexadecimal.
                for (const char* cursor = text; *cursor != '\0'; ++cursor) {
                    if (*cursor >= 'a' && *cursor <= 'f') {
                        base = 16;

                        break;
                    }
                }
            }

            u64 value = 0;

            for (const char* cursor = text; *cursor != '\0'; ++cursor) {
                u32 digit = 0;

                if (*cursor >= '0' && *cursor <= '9')
                    digit = static_cast<u32>(*cursor - '0');
                else if (base == 16 && *cursor >= 'a' && *cursor <= 'f')
                    digit = static_cast<u32>(*cursor - 'a') + 10;
                else if (base == 16 && *cursor >= 'A' && *cursor <= 'F')
                    digit = static_cast<u32>(*cursor - 'A') + 10;
                else
                    break;

                value = value * base + digit;
            }

            return value;
        }

        /// Read `key0x` from a prom string, leaving `text` past the value.
        bool take_key(const char*& text, const char* key, u64& value) {
            if (!starts_with(text, key))
                return false;

            while (*key != '\0') {
                ++text;
                ++key;
            }

            value = parse_number(text);

            while (*text != '\0' && *text != ' ') {
                ++text;
            }

            while (*text == ' ') {
                ++text;
            }

            return true;
        }

        struct prom_handoff {
            u64         ram_size    = 0;
            u64         initrd_base = 0;
            u64         initrd_size = 0;
            const char* cmdline     = nullptr;
        };

        prom_handoff parse_prom(char** table, u32 ram_hint) {
            prom_handoff handoff{};

            u64 memsize = 0;

            if (table != nullptr) {
                u32 count = 0;

                while (count < prom_entries_max && table[count] != nullptr) {
                    ++count;
                }

                if (count > 1) {
                    const char* second = table[1];

                    if (starts_with(second, "rd_start=")) {
                        const char* cursor = second;

                        (void) take_key(cursor, "rd_start=", handoff.initrd_base);
                        (void) take_key(cursor, "rd_size=", handoff.initrd_size);

                        handoff.cmdline = cursor;
                    }
                    else {
                        handoff.cmdline = second;
                    }
                }

                for (u32 index = 0; index < count; ++index) {
                    const char* entry = table[index];
                    if (entry == nullptr)
                        continue;

                    const char* cursor = entry;

                    (void) take_key(cursor, "rd_start=", handoff.initrd_base);
                    (void) take_key(cursor, "rd_size=", handoff.initrd_size);

                    if (starts_with(entry, "memsize") && index + 1 < count)
                        memsize = parse_number(table[index + 1]);
                }
            }

            constexpr u64 min_plausible_ram = 0x00100000;
            constexpr u64 max_plausible_ram = 0x20000000;

            if (ram_hint >= min_plausible_ram && ram_hint <= max_plausible_ram)
                handoff.ram_size = ram_hint;
            else if (memsize >= min_plausible_ram && memsize <= max_plausible_ram)
                handoff.ram_size = memsize;
            else
                handoff.ram_size = default_ram_size;

            return handoff;
        }

        void fill_boot_info(const prom_handoff& handoff) {
            storage = boot_info{};

            (void) storage.memory.try_add(0, handoff.ram_size, mm::memory_type::usable);

            // YAMON hands the initrd over as a KSEG0 address; the memory map
            // and the frame allocator work in physical addresses.
            const u64 initrd_physical =
                handoff.initrd_base >= astia::arch::kernel_base
                    ? handoff.initrd_base - astia::arch::kernel_base
                    : handoff.initrd_base;

            const u64 image_end =
                static_cast<u64>(reinterpret_cast<astia::usz>(__image_end));

            if (image_end > astia::arch::kernel_base) {
                const u64 physical_end = image_end - astia::arch::kernel_base;

                if (physical_end > astia::arch::image_base - astia::arch::kernel_base)
                    (void) storage.memory.try_add(
                        astia::arch::image_base - astia::arch::kernel_base,
                        physical_end -
                            (astia::arch::image_base - astia::arch::kernel_base),
                        mm::memory_type::reserved);
            }

            (void) storage.memory.try_add(prom_block_base, prom_block_size,
                                          mm::memory_type::reserved);

            // The kernel heap lives in this contiguous KSEG0 arena; the frame
            // allocator must never hand these frames out to anyone else.
            (void) storage.memory.try_add(heap_physical, heap_bytes,
                                          mm::memory_type::reserved);

            if (handoff.initrd_size != 0)
                (void) storage.memory.try_add(initrd_physical, handoff.initrd_size,
                                              mm::memory_type::reserved);

            storage.cmdline   = handoff.cmdline;
            storage.boot_data = {prom_block_base, prom_block_size};

            if (handoff.initrd_size != 0) {
                storage.initrd.paddr = initrd_physical;
                storage.initrd.size  = handoff.initrd_size;
            }
        }
    } // namespace

    const boot_info& info() {
        return storage;
    }
} // namespace astia::boot::mips::malta

extern "C" void kmain_entry(void* start_info);

namespace {
    /// Ring-destroy attribution writes raw user stack words to the console on
    /// every io_destroy, so it is opt-in: enable it with the boot token
    /// "mips.iodestroy-trace".
    bool iodestroy_trace = false;

    /// Read one word of the calling process's memory without trusting it.
    /// The page is translated in the process map and read through the
    /// kernel's direct map of its frame: the direct map never faults, so a
    /// bad user address cannot take a TLB refill inside the exception
    /// handler.  False if the page is not mapped or not user-readable.
    bool read_user_word(astia::proc::process* process, astia::u64 address,
                        astia::u32& out) {
        if (process == nullptr)
            return false;

        astia::mm::address_space* space = process->address_space();
        if (space == nullptr)
            return false;

        // The caller must have a user-accessible, readable mapping for the
        // whole word, and the word must lie inside one page: the frame is
        // translated once below, so a word crossing into the next page would
        // read from the adjacent physical frame.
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

        astia::mm::phys_window window;

        if (!window.map(frame, astia::mm::page_size))
            return false;

        const auto* bytes = static_cast<const astia::u8*>(window.mapped_address());

        // Assemble the word in the target's own byte order: byte i of memory
        // is byte i of the object, as a native load would produce.  Malta is
        // big-endian, so shifting by index would swap every word.
        astia::u32 word   = 0;
        auto*      target = reinterpret_cast<astia::u8*>(&word);

        for (astia::usz index = 0; index < sizeof(word); ++index) {
            target[index] = bytes[within + index];
        }

        out = word;

        return true;
    }

    bool cmdline_has_token(const char* command_line, const char* token) {
        if (command_line == nullptr)
            return false;

        astia::u32 token_length = 0;

        while (token[token_length] != '\0') {
            ++token_length;
        }

        const char* cursor = command_line;

        while (*cursor != '\0') {
            while (*cursor == ' ' || *cursor == '\t') {
                ++cursor;
            }

            const char* start = cursor;

            while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') {
                ++cursor;
            }

            if (static_cast<astia::u32>(cursor - start) != token_length)
                continue;

            bool match = true;

            for (astia::u32 index = 0; index < token_length; ++index) {
                match = match && start[index] == token[index];
            }

            if (match)
                return true;
        }

        return false;
    }
} // namespace

extern "C" void astia_mips_early_main(astia::u32 argc, char** argv, char** envp) {
    using namespace astia::boot::mips::malta;

    // a3 carries the RAM size.  Read it before any call can clobber it.
    astia::u32 ram_hint = 0;

    __asm__ volatile("move %0, $7" : "=r"(ram_hint));

    (void) argc;
    (void) envp;

    // The exception vector is not installed until the interrupts init step,
    // so a fault before then would silently reset the machine.  Talk to the
    // UART directly first, like the bring-up image does.
    astia::plat::mips_malta::malta_console early =
        astia::plat::mips_malta::malta_console::probe();

    early.initialize();
    early.write_line("ASTIA MIPS GENERIC BOOT: EARLY");

    const prom_handoff handoff = parse_prom(argv, ram_hint);

    iodestroy_trace = cmdline_has_token(handoff.cmdline, "mips.iodestroy-trace");

    (void) astia::dev::register_console("/dev/console",
                                        astia::plat::mips_malta::console_backend());

    fill_boot_info(handoff);

    // Install the O32 vector now so a fault inside the generic kernel is
    // reported instead of resetting through the firmware vector.
    astia::arch::load_interrupts();

    logs::info("prom ram=%llu initrd=[%llx,+%llx) cmdline=%s",
               static_cast<unsigned long long>(handoff.ram_size),
               static_cast<unsigned long long>(handoff.initrd_base),
               static_cast<unsigned long long>(handoff.initrd_size),
               handoff.cmdline != nullptr ? handoff.cmdline : "(none)");

    kmain_entry(&storage);

    while (true) {
        astia::arch::cpu::halt();
    }
}

// The O32 exception vector (src/arch/mips/exception.S) calls this with the
// saved frame.  Timer ticks and syscalls are handled; anything else is fatal
// until the M2a TLB/fault work lands.
extern "C" [[noreturn]] void astia_mips_exception_stack_overflow() {
    astia::plat::mips_malta::malta_console uart =
        astia::plat::mips_malta::malta_console::probe();

    uart.initialize();
    uart.write_line("PANIC: MIPS exception stack guard overwritten");
    astia::arch::platform::debug_exit(1);

    while (true) {
        astia::arch::cpu::halt();
    }
}

namespace {
    /// Assert the current thread's kernel-stack guard on every exception
    /// handler exit so a future stack overflow is caught immediately rather
    /// than corrupting a neighbouring heap block.
    struct kernel_stack_guard_scope {
        ~kernel_stack_guard_scope() {
            if (auto* current = astia::proc::current_thread(); current != nullptr)
                current->check_kernel_stack_guard();
        }
    };
} // namespace

extern "C" void astia_mips_exception_dispatch(astia::arch::interrupt_frame* frame) {
    using namespace astia;
    using namespace astia::arch::mips;

    if (frame == nullptr)
        return;

    const kernel_stack_guard_scope stack_guard;

    const astia::u32 cause = frame->cause;
    const astia::u32 code  = exception_code(cause);

    if (code == exception_code_interrupt) {
        astia::arch::cpu::interrupt_enter();

        // The Compare timer is CP0 interrupt 7: only that line re-arms and
        // advances the tick.
        if ((cause & (1u << (8 + 7))) != 0) {
            timer::rearm();
            timer::note_tick();
            timer::notify_tick_hook(false);
        }

        // IP2 is the PIIX4 8259 output: acknowledge the vector, run the ISA
        // line's listeners, then EOI.  Line 2 is the cascade itself and is
        // owned here, so the generic loop below skips it.
        if ((cause & (1u << (8 + 2))) != 0 && (frame->status & (1u << (8 + 2))) != 0) {
            const astia::u32 vector = astia::plat::mips_malta::pic::acknowledge();

            if (vector >= astia::plat::mips_malta::pic::irq_base) {
                astia::arch::dispatch_irq(static_cast<astia::u8>(
                    vector - astia::plat::mips_malta::pic::irq_base));
                astia::plat::mips_malta::pic::eoi(vector);
            }
        }

        // Device lines 0-6: dispatch whatever is pending and enabled.  The
        // line's handler acks the source; dispatch_irq skips a masked line.
        // A masked pending line would otherwise re-enter forever, so its
        // saved status bit is cleared too: the eret then leaves the CPU mask
        // off until unmask_irq_handler re-enables it.
        for (astia::u32 line = 0; line < 7; ++line) {
            const astia::u32 bit = 1u << (8 + line);

            if (line == 2 || (cause & bit) == 0 || (frame->status & bit) == 0)
                continue;

            if (astia::arch::irq_line_masked(static_cast<astia::u8>(line)))
                frame->status &= ~bit;
            else
                astia::arch::dispatch_irq(static_cast<astia::u8>(line));
        }

        astia::arch::cpu::interrupt_exit();

        (void) astia::arch::cpu::consume_should_yield();

        return;
    }

    if (code == exception_code_tlb_load || code == exception_code_tlb_store) {
        static bool snapshot_reported = false;
        if (!snapshot_reported) {
            snapshot_reported = true;

            astia::plat::mips_malta::malta_console uart =
                astia::plat::mips_malta::malta_console::probe();

            uart.initialize();
            uart.write("MIPS ERet SNAP prep_entry=0x");
            uart.write_hex(astia_mips_prepare_snapshot[0], 8);
            uart.write(" prep_sp=0x");
            uart.write_hex(astia_mips_prepare_snapshot[1], 8);
            uart.write(" prep_a0=0x");
            uart.write_hex(astia_mips_prepare_snapshot[2], 8);
            uart.write(" prep_a1=0x");
            uart.write_hex(astia_mips_prepare_snapshot[3], 8);
            uart.write(" s0=0x");
            uart.write_hex(astia_mips_eret_snapshot[1], 8);
            uart.write(" s1=0x");
            uart.write_hex(astia_mips_eret_snapshot[2], 8);
            uart.write(" s2=0x");
            uart.write_hex(astia_mips_eret_snapshot[3], 8);
            uart.write(" s3=0x");
            uart.write_hex(astia_mips_eret_snapshot[4], 8);
            uart.write(" status=0x");
            uart.write_hex(astia_mips_eret_snapshot[5], 8);
            uart.write(" thread_kind=0x");
            uart.write_hex(astia_mips_thread_prepare_snapshot[0], 8);
            uart.write(" thread_entry=0x");
            uart.write_hex(astia_mips_thread_prepare_snapshot[1], 8);
            uart.write(" thread_context=0x");
            uart.write_hex(astia_mips_thread_prepare_snapshot[2], 8);
            uart.write(" thread_ksp=0x");
            uart.write_hex(astia_mips_thread_prepare_snapshot[3], 8);
            uart.write(" thread_usp=0x");
            uart.write_hex(astia_mips_thread_prepare_snapshot[4], 8);
            uart.write(" boot=0x");
            uart.write_hex(astia_mips_bootstrap_entered, 8);
            uart.write(" switch_magic=0x");
            uart.write_hex(astia_mips_switch_target[0], 8);
            uart.write(" switch_context=0x");
            uart.write_hex(astia_mips_switch_target[1], 8);
            uart.write(" switch_ra=0x");
            uart.write_hex(astia_mips_switch_target[2], 8);
            uart.write_line("");
        }

        // A software refill installs the missing entry; eret then retries
        // the faulting instruction.
        if (handle_tlb_refill(frame->badvaddr)) {
            astia::plat::mips_malta::malta_console uart =
                astia::plat::mips_malta::malta_console::probe();

            uart.initialize();
            uart.write("TLB refill epc=0x");
            uart.write_hex(frame->epc, 8);
            uart.write(" badvaddr=0x");
            uart.write_hex(frame->badvaddr, 8);
            uart.write(" entryhi=0x");
            uart.write_hex(astia::arch::mips::cp0::read_entry_hi(), 8);
            uart.write(" lo0=0x");
            uart.write_hex(astia::arch::mips::cp0::read_entry_lo0(), 8);
            uart.write(" lo1=0x");
            uart.write_hex(astia::arch::mips::cp0::read_entry_lo1(), 8);
            uart.write_line("");

            return;
        }
    }

    if (code == exception_code_syscall) {
        astia::arch::syscall_return image{};

        u64 args[6] = {frame->a0, frame->a1, frame->a2, frame->a3, 0, 0};

        // O32 passes arguments 5 and 6 on the caller's stack.  sp names user
        // memory that may be unmapped, and a raw dereference would fault
        // inside the exception handler, so read through the direct map.  A
        // short read leaves the arguments zero.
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

        astia::arch::syscall_entry_capture(
            image, args, frame->epc, frame->status, frame->sp, callee, frame->fp,
            frame->ra, frame->gp, frame->at, temporaries, frame->hi, frame->lo);

        astia::plat::mips_malta::malta_console uart =
            astia::plat::mips_malta::malta_console::probe();

        uart.initialize();
        uart.write("MIPS SYSCALL v0=0x");
        uart.write_hex(frame->v0, 8);
        uart.write(" epc=0x");
        uart.write_hex(frame->epc, 8);
        uart.write(" status=0x");
        uart.write_hex(frame->status, 8);
        uart.write(" ra=0x");
        uart.write_hex(frame->ra, 8);
        uart.write(" sp=0x");
        uart.write_hex(frame->sp, 8);

        for (astia::u32 index = 0; index < 6; ++index) {
            uart.write(" a");
            uart.write_hex(index, 1);
            uart.write("=0x");
            uart.write_hex(args[index], 8);
        }

        uart.write_line("");

        if (frame->v0 == SYS_IO_DESTROY && iodestroy_trace) {
            // Attribute an io_destroy that tears a live ring down.  The ring
            // pointer is a0; ra is the return address into the caller, and the
            // stack words are read through the user-copy helper, so an
            // unmapped sp truncates the dump instead of faulting.  Opt-in:
            // enable with the "mips.iodestroy-trace" boot token.
            astia::proc::process* process = astia::proc::current_process();
            astia::proc::thread*  thread  = astia::proc::current_thread();

            uart.write("MIPS IODESTROY pid=0x");
            uart.write_hex(process != nullptr ? astia::raw_id(process->pid()) : 0u, 8);
            uart.write(" tid=0x");
            uart.write_hex(thread != nullptr ? thread->tid() : 0u, 8);
            uart.write(" ring=0x");
            uart.write_hex(frame->a0, 8);
            uart.write(" ra=0x");
            uart.write_hex(frame->ra, 8);
            uart.write(" sp=0x");
            uart.write_hex(frame->sp, 8);

            constexpr astia::u32 stack_words = 12;
            astia::u32           printed     = 0;

            for (; printed < stack_words; ++printed) {
                astia::u32       word = 0;
                const astia::u64 address =
                    static_cast<astia::u64>(frame->sp) + printed * 4u;

                if (!read_user_word(process, address, word))
                    break;

                uart.write(" [sp+0x");
                uart.write_hex(printed * 4u, 2);
                uart.write("]=0x");
                uart.write_hex(word, 8);
            }

            if (printed < stack_words)
                uart.write(" ...");

            uart.write_line("");
        }

        uart.write("D");

        const i64 result = astia_syscall_dispatch(frame->v0, args[0], args[1], args[2],
                                                  args[3], args[4], args[5], &image);

        uart.write("X");

        u64 out_callee[8]{};
        u64 out_args[6]{};
        u64 out_temporaries[10]{};
        u64 epc = frame->epc, status = frame->status, sp = frame->sp, fp = frame->fp,
            ra = frame->ra, gp = frame->gp, at = frame->at, hi = frame->hi,
            lo = frame->lo;

        astia::arch::syscall_entry_return(image, out_args, epc, status, sp, out_callee,
                                          fp, ra, gp, at, out_temporaries, hi, lo,
                                          result);
        uart.write("Y");

        frame->v0 = static_cast<u32>(out_args[0]);
        frame->v1 = 0;
        frame->a0 = static_cast<u32>(out_args[1]);
        frame->a1 = static_cast<u32>(out_args[2]);
        frame->a2 = static_cast<u32>(out_args[3]);
        frame->a3 = static_cast<u32>(out_args[4]);
        frame->epc =
            static_cast<u32>(image.mode() == astia::arch::return_mode::ordinary
                                 ? epc + (cause_has_branch_delay(cause) ? 8u : 4u)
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

        // The O32 PIC prologue of a signal handler derives the GOT from $t9,
        // so the handler address must arrive there (Linux MIPS does the same
        // in setup_frame), whatever the interrupted code had.
        if (image.mode() == astia::arch::return_mode::signal)
            frame->t9 = static_cast<u32>(epc);

        return;
    }

    // The generic log path may itself be what faulted, so report the frame
    // on the UART directly first.
    astia::plat::mips_malta::malta_console uart =
        astia::plat::mips_malta::malta_console::probe();

    uart.initialize();
    uart.write("EXC code=0x");
    uart.write_hex(code, 2);
    uart.write(" epc=0x");
    uart.write_hex(frame->epc, 8);
    uart.write(" cause=0x");
    uart.write_hex(cause, 8);
    uart.write(" status=0x");
    uart.write_hex(frame->status, 8);
    uart.write(" badvaddr=0x");
    uart.write_hex(frame->badvaddr, 8);
    uart.write_line("");

    // Only a fault taken from user mode may be handed to the user-fault
    // resolver.  A handler redirect (signal) changes EPC; a repaired page
    // (stack growth / COW) leaves it alone and the faulting instruction is
    // simply retried.  A repeated unresolved fault is bounded.
    const bool from_user = frame->epc < 0x80000000u && (frame->status & 0x18u) != 0;
    if (from_user) {
        const astia::u32 fault_epc = frame->epc;
        const astia::u32 fault_va  = frame->badvaddr;

        const bool tlb_fault =
            code == exception_code_tlb_load || code == exception_code_tlb_store;

        static astia::u32 guard_va   = 0;
        static astia::u32 guard_hits = 0;

        if (astia::arch::offer_user_fault(frame)) {
            if (frame->epc != fault_epc)
                return;

            if (tlb_fault && astia::arch::mips::handle_tlb_refill(fault_va))
                return;

            // A fatal delivery only marks the thread for kill (the signal
            // hook never unwinds), so the exit has to happen here before the
            // faulting instruction is retried.  Without this the retry loop
            // below panics the kernel on a defined user fault.
            astia::proc::terminate_current_if_killed();

            if (fault_va == guard_va) {
                guard_hits = guard_hits + 1;
            }
            else {
                guard_va   = fault_va;
                guard_hits = 1;
            }

            if (guard_hits <= 8)
                return;
        }
    }

    logs::error("mips fault code=%u epc=%08x cause=%08x status=%08x badvaddr=%08x", code,
                frame->epc, frame->cause, frame->status, frame->badvaddr);
    astia::log::flush();

    astia::arch::platform::debug_exit(1);

    while (true) {
        astia::arch::cpu::halt();
    }
}

namespace astia::arch::platform {
    void debug_exit(u32 status) {
        astia::u32 caller = 0;

        // Capture the caller before any other call clobbers $ra.
        __asm__ volatile("move %0, $31" : "=r"(caller));

        (void) status;

        // A panic may reach here with its log line still buffered, so leave a
        // direct UART breadcrumb with the return address before resetting.
        astia::plat::mips_malta::malta_console uart =
            astia::plat::mips_malta::malta_console::probe();

        uart.initialize();
        uart.write("DEBUG_EXIT status=0x");
        uart.write_hex(status, 8);
        uart.write(" caller=0x");
        uart.write_hex(caller, 8);
        uart.write_line("");

        // Malta FPGA SOFTRES: writing 0x42 resets the machine.  With QEMU
        // -no-reboot this terminates the emulator.
        *reinterpret_cast<volatile u32*>(0xbf000500ull) = 0x42;

        while (true) {
            cpu::halt();
        }
    }
} // namespace astia::arch::platform
