/*
 * ARMv7-A exception vector table and entry stubs.
 *
 * The table occupies eight consecutive words at a 32-byte boundary and is
 * installed through VBAR.  Synchronous exceptions have no initialized stack in
 * their banked modes, so their stubs switch to the supervisor stack before
 * calling the C stage.  IRQ entry saves the interrupted context on the
 * supervisor stack with SRSDB and returns with RFEIA.
 */

.syntax unified
.arm

.section .vectors, "ax"
.align 5
.global __vector_table
.type __vector_table, %function
__vector_table:
    b armv7_vector_reset
    b armv7_vector_undefined
    b armv7_vector_svc
    b armv7_vector_prefetch
    b armv7_vector_data
    b armv7_vector_reserved
    b armv7_vector_irq
    b armv7_vector_fiq
.size __vector_table, . - __vector_table

/* kind values match the C-side decoder: 0 reset, 1 undefined, 2 svc,
   3 prefetch abort, 4 data abort, 5 reserved, 6 irq, 7 fiq. */

armv7_vector_reset:
    mov r0, #0
    mov r1, lr
    cps #0x13
    b armv7_exception_report

armv7_vector_undefined:
    mov r0, #1
    mov r1, lr
    cps #0x13
    b armv7_exception_report

armv7_vector_svc:
    /* SVC from supervisor mode: save return state and the shared registers,
       run the C dispatch, and return through RFEIA. */
    srsdb sp!, #0x13
    cps #0x13
    push {r0-r12, lr}
    mov r0, sp
    bl armv7_svc_dispatch
    pop {r0-r12, lr}
    rfeia sp!

armv7_vector_prefetch:
    mov r0, #3
    mov r1, lr
    cps #0x13
    b armv7_exception_report

armv7_vector_data:
    mov r0, #4
    mov r1, lr
    cps #0x13
    b armv7_exception_report

armv7_vector_reserved:
    mov r0, #5
    mov r1, lr
    cps #0x13
    b armv7_exception_report

armv7_vector_irq:
    /* IRQ return address is the interrupted instruction plus four. */
    sub lr, lr, #4
    srsdb sp!, #0x13
    cps #0x13
    push {r0-r12, lr}
    mov r0, sp
    bl armv7_irq_dispatch
    pop {r0-r12, lr}
    rfeia sp!

armv7_vector_fiq:
    mov r0, #7
    mov r1, lr
    cps #0x13
    b armv7_exception_report
