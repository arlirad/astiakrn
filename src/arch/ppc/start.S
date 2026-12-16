/*
 * QEMU ppce500 direct ELF entry for the PowerPC early boot stage.
 *
 * QEMU jumps to the ELF entry with r3 holding the device-tree pointer and no
 * usable stack.  This entry preserves r3, clears .bss, establishes the stage
 * stack and calls the C++ entry.  Translation is still off: the C++ stage
 * parses the DTB from r3 before programming the e500 TLB1.
 */

.section .text.boot, "ax"
.p2align 2
.global _start
.type _start, @function
_start:
    mr %r11, %r3

    lis %r4, __bss_start@ha
    addi %r4, %r4, __bss_start@l
    lis %r5, __bss_end@ha
    addi %r5, %r5, __bss_end@l
    li %r6, 0
1:
    cmplw %r4, %r5
    bge 2f
    stw %r6, 0(%r4)
    addi %r4, %r4, 4
    b 1b
2:
    lis %r1, __stack_top@ha
    addi %r1, %r1, __stack_top@l

    mr %r3, %r11
    bl astia_ppc_early_main
3:
    b 3b
.size _start, . - _start
