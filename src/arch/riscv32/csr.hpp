#pragma once

#include <astia/common.hpp>

// Supervisor CSR accessors for the RISC-V 32-bit bring-up stage.  Supervisor
// CSRs are XLEN wide, so on RV32 every value here is a 32-bit word.
namespace astia::arch::riscv32::csr {
    inline u32 read_sstatus() {
        u32 value = 0;

        __asm__ volatile("csrr %0, sstatus" : "=r"(value));

        return value;
    }

    inline u32 read_sie() {
        u32 value = 0;

        __asm__ volatile("csrr %0, sie" : "=r"(value));

        return value;
    }

    inline void set_sie(u32 mask) {
        __asm__ volatile("csrs sie, %0" : : "r"(mask) : "memory");
    }

    inline void clear_sie(u32 mask) {
        __asm__ volatile("csrc sie, %0" : : "r"(mask) : "memory");
    }

    inline void enable_interrupts() {
        __asm__ volatile("csrs sstatus, %0" : : "r"(u32{1} << 1) : "memory");
    }

    inline void disable_interrupts() {
        __asm__ volatile("csrc sstatus, %0" : : "r"(u32{1} << 1) : "memory");
    }

    inline void write_stvec(u32 value) {
        __asm__ volatile("csrw stvec, %0" : : "r"(value) : "memory");
    }

    inline u32 read_stvec() {
        u32 value = 0;

        __asm__ volatile("csrr %0, stvec" : "=r"(value));

        return value;
    }

    inline u32 read_satp() {
        u32 value = 0;

        __asm__ volatile("csrr %0, satp" : "=r"(value));

        return value;
    }

    inline u32 read_sepc() {
        u32 value = 0;

        __asm__ volatile("csrr %0, sepc" : "=r"(value));

        return value;
    }

    inline u32 read_scause() {
        u32 value = 0;

        __asm__ volatile("csrr %0, scause" : "=r"(value));

        return value;
    }

    inline u32 read_stval() {
        u32 value = 0;

        __asm__ volatile("csrr %0, stval" : "=r"(value));

        return value;
    }

    inline void write_sstatus(u32 value) {
        __asm__ volatile("csrw sstatus, %0" : : "r"(value) : "memory");
    }

    inline void write_sepc(u32 value) {
        __asm__ volatile("csrw sepc, %0" : : "r"(value) : "memory");
    }

    inline void write_satp(u32 value) {
        __asm__ volatile("csrw satp, %0" : : "r"(value) : "memory");
    }

    inline void fence_vma() {
        __asm__ volatile("sfence.vma zero, zero" : : : "memory");
    }

    inline void wait_for_interrupt() {
        // The memory clobber keeps the compiler from hoisting loads of state
        // the interrupt handler updates across the wait.
        __asm__ volatile("wfi" : : : "memory");
    }
} // namespace astia::arch::riscv32::csr
