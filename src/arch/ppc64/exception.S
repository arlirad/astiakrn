/*
 * PPC64 server exception stubs and the decrementer handler.
 *
 * The classic interrupt vector table is at 0x0 in real mode.  C++ installs a
 * branch to these stubs in each owned entry; the stubs live in the kernel
 * image, which is identity mapped once translation is enabled.
 *
 * A taken interrupt clears MSR[IR|DR] and MSR[EE], so the stubs and the C++
 * fatal reporter run in real mode.  Addresses are therefore physical, and the
 * TOC register r2 is preserved across the interrupt by the hardware.
 */

    .section .text
    .align 2

/* Fatal vector stubs: r3 = classic IVT offset, then the C++ reporter. */
.macro fatal_stub name, vector
    .globl \name
    .type \name, @function
\name:
    /* C++ global data is addressed through r2, which still holds the
       interrupted context's TOC; stash it and load the kernel TOC. */
    mflr 4               /* interrupted LR (the fault handler clobbers it) */
    mr 5, 1              /* interrupted stack pointer, for the backchain */
    mtsprg 2, 2
    lis 2, .TOC.@ha
    addi 2, 2, .TOC.@l
    /* Report on the dedicated exception stack: a kernel fault can arrive
       with r1 pointing at a translated heap address, which a real-mode store
       in the C prologue would turn into a machine check. */
    lis 1, __ppc64_exception_stack_end@h
    ori 1, 1, __ppc64_exception_stack_end@l
    li 3, \vector
    /* r4 = interrupted LR, r5 = interrupted SP (captured above), r6 = no
       saved frame: the reporter prints both and walks the backchain only
       when it is safe to dereference. */
    li 6, 0
    /* ELFv2 global entry computes the TOC from r12, so a plain branch has
       to leave the function address there. */
    lis 12, fatal_exception@h
    ori 12, 12, fatal_exception@l
    b fatal_exception
    .size \name, . - \name
.endm


#ifdef ASTIA_PPC64_GENERIC
/*
 * Data storage interrupt: repair a user fault (lazy stack page, CoW) and
 * return to the interrupted instruction, or report it fatally.  The frame
 * lives on the static exception stack; the interrupted volatile GPRs, LR,
 * CTR, XER and CR are saved because the C handler may clobber them.
 *
 * The saved state starts at 96, above the ELFv2 linkage area (0..31) and
 * parameter save area (32..95) that the C callee owns.
 *
 * Frame (u64 slots): 96 r0, 104..176 r3..r12, 184 LR, 192 CTR,
 * 200 interrupted r1, 208 XER, 216 CR, 224 repair result, 232 interrupted r2,
 * 240 SRR0, 248 SRR1.
 */
    .globl __ppc64_vector_data_storage
    .type __ppc64_vector_data_storage, @function
__ppc64_vector_data_storage:
    mtsprg 1, 12
    lis 12, __ppc64_exception_stack_end@h
    ori 12, 12, __ppc64_exception_stack_end@l
    stdu 12, -512(12)
    std 1, 200(12)
    std 2, 232(12)
    std 0, 96(12)
    std 3, 104(12)
    std 4, 112(12)
    std 5, 120(12)
    std 6, 128(12)
    std 7, 136(12)
    std 8, 144(12)
    std 9, 152(12)
    std 10, 160(12)
    std 11, 168(12)
    /* The nonvolatile GPRs enter a signal context; a C call preserves them,
       but nothing can read them later unless they are saved here. */
    std 14, 256(12)
    std 15, 264(12)
    std 16, 272(12)
    std 17, 280(12)
    std 18, 288(12)
    std 19, 296(12)
    std 20, 304(12)
    std 21, 312(12)
    std 22, 320(12)
    std 23, 328(12)
    std 24, 336(12)
    std 25, 344(12)
    std 26, 352(12)
    std 27, 360(12)
    std 28, 368(12)
    std 29, 376(12)
    std 30, 384(12)
    std 31, 392(12)
    mfsprg 0, 1
    std 0, 176(12)
    mflr 0
    std 0, 184(12)
    mfctr 0
    std 0, 192(12)
    mfxer 0
    std 0, 208(12)
    mfcr 0
    std 0, 216(12)

    mr 1, 12
    /* A nested fault during the repair call would overwrite SRR; keep this
       level's pair in the frame. */
    mfsrr0 0
    std 0, 240(1)
    mfsrr1 0
    std 0, 248(1)
    /* Only problem-state faults are repairable; a kernel fault keeps its own
       fatal diagnostic. */
    mfsrr1 0
    andi. 0, 0, 0x4000
    beq 3f
    /* The fault handler walks process and heap objects, which only exist in
       the translated kernel half: turn the MMU back on for the C call. */
    mfmsr 0
    ori 0, 0, 0x30 /* MSR[IR] | MSR[DR] */
    mtmsrd 0
    isync
    lis 2, .TOC.@ha
    addi 2, 2, .TOC.@l
    mfspr 3, 19 /* DAR */
    mfspr 4, 18 /* DSISR */
    mr 5, 1     /* frame, for the signal delivery path */
    bl astia_ppc64_data_fault
    std 3, 224(1)

    /* A fatal default action only marks the thread for kill during the C
       dispatch.  Run the exit here, at the exception-return boundary and
       never inside the handler.  The call needs a stack below every live
       frame: a kernel context may have been interrupted mid-syscall with
       its frame at [top-1024, top), so resume its own r1; a user context
       has no kernel frame, so start a syscall frame size below the thread's
       stack top. */
    mfsrr1 12
    andi. 12, 12, 0x4000
    bne 6f
    /* 288 bytes below r1 are the interrupted leaf's red zone and the
       next 64 its caller-provided parameter area; step past both so this
       callee cannot touch them. */
    ld 1, 200(1) /* interrupted kernel r1 */
    addi 1, 1, -384
    bl astia_ppc64_exception_exit
    b 7f
6:
    mfspr 12, 1023
    rlwinm 12, 12, 0, 24, 31
    sldi 12, 12, 3
    addis 12, 12, __ppc64_syscall_stack_top@h
    addi 12, 12, __ppc64_syscall_stack_top@l
    ld 12, 0(12)
    cmpdi 12, 0
    beq 4f
    addi 1, 12, -1024
    bl astia_ppc64_exception_exit
7:
    lis 1, __ppc64_exception_stack_end@h
    ori 1, 1, __ppc64_exception_stack_end@l
    addi 1, 1, -512
4:

    ld 0, 216(1)
    mtcrf 0xff, 0
    ld 0, 208(1)
    mtxer 0
    ld 0, 192(1)
    mtctr 0
    ld 0, 184(1)
    mtlr 0
    ld 3, 104(1)
    ld 4, 112(1)
    ld 5, 120(1)
    ld 6, 128(1)
    ld 7, 136(1)
    ld 8, 144(1)
    ld 9, 152(1)
    ld 10, 160(1)
    ld 11, 168(1)
    ld 12, 176(1)
    ld 0, 224(1)
    cmpdi 0, 0
    beq 3f
    /* The repair-result test above clobbered CR0, and the interrupted
       instruction's condition register is part of the user state a repaired
       fault resumes with (the instruction after the faulting one may branch
       on it).  Restore it again before returning. */
    ld 0, 216(1)
    mtcrf 0xff, 0
    /* Install SRR while r0 is still scratch, then restore the GPRs.  r1 is
       the frame base, so it is the very last load. */
    ld 0, 240(1)
    mtsrr0 0
    ld 0, 248(1)
    mtsrr1 0
    ld 2, 232(1)
    ld 0, 96(1)
    ld 1, 200(1)
    rfid
3:
    /* r1 is still the saved frame: the reporter prints it (the C call grows
       down from it, so the frame itself stays intact). */
    li 3, 0x300
    ld 4, 184(1)         /* interrupted LR */
    ld 5, 200(1)         /* interrupted SP */
    mr 6, 1              /* saved frame */
    lis 12, fatal_exception@h
    ori 12, 12, fatal_exception@l
    b fatal_exception
    .size __ppc64_vector_data_storage, . - __ppc64_vector_data_storage
#else
fatal_stub __ppc64_vector_data_storage, 0x300
#endif

/*
 * Instruction storage interrupt: the segment is present but the instruction
 * page is not (or not executable).  Same frame and repair/delivery path as
 * the data side; the fault address is SRR0.
 */
#ifdef ASTIA_PPC64_GENERIC
    .globl __ppc64_vector_instruction_storage
    .type __ppc64_vector_instruction_storage, @function
__ppc64_vector_instruction_storage:
    mtsprg 1, 12
    lis 12, __ppc64_exception_stack_end@h
    ori 12, 12, __ppc64_exception_stack_end@l
    stdu 12, -512(12)
    std 1, 200(12)
    std 2, 232(12)
    std 0, 96(12)
    std 3, 104(12)
    std 4, 112(12)
    std 5, 120(12)
    std 6, 128(12)
    std 7, 136(12)
    std 8, 144(12)
    std 9, 152(12)
    std 10, 160(12)
    std 11, 168(12)
    /* The nonvolatile GPRs enter a signal context; a C call preserves them,
       but nothing can read them later unless they are saved here. */
    std 14, 256(12)
    std 15, 264(12)
    std 16, 272(12)
    std 17, 280(12)
    std 18, 288(12)
    std 19, 296(12)
    std 20, 304(12)
    std 21, 312(12)
    std 22, 320(12)
    std 23, 328(12)
    std 24, 336(12)
    std 25, 344(12)
    std 26, 352(12)
    std 27, 360(12)
    std 28, 368(12)
    std 29, 376(12)
    std 30, 384(12)
    std 31, 392(12)
    mfsprg 0, 1
    std 0, 176(12)
    mflr 0
    std 0, 184(12)
    mfctr 0
    std 0, 192(12)
    mfxer 0
    std 0, 208(12)
    mfcr 0
    std 0, 216(12)

    mr 1, 12
    /* A nested fault during the repair call would overwrite SRR; keep this
       level's pair in the frame. */
    mfsrr0 0
    std 0, 240(1)
    mfsrr1 0
    std 0, 248(1)
    /* Only problem-state faults are repairable; a kernel fault keeps its own
       fatal diagnostic. */
    mfsrr1 0
    andi. 0, 0, 0x4000
    beq 3f
    /* The fault handler walks process and heap objects, which only exist in
       the translated kernel half: turn the MMU back on for the C call. */
    mfmsr 0
    ori 0, 0, 0x30 /* MSR[IR] | MSR[DR] */
    mtmsrd 0
    isync
    lis 2, .TOC.@ha
    addi 2, 2, .TOC.@l
    mfsrr0 3 /* the faulting instruction address */
    mr 4, 1  /* frame, for the signal delivery path */
    bl astia_ppc64_instruction_fault
    std 3, 224(1)

    /* A fatal default action only marks the thread for kill during the C
       dispatch.  Run the exit here, at the exception-return boundary and
       never inside the handler.  The call needs a stack below every live
       frame: a kernel context may have been interrupted mid-syscall with
       its frame at [top-1024, top), so resume its own r1; a user context
       has no kernel frame, so start a syscall frame size below the thread's
       stack top. */
    mfsrr1 12
    andi. 12, 12, 0x4000
    bne 6f
    /* 288 bytes below r1 are the interrupted leaf's red zone and the
       next 64 its caller-provided parameter area; step past both so this
       callee cannot touch them. */
    ld 1, 200(1) /* interrupted kernel r1 */
    addi 1, 1, -384
    bl astia_ppc64_exception_exit
    b 7f
6:
    mfspr 12, 1023
    rlwinm 12, 12, 0, 24, 31
    sldi 12, 12, 3
    addis 12, 12, __ppc64_syscall_stack_top@h
    addi 12, 12, __ppc64_syscall_stack_top@l
    ld 12, 0(12)
    cmpdi 12, 0
    beq 4f
    addi 1, 12, -1024
    bl astia_ppc64_exception_exit
7:
    lis 1, __ppc64_exception_stack_end@h
    ori 1, 1, __ppc64_exception_stack_end@l
    addi 1, 1, -512
4:

    ld 0, 216(1)
    mtcrf 0xff, 0
    ld 0, 208(1)
    mtxer 0
    ld 0, 192(1)
    mtctr 0
    ld 0, 184(1)
    mtlr 0
    ld 3, 104(1)
    ld 4, 112(1)
    ld 5, 120(1)
    ld 6, 128(1)
    ld 7, 136(1)
    ld 8, 144(1)
    ld 9, 152(1)
    ld 10, 160(1)
    ld 11, 168(1)
    ld 12, 176(1)
    ld 0, 224(1)
    cmpdi 0, 0
    beq 3f
    /* The repair-result test above clobbered CR0, and the interrupted
       instruction's condition register is part of the user state a repaired
       fault resumes with (the instruction after the faulting one may branch
       on it).  Restore it again before returning. */
    ld 0, 216(1)
    mtcrf 0xff, 0
    /* Install SRR while r0 is still scratch, then restore the GPRs.  r1 is
       the frame base, so it is the very last load. */
    ld 0, 240(1)
    mtsrr0 0
    ld 0, 248(1)
    mtsrr1 0
    ld 2, 232(1)
    ld 0, 96(1)
    ld 1, 200(1)
    rfid
3:
    /* r1 is still the saved frame: the reporter prints it (the C call grows
       down from it, so the frame itself stays intact). */
    li 3, 0x400
    ld 4, 184(1)         /* interrupted LR */
    ld 5, 200(1)         /* interrupted SP */
    mr 6, 1              /* saved frame */
    lis 12, fatal_exception@h
    ori 12, 12, fatal_exception@l
    b fatal_exception
    .size __ppc64_vector_instruction_storage, . - __ppc64_vector_instruction_storage
#else
fatal_stub __ppc64_vector_instruction_storage, 0x400
#endif
#ifdef ASTIA_PPC64_GENERIC
/*
 * Data segment interrupt: the SLB has no entry for a user address.  Install
 * the segment for the active address space and return to the interrupted
 * instruction; an absent page then takes the ordinary DSI path.  Same frame
 * as the DSI handler: 96 r0, 104..176 r3..r12, 184 LR, 192 CTR, 200 r1,
 * 208 XER, 216 CR, 224 repair result, 232 r2, 240 SRR0, 248 SRR1.
 */
    .globl __ppc64_vector_data_segment
    .type __ppc64_vector_data_segment, @function
__ppc64_vector_data_segment:
    mtsprg 1, 12
    lis 12, __ppc64_exception_stack_end@h
    ori 12, 12, __ppc64_exception_stack_end@l
    stdu 12, -256(12)
    std 1, 200(12)
    std 2, 232(12)
    std 0, 96(12)
    std 3, 104(12)
    std 4, 112(12)
    std 5, 120(12)
    std 6, 128(12)
    std 7, 136(12)
    std 8, 144(12)
    std 9, 152(12)
    std 10, 160(12)
    std 11, 168(12)
    mfsprg 0, 1
    std 0, 176(12)
    mflr 0
    std 0, 184(12)
    mfctr 0
    std 0, 192(12)
    mfxer 0
    std 0, 208(12)
    mfcr 0
    std 0, 216(12)

    mr 1, 12
    mfsrr0 0
    std 0, 240(1)
    mfsrr1 0
    std 0, 248(1)
    /* Only problem-state faults are repairable. */
    mfsrr1 0
    andi. 0, 0, 0x4000
    beq 3f
    /* The segment table lives in the translated kernel half. */
    mfmsr 0
    ori 0, 0, 0x30 /* MSR[IR] | MSR[DR] */
    mtmsrd 0
    isync
    lis 2, .TOC.@ha
    addi 2, 2, .TOC.@l
    mfspr 3, 19 /* DAR */
    bl astia_ppc64_segment_fault
    std 3, 224(1)

    ld 0, 216(1)
    mtcrf 0xff, 0
    ld 0, 208(1)
    mtxer 0
    ld 0, 192(1)
    mtctr 0
    ld 0, 184(1)
    mtlr 0
    ld 3, 104(1)
    ld 4, 112(1)
    ld 5, 120(1)
    ld 6, 128(1)
    ld 7, 136(1)
    ld 8, 144(1)
    ld 9, 152(1)
    ld 10, 160(1)
    ld 11, 168(1)
    ld 12, 176(1)
    ld 0, 224(1)
    cmpdi 0, 0
    beq 3f
    /* The repair-result test clobbered CR0; restore the interrupted CR. */
    ld 0, 216(1)
    mtcrf 0xff, 0
    ld 0, 240(1)
    mtsrr0 0
    ld 0, 248(1)
    mtsrr1 0
    ld 2, 232(1)
    ld 0, 96(1)
    ld 1, 200(1)
    rfid
3:
    li 3, 0x380
    ld 4, 184(1)         /* interrupted LR */
    ld 5, 200(1)         /* interrupted SP */
    mr 6, 1              /* saved frame */
    lis 12, fatal_exception@h
    ori 12, 12, fatal_exception@l
    b fatal_exception
    .size __ppc64_vector_data_segment, . - __ppc64_vector_data_segment
#else
fatal_stub __ppc64_vector_data_segment, 0x380
#endif
#ifdef ASTIA_PPC64_GENERIC
/*
 * Instruction segment interrupt: the SLB has no entry for a user code
 * address.  Same repair as the data side, but the address is SRR0 (the
 * faulting instruction), not DAR.  Same frame layout.
 */
    .globl __ppc64_vector_instruction_segment
    .type __ppc64_vector_instruction_segment, @function
__ppc64_vector_instruction_segment:
    mtsprg 1, 12
    lis 12, __ppc64_exception_stack_end@h
    ori 12, 12, __ppc64_exception_stack_end@l
    stdu 12, -256(12)
    std 1, 200(12)
    std 2, 232(12)
    std 0, 96(12)
    std 3, 104(12)
    std 4, 112(12)
    std 5, 120(12)
    std 6, 128(12)
    std 7, 136(12)
    std 8, 144(12)
    std 9, 152(12)
    std 10, 160(12)
    std 11, 168(12)
    mfsprg 0, 1
    std 0, 176(12)
    mflr 0
    std 0, 184(12)
    mfctr 0
    std 0, 192(12)
    mfxer 0
    std 0, 208(12)
    mfcr 0
    std 0, 216(12)

    mr 1, 12
    mfsrr0 0
    std 0, 240(1)
    mfsrr1 0
    std 0, 248(1)
    /* Only problem-state faults are repairable. */
    mfsrr1 0
    andi. 0, 0, 0x4000
    beq 3f
    /* The segment table lives in the translated kernel half. */
    mfmsr 0
    ori 0, 0, 0x30 /* MSR[IR] | MSR[DR] */
    mtmsrd 0
    isync
    lis 2, .TOC.@ha
    addi 2, 2, .TOC.@l
    mfsrr0 3 /* SRR0: the faulting instruction address */
    bl astia_ppc64_segment_fault
    std 3, 224(1)

    ld 0, 216(1)
    mtcrf 0xff, 0
    ld 0, 208(1)
    mtxer 0
    ld 0, 192(1)
    mtctr 0
    ld 0, 184(1)
    mtlr 0
    ld 3, 104(1)
    ld 4, 112(1)
    ld 5, 120(1)
    ld 6, 128(1)
    ld 7, 136(1)
    ld 8, 144(1)
    ld 9, 152(1)
    ld 10, 160(1)
    ld 11, 168(1)
    ld 12, 176(1)
    ld 0, 224(1)
    cmpdi 0, 0
    beq 3f
    /* The repair-result test clobbered CR0; restore the interrupted CR. */
    ld 0, 216(1)
    mtcrf 0xff, 0
    ld 0, 240(1)
    mtsrr0 0
    ld 0, 248(1)
    mtsrr1 0
    ld 2, 232(1)
    ld 0, 96(1)
    ld 1, 200(1)
    rfid
3:
    li 3, 0x480
    ld 4, 184(1)         /* interrupted LR */
    ld 5, 200(1)         /* interrupted SP */
    mr 6, 1              /* saved frame */
    lis 12, fatal_exception@h
    ori 12, 12, fatal_exception@l
    b fatal_exception
    .size __ppc64_vector_instruction_segment, . - __ppc64_vector_instruction_segment
#else
fatal_stub __ppc64_vector_instruction_segment, 0x480
#endif
/* External interrupts (XICS/IPIs) are not delivered to the guest kernel yet:
   during M1/M2 bring-up the stage's IVT owns them.  Tracked for the next
   interrupt milestone. */
fatal_stub __ppc64_vector_external, 0x500
fatal_stub __ppc64_vector_program, 0x700

/*
 * Decrementer: re-arm a bounded number of ticks, then leave MSR[EE] clear in
 * the saved SRR1 so the return drops to the masked context.  The registers
 * the handler clobbers are saved on the interrupted stack when it is
 * addressable, otherwise on this CPU's exception stack; SPRG0 is deliberately
 * not touched because the firmware's hypercall path owns it.
 *
 * Stack frame below the interrupted SP (u64 slots):
 *   96 r1, 104 r0, 112..176 r3-r11, 184 r12, 192 LR, 200 CTR, 208 XER,
 *   216 CR, 224 r2, 232 can-preempt, 240 SRR0, 248 SRR1.  0..95 stay free for the C tick's
 *   ELFv2 linkage and parameter save areas.
 * __ppc64_dec_state (u64, native big-endian):
 *   24 handled count, 32 interval, 40 budget.
 */
    .globl __ppc64_decrementer_handler
    .type __ppc64_decrementer_handler, @function
__ppc64_decrementer_handler:
    /* The full volatile set is saved: the handler body is free to use any of
       these registers, and a returning interrupt must not corrupt the
       interrupted kernel code.  SPRG1/2/3 park r12, CR and r0 until the frame
       exists; SPRG0 is deliberately not touched because the firmware's
       hypercall path owns it. */
    mtsprg 1, 12
    mfcr 12
    mtsprg 2, 12
    mtsprg 3, 0
    mr 0, 1              /* interrupted r1; the original r0 is in SPRG3 */
    mfsrr1 12
    andi. 12, 12, 0x4000
    beq 5f               /* from kernel: no free kernel stack to borrow */
    /* From user: the interrupted stack is a user address, unusable in real
       mode, but this thread's own kernel stack is free (the thread was in
       user mode) and sized for the deepest kernel paths.  The polled-IRQ and
       network receive chain alone needs tens of KiB, far more than a small
       per-CPU exception stack can hold.  That stack is a translated heap
       address, so first park the interrupted r1 and the target top on the
       identity-mapped exception stack, turn translation on, and only then
       switch.  Fall back to the exception stack before this CPU's kernel
       stack top has been published. */
    mfspr 12, 1023
    rlwinm 12, 12, 0, 24, 31
    sldi 12, 12, 3
    addis 1, 12, __ppc64_syscall_stack_top@h
    addi 1, 1, __ppc64_syscall_stack_top@l
    ld 12, 0(1)
    cmpdi 12, 0
    beq 3f
    lis 1, __ppc64_exception_stack_end@h
    ori 1, 1, __ppc64_exception_stack_end@l
    std 0, -8(1)         /* interrupted r1 */
    std 12, -16(1)       /* thread kernel stack top */
    mfmsr 12
    ori 12, 12, 0x30 /* MSR[IR] | MSR[DR] */
    mtmsrd 12
    isync
    ld 0, -8(1)
    ld 12, -16(1)
    mr 1, 12
    li 12, 0             /* same preemption policy as the exception-stack path */
    b 4f
5:
    /* The decision is about the INTERRUPTED MSR, not the handler's: entry
       cleared IR/DR, so the live MSR always looks like real mode. */
    mfsrr1 12
    andi. 12, 12, 0x10
    beq 3f               /* interrupted kernel was in real mode */
    /* Kernel with translation: the interrupted stack is addressable, but
       translation is off right now.  Put it back before touching it. */
    mfmsr 12
    ori 12, 12, 0x30 /* MSR[IR] | MSR[DR] */
    mtmsrd 12
    isync
    li 12, 1             /* preemption is safe on this stack */
    b 4f
3:
    /* Build the frame on this CPU's exception stack.  A switched-out frame
       must not live here (another thread on the CPU would reuse it), so the
       tick is told not to let the scheduler act on it. */
    mfspr 12, 1023
    rlwinm 12, 12, 0, 24, 31
    sldi 12, 12, 13
    addis 12, 12, __ppc64_decrementer_stacks@h
    addi 12, 12, __ppc64_decrementer_stacks@l
    addi 12, 12, 8192
    mr 1, 12
    li 12, 0
4:
    /* Saved state starts at 96, above the ELFv2 linkage (0..31) and
       parameter save (32..95) areas the C tick owns.  The frame reaches
       below the 288-byte protected zone of the interrupted stack. */
    stdu 1, -688(1)
    std 0, 96(1)          /* interrupted r1 */
    std 12, 232(1)        /* may the scheduler act on this tick? */
    mfsprg 0, 3
    std 0, 104(1)         /* interrupted r0 */
    std 3, 112(1)
    std 4, 120(1)
    std 5, 128(1)
    std 6, 136(1)
    std 7, 144(1)
    std 8, 152(1)
    std 9, 160(1)
    std 10, 168(1)
    std 11, 176(1)
    mfsprg 0, 1
    std 0, 184(1)         /* interrupted r12 */
    mflr 0
    std 0, 192(1)
    mfctr 0
    std 0, 200(1)
    mfxer 0
    std 0, 208(1)
    mfsprg 0, 2
    std 0, 216(1)         /* interrupted CR */
    std 2, 224(1)         /* interrupted TOC: the tick call uses the kernel's */
    /* SRR0/SRR1 are shared SPRs: a nested exception during the C tick would
       overwrite them and this handler's rfid would return to the nested
       fault.  Capture them now, restore them just before rfid. */
    mfsrr0 0
    std 0, 240(1)
    mfsrr1 0
    std 0, 248(1)

#if defined(ASTIA_HEAP_DEBUG)
    /* Canary: dirty every saved volatile register.  A correct restore of
       the frame makes this invisible; a broken offset corrupts the
       interrupted context immediately. */
    li 9, 0x5a5a
    mr 4, 9
    mr 5, 9
    mr 6, 9
    mr 7, 9
    mr 8, 9
    mr 10, 9
    mr 11, 9
    mr 0, 9
    mtlr 0
    mtctr 0
    mtxer 0
    mtcrf 0xff, 0
#endif

    lis 9, __ppc64_dec_state@h
    ori 9, 9, __ppc64_dec_state@l
    ld 3, 24(9)
    addi 3, 3, 1
    std 3, 24(9)

    ld 0, 40(9)
    cmpld 3, 0
    bge 1f
    ld 3, 32(9)
    mtdec 3
    b 2f
1:
    lis 3, 0x7fff
    ori 3, 3, 0xffff
    mtdec 3
    ld 3, 248(1)
    li 0, 1
    sldi 0, 0, 15
    andc 3, 3, 0
    std 3, 248(1)
2:
#ifdef ASTIA_PPC64_GENERIC
    /* The tick touches heap objects, which only exist in the translated
       kernel half.  The interrupted-stack path restored translation before
       the frame; the per-CPU stack path still needs it here.  rfid restores
       the interrupted MSR from SRR1, so this does not need undoing. */
    mfmsr 0
    ori 0, 0, 0x30 /* MSR[IR] | MSR[DR] */
    mtmsrd 0
    isync
    /* Scheduler tick.  r2 is set to the kernel TOC for the C call and the
       interrupted value is restored from the frame afterwards. */
    mfsrr0 3
    mfsrr1 4
    ld 5, 232(1)
    lis 2, .TOC.@ha
    addi 2, 2, .TOC.@l
    bl astia_ppc64_decrementer_tick
#endif
    ld 2, 224(1)
    ld 0, 216(1)
    mtcrf 0xff, 0
    ld 0, 208(1)
    mtxer 0
    ld 0, 200(1)
    mtctr 0
    ld 0, 192(1)
    mtlr 0
    ld 12, 184(1)
    ld 11, 176(1)
    ld 10, 168(1)
    ld 9, 160(1)
    ld 8, 152(1)
    ld 7, 144(1)
    ld 6, 136(1)
    ld 5, 128(1)
    ld 4, 120(1)
    ld 3, 112(1)
    ld 0, 240(1)
    mtsrr0 0
    ld 0, 248(1)
    mtsrr1 0
    /* Same ordering rule: the frame base in r1 goes last. */
    ld 0, 104(1)
    ld 1, 96(1)
    rfid
    .size __ppc64_decrementer_handler, . - __ppc64_decrementer_handler

    .section .bss
    .align 3
    .globl __ppc64_dec_state
__ppc64_dec_state:
    .space 48

/*
 * User system-call entry (classic IVT 0xC00, installed by the stage).
 *
 * User ABI: r0 = number, r3-r8 = arguments, r3 = return, CR0.SO = error.
 * The generic dispatch is astia_syscall_dispatch(nr, a0..a5, image*).
 * r2/r13 carry the ELFv2 TOC and thread pointer for user code and are saved
 * with every other GPR.
 */
#ifdef ASTIA_PPC64_GENERIC
    .section .text
    .align 2
    .globl __ppc64_syscall_entry
    .type __ppc64_syscall_entry, @function
__ppc64_syscall_entry:
    /* Park the scratch registers before first use: the frame that saves
       them does not exist yet.  EE is clear on entry, so no interrupt
       handler can run and reuse SPRG1-3 before they are consumed below. */
    mtsprg 1, 10
    mtsprg 2, 11
    mtsprg 3, 12
    mr 12, 1
    /* The sc exception leaves MSR[IR|DR] clear, but the running thread's
       kernel stack is a translated heap address.  The entry code itself is
       in the identity-mapped low segment, so re-enable translation first. */
    mfmsr 11
    ori 11, 11, 0x30 /* MSR[IR] | MSR[DR] in the low half of the 64-bit MSR. */
    mtmsrd 11
    isync
    /* One stack per CPU, indexed by PIR.  r10 is ABI-volatile and not one of
       the six syscall arguments, so it is safe scratch here. */
    mfspr 10, 1023
    rlwinm 10, 10, 0, 24, 31
    sldi 10, 10, 3
    lis 11, __ppc64_syscall_stack_top@h
    ori 11, 11, __ppc64_syscall_stack_top@l
    add 11, 11, 10
    ld 11, 0(11)
    mr 1, 11
    stdu 1, -1024(1)

    /* The 32-byte linkage area (0..31) and the parameter save area (32..95)
       belong to callees, and the syscall image lives at 160: the interrupted
       state is kept above all of them at 512. */
    std 12, 520(1)        /* user r1 */
    std 0, 512(1)         /* syscall number */
    std 2, 528(1)
    std 3, 536(1)
    std 4, 544(1)
    std 5, 552(1)
    std 6, 560(1)
    std 7, 568(1)
    std 8, 576(1)
    std 9, 584(1)
    mfsprg 0, 1
    std 0, 592(1)         /* user r10, parked before the stack lookup */
    mfsprg 0, 2
    std 0, 600(1)         /* user r11, parked before the MSR edit */
    mfsprg 0, 3
    std 0, 608(1)         /* user r12, parked before mr 12,1 */
    mfcr 0
    std 0, 616(1)
    mflr 0
    std 0, 624(1)
    mfctr 0
    std 0, 632(1)
    mfxer 0
    std 0, 640(1)
    mfsrr0 0
    std 0, 648(1)
    mfsrr1 0
    std 0, 656(1)
    std 13, 664(1)        /* user thread pointer: restored last */

    /* syscall_return image at 160 (layout pinned in syscall_image.hpp).
       The return path above restores from this frame, not from the image,
       but fork hands the image to context_prepare_fork so the child
       inherits the parent's user state.  r0 is scratch here: every live
       value it could hold is already stored above. */
    li 0, 0
    std 0, 160(1)         /* mode = ordinary */
    std 14, 240(1)
    std 15, 248(1)
    std 16, 256(1)
    std 17, 264(1)
    std 18, 272(1)
    std 19, 280(1)
    std 20, 288(1)
    std 21, 296(1)
    std 22, 304(1)
    std 23, 312(1)
    std 24, 320(1)
    std 25, 328(1)
    std 26, 336(1)
    std 27, 344(1)
    std 28, 352(1)
    std 29, 360(1)
    std 30, 368(1)
    std 31, 376(1)
    ld 0, 536(1)
    std 0, 168(1)         /* r3 */
    ld 0, 544(1)
    std 0, 176(1)         /* r4 */
    ld 0, 552(1)
    std 0, 184(1)         /* r5 */
    ld 0, 560(1)
    std 0, 192(1)         /* r6 */
    ld 0, 568(1)
    std 0, 200(1)         /* r7 */
    ld 0, 576(1)
    std 0, 208(1)         /* r8 */
    ld 0, 648(1)
    std 0, 216(1)         /* srr0 */
    ld 0, 656(1)
    std 0, 224(1)         /* srr1 */
    ld 0, 520(1)
    std 0, 232(1)         /* sp */
    ld 0, 624(1)
    std 0, 384(1)         /* lr */
    ld 0, 528(1)
    std 0, 392(1)         /* r2 */
    ld 0, 616(1)
    std 0, 400(1)         /* cr */
    ld 0, 512(1)
    std 0, 408(1)         /* r0 */
    ld 0, 584(1)
    std 0, 416(1)         /* r9 */
    ld 0, 592(1)
    std 0, 424(1)         /* r10 */
    ld 0, 600(1)
    std 0, 432(1)         /* r11 */
    ld 0, 608(1)
    std 0, 440(1)         /* r12 */
    ld 0, 640(1)
    std 0, 448(1)         /* xer */
    ld 0, 632(1)
    std 0, 456(1)         /* ctr */
    ld 0, 664(1)
    std 0, 464(1)         /* r13 */

    /* The C++ dispatcher addresses globals through the kernel TOC. */
    lis 2, .TOC.@ha
    addi 2, 2, .TOC.@l

    ld 3, 512(1)
    ld 4, 536(1)
    ld 5, 544(1)
    ld 6, 552(1)
    ld 7, 560(1)
    ld 8, 568(1)
    ld 9, 576(1)
    addi 10, 1, 160
    bl astia_syscall_dispatch

    std 3, 536(1)         /* user return value */

    /* execve hands the new entry point over in the syscall image instead of
       switching contexts.  Mode 0 (ordinary) with a moved srr0 is an exec:
       adopt its srr0/srr1/stack before the cross-context check validates the
       new pair.  Signal delivery (mode 1) and sigreturn (mode 2) are not
       consumed on this return path yet. */
    ld 0, 160(1)
    cmpdi 0, 0
    beq .Lexec_resume
    cmpdi 0, 1
    beq .Lsignal_resume
    b .Lresume_done
.Lexec_resume:
    ld 0, 216(1)
    ld 9, 648(1)
    cmpld 0, 9
    beq .Lresume_done
    std 0, 648(1)
    /* ELFv2 global entry computes its TOC from r12, so the new image must
       see r12 = entry (first entry does the same in context_prepare_user). */
    std 0, 608(1)
    ld 0, 224(1)
    std 0, 656(1)
    ld 0, 232(1)
    std 0, 520(1)
    b .Lresume_done
.Lsignal_resume:
    /* Signal delivery (mode 1): the image carries the handler entry.  Keep
       the interrupted srr1 (the user MSR) - enter_signal leaves it zero.
       r12 = handler because an ELFv2 global entry derives the TOC from it.
       The interrupted r12 moves to slot 480 first: the C context does not
       carry it, so sigreturn restores it from there. */
    ld 0, 608(1)
    std 0, 480(1)
    ld 0, 216(1)
    std 0, 648(1)         /* srr0 = handler */
    std 0, 608(1)         /* r12 = handler */
    ld 0, 384(1)
    std 0, 624(1)         /* lr = restorer */
    ld 0, 232(1)
    std 0, 520(1)         /* sp = handler stack */
    ld 0, 168(1)
    std 0, 536(1)         /* r3 = signo */
    ld 0, 176(1)
    std 0, 544(1)         /* r4 = info */
    ld 0, 184(1)
    std 0, 552(1)         /* r5 = context */
.Lresume_done:

    /* Last chance to catch a crossed context before rfid: srr0/srr1 must
       agree on user vs kernel, then give the scheduler its pending tick. */
    ld 3, 648(1)
    ld 4, 656(1)
    bl astia_ppc64_check_return
    bl astia_reschedule_if_needed
    /* sigreturn (mode 2): restore_signal() filled the image from the
       validated user frame, so rebuild every register from it and return
       straight to user mode. */
    ld 0, 160(1)
    cmpdi 0, 2
    beq .Lsigreturn
    ld 0, 616(1)
    mtcrf 0xff, 0
    cmpdi 3, 0
    bge 1f
    crset 3
    b 2f
1:
    crclr 3
2:
    ld 0, 512(1)
    ld 2, 528(1)
    ld 3, 536(1)
    ld 4, 544(1)
    ld 5, 552(1)
    ld 6, 560(1)
    ld 7, 568(1)
    ld 8, 576(1)
    ld 9, 584(1)
    ld 10, 592(1)
    ld 11, 600(1)
    ld 12, 608(1)
    ld 0, 624(1)
    mtlr 0
    ld 0, 632(1)
    mtctr 0
    ld 0, 640(1)
    mtxer 0
    ld 0, 648(1)
    mtsrr0 0
    ld 0, 656(1)
    mtsrr1 0
    /* r13 is the ELFv2 thread pointer and callee-saved for user code: the
       interrupted value saved at entry is restored on every return path
       (here and in .Lsigreturn), never left with a kernel value. */
    ld 13, 664(1)
    ld 1, 520(1)
    rfid
.Lsigreturn:
    /* Image layout: 160 mode, 168..208 r3..r8, 216 srr0, 224 srr1,
       232 sp, 240..376 r14..r31, 384 lr, 392 r2, 400 cr, 408 r0,
       416..440 r9..r12, 448 xer, 456 ctr, 464 r13. */
    /* The C context covers mode..r2; the frame slots keep the interrupted
       values of the registers it does not carry (CR and the volatile GPRs),
       and r12 comes from the stash the delivery made. */
    ld 0, 616(1)
    mtcrf 0xff, 0
    ld 0, 640(1)
    mtxer 0
    ld 0, 632(1)
    mtctr 0
    ld 0, 384(1)
    mtlr 0
    ld 2, 392(1)
    ld 3, 168(1)
    ld 4, 176(1)
    ld 5, 184(1)
    ld 6, 192(1)
    ld 7, 200(1)
    ld 8, 208(1)
    ld 9, 584(1)
    ld 10, 592(1)
    ld 11, 600(1)
    ld 12, 480(1)
    ld 13, 664(1)
    ld 0, 216(1)
    mtsrr0 0
    ld 0, 224(1)
    mtsrr1 0
    ld 14, 240(1)
    ld 15, 248(1)
    ld 16, 256(1)
    ld 17, 264(1)
    ld 18, 272(1)
    ld 19, 280(1)
    ld 20, 288(1)
    ld 21, 296(1)
    ld 22, 304(1)
    ld 23, 312(1)
    ld 24, 320(1)
    ld 25, 328(1)
    ld 26, 336(1)
    ld 27, 344(1)
    ld 28, 352(1)
    ld 29, 360(1)
    ld 30, 368(1)
    ld 31, 376(1)
    ld 0, 512(1)
    ld 1, 232(1)
    rfid
    .size __ppc64_syscall_entry, . - __ppc64_syscall_entry
#endif

    /* Per-CPU kernel stack tops.  The user syscall entry saves its frame
       here, and the decrementer handler borrows the same stack for
       user-mode ticks (see the user path above), so the table must exist
       even in a bring-up image without the syscall entry. */
    .section .bss
    .align 3
    .globl __ppc64_syscall_stack_top
__ppc64_syscall_stack_top:
    /* One u64 per CPU, indexed by (PIR & 0xff) in the entry above. */
    .space 8 * 256

    /* Kernel stack for exceptions taken from problem state, where the
       interrupted r1 is a user address and cannot be used in real mode. */
    .section .bss
    .align 4
__ppc64_exception_stack:
    .space 16384
__ppc64_exception_stack_end:

    /* 8 KiB per CPU for decrementer frames that cannot live on the
       interrupted stack (user context, or kernel context in real mode).
       Indexed by (PIR & 0xff), matching the syscall stacks. */
    .align 4
__ppc64_decrementer_stacks:
    .space 8192 * 256
