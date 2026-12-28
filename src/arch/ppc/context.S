/*
 * ppc32 cooperative context switch.
 *
 * The C++ side owns the layout (src/arch/ppc/context.hpp):
 *
 *   0x00 r14 .. 0x44 r31   0x48 SP   0x4c r2
 *   0x50 LR               0x54 CR   0x58 MSR
 *   0x5c SRR0             0x60 SRR1 0x64 r13 (thread pointer)
 *   0x68 f0 .. 0x160 f31  0x168 FPSCR
 *
 * Only the callee-saved register set crosses a call; SP is switched
 * explicitly and the MSR travels with the context so interrupt masking
 * survives a switch.  The scheduler masks interrupts before every switch, so
 * a restored MSR never opens the gate behind its back.  r13 is the ppc32
 * thread pointer and belongs to the thread, so it switches with it.
 *
 * The FPR file is moved only when MSR[FP] is set in the saved image.  QEMU's
 * ppce500 e500v2 CPU model does not implement the classic FPR facility
 * (PPC_FLOAT omitted): any executed stfd/lfd/mffs/mtfsf faults with HV_EMU,
 * even in supervisor mode and with MSR[FP] set.  This port keeps MSR[FP] out
 * of the user allowlist (msr.hpp), so the guards below are never true on
 * e500v2 and both moves are inert there.  They are written for FPR-capable
 * e500 cores (e500mc, real hardware); the FP-enabled path cannot be
 * exercised on QEMU's e500v2.
 */
.equ CONTEXT_GPR14, 0x00
.equ CONTEXT_SP,    0x48
.equ CONTEXT_TOC,   0x4c
.equ CONTEXT_LR,    0x50
.equ CONTEXT_CR,    0x54
.equ CONTEXT_MSR,   0x58
.equ CONTEXT_TLS,   0x64
.equ CONTEXT_FPR,   0x68
.equ CONTEXT_FPSCR, 0x168

/* MSR[FP].  msr.hpp owns the C++ value; context.hpp pins the two together. */
.equ MSR_FP, 0x2000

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

    /* FPR file of the outgoing context: live only when its saved MSR had
     * MSR[FP] set.  CR is already saved, so andi. may clobber CR0. */
    andi. %r0, %r0, MSR_FP
    beq 1f
    stfd %f0, CONTEXT_FPR + 0x00(%r3)
    stfd %f1, CONTEXT_FPR + 0x08(%r3)
    stfd %f2, CONTEXT_FPR + 0x10(%r3)
    stfd %f3, CONTEXT_FPR + 0x18(%r3)
    stfd %f4, CONTEXT_FPR + 0x20(%r3)
    stfd %f5, CONTEXT_FPR + 0x28(%r3)
    stfd %f6, CONTEXT_FPR + 0x30(%r3)
    stfd %f7, CONTEXT_FPR + 0x38(%r3)
    stfd %f8, CONTEXT_FPR + 0x40(%r3)
    stfd %f9, CONTEXT_FPR + 0x48(%r3)
    stfd %f10, CONTEXT_FPR + 0x50(%r3)
    stfd %f11, CONTEXT_FPR + 0x58(%r3)
    stfd %f12, CONTEXT_FPR + 0x60(%r3)
    stfd %f13, CONTEXT_FPR + 0x68(%r3)
    stfd %f14, CONTEXT_FPR + 0x70(%r3)
    stfd %f15, CONTEXT_FPR + 0x78(%r3)
    stfd %f16, CONTEXT_FPR + 0x80(%r3)
    stfd %f17, CONTEXT_FPR + 0x88(%r3)
    stfd %f18, CONTEXT_FPR + 0x90(%r3)
    stfd %f19, CONTEXT_FPR + 0x98(%r3)
    stfd %f20, CONTEXT_FPR + 0xa0(%r3)
    stfd %f21, CONTEXT_FPR + 0xa8(%r3)
    stfd %f22, CONTEXT_FPR + 0xb0(%r3)
    stfd %f23, CONTEXT_FPR + 0xb8(%r3)
    stfd %f24, CONTEXT_FPR + 0xc0(%r3)
    stfd %f25, CONTEXT_FPR + 0xc8(%r3)
    stfd %f26, CONTEXT_FPR + 0xd0(%r3)
    stfd %f27, CONTEXT_FPR + 0xd8(%r3)
    stfd %f28, CONTEXT_FPR + 0xe0(%r3)
    stfd %f29, CONTEXT_FPR + 0xe8(%r3)
    stfd %f30, CONTEXT_FPR + 0xf0(%r3)
    stfd %f31, CONTEXT_FPR + 0xf8(%r3)
    /* f0 is already stored; reuse it to carry FPSCR. */
    mffs %f0
    stfd %f0, CONTEXT_FPSCR(%r3)
1:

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

    /* FPR file of the incoming context: restore only when its saved MSR had
     * MSR[FP] set.  lfd needs MSR[FP] in the *live* MSR even when the target
     * image has it, so enable it around the loads and put the live MSR back;
     * the final mtmsr below installs the incoming image.  andi. clobbers
     * CR0, which mtcrf restores right after. */
    lwz %r5, CONTEXT_MSR(%r4)
    andi. %r5, %r5, MSR_FP
    beq 2f
    mfmsr %r6
    ori %r7, %r6, MSR_FP
    mtmsr %r7
    isync
    lfd %f0, CONTEXT_FPSCR(%r4)
    mtfsf 255, %f0
    lfd %f0, CONTEXT_FPR + 0x00(%r4)
    lfd %f1, CONTEXT_FPR + 0x08(%r4)
    lfd %f2, CONTEXT_FPR + 0x10(%r4)
    lfd %f3, CONTEXT_FPR + 0x18(%r4)
    lfd %f4, CONTEXT_FPR + 0x20(%r4)
    lfd %f5, CONTEXT_FPR + 0x28(%r4)
    lfd %f6, CONTEXT_FPR + 0x30(%r4)
    lfd %f7, CONTEXT_FPR + 0x38(%r4)
    lfd %f8, CONTEXT_FPR + 0x40(%r4)
    lfd %f9, CONTEXT_FPR + 0x48(%r4)
    lfd %f10, CONTEXT_FPR + 0x50(%r4)
    lfd %f11, CONTEXT_FPR + 0x58(%r4)
    lfd %f12, CONTEXT_FPR + 0x60(%r4)
    lfd %f13, CONTEXT_FPR + 0x68(%r4)
    lfd %f14, CONTEXT_FPR + 0x70(%r4)
    lfd %f15, CONTEXT_FPR + 0x78(%r4)
    lfd %f16, CONTEXT_FPR + 0x80(%r4)
    lfd %f17, CONTEXT_FPR + 0x88(%r4)
    lfd %f18, CONTEXT_FPR + 0x90(%r4)
    lfd %f19, CONTEXT_FPR + 0x98(%r4)
    lfd %f20, CONTEXT_FPR + 0xa0(%r4)
    lfd %f21, CONTEXT_FPR + 0xa8(%r4)
    lfd %f22, CONTEXT_FPR + 0xb0(%r4)
    lfd %f23, CONTEXT_FPR + 0xb8(%r4)
    lfd %f24, CONTEXT_FPR + 0xc0(%r4)
    lfd %f25, CONTEXT_FPR + 0xc8(%r4)
    lfd %f26, CONTEXT_FPR + 0xd0(%r4)
    lfd %f27, CONTEXT_FPR + 0xd8(%r4)
    lfd %f28, CONTEXT_FPR + 0xe0(%r4)
    lfd %f29, CONTEXT_FPR + 0xe8(%r4)
    lfd %f30, CONTEXT_FPR + 0xf0(%r4)
    lfd %f31, CONTEXT_FPR + 0xf8(%r4)
    mtmsr %r6
    isync
2:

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
 * void astia_ppc_context_snapshot_fp(context* value, u32 guard_msr)
 *
 * Fork helper: when MSR[FP] is set in guard_msr (the parent's saved user
 * image), copy the live FPR file into `value`.  The FPRs still hold the user
 * file because the kernel never uses FP itself.  The guard keeps e500v2 from
 * ever executing an FP move; MSR[FP] is enabled only around the stores and
 * the caller's MSR is restored afterwards.  r5/r6 are caller-saved scratch.
 */
.p2align 2
.global astia_ppc_context_snapshot_fp
.type astia_ppc_context_snapshot_fp, @function
astia_ppc_context_snapshot_fp:
    andi. %r4, %r4, MSR_FP
    beq 1f
    mfmsr %r5
    ori %r6, %r5, MSR_FP
    mtmsr %r6
    isync
    stfd %f0, CONTEXT_FPR + 0x00(%r3)
    stfd %f1, CONTEXT_FPR + 0x08(%r3)
    stfd %f2, CONTEXT_FPR + 0x10(%r3)
    stfd %f3, CONTEXT_FPR + 0x18(%r3)
    stfd %f4, CONTEXT_FPR + 0x20(%r3)
    stfd %f5, CONTEXT_FPR + 0x28(%r3)
    stfd %f6, CONTEXT_FPR + 0x30(%r3)
    stfd %f7, CONTEXT_FPR + 0x38(%r3)
    stfd %f8, CONTEXT_FPR + 0x40(%r3)
    stfd %f9, CONTEXT_FPR + 0x48(%r3)
    stfd %f10, CONTEXT_FPR + 0x50(%r3)
    stfd %f11, CONTEXT_FPR + 0x58(%r3)
    stfd %f12, CONTEXT_FPR + 0x60(%r3)
    stfd %f13, CONTEXT_FPR + 0x68(%r3)
    stfd %f14, CONTEXT_FPR + 0x70(%r3)
    stfd %f15, CONTEXT_FPR + 0x78(%r3)
    stfd %f16, CONTEXT_FPR + 0x80(%r3)
    stfd %f17, CONTEXT_FPR + 0x88(%r3)
    stfd %f18, CONTEXT_FPR + 0x90(%r3)
    stfd %f19, CONTEXT_FPR + 0x98(%r3)
    stfd %f20, CONTEXT_FPR + 0xa0(%r3)
    stfd %f21, CONTEXT_FPR + 0xa8(%r3)
    stfd %f22, CONTEXT_FPR + 0xb0(%r3)
    stfd %f23, CONTEXT_FPR + 0xb8(%r3)
    stfd %f24, CONTEXT_FPR + 0xc0(%r3)
    stfd %f25, CONTEXT_FPR + 0xc8(%r3)
    stfd %f26, CONTEXT_FPR + 0xd0(%r3)
    stfd %f27, CONTEXT_FPR + 0xd8(%r3)
    stfd %f28, CONTEXT_FPR + 0xe0(%r3)
    stfd %f29, CONTEXT_FPR + 0xe8(%r3)
    stfd %f30, CONTEXT_FPR + 0xf0(%r3)
    stfd %f31, CONTEXT_FPR + 0xf8(%r3)
    mffs %f0
    stfd %f0, CONTEXT_FPSCR(%r3)
    mtmsr %r5
    isync
1:
    blr
.size astia_ppc_context_snapshot_fp, . - astia_ppc_context_snapshot_fp

/*
 * Signal-frame FP tail (astia_ppc_signal_fp, signal_context.h):
 *   0x00 f0 .. 0xf8 f31   0x100 FPSCR   0x104 version
 *
 * void astia_ppc_capture_signal_fp(astia_ppc_signal_fp* fp, u32 srr1)
 *
 * srr1 is the interrupted (user) MSR saved in the image: MSR[FP] there means
 * the FPR file belongs to the interrupted thread.  No FP instruction runs
 * unless the guard is true, and e500v2 never gets past it because the port
 * keeps MSR[FP] out of the user allowlist.
 */
.p2align 2
.global astia_ppc_capture_signal_fp
.type astia_ppc_capture_signal_fp, @function
astia_ppc_capture_signal_fp:
    andi. %r4, %r4, MSR_FP
    beq 1f
    mfmsr %r5
    ori %r6, %r5, MSR_FP
    mtmsr %r6
    isync
    stfd %f0, 0x00(%r3)
    stfd %f1, 0x08(%r3)
    stfd %f2, 0x10(%r3)
    stfd %f3, 0x18(%r3)
    stfd %f4, 0x20(%r3)
    stfd %f5, 0x28(%r3)
    stfd %f6, 0x30(%r3)
    stfd %f7, 0x38(%r3)
    stfd %f8, 0x40(%r3)
    stfd %f9, 0x48(%r3)
    stfd %f10, 0x50(%r3)
    stfd %f11, 0x58(%r3)
    stfd %f12, 0x60(%r3)
    stfd %f13, 0x68(%r3)
    stfd %f14, 0x70(%r3)
    stfd %f15, 0x78(%r3)
    stfd %f16, 0x80(%r3)
    stfd %f17, 0x88(%r3)
    stfd %f18, 0x90(%r3)
    stfd %f19, 0x98(%r3)
    stfd %f20, 0xa0(%r3)
    stfd %f21, 0xa8(%r3)
    stfd %f22, 0xb0(%r3)
    stfd %f23, 0xb8(%r3)
    stfd %f24, 0xc0(%r3)
    stfd %f25, 0xc8(%r3)
    stfd %f26, 0xd0(%r3)
    stfd %f27, 0xd8(%r3)
    stfd %f28, 0xe0(%r3)
    stfd %f29, 0xe8(%r3)
    stfd %f30, 0xf0(%r3)
    stfd %f31, 0xf8(%r3)
    mffs %f0
    stfd %f0, 0x100(%r3) /* FPSCR in the low (0x104) half, big-endian */
    li %r0, 1
    stw %r0, 0x100(%r3) /* ASTIA_PPC_SIGNAL_FP_VERSION, high half */
    mtmsr %r5
    isync
1:
    blr
.size astia_ppc_capture_signal_fp, . - astia_ppc_capture_signal_fp

/*
 * void astia_ppc_restore_signal_fp(const astia_ppc_signal_fp* fp, u32 srr1)
 *
 * Install the FP tail on sigreturn.  Double-guarded: the tail must carry the
 * current version (v2 wrote it at capture) and the return image must have
 * MSR[FP] set.  An unknown version leaves the live file alone, and no FP
 * instruction runs without both conditions - the validation in
 * generic_support.cpp rejects such an image before this is called.
 */
.p2align 2
.global astia_ppc_restore_signal_fp
.type astia_ppc_restore_signal_fp, @function
astia_ppc_restore_signal_fp:
    lwz %r0, 0x100(%r3)
    cmpwi %r0, 1
    bne 1f
    andi. %r4, %r4, MSR_FP
    beq 1f
    mfmsr %r5
    ori %r6, %r5, MSR_FP
    mtmsr %r6
    isync
    lfd %f0, 0x100(%r3)
    mtfsf 255, %f0
    lfd %f0, 0x00(%r3)
    lfd %f1, 0x08(%r3)
    lfd %f2, 0x10(%r3)
    lfd %f3, 0x18(%r3)
    lfd %f4, 0x20(%r3)
    lfd %f5, 0x28(%r3)
    lfd %f6, 0x30(%r3)
    lfd %f7, 0x38(%r3)
    lfd %f8, 0x40(%r3)
    lfd %f9, 0x48(%r3)
    lfd %f10, 0x50(%r3)
    lfd %f11, 0x58(%r3)
    lfd %f12, 0x60(%r3)
    lfd %f13, 0x68(%r3)
    lfd %f14, 0x70(%r3)
    lfd %f15, 0x78(%r3)
    lfd %f16, 0x80(%r3)
    lfd %f17, 0x88(%r3)
    lfd %f18, 0x90(%r3)
    lfd %f19, 0x98(%r3)
    lfd %f20, 0xa0(%r3)
    lfd %f21, 0xa8(%r3)
    lfd %f22, 0xb0(%r3)
    lfd %f23, 0xb8(%r3)
    lfd %f24, 0xc0(%r3)
    lfd %f25, 0xc8(%r3)
    lfd %f26, 0xd0(%r3)
    lfd %f27, 0xd8(%r3)
    lfd %f28, 0xe0(%r3)
    lfd %f29, 0xe8(%r3)
    lfd %f30, 0xf0(%r3)
    lfd %f31, 0xf8(%r3)
    mtmsr %r5
    isync
1:
    blr
.size astia_ppc_restore_signal_fp, . - astia_ppc_restore_signal_fp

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
 * state (MSR[PR]=1). This bootstrap does not call C: unlike the kernel
 * context bootstrap, it enters at the user stack top and does not reserve a
 * kernel ABI linkage area there. If it needs a C helper, prepare a linkage
 * area and enter below it before making that call.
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
 *   36 context pointer (FPR image)          40..47 pad
 *
 * The rest already travelled in the context: context_switch restored
 * r14..r31 (the parent's callee-saved image), r2 (the compiler's TLS base,
 * derived from r13), r13 (thread pointer), CR and the kernel MSR before
 * branching here.  The parent's syscall return path
 * puts r4..r8 back from the same image, so the child matches it.  r3 is the
 * child's fork() return value, 0.
 *
 * The FPR file is installed only when the resumed user image (srr1) carries
 * MSR[FP]; context_prepare_fork captured it into the context under the same
 * guard.  e500v2 never sets it (MSR[FP] is outside the user allowlist), so no
 * FP instruction executes there.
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
.equ FORK_CONTEXT, 36

.p2align 2
.global astia_ppc_user_fork_bootstrap
.type astia_ppc_user_fork_bootstrap, @function
astia_ppc_user_fork_bootstrap:
    lwz %r0, FORK_SRR0(%r1)
    mtsrr0 %r0
    /* Restore the child's FPR file before entering user mode, guarded by
     * MSR[FP] in the saved user image.  lfd needs MSR[FP] live, so enable it
     * around the loads and put the kernel MSR back; rfi installs srr1. */
    lwz %r0, FORK_SRR1(%r1)
    andi. %r0, %r0, MSR_FP
    beq 9f
    lwz %r5, FORK_CONTEXT(%r1)
    mfmsr %r6
    ori %r7, %r6, MSR_FP
    mtmsr %r7
    isync
    lfd %f0, CONTEXT_FPSCR(%r5)
    mtfsf 255, %f0
    lfd %f0, CONTEXT_FPR + 0x00(%r5)
    lfd %f1, CONTEXT_FPR + 0x08(%r5)
    lfd %f2, CONTEXT_FPR + 0x10(%r5)
    lfd %f3, CONTEXT_FPR + 0x18(%r5)
    lfd %f4, CONTEXT_FPR + 0x20(%r5)
    lfd %f5, CONTEXT_FPR + 0x28(%r5)
    lfd %f6, CONTEXT_FPR + 0x30(%r5)
    lfd %f7, CONTEXT_FPR + 0x38(%r5)
    lfd %f8, CONTEXT_FPR + 0x40(%r5)
    lfd %f9, CONTEXT_FPR + 0x48(%r5)
    lfd %f10, CONTEXT_FPR + 0x50(%r5)
    lfd %f11, CONTEXT_FPR + 0x58(%r5)
    lfd %f12, CONTEXT_FPR + 0x60(%r5)
    lfd %f13, CONTEXT_FPR + 0x68(%r5)
    lfd %f14, CONTEXT_FPR + 0x70(%r5)
    lfd %f15, CONTEXT_FPR + 0x78(%r5)
    lfd %f16, CONTEXT_FPR + 0x80(%r5)
    lfd %f17, CONTEXT_FPR + 0x88(%r5)
    lfd %f18, CONTEXT_FPR + 0x90(%r5)
    lfd %f19, CONTEXT_FPR + 0x98(%r5)
    lfd %f20, CONTEXT_FPR + 0xa0(%r5)
    lfd %f21, CONTEXT_FPR + 0xa8(%r5)
    lfd %f22, CONTEXT_FPR + 0xb0(%r5)
    lfd %f23, CONTEXT_FPR + 0xb8(%r5)
    lfd %f24, CONTEXT_FPR + 0xc0(%r5)
    lfd %f25, CONTEXT_FPR + 0xc8(%r5)
    lfd %f26, CONTEXT_FPR + 0xd0(%r5)
    lfd %f27, CONTEXT_FPR + 0xd8(%r5)
    lfd %f28, CONTEXT_FPR + 0xe0(%r5)
    lfd %f29, CONTEXT_FPR + 0xe8(%r5)
    lfd %f30, CONTEXT_FPR + 0xf0(%r5)
    lfd %f31, CONTEXT_FPR + 0xf8(%r5)
    mtmsr %r6
    isync
9:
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
