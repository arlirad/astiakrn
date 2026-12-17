/*
 * Secondary-hart entry for the RISC-V virt port.
 *
 * The SBI HSM hart_start call enters here in S-mode with a0 = hart id and
 * a1 = the opaque value, which smp::start_harts() sets to this hart's stack
 * top.  The hart has no address space of its own yet: map the hart id to its
 * logical CPU index (filled by smp::configure), install the boot hart's
 * kernel satp (identity mapped, so this code and its stack stay reachable),
 * set the trap vector and join the C side.
 */

.section .text
.balign 4
.global astia_secondary_entry
.type astia_secondary_entry, @function
astia_secondary_entry:
    /* Per-CPU identity before anything can trap.  Bounds: smp::max_harts. */
    li t0, 8
    bgeu a0, t0, 2f
    la t0, astia_hart_index_map
    slli t1, a0, 2
    add t0, t0, t1
    lw tp, 0(t0)
    j 3f
2:
    li tp, 0
3:
    mv sp, a1

    la t0, astia_secondary_satp
    ld t0, 0(t0)
    csrw satp, t0
    sfence.vma zero, zero

    la t0, __trap_vector
    csrw stvec, t0
    csrw sscratch, zero

    call astia_riscv64_secondary_main
1:
    wfi
    j 1b
.size astia_secondary_entry, . - astia_secondary_entry
