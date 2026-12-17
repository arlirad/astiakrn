#include "gdt.hpp"

#include <astia/arch/x86/descriptor.hpp>

// 32-bit x86 descriptors: the flat ring-0 pair, the ring-3 pair the iret
// path needs, and the hardware TSS that supplies the ring-0 stack on a
// privilege transition (Intel SDM Vol. 3A, 7.2.2 / 6.12.1).

namespace astia::arch::i686::gdt {
    namespace {
        constexpr u32 kernel_stack_selector = data_selector;

        // limit 0xFFFFF, granule 4 KiB, 32-bit, present:
        //   ring 0 code/data: 0x9A / 0x92
        //   ring 3 code/data: 0xFA / 0xF2
        constexpr u64 code_descriptor = x86::descriptor::segment(
            0, 0xFFFFF, x86::descriptor::access_kernel_code,
            x86::descriptor::flags_granularity_4k | x86::descriptor::flags_operand_32);
        constexpr u64 data_descriptor = x86::descriptor::segment(
            0, 0xFFFFF, x86::descriptor::access_kernel_data,
            x86::descriptor::flags_granularity_4k | x86::descriptor::flags_operand_32);
        constexpr u64 user_code_descriptor = x86::descriptor::segment(
            0, 0xFFFFF, x86::descriptor::access_user_code,
            x86::descriptor::flags_granularity_4k | x86::descriptor::flags_operand_32);
        constexpr u64 user_data_descriptor = x86::descriptor::segment(
            0, 0xFFFFF, x86::descriptor::access_user_data,
            x86::descriptor::flags_granularity_4k | x86::descriptor::flags_operand_32);

        static_assert(code_descriptor == 0x00CF9A000000FFFFull);
        static_assert(data_descriptor == 0x00CF92000000FFFFull);
        static_assert(user_code_descriptor == 0x00CFFA000000FFFFull);
        static_assert(user_data_descriptor == 0x00CFF2000000FFFFull);

        /// 32-bit TSS (Intel SDM Vol. 3A, Figure 7-1): esp0/ss0 are what the
        /// CPU loads on a ring-3 -> ring-0 interrupt.
        struct [[gnu::packed]] tss {
            u32 previous;
            u32 esp0;
            u32 ss0;
            u32 esp1;
            u32 ss1;
            u32 esp2;
            u32 ss2;
            u32 cr3;
            u32 eip;
            u32 eflags;
            u32 eax;
            u32 ecx;
            u32 edx;
            u32 ebx;
            u32 esp;
            u32 ebp;
            u32 esi;
            u32 edi;
            u32 es;
            u32 cs;
            u32 ss;
            u32 ds;
            u32 fs;
            u32 gs;
            u32 ldt;
            u16 trap;
            u16 iomap_base;
        };

        static_assert(sizeof(tss) == 104);

        constexpr u32 tss_type_available =
            0x89; // present, ring 0, 32-bit TSS (available)

        // null, kcode, kdata, udata, ucode, TSS, TLS.
        constexpr usz entry_count = 7;

        constexpr usz tls_index = 6;

        alignas(8) u64 entries[entry_count]{};
        tss     task_state{};
        pointer descriptor{};

        extern "C" void astia_load_gdt(const pointer*, u16 tss_selector);
    } // namespace

    namespace {
        // x86-64 userspace has SSE2 baked into its ABI, and the i686 libc is
        // also built with SSE: ring 3 may only execute it once the kernel
        // enables the unit (CR0.EM clear, CR0.MP, CR4.OSFXSR/OSXMMEXCPT).
        // The kernel itself stays -mno-sse and never touches xmm.
        void enable_sse() {
            u32 cr0 = 0;
            u32 cr4 = 0;

            asm volatile("movl %%cr0, %0" : "=r"(cr0));

            cr0 &= ~(1u << 2); // EM: no x87 emulation
            cr0 |= (1u << 1);  // MP: monitor co-processor

            asm volatile("movl %0, %%cr0" : : "r"(cr0) : "memory");

            asm volatile("movl %%cr4, %0" : "=r"(cr4));

            cr4 |= (1u << 9);  // OSFXSR: FXSAVE/FXRSTOR + SSE
            cr4 |= (1u << 10); // OSXMMEXCPT: unmasked #XM

            asm volatile("movl %0, %%cr4" : : "r"(cr4) : "memory");

            asm volatile("fninit");
        }
    } // namespace

    void install() {
        enable_sse();

        task_state.iomap_base = sizeof(tss);
        task_state.ss0        = kernel_stack_selector;

        const u32 tss_base  = reinterpret_cast<u32>(&task_state);
        const u32 tss_limit = sizeof(tss) - 1;

        // 32-bit TSS descriptor: base split over the entry, type 0x89.
        const u64 tss_descriptor = (static_cast<u64>(tss_limit & 0xFFFFu)) |
                                   (static_cast<u64>(tss_base & 0xFFFFFFu) << 16) |
                                   (static_cast<u64>(tss_type_available) << 40) |
                                   (static_cast<u64>((tss_limit >> 16) & 0xFu) << 48) |
                                   (static_cast<u64>((tss_base >> 24) & 0xFFu) << 56);

        entries[0]         = 0;
        entries[1]         = code_descriptor;
        entries[2]         = data_descriptor;
        entries[3]         = user_data_descriptor;
        entries[4]         = user_code_descriptor;
        entries[5]         = tss_descriptor;
        entries[tls_index] = x86::descriptor::segment(
            0, 0xFFFFF, x86::descriptor::access_user_data,
            x86::descriptor::flags_granularity_4k | x86::descriptor::flags_operand_32);

        descriptor.limit = sizeof(entries) - 1;
        descriptor.base  = reinterpret_cast<u32>(entries);

        static bool task_register_loaded = false;

        astia_load_gdt(&descriptor, task_register_loaded ? 0 : tss_selector);

        task_register_loaded = true;
    }

    void set_kernel_stack(u32 stack_top) {
        task_state.esp0 = stack_top;
    }

    void set_user_tls(u32 base) {
        entries[tls_index] = x86::descriptor::segment(
            base, 0xFFFFF, x86::descriptor::access_user_data,
            x86::descriptor::flags_granularity_4k | x86::descriptor::flags_operand_32);

        // Reload %gs so the new base is visible to the next ring-3 code.
        asm volatile("movw %0, %%gs" : : "rm"(user_tls_selector) : "memory");
    }

    u32 base() {
        return descriptor.base;
    }

    u16 limit() {
        return descriptor.limit;
    }
} // namespace astia::arch::i686::gdt
