#include <astia/arch/interrupt_frame.hpp>
#include <astia/dbg/panic_report.hpp>

// Minimal i686 panic report: the arch identity, the page-directory root and
// a register dump through the shared sink.  Stack unwinding is not ported
// yet (M1), so the register record is the whole arch contribution.

namespace astia::arch {
    const char* panic_arch_name() {
        return "i686";
    }

    u64 panic_address_space_root() {
        u32 value = 0;

        asm volatile("movl %%cr3, %0" : "=r"(value));

        return value;
    }

    namespace {
        void emit(dbg::sink_fn sink, void* context, const char* label, u32 value) {
            char buffer[40];
            u32  length = 0;

            while (*label != '\0' && length < 16) {
                buffer[length++] = *label++;
            }

            buffer[length++] = '=';
            buffer[length++] = '0';
            buffer[length++] = 'x';

            for (u32 index = 0; index < 8; ++index) {
                const u32 nibble = (value >> ((7 - index) * 4)) & 0xFu;

                buffer[length++] =
                    static_cast<char>(nibble < 10 ? '0' + nibble : 'a' + (nibble - 10));
            }

            sink(context, buffer, length);
        }
    } // namespace

    void panic_report_registers(dbg::sink_fn sink, void* context, const void* frame) {
        if (sink == nullptr)
            return;

        if (frame != nullptr) {
            const auto& saved = *static_cast<const interrupt_frame*>(frame);

            emit(sink, context, "vector", saved.vector);
            emit(sink, context, "error", saved.error);
            emit(sink, context, "eip", saved.eip);
            emit(sink, context, "cs", saved.cs);
            emit(sink, context, "eflags", saved.eflags);
            emit(sink, context, "eax", saved.eax);
            emit(sink, context, "ebx", saved.ebx);
            emit(sink, context, "ecx", saved.ecx);
            emit(sink, context, "edx", saved.edx);
            emit(sink, context, "esi", saved.esi);
            emit(sink, context, "edi", saved.edi);
            emit(sink, context, "ebp", saved.ebp);

            return;
        }

        u32 eip = 0;
        u32 esp = 0;
        u32 ebp = 0;
        u32 cr0 = 0;
        u32 cr2 = 0;
        u32 cr3 = 0;
        u32 cr4 = 0;

        asm volatile("call 1f\n"
                     "1: popl %0"
                     : "=r"(eip));
        asm volatile("movl %%esp, %0" : "=r"(esp));
        asm volatile("movl %%ebp, %0" : "=r"(ebp));
        asm volatile("movl %%cr0, %0" : "=r"(cr0));
        asm volatile("movl %%cr2, %0" : "=r"(cr2));
        asm volatile("movl %%cr3, %0" : "=r"(cr3));
        asm volatile("movl %%cr4, %0" : "=r"(cr4));

        emit(sink, context, "eip", eip);
        emit(sink, context, "esp", esp);
        emit(sink, context, "ebp", ebp);
        emit(sink, context, "cr0", cr0);
        emit(sink, context, "cr2", cr2);
        emit(sink, context, "cr3", cr3);
        emit(sink, context, "cr4", cr4);
    }
} // namespace astia::arch
