/*
 * ARMv7-A exception vector table and entry stubs.
 *
 * The table occupies eight consecutive words at a 32-byte boundary and is
 * installed through VBAR.  Synchronous exceptions have no initialized stack in
 * their banked modes, so their stubs switch to the supervisor stack before
 * calling the C stage.  Synchronous and IRQ entry save the interrupted context
 * on the supervisor stack with SRSDB and return with RFEIA.
 *
 * Saved frame (astia::arch::armv7::exception_frame, 0x40 bytes):
 *   sp+0x00 r0     sp+0x04 r1     sp+0x08 r2     sp+0x0c r3
 *   sp+0x10 r4     sp+0x14 r5     sp+0x18 r6     sp+0x1c r7
 *   sp+0x20 r8     sp+0x24 r9     sp+0x28 r10    sp+0x2c r11
 *   sp+0x30 r12    sp+0x34 lr     sp+0x38 pc     sp+0x3c cpsr
 *
 * r7 is the syscall number of the frozen userspace ABI (svc #0, arguments in
 * r0-r5, result in r0); the C entry reads it out of the saved frame.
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
    /* Undefined instruction: LR is the undefined instruction plus four
       (the port is ARM-state only).  A trapped VFP exception arrives here
       too, with FPEXC.EX set: the dispatcher clears it and signals SIGFPE
       (a plain undefined instruction gets SIGILL).  Save the interrupted
       context so the dispatcher can deliver the fault as a signal; RFEIA
       returns to the handler or the SVC stub's frame is abandoned when the
       thread dies. */
    sub lr, lr, #4
    srsdb sp!, #0x13
    cps #0x13
    push {r0-r12, lr}
    mov r0, sp
    bl armv7_undefined_dispatch
    pop {r0-r12, lr}
    rfeia sp!

armv7_vector_svc:
    /* SVC from user or supervisor mode.  SRSDB stores the return pc/cpsr on
       the supervisor stack, then the shared registers r0-r12 and the banked
       lr are pushed over it.  The C stage may rewrite the frame in place
       (syscall result in r0, signal resume point in pc/cpsr); RFEIA restores
       the saved mode either way. */
    srsdb sp!, #0x13
    cps #0x13
    push {r0-r12, lr}
    mov r0, sp
    bl armv7_svc_dispatch
    pop {r0-r12, lr}
    rfeia sp!

armv7_vector_prefetch:
    /* Prefetch abort: LR is the aborted instruction plus four (ARM state).
       Same frame and return path as the data abort. */
    sub lr, lr, #4
    srsdb sp!, #0x13
    cps #0x13
    push {r0-r12, lr}
    mov r0, sp
    bl armv7_prefetch_abort_dispatch
    pop {r0-r12, lr}
    rfeia sp!

armv7_vector_data:
    /* Data abort: LR is the faulting instruction plus eight.  Save the
       retry address so the dispatcher can repair the fault (lazy stack,
       CoW) and resume the instruction through RFEIA. */
    sub lr, lr, #8
    srsdb sp!, #0x13
    cps #0x13
    push {r0-r12, lr}
    mov r0, sp
    bl armv7_data_abort_dispatch
    pop {r0-r12, lr}
    rfeia sp!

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
