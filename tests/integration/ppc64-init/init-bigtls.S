/*
 * Minimal static PPC64 ELFv2 /sbin/init carrying a TLS image larger than the
 * 0x7000 thread-pointer bias.  The kernel must reject the image cleanly (the
 * TCB self-pointer would otherwise overlap the TLS data) instead of loading
 * it and corrupting the block; the smoke asserts the rejection.
 */
    .section .tbss,"awT",@nobits
    .globl big_tls
    .type big_tls, @object
big_tls:
    .space 0x8000
    .size big_tls, 0x8000

    .text
    .globl _start
    .type _start, @function
_start:
    li 0, 10          /* SYS_GETPID */
    sc
    li 0, 8           /* SYS_EXIT */
    li 3, 0x5a
    sc
1:  b 1b
    .size _start, . - _start
