#pragma once

#include <astia/common.hpp>

// Supervisor CSR accessors for the RISC-V 64-bit bring-up stage.
namespace astia::arch::riscv64::csr {
    inline u64 read_sstatus() {
        u64 value = 0;

        __asm__ volatile("csrr %0, sstatus" : "=r"(value));

        return value;
    }

    inline u64 read_sie() {
        u64 value = 0;

        __asm__ volatile("csrr %0, sie" : "=r"(value));

        return value;
    }

    inline void set_sie(u64 mask) {
        __asm__ volatile("csrs sie, %0" : : "r"(mask) : "memory");
    }

    inline void clear_sie(u64 mask) {
        __asm__ volatile("csrc sie, %0" : : "r"(mask) : "memory");
    }

    inline void enable_interrupts() {
        __asm__ volatile("csrs sstatus, %0" : : "r"(u64{1} << 1) : "memory");
    }

    inline void disable_interrupts() {
        __asm__ volatile("csrc sstatus, %0" : : "r"(u64{1} << 1) : "memory");
    }

    inline void write_stvec(u64 value) {
        __asm__ volatile("csrw stvec, %0" : : "r"(value) : "memory");
    }

    inline u64 read_stvec() {
        u64 value = 0;

        __asm__ volatile("csrr %0, stvec" : "=r"(value));

        return value;
    }

    inline u64 read_satp() {
        u64 value = 0;

        __asm__ volatile("csrr %0, satp" : "=r"(value));

        return value;
    }

    inline u64 read_sepc() {
        u64 value = 0;

        __asm__ volatile("csrr %0, sepc" : "=r"(value));

        return value;
    }

    inline u64 read_scause() {
        u64 value = 0;

        __asm__ volatile("csrr %0, scause" : "=r"(value));

        return value;
    }

    inline u64 read_stval() {
        u64 value = 0;

        __asm__ volatile("csrr %0, stval" : "=r"(value));

        return value;
    }

    inline void write_satp(u64 value) {
        __asm__ volatile("csrw satp, %0" : : "r"(value) : "memory");
    }

    inline void fence_vma() {
        __asm__ volatile("sfence.vma zero, zero" : : : "memory");
    }

    inline void wait_for_interrupt() {
        // The "memory" clobber stops the compiler from hoisting loads (for
        // example the timer tick counter) out of the wait loop: the interrupt
        // that ends the WFI is visible only through memory written by the trap
        // handler.
        __asm__ volatile("wfi" : : : "memory");
    }
} // namespace astia::arch::riscv64::csr
