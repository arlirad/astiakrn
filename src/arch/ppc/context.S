/*
 * ppc32 cooperative context switch.
 *
 * The C++ side owns the layout (src/arch/ppc/context.hpp):
 *
 *   0x00 r14 .. 0x44 r31   0x48 SP   0x4c r2
 *   0x50 LR               0x54 CR   0x58 MSR
 *   0x5c SRR0             0x60 SRR1 0x64 r13 (thread pointer)
 *
 * Only the callee-saved register set crosses a call; SP is switched
 * explicitly and the MSR travels with the context so interrupt masking
 * survives a switch.  The scheduler masks interrupts before every switch, so
 * a restored MSR never opens the gate behind its back.  r13 is the ppc32
 * thread pointer and belongs to the thread, so it switches with it.
 */
.equ CONTEXT_GPR14, 0x00
.equ CONTEXT_SP,    0x48
.equ CONTEXT_TOC,   0x4c
.equ CONTEXT_LR,    0x50
.equ CONTEXT_CR,    0x54
.equ CONTEXT_MSR,   0x58
.equ CONTEXT_TLS,   0x64

.section .text
.p2align 2
.global context_switch
.type context_switch, @function
context_switch:
    stw %r14, CONTEXT_GPR14 + 0x00(%r3)
    stw %r15, CONTEXT_GPR14 + 0x04(%r3)
    stw %r16, CONTEXT_GPR14 + 0x08(%r3)
    stw %r17, CONTEXT_GPR14 + 0x0c(%r3)
    stw %r18, CONTEXT_GPR14 + 0x10(%r3)
    stw %r19, CONTEXT_GPR14 + 0x14(%r3)
    stw %r20, CONTEXT_GPR14 + 0x18(%r3)
    stw %r21, CONTEXT_GPR14 + 0x1c(%r3)
    stw %r22, CONTEXT_GPR14 + 0x20(%r3)
    stw %r23, CONTEXT_GPR14 + 0x24(%r3)
    stw %r24, CONTEXT_GPR14 + 0x28(%r3)
    stw %r25, CONTEXT_GPR14 + 0x2c(%r3)
    stw %r26, CONTEXT_GPR14 + 0x30(%r3)
    stw %r27, CONTEXT_GPR14 + 0x34(%r3)
    stw %r28, CONTEXT_GPR14 + 0x38(%r3)
    stw %r29, CONTEXT_GPR14 + 0x3c(%r3)
    stw %r30, CONTEXT_GPR14 + 0x40(%r3)
    stw %r31, CONTEXT_GPR14 + 0x44(%r3)
    stw %r1, CONTEXT_SP(%r3)
    stw %r2, CONTEXT_TOC(%r3)
    mflr %r0
    stw %r0, CONTEXT_LR(%r3)
    mfcr %r0
    stw %r0, CONTEXT_CR(%r3)
    mfmsr %r0
    stw %r0, CONTEXT_MSR(%r3)
    stw %r13, CONTEXT_TLS(%r3)

    lwz %r14, CONTEXT_GPR14 + 0x00(%r4)
    lwz %r15, CONTEXT_GPR14 + 0x04(%r4)
    lwz %r16, CONTEXT_GPR14 + 0x08(%r4)
    lwz %r17, CONTEXT_GPR14 + 0x0c(%r4)
    lwz %r18, CONTEXT_GPR14 + 0x10(%r4)
    lwz %r19, CONTEXT_GPR14 + 0x14(%r4)
    lwz %r20, CONTEXT_GPR14 + 0x18(%r4)
    lwz %r21, CONTEXT_GPR14 + 0x1c(%r4)
    lwz %r22, CONTEXT_GPR14 + 0x20(%r4)
    lwz %r23, CONTEXT_GPR14 + 0x24(%r4)
    lwz %r24, CONTEXT_GPR14 + 0x28(%r4)
    lwz %r25, CONTEXT_GPR14 + 0x2c(%r4)
    lwz %r26, CONTEXT_GPR14 + 0x30(%r4)
    lwz %r27, CONTEXT_GPR14 + 0x34(%r4)
    lwz %r28, CONTEXT_GPR14 + 0x38(%r4)
    lwz %r29, CONTEXT_GPR14 + 0x3c(%r4)
    lwz %r30, CONTEXT_GPR14 + 0x40(%r4)
    lwz %r31, CONTEXT_GPR14 + 0x44(%r4)
    lwz %r1, CONTEXT_SP(%r4)
    lwz %r2, CONTEXT_TOC(%r4)
    lwz %r0, CONTEXT_LR(%r4)
    mtlr %r0
    lwz %r0, CONTEXT_CR(%r4)
    mtcrf 255, %r0
    lwz %r13, CONTEXT_TLS(%r4)
    /* A thread switch suspends the outgoing thread's exception chain; the
     * nesting record is per-CPU, so retire it here - before mtmsr, because
     * an interrupt after the MSR restore must never see a stale nesting.
     * The resumed thread's own record was retired when it switched out. */
    lis %r5, ppc_trap_record@ha
    li %r0, 0
    stw %r0, ppc_trap_record@l(%r5)
    lwz %r0, CONTEXT_MSR(%r4)
    mtmsr %r0
    isync
    blr
.size context_switch, . - context_switch

/*
 * First entry of a fresh kernel context.  context_prepare_kernel_entry stores
 * the entry point in r14 and the argument in r15; the C++ start hook calls
 * entry(argument).  Returning from an entry point retires the context.
 */
.p2align 2
.global astia_ppc_context_bootstrap
.type astia_ppc_context_bootstrap, @function
astia_ppc_context_bootstrap:
    mr %r3, %r14
    mr %r4, %r15
    bl astia_ppc_context_start
    b astia_ppc_context_returned
.size astia_ppc_context_bootstrap, . - astia_ppc_context_bootstrap

/*
 * First entry of a fresh user context.  context_prepare_user_start packs:
 *   r14 = user entry      r15 = user stack top
 *   r16 = argument0       r17 = argument1
 *   r18 = user MSR image
 * The scheduler has already restored r13 (thread pointer), r2 (the
 * compiler's ppc32 TLS base, derived from r13) and is running on this
 * thread's kernel stack, masked.  rfi loads SRR0/SRR1 and drops to problem
 * state (MSR[PR]=1).
 */
.p2align 2
.global astia_ppc_user_bootstrap
.type astia_ppc_user_bootstrap, @function
astia_ppc_user_bootstrap:
    mr %r3, %r16
    mr %r4, %r17
    li %r0, 0
    mtlr %r0
    mtcrf 255, %r0
    cmpwi %r19, 0
    beq 1f
    /*
     * A thread entry is a called function, so the 8-byte linkage area above
     * its first frame must be writable and terminated.  context_prepare_user_start
     * validated [top-16, top) as mapped, entered at top-16 and set r19; zero
     * the back chain and LR slot through translation space 1 (the thread's
     * address space is already active).  r1 stays the kernel stack until the
     * stores are done: a fault here is handled on a valid stack, whereas
     * pushing a vector frame onto the user stack would fault forever.
     */
    mfmsr %r19
    ori %r19, %r19, 0x10
    mtmsr %r19
    isync
    stw %r0, 0(%r15)
    stw %r0, 4(%r15)
1:
    mr %r1, %r15
    /*
     * Set the rfi state last: a fault above returns through the exception
     * handler, whose rfi does not consume SRR0/SRR1 - writing them here,
     * after every operation that can fault, keeps its stale values from
     * hijacking our return.
     */
    mtsrr0 %r14
    mtsrr1 %r18
    rfi
.size astia_ppc_user_bootstrap, . - astia_ppc_user_bootstrap

/*
 * Forked user context entry.  context_prepare_fork stages the rfi state and
 * the caller-saved argument registers on the child's kernel stack at r1:
 *
 *   0 srr0   4 srr1   8 user sp   12 user lr
 *   16 r4    20 r5    24 r6       28 r7       32 r8
 *
 * The rest already travelled in the context: context_switch restored
 * r14..r31 (the parent's callee-saved image), r2 (the compiler's TLS base,
 * derived from r13), r13 (thread pointer), CR and the kernel MSR before
 * branching here.  The parent's syscall return path
 * puts r4..r8 back from the same image, so the child matches it.  r3 is the
 * child's fork() return value, 0.
 */
.equ FORK_SRR0, 0
.equ FORK_SRR1, 4
.equ FORK_SP,   8
.equ FORK_LR,   12
.equ FORK_R4,   16
.equ FORK_R5,   20
.equ FORK_R6,   24
.equ FORK_R7,   28
.equ FORK_R8,   32

.p2align 2
.global astia_ppc_user_fork_bootstrap
.type astia_ppc_user_fork_bootstrap, @function
astia_ppc_user_fork_bootstrap:
    lwz %r0, FORK_SRR0(%r1)
    mtsrr0 %r0
    lwz %r0, FORK_SRR1(%r1)
    mtsrr1 %r0
    lwz %r4, FORK_R4(%r1)
    lwz %r5, FORK_R5(%r1)
    lwz %r6, FORK_R6(%r1)
    lwz %r7, FORK_R7(%r1)
    lwz %r8, FORK_R8(%r1)
    lwz %r0, FORK_LR(%r1)
    mtlr %r0
    lwz %r1, FORK_SP(%r1)
    li %r3, 0
    rfi
.size astia_ppc_user_fork_bootstrap, . - astia_ppc_user_fork_bootstrap
