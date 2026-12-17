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
 *   0  interrupted r1      4  r0       8  exception number
 *   12 CR                 16  LR      20  XER
 *   24 r2 ... 64 r12      68..79 reserved
 */
.set ASTIA_FRAME_SIZE, 80

.macro ASTIA_VECTOR number
    .p2align 4
    .global ppc_vector_\number
ppc_vector_\number:
    stwu %r1, -ASTIA_FRAME_SIZE(%r1)
    stw %r0, 4(%r1)
    li %r0, \number
    stw %r0, 8(%r1)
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
 *   32..55 r3..r8          56..95 r14..r23          96..111 padding
 * SPRG0/SPRG1 are scratch: this port reserves them for the trap path.
 * ------------------------------------------------------------------------ */
.set SYSCALL_SP,     8
.set SYSCALL_NR,     12
.set SYSCALL_SRR0,   16
.set SYSCALL_SRR1,   20
.set SYSCALL_CR,     24
.set SYSCALL_LR,     28
.set SYSCALL_ARGS,   32
.set SYSCALL_CALLEE, 56
.set SYSCALL_FRAME_SIZE, 112

.set SPRG0, 272
.set SPRG1, 273

.p2align 4
.global ppc_vector_8
ppc_vector_8:
    mtspr SPRG0, %r1
    mtspr SPRG1, %r0
    lis %r1, ppc_syscall_stack_top@ha
    lwz %r1, ppc_syscall_stack_top@l(%r1)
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

    mr %r3, %r1
    bl ppc_syscall_entry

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
    mfcr %r0
    stw %r0, 12(%r1)
    mflr %r0
    stw %r0, 16(%r1)
    mfxer %r0
    stw %r0, 20(%r1)
    stw %r2, 24(%r1)
    stw %r3, 28(%r1)
    stw %r4, 32(%r1)
    stw %r5, 36(%r1)
    stw %r6, 40(%r1)
    stw %r7, 44(%r1)
    stw %r8, 48(%r1)
    stw %r9, 52(%r1)
    stw %r10, 56(%r1)
    stw %r11, 60(%r1)
    stw %r12, 64(%r1)

    mr %r3, %r1
    bl ppc_exception_dispatch

    lwz %r0, 12(%r1)
    mtcrf 255, %r0
    lwz %r0, 16(%r1)
    mtlr %r0
    lwz %r0, 20(%r1)
    mtxer %r0
    lwz %r2, 24(%r1)
    lwz %r3, 28(%r1)
    lwz %r4, 32(%r1)
    lwz %r5, 36(%r1)
    lwz %r6, 40(%r1)
    lwz %r7, 44(%r1)
    lwz %r8, 48(%r1)
    lwz %r9, 52(%r1)
    lwz %r10, 56(%r1)
    lwz %r11, 60(%r1)
    lwz %r12, 64(%r1)
    lwz %r0, 4(%r1)
    addi %r1, %r1, ASTIA_FRAME_SIZE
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
