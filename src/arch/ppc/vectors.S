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
ASTIA_VECTOR 8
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
