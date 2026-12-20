/*
 * Exec FP-leak probe: the parent leaves st0 = 1.0 and execs this image.  A
 * kernel that does not reset the floating-point file at the exec boundary
 * hands the old registers to the new image, so st0 is still 1.0 here and the
 * child exits 0x60; a clean exec leaves the x87 stack empty and the popped
 * value is the indefinite NaN, so it exits 0x61.
 */
    .text
    .globl _start
_start:
    subl $12, %esp
    fstpt (%esp)              /* store st0 (empty stack: indefinite) and pop */

    cmpl $0x80000000, 4(%esp)
    jne clean
    cmpw $0x3fff, 8(%esp)
    jne clean
    movl $0x60, %ebx         /* leaked the parent's 1.0 */
    jmp exit
clean:
    movl $0x61, %ebx
exit:
    movl $8, %eax            /* SYS_EXIT */
    int $0x80
1:  jmp 1b
