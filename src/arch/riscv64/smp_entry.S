/*
 * Secondary-hart entry for the RISC-V virt port.
 *
 * The SBI HSM hart_start call enters here in S-mode with a0 = hart id and
 * a1 = the opaque value, which smp::start_harts() sets to this hart's stack
 * top.  The hart has no address space of its own yet: install the boot
 * hart's kernel satp (identity mapped, so this code and its stack stay
 * reachable), set the trap vector and join the C side.
 */

.section .text
.balign 4
.global astia_secondary_entry
.type astia_secondary_entry, @function
astia_secondary_entry:
    /* Per-CPU identity before anything can trap: hart id is the index. */
    mv tp, a0
    mv sp, a1

    la t0, astia_secondary_satp
    ld t0, 0(t0)
    csrw satp, t0
    sfence.vma zero, zero

    la t0, __trap_vector
    csrw stvec, t0

    call astia_riscv64_secondary_main
1:
    wfi
    j 1b
.size astia_secondary_entry, . - astia_secondary_entry
