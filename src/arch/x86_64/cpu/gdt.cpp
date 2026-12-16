#include "gdt.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/x86_64/cpu_local.hpp>
#include <astia/mm/heap.hpp>

#include "io.hpp"
#include <astia/arch/x86/cpuid.hpp>

namespace astia::arch::x86_64 {
    extern "C" {
    void astia_syscall_entry();
    }

    /// Set once PAT entry 4 has been programmed as write-combining on every
    /// CPU that ran init_gdt_tss_cpu().
    bool pat_write_combining_ready = false;

    namespace {
        struct [[gnu::packed]] gdtr {
            u16 limit;
            u64 base;
        };

        struct [[gnu::packed]] tss {
            u32 reserved0;
            u64 rsp0;
            u64 rsp1;
            u64 rsp2;
            u64 reserved1;
            u64 ist1;
            u64 ist2;
            u64 ist3;
            u64 ist4;
            u64 ist5;
            u64 ist6;
            u64 ist7;
            u64 reserved2;
            u16 reserved3;
            u16 iomap_base;
        };

        static_assert(sizeof(tss) == 104);

        constexpr usz max_cpus = platform::max_cpu_count;
        alignas(8) u64 gdt[max_cpus][7];
        alignas(16) tss task_state[max_cpus];
        gdtr  descriptor[max_cpus];
        void* kernel_stack[max_cpus];
        // GS points at one of these anchors.  The struct and the %%gs offsets
        // the assembly uses live in astia/arch/x86_64/cpu_local.hpp.
        cpu_local cpu_locals[max_cpus]{};

        extern "C" void astia_load_gdt_tss(const gdtr*, u16 selector);

        // x86-64 userspace has SSE2 baked into its ABI — compilers emit
        // pxor/movups for plain struct zeroing — so ring 3 needs the
        // FPU/SSE unit enabled: CR0.EM clear, CR0.MP set, CR4.OSFXSR
        // and CR4.OSXMMEXCPT set, then a clean fninit.  The kernel
        // itself stays -mgeneral-regs-only and never touches xmm, so
        // there is no kernel SSE state to manage here.
        void enable_sse() {
            u64 cr0 = 0;
            u64 cr4 = 0;

            asm volatile("mov %%cr0, %0" : "=r"(cr0));

            cr0 &= ~(1ull << 2); // EM: no x87 emulation
            cr0 |= (1ull << 1);  // MP: monitor co-processor

            asm volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
            asm volatile("mov %%cr4, %0" : "=r"(cr4));

            cr4 |= (1ull << 9);  // OSFXSR: enable FXSAVE/FXRSTOR + SSE
            cr4 |= (1ull << 10); // OSXMMEXCPT: unmasked #XM

            asm volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
            asm volatile("fninit");
        }
    } // namespace

    bool init_gdt_tss_cpu(u32 cpu_index) {
        constexpr usz kernel_stack_bytes = 16_kib;

        if (cpu_index >= max_cpus)
            return false;

        auto stack = mm::heap::alloc(kernel_stack_bytes);
        if (!stack)
            return false;

        kernel_stack[cpu_index]          = stack.value;
        task_state[cpu_index]            = tss{};
        task_state[cpu_index].iomap_base = sizeof(tss);

        auto* cpu_gdt = gdt[cpu_index];

        // Long mode: code/data descriptors are mostly ignored except the L
        // bit; the access bytes and the flags nibble (G|L) are still the
        // shared x86 encoding.
        constexpr u8 long_flags = x86::descriptor::flags_granularity_4k |
                                 x86::descriptor::flags_long_mode;

        constexpr u64 kernel_code =
            x86::descriptor::segment(0, 0xFFFFF, x86::descriptor::access_kernel_code,
                                     long_flags);
        constexpr u64 kernel_data =
            x86::descriptor::segment(0, 0xFFFFF, x86::descriptor::access_kernel_data,
                                     long_flags);
        constexpr u64 user_data =
            x86::descriptor::segment(0, 0xFFFFF, x86::descriptor::access_user_data,
                                     long_flags);
        constexpr u64 user_code =
            x86::descriptor::segment(0, 0xFFFFF, x86::descriptor::access_user_code,
                                     long_flags);

        static_assert(kernel_code == 0x00AF9A000000FFFFull);
        static_assert(kernel_data == 0x00AF92000000FFFFull);
        static_assert(user_data == 0x00AFF2000000FFFFull);
        static_assert(user_code == 0x00AFFA000000FFFFull);

        cpu_gdt[0] = 0;
        cpu_gdt[1] = kernel_code;
        cpu_gdt[2] = kernel_data;
        cpu_gdt[3] = user_data;
        cpu_gdt[4] = user_code;

        const u64 access = 0x89ull << 40;
        const u64 base   = reinterpret_cast<u64>(&task_state[cpu_index]);

        cpu_gdt[5] = (sizeof(tss) - 1) | ((base & 0xFFFFFFu) << 16) | access |
                     (((sizeof(tss) - 1) >> 16) & 0xFu) << 48 |
                     ((base >> 24) & 0xFFull) << 56;
        cpu_gdt[6] = base >> 32;

        descriptor[cpu_index].limit = sizeof(gdt[0]) - 1;
        descriptor[cpu_index].base  = reinterpret_cast<u64>(cpu_gdt);
        task_state[cpu_index].rsp0 =
            reinterpret_cast<u64>(kernel_stack[cpu_index]) + kernel_stack_bytes;

        astia_load_gdt_tss(&descriptor[cpu_index], tss_selector);

        // GS is reserved for the small CPU-local anchor.  Keeping this out
        // of the process/TLS machinery means the scheduler can identify the
        // current CPU before user mode exists.
        constexpr u32 msr_gs_base = 0xC0000101;

        cpu_locals[cpu_index].index             = cpu_index;
        cpu_locals[cpu_index].syscall_stack_top = task_state[cpu_index].rsp0;
        cpu_locals[cpu_index].syscall_saved_r12 = 0;
        cpu_locals[cpu_index].interrupt_depth   = 0;
        cpu_locals[cpu_index].should_yield      = 0;

        wrmsr(msr_gs_base, reinterpret_cast<u64>(&cpu_locals[cpu_index]));

        constexpr u32 msr_efer  = 0xC0000080;
        constexpr u32 msr_star  = 0xC0000081;
        constexpr u32 msr_lstar = 0xC0000082;
        constexpr u32 msr_fmask = 0xC0000084;

        // SYSCALL enable (SCE) plus NX execution-disable (NXE): page_map
        // emits PTE bit 63 for page_flags::no_execute, and bit 63 is a
        // *reserved* bit until NXE is on — mmap marks its pages NX.
        wrmsr(msr_efer, rdmsr(msr_efer) | 1ull | (1ull << 11));
        wrmsr(msr_star, (0x20ull << 48) | (static_cast<u64>(kernel_code_selector) << 32));
        wrmsr(msr_lstar, reinterpret_cast<u64>(&astia_syscall_entry));
        wrmsr(msr_fmask, (1ull << 8) | (1ull << 9) | (1ull << 10));
        enable_sse();

        // IA32_PAT entry 4 is left at WB by the reset value. Program it as WC
        // so the framebuffer can be mapped write-combining; PCD/PWT stay
        // clear, which is what page_flags::write_combining encodes.
        constexpr u32 msr_pat = 0x277;

        if ((x86::cpuid(1).edx & (1u << 16)) != 0) {
            constexpr u64 wc_entry   = 0x01ull << 32;
            constexpr u64 entry_mask = 0xFFull << 32;

            const u64 pat = rdmsr(msr_pat);

            wrmsr(msr_pat, (pat & ~entry_mask) | wc_entry);

            pat_write_combining_ready = true;
        }

        return true;
    }

    bool init_gdt_tss() {
        return init_gdt_tss_cpu(0);
    }

    void set_kernel_stack(u64 stack_top) {
        const u32 index = ::astia::arch::cpu::current_index();
        if (index >= max_cpus)
            return;

        task_state[index].rsp0              = stack_top;
        cpu_locals[index].syscall_stack_top = stack_top;
    }
} // namespace astia::arch::x86_64

namespace astia::arch {
    bool write_combining_supported() {
        return x86_64::pat_write_combining_ready;
    }
} // namespace astia::arch
