#pragma once

#include <astia/common.hpp>

// Minimal CP0 control surface for the MIPS32 bring-up stage: interrupt
// masking, the Status/Cause/EPC and Count/Compare registers, PRId/EBase,
// and the wait/eret instructions.
namespace astia::arch::mips::cpu {
    using irq_state = u32;

    inline u32 read_status() {
        u32 value = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $12, 0\n\t.set pop"
                         : "=r"(value)
                         :
                         : "memory");

        return value;
    }

    inline void write_status(u32 value) {
        __asm__ volatile(".set push\n\t.set mips32r2\n\tmtc0 %0, $12, 0\n\t.set pop"
                         :
                         : "r"(value)
                         : "memory");
    }

    inline u32 read_cause() {
        u32 value = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $13, 0\n\t.set pop"
                         : "=r"(value)
                         :
                         : "memory");

        return value;
    }

    inline void write_cause(u32 value) {
        __asm__ volatile(".set push\n\t.set mips32r2\n\tmtc0 %0, $13, 0\n\t.set pop"
                         :
                         : "r"(value)
                         : "memory");
    }

    inline u32 read_epc() {
        u32 value = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $14, 0\n\t.set pop"
                         : "=r"(value)
                         :
                         : "memory");

        return value;
    }

    inline void write_epc(u32 value) {
        __asm__ volatile(".set push\n\t.set mips32r2\n\tmtc0 %0, $14, 0\n\t.set pop"
                         :
                         : "r"(value)
                         : "memory");
    }

    inline u32 read_count() {
        u32 value = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $9, 0\n\t.set pop"
                         : "=r"(value)
                         :
                         : "memory");

        return value;
    }

    inline void write_count(u32 value) {
        __asm__ volatile(".set push\n\t.set mips32r2\n\tmtc0 %0, $9, 0\n\t.set pop"
                         :
                         : "r"(value)
                         : "memory");
    }

    inline u32 read_compare() {
        u32 value = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $11, 0\n\t.set pop"
                         : "=r"(value)
                         :
                         : "memory");

        return value;
    }

    inline void write_compare(u32 value) {
        __asm__ volatile(".set push\n\t.set mips32r2\n\tmtc0 %0, $11, 0\n\t.set pop"
                         :
                         : "r"(value)
                         : "memory");
    }

    inline u32 read_prid() {
        u32 value = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $15, 0\n\t.set pop"
                         : "=r"(value)
                         :
                         : "memory");

        return value;
    }

    inline u32 read_ebase() {
        u32 value = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $15, 1\n\t.set pop"
                         : "=r"(value)
                         :
                         : "memory");

        return value;
    }

    inline void write_ebase(u32 value) {
        __asm__ volatile(".set push\n\t.set mips32r2\n\tmtc0 %0, $15, 1\n\t.set pop"
                         :
                         : "r"(value)
                         : "memory");
    }

    inline void wait_instruction() {
        __asm__ volatile(".set push\n\t.set mips32r2\n\twait\n\t.set pop" ::: "memory");
    }

    inline void exception_return() {
        __asm__ volatile(".set push\n\t.set mips32r2\n\teret\n\t.set pop" ::: "memory");
    }

    inline void write_user_local(u32 value) {
        __asm__ volatile(".set push\n\t.set mips32r2\n\tmtc0 %0, $4, 2\n\t.set pop"
                         :
                         : "r"(value)
                         : "memory");
    }

    inline void enable_user_local() {
        u32 value = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $7, 0\n\t.set pop"
                         : "=r"(value));

        value |= 1u << 29;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmtc0 %0, $7, 0\n\t.set pop"
                         :
                         : "r"(value)
                         : "memory");
    }

    inline u32 read_page_mask() {
        u32 value = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $5, 0\n\t.set pop"
                         : "=r"(value)
                         :
                         : "memory");

        return value;
    }

    inline void write_page_mask(u32 value) {
        __asm__ volatile(".set push\n\t.set mips32r2\n\tmtc0 %0, $5, 0\n\t.set pop"
                         :
                         : "r"(value)
                         : "memory");
    }

    inline u32 read_wired() {
        u32 value = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $6, 0\n\t.set pop"
                         : "=r"(value)
                         :
                         : "memory");

        return value;
    }

    inline void write_wired(u32 value) {
        __asm__ volatile(".set push\n\t.set mips32r2\n\tmtc0 %0, $6, 0\n\t.set pop"
                         :
                         : "r"(value)
                         : "memory");
    }

    inline u32 read_index() {
        u32 value = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $0, 0\n\t.set pop"
                         : "=r"(value)
                         :
                         : "memory");

        return value;
    }

    inline void write_index(u32 value) {
        __asm__ volatile(".set push\n\t.set mips32r2\n\tmtc0 %0, $0, 0\n\t.set pop"
                         :
                         : "r"(value)
                         : "memory");
    }

    /// Execution hazard barrier: make CP0 writes visible before continuing.
    inline void ehb() {
        __asm__ volatile(".set push\n\t.set mips32r2\n\tehb\n\t.set pop" ::: "memory");
    }

    inline irq_state irq_save() {
        const u32 status = read_status();

        write_status(status & ~1u);

        return status;
    }

    inline void irq_restore(irq_state state) {
        write_status(state);
    }

    inline void interrupts() {
        write_status(read_status() | 1u);
    }

    inline void nointerrupts() {
        write_status(read_status() & ~1u);
    }
} // namespace astia::arch::mips::cpu
