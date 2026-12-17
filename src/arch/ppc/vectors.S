/*
 * e500 exception entry stubs and the register frame shared with
 * exception.hpp.
 *
 * Book E enters an exception with SRR0/SRR1 holding the interrupted NIP and
 * MSR, and with MSR[EE] cleared.  Each IVOR points at a 16-byte stub that
 * records the exception number on the stack; the common path saves the
 * volatile register set, calls the C dispatcher, restores it and returns with
 * rfi.
 */

.section .vectors, "ax"

/* Frame layout, in bytes (must match astia::arch::ppc::exception_frame):
 *   0  back chain          4  callee LR save
 *   8  interrupted r1     12  r0       16  exception number
 *   20 CR                 24  LR       28  XER
 *   32 r2 ... 72 r12      76  SRR0     80  SRR1     84 CTR   88 r13   92 pad
 *
 * The first two words are the ABI linkage area: the C dispatcher stores its
 * caller's LR at offset 4, so the frame keeps them free.
 */
.set ASTIA_FRAME_SIZE, 96
.set FRAME_SP,   8
.set FRAME_R0,   12
.set FRAME_EXC,  16
.set FRAME_CR,   20
.set FRAME_LR,   24
.set FRAME_XER,  28
.set FRAME_GPR2, 32
.set FRAME_GPR3, 36
.set FRAME_GPR12, 72
.set FRAME_SRR0, 76
.set FRAME_SRR1, 80
.set FRAME_CTR,  84
.set FRAME_R13,  88

/* Scratch SPRs for the entry path: this port reserves SPRG0..SPRG3.
 * SPRG3 holds the current thread's kernel stack top (the scheduler writes it
 * on every switch), so the user path can find a stack without memory loads. */
.set SPRG0, 272
.set SPRG1, 273
.set SPRG2, 274
.set SPRG3, 275

/* Close the interrupt gate before the interrupted image is restored.
 *
 * The vector frame is pushed onto r1, which is only a kernel stack while
 * MSR[PR] is clear, and it saves SRR0/SRR1, which drive the final rfi.  A
 * blocking syscall (waitpid, join) re-enables MSR[EE] before it returns, so
 * an interrupt can arrive while the return path is restoring that image.
 * The same recursion is behind #537 and #584.  Two failures follow:
 *   - after r1 is restored to the user stack, SRR1[PR] is 0 for the nested
 *     exception, so the vector pushes its frame onto the user stack.  If
 *     that page's TLB entry is gone (an address-space switch flushes TLB0),
 *     the push faults and IVOR13 re-enters with the same r1, never reaching
 *     the C dispatcher that could refill it;
 *   - after SRR0/SRR1 are restored, the nested handler's rfi jumps straight
 *     to the user entry with a kernel r1, skipping the rest of the restore.
 *
 * rfi restores MSR[EE] from SRR1 anyway, so masking here loses nothing.
 * r0 is scratch at both call sites. */
.macro ASTIA_MASK_INTERRUPTS
    mfmsr %r0
    rlwinm %r0, %r0, 0, 17, 15
    mtmsr %r0
    isync
.endm

/* Every vector switches to the thread's kernel stack when the interrupted
 * context was problem state (SRR1[PR]); the interrupted r1 travels in SPRG1
 * and is stored in the frame for the rfi back to user mode.  CR is stashed in
 * SPRG2 because testing PR needs a condition register.  SPRG3 holds the
 * current thread's kernel stack top: the scheduler writes it on every switch,
 * so no memory load and no thread lookup is needed in the trap path.
 *
 * Book E enters the handler with MSR[IS] (and possibly MSR[DS]) cleared, so
 * the handler runs in translation space 0; the boot map covers the kernel
 * there.  MSR[EE] stays clear - handlers never nest. */
.macro ASTIA_VECTOR number
    .p2align 4
    .global ppc_vector_\number
ppc_vector_\number:
    mtspr SPRG0, %r0
    mtspr SPRG1, %r1
    mfcr %r0
    mtspr SPRG2, %r0
    mfsrr1 %r0
    andi. %r0, %r0, 0x4000
    beq 1f
    mfspr %r1, SPRG3
    b 2f
1:  mfspr %r1, SPRG1
2:  stwu %r1, -ASTIA_FRAME_SIZE(%r1)
    mfspr %r0, SPRG1
    stw %r0, FRAME_SP(%r1)
    mfspr %r0, SPRG2
    stw %r0, FRAME_CR(%r1)
    mfspr %r0, SPRG0
    stw %r0, FRAME_R0(%r1)

    /* Handlers run in the kernel's normal translation space: Book E clears
     * MSR[IS] and MSR[DS] on a fault, but the C paths copy directly to and
     * from user virtual addresses (signal frames, syscall buffers), which
     * live in translation space 1.  The vector fetch and the frame push
     * above already happened in space 0.  MSR[EE] stays clear. */
    mfmsr %r0
    ori %r0, %r0, 0x30
    mtmsr %r0
    isync

    li %r0, \number
    stw %r0, FRAME_EXC(%r1)
    mfsrr0 %r0
    stw %r0, FRAME_SRR0(%r1)
    mfsrr1 %r0
    stw %r0, FRAME_SRR1(%r1)
    mfctr %r0
    stw %r0, FRAME_CTR(%r1)
    b ppc_exception_common
.endm

ASTIA_VECTOR 0
ASTIA_VECTOR 1
ASTIA_VECTOR 2
ASTIA_VECTOR 3
ASTIA_VECTOR 4
ASTIA_VECTOR 5
ASTIA_VECTOR 6
ASTIA_VECTOR 7

#if defined(ASTIA_PPC_GENERIC)
/* --------------------------------------------------------------------------
 * IVOR8: system call.  Unlike the fault stubs this one always comes from
 * problem state, so it first switches to the thread's kernel stack (r1 is the
 * user stack on entry), saves the register state the syscall image needs,
 * calls the C glue, restores the image and rfi's back to user mode.
 *
 * The first two words are the ABI linkage area: a callee stores its caller's
 * LR at 4(r1 + frame size), i.e. offset 4 of this frame, so nothing else may
 * live there.
 *
 * Frame layout, in bytes (must match ppc_syscall_frame in generic_support.cpp):
 *   0 back chain  4 callee LR save
 *   8 sp   12 nr   16 srr0  20 srr1  24 cr  28 lr
 *   32..55 r3..r8          56..127 r14..r31          128 CTR  132 r13
 *   136..143 padding
 * SPRG0/SPRG1 are scratch: this port reserves them for the trap path
 * (SPRG2 holds CR in the generic entry below).
 * ------------------------------------------------------------------------ */
.set SYSCALL_SP,     8
.set SYSCALL_NR,     12
.set SYSCALL_SRR0,   16
.set SYSCALL_SRR1,   20
.set SYSCALL_CR,     24
.set SYSCALL_LR,     28
.set SYSCALL_ARGS,   32
.set SYSCALL_CALLEE, 56
.set SYSCALL_CTR,    128
.set SYSCALL_R13,    132
.set SYSCALL_FRAME_SIZE, 144

.p2align 4
.global ppc_vector_8
ppc_vector_8:
    mtspr SPRG0, %r1
    mtspr SPRG1, %r0
    mfspr %r1, SPRG3
    stwu %r1, -SYSCALL_FRAME_SIZE(%r1)

    mfspr %r0, SPRG1
    stw %r0, SYSCALL_NR(%r1)
    mfspr %r0, SPRG0
    stw %r0, SYSCALL_SP(%r1)

    mfsrr0 %r0
    stw %r0, SYSCALL_SRR0(%r1)
    mfsrr1 %r0
    stw %r0, SYSCALL_SRR1(%r1)
    mfcr %r0
    stw %r0, SYSCALL_CR(%r1)
    mflr %r0
    stw %r0, SYSCALL_LR(%r1)

    stw %r3, SYSCALL_ARGS + 0(%r1)
    stw %r4, SYSCALL_ARGS + 4(%r1)
    stw %r5, SYSCALL_ARGS + 8(%r1)
    stw %r6, SYSCALL_ARGS + 12(%r1)
    stw %r7, SYSCALL_ARGS + 16(%r1)
    stw %r8, SYSCALL_ARGS + 20(%r1)

    stw %r14, SYSCALL_CALLEE + 0(%r1)
    stw %r15, SYSCALL_CALLEE + 4(%r1)
    stw %r16, SYSCALL_CALLEE + 8(%r1)
    stw %r17, SYSCALL_CALLEE + 12(%r1)
    stw %r18, SYSCALL_CALLEE + 16(%r1)
    stw %r19, SYSCALL_CALLEE + 20(%r1)
    stw %r20, SYSCALL_CALLEE + 24(%r1)
    stw %r21, SYSCALL_CALLEE + 28(%r1)
    stw %r22, SYSCALL_CALLEE + 32(%r1)
    stw %r23, SYSCALL_CALLEE + 36(%r1)
    stw %r24, SYSCALL_CALLEE + 40(%r1)
    stw %r25, SYSCALL_CALLEE + 44(%r1)
    stw %r26, SYSCALL_CALLEE + 48(%r1)
    stw %r27, SYSCALL_CALLEE + 52(%r1)
    stw %r28, SYSCALL_CALLEE + 56(%r1)
    stw %r29, SYSCALL_CALLEE + 60(%r1)
    stw %r30, SYSCALL_CALLEE + 64(%r1)
    stw %r31, SYSCALL_CALLEE + 68(%r1)

    mfctr %r0
    stw %r0, SYSCALL_CTR(%r1)
    stw %r13, SYSCALL_R13(%r1)

    /* Syscall handlers copy directly to and from user virtual addresses,
     * which live in translation space 1; Book E entered us with MSR[IS|DS]
     * cleared.  The frame is already on the kernel stack. */
    mfmsr %r0
    ori %r0, %r0, 0x30
    mtmsr %r0
    isync

    mr %r3, %r1
    bl ppc_syscall_entry

    /* Returning to user mode: close the gate before the image below is
     * restored (ASTIA_MASK_INTERRUPTS). */
    ASTIA_MASK_INTERRUPTS

    lwz %r3, SYSCALL_ARGS + 0(%r1)
    lwz %r4, SYSCALL_ARGS + 4(%r1)
    lwz %r5, SYSCALL_ARGS + 8(%r1)
    lwz %r6, SYSCALL_ARGS + 12(%r1)
    lwz %r7, SYSCALL_ARGS + 16(%r1)
    lwz %r8, SYSCALL_ARGS + 20(%r1)

    lwz %r14, SYSCALL_CALLEE + 0(%r1)
    lwz %r15, SYSCALL_CALLEE + 4(%r1)
    lwz %r16, SYSCALL_CALLEE + 8(%r1)
    lwz %r17, SYSCALL_CALLEE + 12(%r1)
    lwz %r18, SYSCALL_CALLEE + 16(%r1)
    lwz %r19, SYSCALL_CALLEE + 20(%r1)
    lwz %r20, SYSCALL_CALLEE + 24(%r1)
    lwz %r21, SYSCALL_CALLEE + 28(%r1)
    lwz %r22, SYSCALL_CALLEE + 32(%r1)
    lwz %r23, SYSCALL_CALLEE + 36(%r1)
    lwz %r24, SYSCALL_CALLEE + 40(%r1)
    lwz %r25, SYSCALL_CALLEE + 44(%r1)
    lwz %r26, SYSCALL_CALLEE + 48(%r1)
    lwz %r27, SYSCALL_CALLEE + 52(%r1)
    lwz %r28, SYSCALL_CALLEE + 56(%r1)
    lwz %r29, SYSCALL_CALLEE + 60(%r1)
    lwz %r30, SYSCALL_CALLEE + 64(%r1)
    lwz %r31, SYSCALL_CALLEE + 68(%r1)

    lwz %r0, SYSCALL_CTR(%r1)
    mtctr %r0
    lwz %r13, SYSCALL_R13(%r1)

    lwz %r0, SYSCALL_SRR0(%r1)
    mtsrr0 %r0
    lwz %r0, SYSCALL_SRR1(%r1)
    mtsrr1 %r0
    lwz %r0, SYSCALL_CR(%r1)
    mtcrf 255, %r0
    lwz %r0, SYSCALL_LR(%r1)
    mtlr %r0

    lwz %r1, SYSCALL_SP(%r1)
    rfi
#else
/* The bring-up image has no syscall layer; keep IVOR8 on the fault path. */
ASTIA_VECTOR 8
#endif

ASTIA_VECTOR 9
ASTIA_VECTOR 10
ASTIA_VECTOR 11
ASTIA_VECTOR 12
ASTIA_VECTOR 13
ASTIA_VECTOR 14
ASTIA_VECTOR 15

ppc_exception_common:
    mflr %r0
    stw %r0, FRAME_LR(%r1)
    mfxer %r0
    stw %r0, FRAME_XER(%r1)
    mfctr %r0
    stw %r0, FRAME_CTR(%r1)
    stw %r13, FRAME_R13(%r1)
    stw %r2, FRAME_GPR2(%r1)
    stw %r3, FRAME_GPR3(%r1)
    stw %r4, FRAME_GPR3 + 4(%r1)
    stw %r5, FRAME_GPR3 + 8(%r1)
    stw %r6, FRAME_GPR3 + 12(%r1)
    stw %r7, FRAME_GPR3 + 16(%r1)
    stw %r8, FRAME_GPR3 + 20(%r1)
    stw %r9, FRAME_GPR3 + 24(%r1)
    stw %r10, FRAME_GPR3 + 28(%r1)
    stw %r11, FRAME_GPR3 + 32(%r1)
    stw %r12, FRAME_GPR3 + 36(%r1)

    mr %r3, %r1
    bl ppc_exception_dispatch

#if defined(ASTIA_PPC_GENERIC)
    /* Kill a thread marked by signal delivery, then give a reschedule
     * requested during dispatch (timer tick, wake) its one safe switch
     * point.  Both may switch away; this thread resumes here later. */
    bl ppc_exception_epilogue
#endif

    /* Returning to the interrupted context: close the gate before the image
     * below is restored (ASTIA_MASK_INTERRUPTS). */
    ASTIA_MASK_INTERRUPTS

    lwz %r0, FRAME_CR(%r1)
    mtcrf 255, %r0
    lwz %r0, FRAME_LR(%r1)
    mtlr %r0
    lwz %r0, FRAME_XER(%r1)
    mtxer %r0
    lwz %r0, FRAME_CTR(%r1)
    mtctr %r0
    lwz %r13, FRAME_R13(%r1)
    lwz %r2, FRAME_GPR2(%r1)
    lwz %r3, FRAME_GPR3(%r1)
    lwz %r4, FRAME_GPR3 + 4(%r1)
    lwz %r5, FRAME_GPR3 + 8(%r1)
    lwz %r6, FRAME_GPR3 + 12(%r1)
    lwz %r7, FRAME_GPR3 + 16(%r1)
    lwz %r8, FRAME_GPR3 + 20(%r1)
    lwz %r9, FRAME_GPR3 + 24(%r1)
    lwz %r10, FRAME_GPR3 + 28(%r1)
    lwz %r11, FRAME_GPR3 + 32(%r1)
    lwz %r12, FRAME_GPR3 + 36(%r1)
    lwz %r0, FRAME_SRR0(%r1)
    mtsrr0 %r0
    lwz %r0, FRAME_SRR1(%r1)
    mtsrr1 %r0
    lwz %r0, FRAME_CTR(%r1)
    mtctr %r0
    lwz %r0, FRAME_R0(%r1)
    lwz %r1, FRAME_SP(%r1)
    rfi

.section .rodata.ppc_vectors, "a"
.p2align 2
.global ppc_vector_table
ppc_vector_table:
    .long ppc_vector_0
    .long ppc_vector_1
    .long ppc_vector_2
    .long ppc_vector_3
    .long ppc_vector_4
    .long ppc_vector_5
    .long ppc_vector_6
    .long ppc_vector_7
    .long ppc_vector_8
    .long ppc_vector_9
    .long ppc_vector_10
    .long ppc_vector_11
    .long ppc_vector_12
    .long ppc_vector_13
    .long ppc_vector_14
    .long ppc_vector_15
