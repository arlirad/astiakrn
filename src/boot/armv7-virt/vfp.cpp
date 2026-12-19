#include "vfp.hpp"

#include <astia/arch/context.hpp>
#include <astia/arch/signal.hpp>
#include <astia/arch/signal_context.h>
#include <astia/arch/syscall_image.hpp>

#include "board.hpp"
#include "context.hpp"
#include "pl011.hpp"

namespace astia::boot::armv7::virt::vfp {
    namespace {
        using namespace astia::plat::armv7_virt;

        pl011_uart console{pl011_base};

        // d0/d8/d16 are the first double of each ABI class (caller-saved,
        // callee-saved, caller-saved high half), so a switch that only moves
        // the callee-saved set fails here.
        constexpr file switch_a{0x3ff0000000000000ull, 0x4000000000000000ull,
                                0x4008000000000000ull};
        constexpr file switch_b{0xc004000000000000ull, 0xbff8000000000000ull,
                                0x4014000000000000ull};
        constexpr file signal_a{0x0123456789abcdefull, 0xfedcba9876543210ull,
                                0x0f1e2d3c4b5a6978ull};
        constexpr file signal_b{0x1111222233334444ull, 0x5555666677778888ull,
                                0x9999aaaabbbbccccull};
        constexpr file fork_a{0xdeadbeefcafef00dull, 0x0011223344556677ull,
                              0x8899aabbccddeeffull};
        constexpr file fork_b{0x76543210fedcba98ull, 0xffff0000ffff0000ull,
                              0x0000ffff0000ffffull};
        constexpr file exec_a{0x400921fb54442d18ull, 0xbff0000000000000ull,
                              0x7ff8000000000000ull};
        constexpr u32  exec_fpscr = 0x00c00000; // round toward zero

        [[nodiscard]] u32 low(u64 value) {
            return static_cast<u32>(value);
        }

        [[nodiscard]] u32 high(u64 value) {
            return static_cast<u32>(value >> 32);
        }

        [[nodiscard]] u32 read_fpscr() {
            u32 value = 0;

            __asm__ volatile(".fpu vfpv4\n\tvmrs %0, fpscr" : "=r"(value));

            return value;
        }

        void write_fpscr(u32 value) {
            __asm__ volatile(".fpu vfpv4\n\tvmsr fpscr, %0" : : "r"(value) : "memory");
        }

        [[nodiscard]] u32 read_fpexc() {
            u32 value = 0;

            __asm__ volatile(".fpu vfpv4\n\tvmrs %0, fpexc" : "=r"(value));

            return value;
        }

        void write_fpexc(u32 value) {
            __asm__ volatile(".fpu vfpv4\n\tvmsr fpexc, %0" : : "r"(value) : "memory");
        }

        /// Compare a saved d0-d31 word area against the three probe doubles.
        [[nodiscard]] bool words_match(const u32* words, const file& value) {
            return words[0] == low(value.d0) && words[1] == high(value.d0) &&
                   words[16] == low(value.d8) && words[17] == high(value.d8) &&
                   words[32] == low(value.d16) && words[33] == high(value.d16);
        }

        void report(bool passed, const char* ok, const char* failed) {
            console.write_line(passed ? ok : failed);
        }

        /// A handler clobbering FP before sigreturn: capture must save the
        /// interrupted file and restore_signal must install it back.
        void signal_roundtrip() {
            load(signal_a);

            astia_armv7_signal_context_t saved{};
            astia::arch::syscall_return  image{};

            image.set_resume_point(0x1000, 0x2000, 0x10);
            astia::arch::capture_signal_context(&saved, image, 0x1234, 0, false);

            const bool captured = words_match(saved.vfp.d, signal_a);

            load(signal_b);

            const i64 resumed = image.restore_signal(&saved);

            report(captured && resumed == 0x1234 && matches(signal_a), "vfp: signal ok",
                   "vfp: signal FAIL");
        }

        /// The child context must carry the parent's live file, and installing
        /// it must reproduce the parent's registers.
        void fork_inheritance() {
            load(fork_a);

            astia::arch::syscall_return image{};

            image.set_resume_point(0x3000, 0x4000, 0x10);

            astia::arch::user_context caller =
                astia::arch::caller_image(image, 1, 2, 3, 4, 5, 6, 0x777);

            alignas(8) u32       stack[256];
            astia::arch::context child{};

            const bool prepared = astia::arch::context_prepare_fork(
                &child, reinterpret_cast<u64>(stack + 256), &caller);

            const bool inherited =
                prepared && child.tpidr == 0x777 && words_match(child.vfp.d, fork_a);

            load(fork_b);
            astia::arch::armv7::armv7_vfp_restore(&child.vfp);

            report(inherited && matches(fork_a), "vfp: fork ok", "vfp: fork FAIL");
        }

        /// Exec cannot run in the bring-up image, so exercise the handoff it
        /// performs: a context holding the parent's live file must come out
        /// with the architectural default a freshly exec'd image observes.
        /// The i686 exec smoke proves the same invariant end to end.
        void exec_reset() {
            load(exec_a);
            // Non-default FPSCR: rounding mode plus cumulative exception flags.
            write_fpscr(exec_fpscr | 0x0000009fu);

            astia::arch::context value{};

            // What a switch out of the parent would have saved.
            astia::arch::armv7::armv7_vfp_save(&value.vfp);

            if (astia::arch::context_reset_fp == nullptr) {
                console.write_line("vfp: exec FAIL no reset hook");

                return;
            }

            // Try to leave a pending VFP exception for the reset to clear.
            // FPEXC.EX is writable on real VFP, but QEMU keeps only the EN
            // bit on a VMSR, so there the check degrades to EX being clear.
            write_fpexc(read_fpexc() | 0x80000000u);

            const bool ex_pending = (read_fpexc() & 0x80000000u) != 0;

            astia::arch::context_reset_fp(&value);

            const file child = read();

            const u32 fpscr = read_fpscr();
            const u32 fpexc = read_fpexc();

            bool saved_default = value.vfp.fpscr == 0;

            for (u32 index = 0; index < 64 && saved_default; ++index) {
                saved_default = value.vfp.d[index] == 0;
            }

            const bool live_default = child.d0 == 0 && child.d8 == 0 &&
                                      (!has_d32() || child.d16 == 0) && fpscr == 0;

            // FPEXC.EN stays set (the port enables VFP at boot); the exception
            // bit must be clear, including a parent's pending exception when
            // the implementation lets software stage one.
            const bool fpexc_ok =
                (fpexc & 0x80000000u) == 0 && (fpexc & 0x40000000u) != 0;

            if (saved_default && live_default && fpexc_ok) {
                console.write_line("vfp: exec ok");
                console.write_line(ex_pending ? "vfp: exec ex ok"
                                              : "vfp: exec ex skipped");

                return;
            }

            console.write("vfp: exec FAIL d0=0x");
            console.write_hex(child.d0, 16);
            console.write(" d8=0x");
            console.write_hex(child.d8, 16);
            console.write(" d16=0x");
            console.write_hex(child.d16, 16);
            console.write(" fpscr=0x");
            console.write_hex(fpscr, 8);
            console.write(" saved=0x");
            console.write_hex(value.vfp.fpscr, 8);
            console.write(" ex=0x");
            console.write_hex(ex_pending ? 1 : 0, 8);
            console.write(" fpexc=0x");
            console.write_hex(fpexc, 8);
            console.write_line("");
        }
    } // namespace

    void load(const file& value) {
        // MVFR0[19:16] is the D-register count (0 = 16, 1 = 32); d16 only
        // exists on a D32 core, so the same guard as context.S applies.
        __asm__ volatile(".fpu vfpv4\n\t"
                         "vmrs r12, mvfr0\n\t"
                         "and r12, r12, #0x000f0000\n\t"
                         "cmp r12, #0x00010000\n\t"
                         "vldr d0, [%0]\n\t"
                         "vldr d8, [%0, #8]\n\t"
                         "bne 1f\n\t"
                         "vldr d16, [%0, #16]\n"
                         "1:"
                         :
                         : "r"(&value)
                         : "memory", "cc", "r12");
    }

    file read() {
        file value{};

        __asm__ volatile(".fpu vfpv4\n\t"
                         "vmrs r12, mvfr0\n\t"
                         "and r12, r12, #0x000f0000\n\t"
                         "cmp r12, #0x00010000\n\t"
                         "vstr d0, [%0]\n\t"
                         "vstr d8, [%0, #8]\n\t"
                         "bne 1f\n\t"
                         "vstr d16, [%0, #16]\n"
                         "1:"
                         :
                         : "r"(&value)
                         : "memory", "cc", "r12");

        return value;
    }

    bool has_d32() {
        u32 mvfr0 = 0;

        __asm__ volatile(".fpu vfpv4\n\tvmrs %0, mvfr0" : "=r"(mvfr0));

        return (mvfr0 & 0x000f0000u) == 0x00010000u;
    }

    bool matches(const file& expected) {
        const file actual = read();

        if (actual.d0 != expected.d0 || actual.d8 != expected.d8)
            return false;

        return !has_d32() || actual.d16 == expected.d16;
    }

    void run() {
        signal_roundtrip();
        fork_inheritance();
        exec_reset();
    }

    // The scheduler proof uses the same probe values from its own threads.
    file scheduler_value(u32 which) {
        return which == 0 ? switch_a : switch_b;
    }
} // namespace astia::boot::armv7::virt::vfp
