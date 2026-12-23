#pragma once

/* Raw six-argument trap for N64: the syscall number goes in $v0 and the
 * arguments in $a0-$a3 plus $a4/$a5.  Under the N64 ABI $8/$9 are the a4/a5
 * argument registers (the O32 assembler calls the same registers $t0/$t1),
 * so all six arguments stay in registers - there are no stack argument slots
 * as in O32.
 *
 * The MIPS64 bring-up does not enter user mode yet; this is the userspace ABI
 * header the libc will use once user entry lands.
 *
 * The module build compiles kernel modules with the host compiler, so the
 * trap is only emitted when the translation unit really targets MIPS; the
 * host build gets a compiling stub.
 *
 * Register contract across the trap (astiakrn#865):
 * - Preserved: the ordinary return restores the whole register file from
 *   the frame (restore_frame, src/arch/mips64/vectors.S), including
 *   $s0-$s7, $gp, $sp, $fp and $ra; $v0 carries the result.  The syscall
 *   writeback rewrites $v0, $a0-$a3, $a4/$a5, $s0-$s7 and the image-owned
 *   sp/fp/ra/t9/userlocal/epc/status.
 * - Clobbered: $1, $3, $10-$15, $24, $25 (declared, matching the libc
 *   mirror) - the sigreturn image does not carry all of them ($25 is
 *   carried, $24 is not), so the set is conservative, not exact.  $26/$27
 *   (k0/k1) are reserved and never saved.  The clobbers matter even though
 *   the return path restores the frame: astia_raw6 is static inline, so an
 *   inlined caller can keep a value live across the trap in one of them
 *   (the astiakrn#1248 class).  memory is declared as well. */
#if defined(__mips__)
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    register long v0 __asm__("v0") = nr;
    register long r4 __asm__("a0") = a0;
    register long r5 __asm__("a1") = a1;
    register long r6 __asm__("a2") = a2;
    register long r7 __asm__("a3") = a3;
    register long r8 __asm__("a4") = a4;
    register long r9 __asm__("a5") = a5;

    __asm__ volatile("syscall"
                     : "+r"(v0)
                     : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8), "r"(r9)
                     : "$1", "$3", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25",
                       "memory");

    return v0;
}
#else
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    (void) nr;
    (void) a0;
    (void) a1;
    (void) a2;
    (void) a3;
    (void) a4;
    (void) a5;

    return -1;
}
#endif
