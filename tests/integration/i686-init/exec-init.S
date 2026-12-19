/*
 * Minimal static i686 /sbin/init for the exec-rollback smoke: it execs a
 * dynamic payload whose PT_INTERP is missing.  The exec must fail with
 * ENOEXEC and leave this image running, so the init exits with the errno -
 * a kernel that adopted the half-loaded address space would crash instead
 * (issue #569).
 */
    .text
    .globl _start
_start:
    movl $24, %eax          /* SYS_EXECVE */
    movl $exec_path, %ebx
    xorl %ecx, %ecx         /* argv = NULL */
    xorl %edx, %edx         /* envp = NULL */
    int $0x80

    /* Failure path: eax = -errno, which must be -ENOEXEC. */
    cmpl $-8, %eax
    jne bad_errno

    /* Leave a known value in st0, then exec the FP probe child: a kernel
       that does not reset the FP file at the exec boundary leaks it. */
    fld1

    movl $24, %eax          /* SYS_EXECVE */
    movl $child_path, %ebx
    xorl %ecx, %ecx
    xorl %edx, %edx
    int $0x80

bad_errno:
    movl $0x62, %ebx
    movl $8, %eax          /* SYS_EXIT */
    int $0x80
1:  jmp 1b

    .section .rodata
exec_path:
    .asciz "/sbin/bad-interp"
child_path:
    .asciz "/sbin/fp-child"
