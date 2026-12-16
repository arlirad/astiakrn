/*
 * ARMv7-A exception vector table and entry stubs.
 *
 * The table occupies eight consecutive words at a 32-byte boundary and is
 * installed through VBAR.  Synchronous exceptions have no initialized stack in
 * their banked modes, so their stubs switch to the supervisor stack before
 * calling the C stage.  IRQ and SVC entries save the interrupted context on
 * the supervisor stack with SRSDB and return with RFEIA.
 *
 * The saved frame is: r0-r12, lr, usr_sp, usr_lr, pc, cpsr (18 words).  The
 * banked user stack and link register are captured through SYS mode so the
 * signal path can inspect and rewrite them; they are restored on return.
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

armv7_vector_fiq:
    mov r0, #7
    mov r1, lr
    cps #0x13
    b armv7_exception_report

/* Capture the banked user sp/lr when the interrupted context was USR; the
   two words keep the frame size constant otherwise.  Clobbers r0-r2, which
   are already saved. */
.macro capture_user_state
    mrs r0, spsr
    and r0, r0, #0x1f
    cmp r0, #0x10
    bne 1f
    cps #0x1f
    mov r1, sp
    mov r2, lr
    cps #0x13
    b 2f
1:
    mov r1, #0
    mov r2, #0
2:
    push {r1, r2}
.endm

armv7_vector_svc:
    srsdb sp!, #0x13
    cps #0x13
    push {r0-r12, lr}
    capture_user_state
    mov r0, sp
    bl armv7_svc_dispatch
    b armv7_exception_return

armv7_vector_irq:
    /* IRQ return address is the interrupted instruction plus four. */
    sub lr, lr, #4
    srsdb sp!, #0x13
    cps #0x13
    push {r0-r12, lr}
    capture_user_state
    mov r0, sp
    bl armv7_irq_dispatch

armv7_exception_return:
    /* Install a rewritten banked user stack/link register before returning
       (the signal path changes them; ordinary entries restore the captured
       values unchanged). */
    ldr r1, [sp, #56]
    ldr r2, [sp, #60]
    cmp r1, #0
    beq 3f
    cps #0x1f
    mov sp, r1
    cps #0x13
3:
    cmp r2, #0
    beq 4f
    cps #0x1f
    mov lr, r2
    cps #0x13
4:
    pop {r0-r12, lr}
    rfeia sp!
