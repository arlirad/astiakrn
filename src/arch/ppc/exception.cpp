#include "exception.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>

#include "cpu.hpp"

#if defined(ASTIA_PPC_GENERIC)
namespace astia::arch {
    /// page_map.cpp: install a TLB0 entry for a miss on the active map.
    /// Weak: the bring-up image links this arch library without the generic
    /// page map.
    bool page_map_refill(vaddr_t virt, bool instruction, bool write)
        __attribute__((weak));
}
#endif

namespace {
    // The process layer's fault hooks, consulted by the data/instruction
    // storage and program exception paths when the fault came from user mode
    // (MSR[PR] set).  Null until proc registers them.
    astia::arch::user_fault_handler        user_fault_resolver = nullptr;
    astia::arch::user_fault_signal_handler user_fault_signaler = nullptr;

    // rfmci_probe.S: set to 1 when the CPU implements rfmci, plus the two
    // entries the probe returns through.
    extern "C" volatile astia::u32 ppc_rfmci_available;
    extern "C" astia::u32          ppc_rfmci_probe();
    extern "C" void                ppc_rfmci_probe_recovery();
    extern "C" volatile astia::u32 ppc_wait_available;
    extern "C" void                ppc_wait_site();
    extern "C" void                ppc_wait_site_after();

    /// IVOR6 handler installed only while the rfmci probe runs: an
    /// unsupported rfmci is an illegal-instruction program exception at the
    /// probe instruction, so resume at the probe's recovery entry instead of
    /// reporting a fault.
    void rfmci_probe_handler(astia::arch::ppc::exception_frame& frame) {
        frame.srr0 = reinterpret_cast<astia::u32>(&ppc_rfmci_probe_recovery);
    }

    // Book E carries the data fault address/syndrome in DEAR/ESR (SPR
    // 61/62); DAR/DSISR are the classic-PowerPC registers and read as zero
    // on the e500.  ESR[ST] marks a store.
    constexpr astia::u32 esr_store           = 0x00800000;
    constexpr astia::u32 esr_program_illegal = 0x08000000;
    constexpr astia::u32 spr_esr             = 62;
    constexpr astia::u32 spr_dear            = 61;

} // namespace

namespace astia::arch::ppc {
    extern "C" const u32 ppc_vector_table[16];

    /// Nesting record owned by vectors.S: [active, exception, srr0, srr1].
    /// A guarded vector fills it on entry and the return path retires it, so
    /// a second exception can name both faults instead of recursing.  One
    /// record is one CPU; the e500 port runs a single CPU in M1, and an SMP
    /// port would move this into per_cpu and index it from the vector.
    extern "C" volatile u32 ppc_trap_record[4] = {0, 0, 0, 0};

    namespace {
        /// Compile-time mirror of the nesting record, which vectors.S indexes
        /// with TRAP_ACTIVE/TRAP_EXCEPTION/TRAP_SRR0/TRAP_SRR1 (0/4/8/12).
        /// The assembly owns the real record; the mirror pins what each C++
        /// index of ppc_trap_record means.
        struct trap_record_layout {
            u32 active;
            u32 exception;
            u32 srr0;
            u32 srr1;
        };

        static_assert(sizeof(trap_record_layout) == sizeof(ppc_trap_record));
        static_assert(__builtin_offsetof(trap_record_layout, active) == 0);
        static_assert(__builtin_offsetof(trap_record_layout, exception) == 4);
        static_assert(__builtin_offsetof(trap_record_layout, srr0) == 8);
        static_assert(__builtin_offsetof(trap_record_layout, srr1) == 12);
    } // namespace

    namespace {
#if defined(ASTIA_PPC_GENERIC)
        /// Book E enters every handler with MSR[EE] clear, but the generic
        /// layers still ask in_interrupt() whether they run in interrupt
        /// context (AIO readiness reschedules, block-cache merge refusal,
        /// module callback boundaries). Bracket the whole dispatch so the
        /// answer stays true until the outermost handler returns; a blocking
        /// syscall inside a handler may re-enable EE and let a timer nest,
        /// which the depth counts too. Module entrypoints nested under a
        /// handler are intentionally not attributed as the active module:
        /// active_module_id() rejects all interrupt context. The bring-up
        /// image links no port.cpp and keeps its own self-contained handlers.
        struct interrupt_scope {
            interrupt_scope() {
                astia::arch::cpu::interrupt_enter();
            }

            ~interrupt_scope() {
                astia::arch::cpu::interrupt_exit();
            }
        };
#endif

        // IVPR is SPR 0x03F; IVOR0..15 are SPR 400..415.
        constexpr u32 spr_ivpr   = 63;
        constexpr u32 ivor_base  = 400;
        constexpr u32 ivor_count = 16;

        exception_handler handlers[ivor_count]{};
        fault_reporter    reporter = nullptr;

        template <u32 Number>
        void install_ivor() {
            // IVPR supplies the upper 16 bits of the vector address; IVORn
            // only carries the offset inside that 64 KiB window.
            write_spr<ivor_base + Number>(ppc_vector_table[Number] & 0xffff);
        }

        /// The generic interrupt image for the interrupted context.  The
        /// vector's return pair travels in the frame as srr0/srr1 (a
        /// preempted thread must resume with its own), and every register
        /// the vector saved lives in the frame slots.
        astia::arch::interrupt_frame capture_frame(const exception_frame& frame) {
            astia::arch::interrupt_frame out{};

            out.interrupted_stack = frame.interrupted_stack;
            out.srr0              = frame.srr0;
            out.srr1              = frame.srr1;

            out.gpr[0]  = frame.gpr0;
            out.gpr[1]  = frame.interrupted_stack;
            out.gpr[2]  = frame.gpr2;
            out.gpr[3]  = frame.gpr3;
            out.gpr[4]  = frame.gpr4;
            out.gpr[5]  = frame.gpr5;
            out.gpr[6]  = frame.gpr6;
            out.gpr[7]  = frame.gpr7;
            out.gpr[8]  = frame.gpr8;
            out.gpr[9]  = frame.gpr9;
            out.gpr[10] = frame.gpr10;
            out.gpr[11] = frame.gpr11;
            out.gpr[12] = frame.gpr12;

            out.lr  = frame.lr;
            out.cr  = frame.cr;
            out.xer = frame.xer;
            out.ctr = frame.ctr;
            out.tp  = frame.gpr13;

            return out;
        }

        /// Publish a signal redirect back into the register image the vector
        /// stub restores.  The return pair lives in the frame, so the final
        /// rfi/rfci takes it from there after any thread switch.
        void apply_frame(const astia::arch::interrupt_frame& image,
                         exception_frame&                    frame) {
            frame.srr0 = image.srr0;
            frame.srr1 = image.srr1;

            frame.interrupted_stack = image.interrupted_stack;
            frame.gpr0              = image.gpr[0];
            frame.gpr2              = image.gpr[2];
            frame.gpr3              = image.gpr[3];
            frame.gpr4              = image.gpr[4];
            frame.gpr5              = image.gpr[5];
            frame.gpr6              = image.gpr[6];
            frame.gpr7              = image.gpr[7];
            frame.gpr8              = image.gpr[8];
            frame.gpr9              = image.gpr[9];
            frame.gpr10             = image.gpr[10];
            frame.gpr11             = image.gpr[11];
            frame.gpr12             = image.gpr[12];

            frame.lr    = image.lr;
            frame.cr    = image.cr;
            frame.xer   = image.xer;
            frame.ctr   = image.ctr;
            frame.gpr13 = image.tp;
        }

        /// Offer a user-mode fault to the process layer.  Returns true when
        /// the fault was repaired or a signal frame was installed.
        bool dispatch_user_fault(exception_frame& frame, u32 number) {
            // The frame carries the return MSR from the vector's own pair
            // (SRR1, CSRR1 or MCSRR1), so this works for the debug vector as
            // well as the storage/program vectors.
            if ((frame.srr1 & ppc::msr_problem_state) == 0)
                return false;

            u64 address = 0;
            u64 error   = 0;

            switch (number) {
            case static_cast<u32>(exception_number::data_storage):
            case static_cast<u32>(exception_number::data_tlb):
                // An e500 data access to an unmapped page raises the TLB
                // error vector; a protection violation raises data storage.
                // Both carry DEAR/ESR and both may be a repairable user
                // fault (lazy stack growth, copy-on-write).
                address = read_spr<spr_dear>();
                error   = read_spr<spr_esr>();

                break;
            case static_cast<u32>(exception_number::instruction_storage):
            case static_cast<u32>(exception_number::instruction_tlb):
            case static_cast<u32>(exception_number::program):
                address = frame.srr0;

                break;
            default:
                return false;
            }

            if ((number == static_cast<u32>(exception_number::data_storage) ||
                 number == static_cast<u32>(exception_number::data_tlb)) &&
                user_fault_resolver != nullptr &&
                user_fault_resolver(address, (error & esr_store) != 0))
                return true;

            if (user_fault_signaler == nullptr)
                return false;

            astia::arch::interrupt_frame image = capture_frame(frame);

            if (!user_fault_signaler(&image, address, error))
                return false;

            apply_frame(image, frame);

            return true;
        }
    } // namespace

    void install_vectors() {
        write_spr<spr_ivpr>(ppc_vector_table[0] & 0xffff0000);

        install_ivor<0>();
        install_ivor<1>();
        install_ivor<2>();
        install_ivor<3>();
        install_ivor<4>();
        install_ivor<5>();
        install_ivor<6>();
        install_ivor<7>();
        install_ivor<8>();
        install_ivor<9>();
        install_ivor<10>();
        install_ivor<11>();
        install_ivor<12>();
        install_ivor<13>();
        install_ivor<14>();
        install_ivor<15>();

        memory_sync();
        instruction_sync();
    }

    void detect_rfmci() {
        // QEMU's e500v2 and the hardware share a PVR but differ in rfmci,
        // so ask the instruction itself: the probe executes it once with a
        // controlled MCSRR image (rfmci_probe.S).
        set_handler(static_cast<u32>(exception_number::program), rfmci_probe_handler);

        const u32 available = ppc_rfmci_probe();

        set_handler(static_cast<u32>(exception_number::program), nullptr);

        ppc_rfmci_available = available;
    }

    bool rfmci_available() {
        return ppc_rfmci_available != 0;
    }

    void set_handler(u32 exception, exception_handler handler) {
        if (exception < ivor_count)
            handlers[exception] = handler;
    }

    void set_fault_reporter(fault_reporter value) {
        reporter = value;
    }

    /// Entered from vectors.S when a guarded exception faults again.  The
    /// outer context lives in the nesting record; the inner one is passed in
    /// because the hardware SRRs still describe it.
    extern "C" [[noreturn]] void
    ppc_exception_nested_report(u32 inner_srr0, u32 inner_srr1, u32 inner_exception,
                                u32 outer_exception, u32 outer_srr0, u32 outer_srr1) {
        exception_frame outer{};

        outer.exception = outer_exception;
        outer.srr0      = outer_srr0;
        outer.srr1      = outer_srr1;

        // The entry path already retired the record; keep it clear so a fault
        // inside this report is not attributed to the exception being
        // unwound.
        ppc_trap_record[0] = 0;

        exception_frame inner{};

        inner.exception = inner_exception;
        inner.srr0      = inner_srr0;
        inner.srr1      = inner_srr1;

        if (reporter != nullptr) {
            reporter(fault_kind::nested_outer, outer);
            reporter(fault_kind::nested_inner, inner);
        }

        halt();
    }

    extern "C" void ppc_exception_dispatch(exception_frame* frame) {
#if defined(ASTIA_PPC_GENERIC)
        const interrupt_scope scope;
#endif

        const u32 number = frame->exception;

#if defined(ASTIA_PPC_GENERIC)
        // A TLB miss on a page this address space already records is refilled
        // into TLB0 and retried, for user accesses and for kernel copies that
        // reach a user virtual address.  Only a genuine fault continues below.
        //
        // This runs before the IVOR handler table on purpose: a refillable
        // miss must be retried, and a handler could not retry it (it returns
        // through the same rfi, which re-executes the access only if the TLB
        // was fixed).  A registered data/instruction TLB handler is therefore
        // not shadowed for faults the refill declines - it still handles
        // those - but it never sees a refillable miss.  None is registered on
        // e500 today; a handler that wants to observe every miss would have
        // to hook page_map_refill instead.
        if (number == static_cast<u32>(exception_number::data_tlb) ||
            number == static_cast<u32>(exception_number::instruction_tlb)) {
            const bool instruction =
                number == static_cast<u32>(exception_number::instruction_tlb);
            const u64 address = instruction ? frame->srr0 : read_spr<spr_dear>();
            // ESR[ST] describes the last storage access; an instruction miss
            // is never a write, so a stale store bit must not mark it so.
            const bool write = !instruction && (read_spr<spr_esr>() & esr_store) != 0;

            if (page_map_refill != nullptr &&
                page_map_refill(address, instruction, write))
                return;
        }
#endif

        // QEMU's e500v2 model reports an unimplemented `wait` as a program
        // exception with ESR[PIL].  Handle only the exact kernel probe site;
        // all other program exceptions continue through the normal handler
        // and user-fault paths.
        if (number == static_cast<u32>(exception_number::program) &&
            (frame->srr1 & msr_problem_state) == 0 &&
            frame->srr0 == reinterpret_cast<u32>(&ppc_wait_site) &&
            (read_spr<spr_esr>() & esr_program_illegal) != 0) {
            ppc_wait_available = 0;
            frame->srr0        = reinterpret_cast<u32>(&ppc_wait_site_after);

            return;
        }

        if (number < ivor_count && handlers[number] != nullptr) {
            handlers[number](*frame);

            return;
        }

        if (dispatch_user_fault(*frame, number))
            return;

        if (reporter != nullptr)
            reporter(fault_kind::unhandled, *frame);

        halt();
    }
} // namespace astia::arch::ppc

namespace astia::arch {
    bool register_user_fault_handler(user_fault_handler handler) {
        if (handler == nullptr || user_fault_resolver != nullptr)
            return false;

        user_fault_resolver = handler;

        return true;
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        if (handler == nullptr || user_fault_signaler != nullptr)
            return false;

        user_fault_signaler = handler;

        return true;
    }
} // namespace astia::arch
