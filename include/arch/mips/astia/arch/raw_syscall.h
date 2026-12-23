#pragma once

/* Raw six-argument trap for O32: the syscall number goes in $v0, the first
 * four arguments in $a0-$a3, and the remaining two at 16($sp) and 20($sp).
 * The kernel returns the result in $v0 and the error indicator in $v1.
 *
 * O32 places the fifth and sixth arguments of a call in the caller's stack
 * argument slots, so the trap reserves 32 bytes and stores them at
 * 16($sp)/20($sp) exactly where the kernel reads them.
 *
 * Register contract across the trap (astiakrn#865):
 * - Preserved: the callee-saved $s0-$s7, $gp, $sp, $fp and $ra are restored
 *   by the trap return.  $a0-$a3 are in-out: arguments on entry, rewritten
 *   by the syscall writeback on return.  $v0 carries the result.
 * - Clobbered: $1, $3, $8-$15, $24, $25 (declared), hi/lo and memory. */
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    register long v0 __asm__("$2") = nr;
    register long r4 __asm__("$4") = a0;
    register long r5 __asm__("$5") = a1;
    register long r6 __asm__("$6") = a2;
    register long r7 __asm__("$7") = a3;

    __asm__ volatile("addiu $sp, $sp, -32\n\t"
                     "sw %5, 16($sp)\n\t"
                     "sw %6, 20($sp)\n\t"
                     "syscall\n\t"
                     "addiu $sp, $sp, 32"
                     : "+r"(v0), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                     : "r"(a4), "r"(a5)
                     : "$1", "$3", "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15",
                       "$24", "$25", "hi", "lo", "memory");

    return v0;
}
