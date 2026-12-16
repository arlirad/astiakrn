/*
 * QEMU virt direct ELF entry for the ARMv7-A early boot stage.
 *
 * QEMU treats an ELF -kernel image as bare metal: it jumps to the ELF entry
 * without a firmware reset, so no stack is supplied.  The boot protocol leaves
 * the DTB hint in r2 (and historically r0/r1 from the ARM Linux convention);
 * this entry preserves them, clears .bss, establishes the stage stack and
 * calls the C++ stage entry.  The C++ stage validates the DTB itself instead
 * of trusting the hint.
 */

.syntax unified
.arm
.section .text.boot, "ax"
.align 4
.global _start
.type _start, %function
_start:
    mov r4, r0
    mov r5, r1
    mov r6, r2

    /* Clear .bss before any C code runs. */
    ldr r1, =__bss_start
    ldr r2, =__bss_end
    mov r3, #0
1:
    cmp r1, r2
    bhs 2f
    str r3, [r1], #4
    b 1b
2:

    /* The stage owns one supervisor stack; IRQ/FIQ/abort modes borrow it
       until the exception entry paths get their own stacks. */
    ldr sp, =__stack_top

    mov r0, r6
    mov r1, r5
    mov r2, r4
    bl astia_armv7_early_main
3:
    wfi
    b 3b
    .ltorg
.size _start, . - _start
