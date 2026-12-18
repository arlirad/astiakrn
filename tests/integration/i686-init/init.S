/*
 * Minimal static i686 /sbin/init for the fault-path smoke: it dereferences an
 * unmapped address in ring 3.  A kernel that only queues the fatal signal and
 * returns retries the faulting instruction forever (issue #407); the correct
 * behavior is one fault and termination with SIGSEGV.
 */
    .text
    .globl _start
_start:
    movl $0xdeadbe00, %eax
    movl (%eax), %ebx
1:  jmp 1b
