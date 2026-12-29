/*
 * e500 exception entry stubs and the register frame shared with
 * exception.hpp.
 *
 * Book E enters an exception with the interrupted NIP and MSR in a
 * save/restore pair that depends on the interrupt class (e500 manual,
 * "Interrupt Types" and the per-interrupt register tables):
 *
 *   SRR0/SRR1      noncritical interrupts, returned with rfi
 *   CSRR0/CSRR1    critical interrupts, returned with rfci: critical input
 *                  (IVOR0), watchdog timer (IVOR12) and, on the e500, debug
 *                  (IVOR15)
 *   MCSRR0/MCSRR1  machine check (IVOR1); returned with rfmci when the CPU
 *                  implements it (e500v2 hardware does), otherwise its image
 *                  is copied back into SRR0/SRR1 and returned with rfi
 *                  (QEMU's e500v2 has no rfmci).  detect_rfmci() probes the
 *                  instruction at boot - see rfmci_probe.S.
 *
 * DSRR0/DSRR1 with rfdi are the enhanced-debug pair of e500mc and later;
 * the e500v2 this port targets does not implement them.
 *
 * Masking follows the same classes (e500 manual, "Interrupt Processing"
 * step 4 and "Interrupt Ordering and Masking"): every interrupt clears
 * MSR[EE]; a critical-class interrupt (critical input, watchdog, debug and
 * machine check) also clears MSR[CE] and MSR[DE], while a noncritical one
 * leaves CE and DE unchanged.  The stubs therefore mask all three classes
 * on entry and again before the return image is restored - see
 * ASTIA_MASK_INTERRUPTS - and the return instruction puts back whatever
 * the interrupted image had.
 *
 * Each IVOR points at a 16-byte stub that records the exception number on
 * the stack; the common path saves the volatile register set, calls the C
 * dispatcher, restores it and returns through the pair that saved it.
 */

.section .vectors, "ax"

/* Frame layout, in bytes (must match astia::arch::ppc::exception_frame):
 *   0  back chain          4  callee LR save
 *   8  interrupted r1     12  r0       16  exception number
 *   20 CR                 24  LR       28  XER
 *   32 r2 ... 72 r12      76  return address (from the vector's pair)
 *   80 return MSR          84 CTR      88 r13
 *   92 return kind (0 SRR/rfi, 1 CSRR/rfci, 2 MCSRR/rfmci or, without
 *      rfmci, the MCSRR image restored via SRR/rfi)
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
.set FRAME_RET,  92

/* Save/restore register pairs, by SPR number. */
.set SRR0,   26
.set SRR1,   27
.set CSRR0,  58
.set CSRR1,  59
.set MCSRR0, 570
.set MCSRR1, 571

/* FRAME_RET values: which pair holds the return image, so the restore path
 * knows whether to return with rfci, rfi or rfmci (SRR, or the MCSRR image
 * copied into SRR when rfmci is unavailable). */
.set RETURN_SRR,   0
.set RETURN_CSRR,  1
.set RETURN_MCSRR, 2

/* Scratch SPRs for the entry path: this port reserves SPRG0..SPRG3.
 * SPRG3 holds the current thread's kernel stack top (the scheduler writes it
 * on every switch), so the user path can find a stack without memory loads. */
.set SPRG0, 272
.set SPRG1, 273
.set SPRG2, 274
.set SPRG3, 275

/* Nesting record (ppc_trap_record in exception.cpp), one per CPU:
 *   0 active    nonzero while a guarded exception is in flight
 *   4 exception IVOR index of that exception
 *   8 srr0      12 srr1  its interrupted NIP/MSR
 * A guarded vector checks it before pushing anything, so a fault taken
 * inside a handler is reported instead of re-entering until the stack is
 * gone.  The record holds the outer context because the hardware SRRs are
 * already overwritten by the time the second exception runs. */
.set TRAP_ACTIVE,    0
.set TRAP_EXCEPTION, 4
.set TRAP_SRR0,      8
.set TRAP_SRR1,      12

/* Close the interrupt gate before the interrupted image is restored.
 *
 * The vector frame is pushed onto r1, which is only a kernel stack while
 * MSR[PR] is clear, and it saves the interrupt class's return pair, which
 * drives the final rfi/rfci.  A blocking syscall (waitpid, join)
 * re-enables MSR[EE] before it returns, so an interrupt can arrive while
 * the return path is restoring that image.  The same recursion is behind
 * #537 and #584.  Two failures follow:
 *   - after r1 is restored to the user stack, MSR[PR] is 0 for the nested
 *     exception, so the vector pushes its frame onto the user stack.  If
 *     that page's TLB entry is gone (an address-space switch flushes TLB0),
 *     the push faults and IVOR13 re-enters with the same r1, never reaching
 *     the C dispatcher that could refill it;
 *   - after the return pair is restored, the nested handler's return jumps
 *     straight to the user entry with a kernel r1, skipping the rest of the
 *     restore.
 *
 * All three software-maskable classes are closed here, not just EE:
 * MSR[EE] (external input, decrementer, fixed interval), MSR[CE]
 * (critical input, watchdog) and MSR[DE] (debug).  A noncritical
 * interrupt leaves CE/DE unchanged (e500 manual, Section 5.10), so a
 * handler can run with them set even though it did not enable anything
 * itself; a critical or debug interrupt nesting on the restore path would
 * reproduce exactly the two failures above through the CSRR pair.
 *
 * The return instruction restores MSR from the saved image anyway, so
 * masking here loses nothing.  r0 is scratch at both call sites.
 *
 * The rlwinm bit numbers are MSB-first within the 32-bit value: MSR[CE]
 * (ISA bit 46) is 14, MSR[EE] (48) is 16 and MSR[DE] (54) is 22. */
.macro ASTIA_MASK_INTERRUPTS
    mfmsr %r0
    rlwinm %r0, %r0, 0, 15, 13
    rlwinm %r0, %r0, 0, 17, 15
    rlwinm %r0, %r0, 0, 23, 21
    mtmsr %r0
    isync
.endm

/* Every vector switches to the thread's kernel stack when the interrupted
 * context was problem state (SRR1[PR] of its own save/restore pair); the
 * interrupted r1 travels in SPRG1 and is stored in the frame for the return
 * to user mode.  CR is stashed in SPRG2 because testing PR needs a condition
 * register.  SPRG3 holds the current thread's kernel stack top: the scheduler
 * writes it on every switch, so no memory load and no thread lookup is needed
 * in the trap path.
 *
 * Book E enters the handler with MSR[IS] (and possibly MSR[DS]) cleared, so
 * the handler runs in translation space 0; the boot map covers the kernel
 * there.  MSR[EE, CE and DE] are masked on entry and stay clear - handlers
 * never nest - and the return instruction restores them from the pair.
 *
 * srr0_spr/srr1_spr are the pair that this IVOR's interrupt class saves,
 * and return_kind records it in the frame for the restore path.
 *
 * `guarded` marks the synchronous fault vectors: they own the nesting record
 * above.  Asynchronous vectors (timer, external, critical, machine check,
 * debug) leave it alone, because a tick arriving while a blocking handler has
 * interrupts open is legitimate nesting.  Their return path still retires the
 * record, so such a tick can hide an outer fault's context from a later
 * diagnostic - a lost report, never a false one. */
.macro ASTIA_VECTOR number, srr0_spr, srr1_spr, return_kind, guarded=0
    .p2align 4
    .global ppc_vector_\number
ppc_vector_\number:
    mtspr SPRG0, %r0
    mtspr SPRG1, %r1
    /* r0/r1 are parked, so r0 is scratch: close every software-maskable
     * class before the prologue touches memory.  Critical-class hardware
     * entry has already cleared CE/DE, but a noncritical entry leaves them
     * as the interrupted context had them (e500 manual, Section 5.10), and
     * a critical or debug interrupt could otherwise land before this
     * vector saved its own return pair.  The saved image is untouched. */
    ASTIA_MASK_INTERRUPTS
    /* Park CR before anything below needs a condition register: the nesting
     * guard compares, and a compare before this save would overwrite the
     * interrupted CR0 that the return path restores from the frame.  The
     * e500 clears only MSR bits on entry, never CR. */
    mfcr %r0
    mtspr SPRG2, %r0
.if \guarded
    /* Nesting guard, before a frame is pushed: r0/r1 are already parked in
     * SPRG0/SPRG1 (and CR in SPRG2), so they are free scratch here.  r1 (not
     * r0) is the base: PowerPC reads rA=0 as address zero, never as r0's
     * value. */
    lis %r1, ppc_trap_record@ha
    lwz %r0, ppc_trap_record@l + TRAP_ACTIVE(%r1)
    cmpwi %r0, 0
    beq 0f
    li %r5, \number
    b ppc_exception_nested
0:
    li %r0, \number
    stw %r0, ppc_trap_record@l + TRAP_EXCEPTION(%r1)
    mfsrr0 %r0
    stw %r0, ppc_trap_record@l + TRAP_SRR0(%r1)
    mfsrr1 %r0
    stw %r0, ppc_trap_record@l + TRAP_SRR1(%r1)
    li %r0, 1
    stw %r0, ppc_trap_record@l + TRAP_ACTIVE(%r1)
.endif
#if defined(ASTIA_PPC_NESTED_GUARD_PROBE)
    /*
     * Test-only probe for the SPRG3 path in ppc_exception_nested.  A
     * scheduled user thread stores to the sentinel below after moving r1 to
     * an unmapped address.  The first fault has a live nesting record; trap
     * from this vector creates the inner fault before the normal frame push.
     * If the nested reporter falls back to SPRG1, its 16-byte frame push
     * faults on the deliberately unmapped user stack instead.
     */
.if \number == 2 || \number == 13
    mfspr %r0, 61
    lis %r12, 0xdead
    ori %r12, %r12, 0xbeef
    cmpw %r0, %r12
    bne 3f
    trap
3:
.endif
#endif
    mfspr %r0, \srr1_spr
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
    li %r0, \return_kind
    stw %r0, FRAME_RET(%r1)
    mfspr %r0, \srr0_spr
    stw %r0, FRAME_SRR0(%r1)
    mfspr %r0, \srr1_spr
    stw %r0, FRAME_SRR1(%r1)
    mfctr %r0
    stw %r0, FRAME_CTR(%r1)
    b ppc_exception_common
.endm

ASTIA_VECTOR 0, CSRR0, CSRR1, RETURN_CSRR
ASTIA_VECTOR 1, MCSRR0, MCSRR1, RETURN_MCSRR
ASTIA_VECTOR 2, SRR0, SRR1, RETURN_SRR, 1
ASTIA_VECTOR 3, SRR0, SRR1, RETURN_SRR, 1
ASTIA_VECTOR 4, SRR0, SRR1, RETURN_SRR
ASTIA_VECTOR 5, SRR0, SRR1, RETURN_SRR, 1
ASTIA_VECTOR 6, SRR0, SRR1, RETURN_SRR, 1
ASTIA_VECTOR 7, SRR0, SRR1, RETURN_SRR, 1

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
 *   136 r0  140 r2  144 r9  148 r10  152 r11  156 r12  160 XER
 *   164..175 padding
 * r0 is the syscall number at entry.  r2, r9..r12, XER and CTR complete the
 * caller image: the C side puts their saved values back before returning, so
 * a signal handler that sigreturns resumes the interrupted syscall exactly.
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
.set SYSCALL_R0,     136
.set SYSCALL_R2,     140
.set SYSCALL_R9,     144
.set SYSCALL_R10,    148
.set SYSCALL_R11,    152
.set SYSCALL_R12,    156
.set SYSCALL_XER,    160
.set SYSCALL_FRAME_SIZE, 176

.p2align 4
.global ppc_vector_8
ppc_vector_8:
    mtspr SPRG0, %r1
    mtspr SPRG1, %r0
    mfspr %r1, SPRG3
    stwu %r1, -SYSCALL_FRAME_SIZE(%r1)

    stw %r2, SYSCALL_R2(%r1)
    stw %r9, SYSCALL_R9(%r1)
    stw %r10, SYSCALL_R10(%r1)
    stw %r11, SYSCALL_R11(%r1)
    stw %r12, SYSCALL_R12(%r1)

    mfspr %r0, SPRG1
    stw %r0, SYSCALL_NR(%r1)
    stw %r0, SYSCALL_R0(%r1)
    mfspr %r0, SPRG0
    stw %r0, SYSCALL_SP(%r1)

    mfxer %r0
    stw %r0, SYSCALL_XER(%r1)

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

    lwz %r0, SYSCALL_XER(%r1)
    mtxer %r0
    lwz %r2, SYSCALL_R2(%r1)
    lwz %r9, SYSCALL_R9(%r1)
    lwz %r10, SYSCALL_R10(%r1)
    lwz %r11, SYSCALL_R11(%r1)
    lwz %r12, SYSCALL_R12(%r1)

    lwz %r0, SYSCALL_R0(%r1)
    lwz %r1, SYSCALL_SP(%r1)
    rfi
#else
/* The bring-up image has no syscall layer; keep IVOR8 on the fault path. */
ASTIA_VECTOR 8, SRR0, SRR1, RETURN_SRR
#endif

ASTIA_VECTOR 9, SRR0, SRR1, RETURN_SRR, 1
ASTIA_VECTOR 10, SRR0, SRR1, RETURN_SRR
ASTIA_VECTOR 11, SRR0, SRR1, RETURN_SRR
ASTIA_VECTOR 12, CSRR0, CSRR1, RETURN_CSRR
ASTIA_VECTOR 13, SRR0, SRR1, RETURN_SRR, 1
ASTIA_VECTOR 14, SRR0, SRR1, RETURN_SRR, 1
ASTIA_VECTOR 15, CSRR0, CSRR1, RETURN_CSRR

/* A guarded exception re-entered the exception path.  r5 carries the new
 * exception number; SPRG0/SPRG1 hold the interrupted r0/r1 and the hardware
 * SRR0/SRR1 describe the new fault.  The nesting record still describes the
 * exception that was running, so the diagnostic can name both sides.  The
 * interrupted context is kernel code (the record is cleared before every
 * rfi), so its stack can carry the small panic frame. */
ppc_exception_nested:
    /* Snapshot the outer record, then retire it before pushing anything:
     * this diagnostic path must never re-enter itself, and for a kernel-mode
     * inner fault the interrupted stack may be the one that just overflowed.
     * r5 already carries the inner exception number from the guard. */
    lis %r12, ppc_trap_record@ha
    lwz %r6, ppc_trap_record@l + TRAP_EXCEPTION(%r12)
    lwz %r7, ppc_trap_record@l + TRAP_SRR0(%r12)
    lwz %r8, ppc_trap_record@l + TRAP_SRR1(%r12)
    li %r0, 0
    stw %r0, ppc_trap_record@l + TRAP_ACTIVE(%r12)
    /* Prefer the thread's kernel stack top: it is the only stack guaranteed
     * to have room for the small panic frame.  Before the scheduler exists
     * (bring-up image) SPRG3 is zero, so fall back to the interrupted stack. */
    mfspr %r1, SPRG3
    cmpwi %r1, 0
    bne 2f
    mfspr %r1, SPRG1
2:  stwu %r1, -16(%r1)
    mfsrr0 %r3
    mfsrr1 %r4
    bl ppc_exception_nested_report
1:  b 1b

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
    stw %r12, FRAME_GPR12(%r1)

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
    lwz %r12, FRAME_GPR12(%r1)

    /* Leave through the same pair that saved the image.  A critical or
     * debug interrupt can arrive while a normal handler is running, and
     * returning through SRR0/SRR1 there would destroy the interrupted
     * handler's own return image; critical-class vectors therefore return
     * with rfci.  Machine check (MCSRR) returns with rfmci when the CPU
     * implements it - e500v2 hardware does - and otherwise copies its image
     * into SRR0/SRR1 and returns with rfi, as QEMU's e500v2 must.  Both
     * restore the same MSR image, and a machine check nested on a live SRR
     * image is already unrecoverable.  ppc_rfmci_available is probed at boot
     * (detect_rfmci, rfmci_probe.S), never assumed.  CR is restored in the
     * tails because the compare below clobbers CR0. */
    lwz %r0, FRAME_RET(%r1)
    cmpwi %r0, RETURN_CSRR
    beq .Lreturn_csrr
    cmpwi %r0, RETURN_MCSRR
    beq .Lreturn_mcsrr

    /* SRR, and the MCSRR image when rfmci is unavailable. */
.Lreturn_srr:
    lwz %r0, FRAME_CR(%r1)
    mtcrf 255, %r0
    lwz %r0, FRAME_SRR0(%r1)
    mtsrr0 %r0
    lwz %r0, FRAME_SRR1(%r1)
    mtsrr1 %r0
    /* Leaving the exception path: retire the nesting record.  This rfi
     * tail is shared with asynchronous interrupts that may have nested in a
     * handler, so the clear is unconditional: it can drop an outer fault's
     * record (a lost report), but it never makes a later fault look nested.
     * The rfci tail below deliberately keeps the record instead - see there.
     * r12 is the address scratch and is reloaded from the frame below, so
     * only the last r1 load and the rfi itself run unguarded. */
    lis %r12, ppc_trap_record@ha
    li %r0, 0
    stw %r0, ppc_trap_record@l + TRAP_ACTIVE(%r12)
    lwz %r12, FRAME_GPR12(%r1)
    lwz %r0, FRAME_R0(%r1)
    lwz %r1, FRAME_SP(%r1)
    rfi

.Lreturn_mcsrr:
    lis %r12, ppc_rfmci_available@ha
    lwz %r12, ppc_rfmci_available@l(%r12)
    cmpwi %r12, 0
    beq .Lreturn_srr

    /* rfmci tail: put the machine-check image back into its own pair and
     * return through it.  Retire the nesting record exactly like the rfi
     * tail above. */
    lwz %r0, FRAME_CR(%r1)
    mtcrf 255, %r0
    lwz %r0, FRAME_SRR0(%r1)
    mtspr MCSRR0, %r0
    lwz %r0, FRAME_SRR1(%r1)
    mtspr MCSRR1, %r0
    lis %r12, ppc_trap_record@ha
    li %r0, 0
    stw %r0, ppc_trap_record@l + TRAP_ACTIVE(%r12)
    lwz %r12, FRAME_GPR12(%r1)
    lwz %r0, FRAME_R0(%r1)
    lwz %r1, FRAME_SP(%r1)
    rfmci

.Lreturn_csrr:
    /* Critical-class return (IVOR0/12/15).  The nesting record is
     * deliberately NOT retired here: a critical interrupt nests on a live
     * synchronous fault, and its rfci return must not drop that fault's
     * record - the outer fault clears it on its own rfi return.  Critical
     * vectors never set the record themselves, so nothing stays stale. */
    lwz %r0, FRAME_CR(%r1)
    mtcrf 255, %r0
    lwz %r0, FRAME_SRR0(%r1)
    mtspr CSRR0, %r0
    lwz %r0, FRAME_SRR1(%r1)
    mtspr CSRR1, %r0
    lwz %r0, FRAME_R0(%r1)
    lwz %r1, FRAME_SP(%r1)
    rfci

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
