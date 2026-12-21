/*
 * ppc64 context switch for the generic kernel graph.
 *
 * context layout (see context.hpp):
 *   0 r1, 8 r2, 16 r13, 24..168 r14..r31, 168 lr, 176 cr,
 *   184 fpscr, 192 vscr, 200 vrsave, 208..1231 vsr0..vsr63,
 *   1232 used, 1240 magic, 1248 generation, 1256 srr0, 1264 srr1.
 *
 * The kernel MSR keeps FP, VEC and VSX enabled (start.S), so the full
 * vector-scalar register file is accessible here.  The kernel is built
 * -msoft-float and is written without vector code, so nothing between a user
 * exception and this switch clobbers the saved registers.
 */

    .section .text
    .align 2

    .globl context_switch
    .type context_switch, @function
context_switch:
    std 1, 0(3)
    std 2, 8(3)
    std 13, 16(3)
    std 14, 24(3)
    std 15, 32(3)
    std 16, 40(3)
    std 17, 48(3)
    std 18, 56(3)
    std 19, 64(3)
    std 20, 72(3)
    std 21, 80(3)
    std 22, 88(3)
    std 23, 96(3)
    std 24, 104(3)
    std 25, 112(3)
    std 26, 120(3)
    std 27, 128(3)
    std 28, 136(3)
    std 29, 144(3)
    std 30, 152(3)
    std 31, 160(3)
    mflr 0
    std 0, 168(3)
    mfcr 0
    std 0, 176(3)
    /* SRR0/SRR1 belong to this context too: a thread switched out from
       inside an exception handler must rfid with its own state, not the
       state the next thread leaves in the shared SPRs. */
    mfsrr0 0
    std 0, 1256(3)
    mfsrr1 0
    std 0, 1264(3)

    /* Floating-point and vector state of the outgoing context.  The kernel
       may run with FP/VEC/VSX disabled, so enable them (with EE masked) just
       for the register moves and restore the MSR at the end.  The VSR file is
       saved first: mffs and mfvscr clobber f0/v0. */
    mfmsr 6
    ori 5, 6, 0x2000
    oris 5, 5, 0x0280
    /* Clear EE (bit 16) with a rotate-mask: no GPR scratch, so nothing else
       in the MSR can be clobbered. */
    rlwinm 5, 5, 0, 17, 15
    mtmsr 5
    isync
    addi 5, 3, 208
    stxvd2x 0, 0, 5
    addi 5, 5, 16
    stxvd2x 1, 0, 5
    addi 5, 5, 16
    stxvd2x 2, 0, 5
    addi 5, 5, 16
    stxvd2x 3, 0, 5
    addi 5, 5, 16
    stxvd2x 4, 0, 5
    addi 5, 5, 16
    stxvd2x 5, 0, 5
    addi 5, 5, 16
    stxvd2x 6, 0, 5
    addi 5, 5, 16
    stxvd2x 7, 0, 5
    addi 5, 5, 16
    stxvd2x 8, 0, 5
    addi 5, 5, 16
    stxvd2x 9, 0, 5
    addi 5, 5, 16
    stxvd2x 10, 0, 5
    addi 5, 5, 16
    stxvd2x 11, 0, 5
    addi 5, 5, 16
    stxvd2x 12, 0, 5
    addi 5, 5, 16
    stxvd2x 13, 0, 5
    addi 5, 5, 16
    stxvd2x 14, 0, 5
    addi 5, 5, 16
    stxvd2x 15, 0, 5
    addi 5, 5, 16
    stxvd2x 16, 0, 5
    addi 5, 5, 16
    stxvd2x 17, 0, 5
    addi 5, 5, 16
    stxvd2x 18, 0, 5
    addi 5, 5, 16
    stxvd2x 19, 0, 5
    addi 5, 5, 16
    stxvd2x 20, 0, 5
    addi 5, 5, 16
    stxvd2x 21, 0, 5
    addi 5, 5, 16
    stxvd2x 22, 0, 5
    addi 5, 5, 16
    stxvd2x 23, 0, 5
    addi 5, 5, 16
    stxvd2x 24, 0, 5
    addi 5, 5, 16
    stxvd2x 25, 0, 5
    addi 5, 5, 16
    stxvd2x 26, 0, 5
    addi 5, 5, 16
    stxvd2x 27, 0, 5
    addi 5, 5, 16
    stxvd2x 28, 0, 5
    addi 5, 5, 16
    stxvd2x 29, 0, 5
    addi 5, 5, 16
    stxvd2x 30, 0, 5
    addi 5, 5, 16
    stxvd2x 31, 0, 5
    addi 5, 5, 16
    stxvd2x 32, 0, 5
    addi 5, 5, 16
    stxvd2x 33, 0, 5
    addi 5, 5, 16
    stxvd2x 34, 0, 5
    addi 5, 5, 16
    stxvd2x 35, 0, 5
    addi 5, 5, 16
    stxvd2x 36, 0, 5
    addi 5, 5, 16
    stxvd2x 37, 0, 5
    addi 5, 5, 16
    stxvd2x 38, 0, 5
    addi 5, 5, 16
    stxvd2x 39, 0, 5
    addi 5, 5, 16
    stxvd2x 40, 0, 5
    addi 5, 5, 16
    stxvd2x 41, 0, 5
    addi 5, 5, 16
    stxvd2x 42, 0, 5
    addi 5, 5, 16
    stxvd2x 43, 0, 5
    addi 5, 5, 16
    stxvd2x 44, 0, 5
    addi 5, 5, 16
    stxvd2x 45, 0, 5
    addi 5, 5, 16
    stxvd2x 46, 0, 5
    addi 5, 5, 16
    stxvd2x 47, 0, 5
    addi 5, 5, 16
    stxvd2x 48, 0, 5
    addi 5, 5, 16
    stxvd2x 49, 0, 5
    addi 5, 5, 16
    stxvd2x 50, 0, 5
    addi 5, 5, 16
    stxvd2x 51, 0, 5
    addi 5, 5, 16
    stxvd2x 52, 0, 5
    addi 5, 5, 16
    stxvd2x 53, 0, 5
    addi 5, 5, 16
    stxvd2x 54, 0, 5
    addi 5, 5, 16
    stxvd2x 55, 0, 5
    addi 5, 5, 16
    stxvd2x 56, 0, 5
    addi 5, 5, 16
    stxvd2x 57, 0, 5
    addi 5, 5, 16
    stxvd2x 58, 0, 5
    addi 5, 5, 16
    stxvd2x 59, 0, 5
    addi 5, 5, 16
    stxvd2x 60, 0, 5
    addi 5, 5, 16
    stxvd2x 61, 0, 5
    addi 5, 5, 16
    stxvd2x 62, 0, 5
    addi 5, 5, 16
    stxvd2x 63, 0, 5
    mffs 0
    stfd 0, 184(3)
    mfvscr 0
    mfvsrwz 7, 0
    stw 7, 192(3)
    mfspr 0, 256
    std 0, 200(3)

    /* State of the incoming context, in reverse order. */
    lfd 0, 184(4)
    mtfsf 0xff, 0
    lwz 7, 192(4)
    mtvsrwz 0, 7
    mtvscr 0
    ld 0, 200(4)
    mtspr 256, 0
    addi 5, 4, 208
    lxvd2x 0, 0, 5
    addi 5, 5, 16
    lxvd2x 1, 0, 5
    addi 5, 5, 16
    lxvd2x 2, 0, 5
    addi 5, 5, 16
    lxvd2x 3, 0, 5
    addi 5, 5, 16
    lxvd2x 4, 0, 5
    addi 5, 5, 16
    lxvd2x 5, 0, 5
    addi 5, 5, 16
    lxvd2x 6, 0, 5
    addi 5, 5, 16
    lxvd2x 7, 0, 5
    addi 5, 5, 16
    lxvd2x 8, 0, 5
    addi 5, 5, 16
    lxvd2x 9, 0, 5
    addi 5, 5, 16
    lxvd2x 10, 0, 5
    addi 5, 5, 16
    lxvd2x 11, 0, 5
    addi 5, 5, 16
    lxvd2x 12, 0, 5
    addi 5, 5, 16
    lxvd2x 13, 0, 5
    addi 5, 5, 16
    lxvd2x 14, 0, 5
    addi 5, 5, 16
    lxvd2x 15, 0, 5
    addi 5, 5, 16
    lxvd2x 16, 0, 5
    addi 5, 5, 16
    lxvd2x 17, 0, 5
    addi 5, 5, 16
    lxvd2x 18, 0, 5
    addi 5, 5, 16
    lxvd2x 19, 0, 5
    addi 5, 5, 16
    lxvd2x 20, 0, 5
    addi 5, 5, 16
    lxvd2x 21, 0, 5
    addi 5, 5, 16
    lxvd2x 22, 0, 5
    addi 5, 5, 16
    lxvd2x 23, 0, 5
    addi 5, 5, 16
    lxvd2x 24, 0, 5
    addi 5, 5, 16
    lxvd2x 25, 0, 5
    addi 5, 5, 16
    lxvd2x 26, 0, 5
    addi 5, 5, 16
    lxvd2x 27, 0, 5
    addi 5, 5, 16
    lxvd2x 28, 0, 5
    addi 5, 5, 16
    lxvd2x 29, 0, 5
    addi 5, 5, 16
    lxvd2x 30, 0, 5
    addi 5, 5, 16
    lxvd2x 31, 0, 5
    addi 5, 5, 16
    lxvd2x 32, 0, 5
    addi 5, 5, 16
    lxvd2x 33, 0, 5
    addi 5, 5, 16
    lxvd2x 34, 0, 5
    addi 5, 5, 16
    lxvd2x 35, 0, 5
    addi 5, 5, 16
    lxvd2x 36, 0, 5
    addi 5, 5, 16
    lxvd2x 37, 0, 5
    addi 5, 5, 16
    lxvd2x 38, 0, 5
    addi 5, 5, 16
    lxvd2x 39, 0, 5
    addi 5, 5, 16
    lxvd2x 40, 0, 5
    addi 5, 5, 16
    lxvd2x 41, 0, 5
    addi 5, 5, 16
    lxvd2x 42, 0, 5
    addi 5, 5, 16
    lxvd2x 43, 0, 5
    addi 5, 5, 16
    lxvd2x 44, 0, 5
    addi 5, 5, 16
    lxvd2x 45, 0, 5
    addi 5, 5, 16
    lxvd2x 46, 0, 5
    addi 5, 5, 16
    lxvd2x 47, 0, 5
    addi 5, 5, 16
    lxvd2x 48, 0, 5
    addi 5, 5, 16
    lxvd2x 49, 0, 5
    addi 5, 5, 16
    lxvd2x 50, 0, 5
    addi 5, 5, 16
    lxvd2x 51, 0, 5
    addi 5, 5, 16
    lxvd2x 52, 0, 5
    addi 5, 5, 16
    lxvd2x 53, 0, 5
    addi 5, 5, 16
    lxvd2x 54, 0, 5
    addi 5, 5, 16
    lxvd2x 55, 0, 5
    addi 5, 5, 16
    lxvd2x 56, 0, 5
    addi 5, 5, 16
    lxvd2x 57, 0, 5
    addi 5, 5, 16
    lxvd2x 58, 0, 5
    addi 5, 5, 16
    lxvd2x 59, 0, 5
    addi 5, 5, 16
    lxvd2x 60, 0, 5
    addi 5, 5, 16
    lxvd2x 61, 0, 5
    addi 5, 5, 16
    lxvd2x 62, 0, 5
    addi 5, 5, 16
    lxvd2x 63, 0, 5
    mtmsr 6
    isync

    ld 1, 0(4)
    ld 2, 8(4)
    ld 13, 16(4)
    ld 14, 24(4)
    ld 15, 32(4)
    ld 16, 40(4)
    ld 17, 48(4)
    ld 18, 56(4)
    ld 19, 64(4)
    ld 20, 72(4)
    ld 21, 80(4)
    ld 22, 88(4)
    ld 23, 96(4)
    ld 24, 104(4)
    ld 25, 112(4)
    ld 26, 120(4)
    ld 27, 128(4)
    ld 28, 136(4)
    ld 29, 144(4)
    ld 30, 152(4)
    ld 31, 160(4)
    ld 0, 168(4)
    mtlr 0
    /* A zero link register would jump to the reset vector; catch the
       corrupted context here instead of executing firmware IVT code. */
    cmpdi 0, 0
    beq 9f
    ld 0, 176(4)
    mtcrf 0xff, 0
    /* Mirror the save: resume with this context's own rfid state. */
    ld 0, 1256(4)
    mtsrr0 0
    ld 0, 1264(4)
    mtsrr1 0
    blr
9:
    trap
    .size context_switch, . - context_switch

/*
 * Snapshot the live FP/vector register file into a context slot.
 * context_prepare_fork runs inside the parent's syscall with the parent's
 * user state still live (the kernel is soft-float and never touches
 * FPR/VSR), so this is exactly the register file a forked child inherits.
 * Same MSR dance as context_switch: enable FP/VEC/VSX with EE masked, then
 * restore the caller's MSR.  Volatile GPRs only (r0, r5, r6, r7).
 */
    .globl astia_ppc64_context_snapshot_fp
    .type astia_ppc64_context_snapshot_fp, @function
astia_ppc64_context_snapshot_fp:
    mfmsr 6
    ori 5, 6, 0x2000
    oris 5, 5, 0x0280
    rlwinm 5, 5, 0, 17, 15
    mtmsrd 5
    isync
    addi 5, 3, 208
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63
    stxvd2x \n, 0, 5
    addi 5, 5, 16
    .endr
    mffs 0
    stfd 0, 184(3)
    mfvscr 0
    mfvsrwz 7, 0
    stw 7, 192(3)
    mfspr 0, 256
    std 0, 200(3)
    /* mffs/mfvscr clobbered f0/v0; give the parent back the register
       file we just snapshotted (VSR0 holds both). */
    addi 5, 3, 208
    lxvd2x 0, 0, 5
    mtmsrd 6
    isync
    blr
    .size astia_ppc64_context_snapshot_fp, . - astia_ppc64_context_snapshot_fp

/*
 * First entry of a fresh context: r14 carries the entry point.
 * context_switch has already restored the new stack and TOC.
 */
    .globl astia_ppc64_context_start
    .type astia_ppc64_context_start, @function
astia_ppc64_context_start:
    cmpdi 14, 0
    beq 1f
    /* ELFv2 global entry computes its TOC from r12: an indirect branch must
       leave the target address there, exactly like a PLT call would. */
    mr 12, 14
    /* The callee owns the caller's 32-byte linkage area (it saves LR at
       sp+16), and this is the first frame on the stack: carve that area out
       so the prologue cannot write past the stack top into the next heap
       block. */
    addi 1, 1, -32
    mtctr 14
    bctr
1:
    trap
    .size astia_ppc64_context_start, . - astia_ppc64_context_start

/*
 * First entry of a fresh user context.  r14 points at the user image on the
 * kernel stack (see port.cpp): r0..r31, cr, lr, ctr, xer, srr0, srr1.
 */
    .globl astia_ppc64_user_bootstrap
    .type astia_ppc64_user_bootstrap, @function
astia_ppc64_user_bootstrap:
    /* r14 is the image.  The C call below needs a real caller frame, so
       give it 96 bytes BELOW the image: its linkage area saves LR at +16,
       which would otherwise overwrite image GPR2. */
    addi 1, 14, -96
    /* r14 must really point at a prepared user image: a context whose r14
       and LR were crossed would otherwise interpret arbitrary kernel memory
       as srr0/srr1.  r0/r5 are reloaded from the image below and CR is loaded
       later, so both are safe scratch here. */
    lwz 0, 8*38(14)
    lis 5, 0x4150
    ori 5, 5, 0x5036
    cmpw 0, 5
    beq 1f
    .long 0x7fe00008 /* trap */
1:
    /* The rfid invariant needs a C call; LR/r3/r4 are reloaded from the
       image below. */
    ld 3, 8*36(14)
    ld 4, 8*37(14)
    bl astia_ppc64_check_return
    mr 1, 14
    ld 0, 8*32(1)
    mtcrf 0xff, 0
    ld 0, 8*33(1)
    mtlr 0
    ld 0, 8*34(1)
    mtctr 0
    ld 0, 8*35(1)
    mtxer 0
    ld 0, 8*36(1)
    mtsrr0 0
    ld 0, 8*37(1)
    mtsrr1 0
    ld 2, 8*2(1)
    ld 13, 8*13(1)
    ld 3, 8*3(1)
    ld 4, 8*4(1)
    ld 5, 8*5(1)
    ld 6, 8*6(1)
    ld 7, 8*7(1)
    ld 8, 8*8(1)
    ld 9, 8*9(1)
    ld 10, 8*10(1)
    ld 11, 8*11(1)
    ld 12, 8*12(1)
    ld 14, 8*14(1)
    ld 15, 8*15(1)
    ld 16, 8*16(1)
    ld 17, 8*17(1)
    ld 18, 8*18(1)
    ld 19, 8*19(1)
    ld 20, 8*20(1)
    ld 21, 8*21(1)
    ld 22, 8*22(1)
    ld 23, 8*23(1)
    ld 24, 8*24(1)
    ld 25, 8*25(1)
    ld 26, 8*26(1)
    ld 27, 8*27(1)
    ld 28, 8*28(1)
    ld 29, 8*29(1)
    ld 30, 8*30(1)
    ld 31, 8*31(1)
    ld 0, 8*0(1)
    ld 1, 8*1(1)
    rfid
    .size astia_ppc64_user_bootstrap, . - astia_ppc64_user_bootstrap
