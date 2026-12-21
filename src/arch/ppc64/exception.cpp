#include <astia/arch/ppc64/exception.hpp>
#include <astia/arch/ppc64/page_map.hpp>
#include <astia/log.hpp>

namespace astia::arch::ppc64 {
    namespace {
        constexpr u32 branch_opcode = 0x48000000;
        constexpr u32 branch_mask   = 0x03fffffc;
    } // namespace

    extern "C" char __ppc64_exception_stack[];
    extern "C" char __ppc64_exception_stack_end[];
    extern "C" char __ppc64_exception_stack_guard[];

        /// Deepest word the shared exception stack ever held.  The stack is
        /// magic-filled at link time, so the lowest overwritten word is the
        /// high-water mark: a full stack means an overflow was imminent.
        /// The guard words below the base prove whether it went past it.
        void report_exception_stack_usage() {
            constexpr u32 magic = 0xdeadbeef;
            constexpr u32 guard_magic = 0xcafef00d;

            const auto* words =
                reinterpret_cast<const volatile u32*>(__ppc64_exception_stack);
            const usz count =
                static_cast<usz>(__ppc64_exception_stack_end - __ppc64_exception_stack) / 4;

            usz deepest = 0;

            for (usz index = 0; index < count; ++index) {
                if (words[index] != magic)
                    deepest = index + 1;
            }

            const auto* guard =
                reinterpret_cast<const volatile u32*>(__ppc64_exception_stack_guard);

            usz guard_hit = 0;

            while (guard_hit < 64 && guard[guard_hit] != guard_magic) {
                ++guard_hit;
            }

            astia::log::print(
                astia::log::level::panic,
                "ppc64: exception-stack high-water=%llu of %llu bytes underflow=%llu",
                static_cast<unsigned long long>(deepest * 4),
                static_cast<unsigned long long>(count * 4),
                static_cast<unsigned long long>(guard_hit * 4));
        }

    namespace {

        extern "C" void __ppc64_vector_data_storage();
        extern "C" void __ppc64_vector_data_segment();
        extern "C" void __ppc64_vector_instruction_storage();
        extern "C" void __ppc64_vector_instruction_segment();
        extern "C" void __ppc64_vector_external();
        extern "C" void __ppc64_vector_program();
        extern "C" void __ppc64_decrementer_handler();
        extern "C" void __ppc64_syscall_entry();

        struct vector_site {
            u64         address = 0;
            const char* name    = "";
            void (*stub)()      = nullptr;
        };

        installed_vector vectors[installed_vector_count]{};

        fatal_reporter reporter = nullptr;

        u32 branch_instruction(u64 from, u64 to) {
            const i64 offset = static_cast<i64>(to) - static_cast<i64>(from);

            // The LI field holds the byte displacement with its low two bits
            // zero, so the encoded word is the displacement itself.
            return branch_opcode | (static_cast<u32>(offset) & branch_mask);
        }

        void flush_instruction(u64 address) {
            asm volatile("dcbst 0, %0; icbi 0, %0; sync; isync"
                         :
                         : "r"(address)
                         : "memory");
        }

        template <u32 Number>
        u64 read_spr() {
            u64 value = 0;

            asm volatile("mfspr %0, %1" : "=r"(value) : "n"(Number));

            return value;
        }
    } // namespace

    void set_fatal_reporter(fatal_reporter value) {
        reporter = value;
    }

    void install_exception_vectors() {
        const vector_site sites[installed_vector_count] = {
            {vector_data_storage, "data-storage", __ppc64_vector_data_storage},
            {vector_data_segment, "data-segment", __ppc64_vector_data_segment},
            {vector_instruction_storage, "instruction-storage",
             __ppc64_vector_instruction_storage},
            {vector_instruction_segment, "instruction-segment",
             __ppc64_vector_instruction_segment},
            {vector_external, "external", __ppc64_vector_external},
            {vector_program, "program", __ppc64_vector_program},
            {vector_decrementer, "decrementer", __ppc64_decrementer_handler},
#if defined(ASTIA_PPC64_GENERIC)
            {vector_system_call, "system-call", __ppc64_syscall_entry},
#endif
        };

        for (u32 index = 0; index < installed_vector_count; ++index) {
            const vector_site& site = sites[index];

            if (site.address == 0)
                continue;

            auto* word = reinterpret_cast<volatile u32*>(static_cast<usz>(site.address));

            vectors[index].address  = site.address;
            vectors[index].name     = site.name;
            vectors[index].original = *word;
            vectors[index].branch =
                branch_instruction(site.address, reinterpret_cast<u64>(site.stub));
            *word = vectors[index].branch;

            flush_instruction(site.address);

            vectors[index].readback = *word;
        }
    }

    const installed_vector* exception_vectors() {
        return vectors;
    }

    extern "C" [[noreturn]] void fatal_exception(u64 vector, u64 lr, u64 sp, u64 frame) {
        exception_state state{};

        state.vector = vector;
        state.lr     = lr;
        state.sp     = sp;
        state.frame  = frame;
        state.srr0   = read_spr<26>(); // SRR0
        state.srr1   = read_spr<27>(); // SRR1
        state.dar    = read_spr<19>(); // DAR
        state.dsisr  = read_spr<18>(); // DSISR

        u64 msr = 0;

        asm volatile("mfmsr %0" : "=r"(msr));

        state.msr = msr;

        // A fatal segment/DSI interrupt is usually an SLB state problem:
        // record what the hardware holds and what the root tables expect
        // before halting.
        if (vector == 0x300 || vector == 0x380 || vector == 0x400 || vector == 0x480)
            debug_dump_slb_state();

        report_exception_stack_usage();

        if (reporter != nullptr)
            reporter(state);

        while (true) {
            asm volatile("or 1,1,1");
        }
    }
} // namespace astia::arch::ppc64
