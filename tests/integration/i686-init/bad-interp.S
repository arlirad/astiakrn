/*
 * A dynamic i686 payload whose PT_INTERP names a missing interpreter: the
 * exec must fail cleanly instead of leaving the caller on a half-loaded
 * address space (issue #569).
 */
    .text
    .globl _start
_start:
1:  jmp 1b
