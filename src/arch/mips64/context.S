/*
 * MIPS64 (n64) cooperative context switch.
 *
 * The C++ side owns the layout (src/arch/mips64/context.hpp):
 *
 *   0x00 s0  0x08 s1  0x10 s2  0x18 s3
 *   0x20 s4  0x28 s5  0x30 s6  0x38 s7
 *   0x40 fp  0x48 ra  0x50 sp  0x58 status
 *   0x60 hi  0x68 lo
 *   0xa8 f0 ... 0x1a8 fcsr  (the 32 n64 CP1 registers + FCSR)
 *
 * Only s0-s7/fp/ra are callee-saved across an n64 call; SP is switched
 * explicitly and Status is carried with the context so interrupt masking
 * survives a switch.  HI/LO are saved for switches taken from an exception.
 * The CP1 register file belongs to the user image: the kernel is soft-float,
 * so it is saved and restored eagerly for every switch, with CU1 opened just
 * long enough to reach the registers.
 */

    .set noreorder
    .set noat

    .equ CONTEXT_S0,     0x00
    .equ CONTEXT_S1,     0x08
    .equ CONTEXT_S2,     0x10
    .equ CONTEXT_S3,     0x18
    .equ CONTEXT_S4,     0x20
    .equ CONTEXT_S5,     0x28
    .equ CONTEXT_S6,     0x30
    .equ CONTEXT_S7,     0x38
    .equ CONTEXT_FP,     0x40
    .equ CONTEXT_RA,     0x48
    .equ CONTEXT_SP,     0x50
    .equ CONTEXT_STATUS, 0x58
    .equ CONTEXT_HI,        0x60
    .equ CONTEXT_LO,        0x68
    .equ CONTEXT_USERLOCAL, 0x70
    .equ CONTEXT_EPC,       0x78
    .equ CONTEXT_CAUSE,     0x80
    .equ CONTEXT_ERROREPC,  0x88
    .equ CONTEXT_GP,        0x90
    .equ CONTEXT_TRAP_DEPTH, 0x98
    .equ CONTEXT_TRAP_STACK, 0xa0
    .equ CONTEXT_F0,       0xa8
    .equ CONTEXT_FCSR,     0x1a8

    .text
    .balign 16
    .globl context_switch
    .type context_switch, @function
context_switch:
    sd      $16, CONTEXT_S0($4)
    sd      $17, CONTEXT_S1($4)
    sd      $18, CONTEXT_S2($4)
    sd      $19, CONTEXT_S3($4)
    sd      $20, CONTEXT_S4($4)
    sd      $21, CONTEXT_S5($4)
    sd      $22, CONTEXT_S6($4)
    sd      $23, CONTEXT_S7($4)
    sd      $30, CONTEXT_FP($4)
    sd      $31, CONTEXT_RA($4)
    sd      $29, CONTEXT_SP($4)

    mfc0    $8, $12
    sd      $8, CONTEXT_STATUS($4)
    /* CP1 is reachable only with CU1 set; the target status restored at the
       end of the switch puts the gate back to its saved value. */
    dla     $10, astia_mips64_fpu_present
    lw      $10, 0($10)
    beqz    $10, 1f
    nop
    lui     $10, 0x2000
    or      $8, $8, $10
    mtc0    $8, $12
    ehb
    .set hardfloat
    .set fp=64
    sdc1    $f0,  CONTEXT_F0+0x00($4)
    sdc1    $f1,  CONTEXT_F0+0x08($4)
    sdc1    $f2,  CONTEXT_F0+0x10($4)
    sdc1    $f3,  CONTEXT_F0+0x18($4)
    sdc1    $f4,  CONTEXT_F0+0x20($4)
    sdc1    $f5,  CONTEXT_F0+0x28($4)
    sdc1    $f6,  CONTEXT_F0+0x30($4)
    sdc1    $f7,  CONTEXT_F0+0x38($4)
    sdc1    $f8,  CONTEXT_F0+0x40($4)
    sdc1    $f9,  CONTEXT_F0+0x48($4)
    sdc1    $f10, CONTEXT_F0+0x50($4)
    sdc1    $f11, CONTEXT_F0+0x58($4)
    sdc1    $f12, CONTEXT_F0+0x60($4)
    sdc1    $f13, CONTEXT_F0+0x68($4)
    sdc1    $f14, CONTEXT_F0+0x70($4)
    sdc1    $f15, CONTEXT_F0+0x78($4)
    sdc1    $f16, CONTEXT_F0+0x80($4)
    sdc1    $f17, CONTEXT_F0+0x88($4)
    sdc1    $f18, CONTEXT_F0+0x90($4)
    sdc1    $f19, CONTEXT_F0+0x98($4)
    sdc1    $f20, CONTEXT_F0+0xa0($4)
    sdc1    $f21, CONTEXT_F0+0xa8($4)
    sdc1    $f22, CONTEXT_F0+0xb0($4)
    sdc1    $f23, CONTEXT_F0+0xb8($4)
    sdc1    $f24, CONTEXT_F0+0xc0($4)
    sdc1    $f25, CONTEXT_F0+0xc8($4)
    sdc1    $f26, CONTEXT_F0+0xd0($4)
    sdc1    $f27, CONTEXT_F0+0xd8($4)
    sdc1    $f28, CONTEXT_F0+0xe0($4)
    sdc1    $f29, CONTEXT_F0+0xe8($4)
    sdc1    $f30, CONTEXT_F0+0xf0($4)
    sdc1    $f31, CONTEXT_F0+0xf8($4)
    cfc1    $8, $31
    sw      $8, CONTEXT_FCSR($4)
    .set softfloat
1:
    mfhi    $8
    sd      $8, CONTEXT_HI($4)
    mflo    $8
    sd      $8, CONTEXT_LO($4)
    mfc0    $8, $4, 2
    sd      $8, CONTEXT_USERLOCAL($4)
    dmfc0   $8, $14
    sd      $8, CONTEXT_EPC($4)
    mfc0    $8, $13
    sd      $8, CONTEXT_CAUSE($4)
    dmfc0   $8, $30
    sd      $8, CONTEXT_ERROREPC($4)
    sd      $28, CONTEXT_GP($4)

    /* Trap depth travels with the thread; the stack top is diagnostic. */
    dla     $8, astia_mips64_trap_depth
    ld      $9, 0($8)
    sd      $9, CONTEXT_TRAP_DEPTH($4)
    dla     $8, astia_mips64_kernel_stack_top
    ld      $9, 0($8)
    sd      $9, CONTEXT_TRAP_STACK($4)

    ld      $16, CONTEXT_S0($5)
    ld      $17, CONTEXT_S1($5)
    ld      $18, CONTEXT_S2($5)
    ld      $19, CONTEXT_S3($5)
    ld      $20, CONTEXT_S4($5)
    ld      $21, CONTEXT_S5($5)
    ld      $22, CONTEXT_S6($5)
    ld      $23, CONTEXT_S7($5)
    ld      $30, CONTEXT_FP($5)
    ld      $31, CONTEXT_RA($5)
    ld      $29, CONTEXT_SP($5)

    dla     $10, astia_mips64_fpu_present
    lw      $10, 0($10)
    beqz    $10, 2f
    nop
    .set hardfloat
    .set fp=64
    ldc1    $f0,  CONTEXT_F0+0x00($5)
    ldc1    $f1,  CONTEXT_F0+0x08($5)
    ldc1    $f2,  CONTEXT_F0+0x10($5)
    ldc1    $f3,  CONTEXT_F0+0x18($5)
    ldc1    $f4,  CONTEXT_F0+0x20($5)
    ldc1    $f5,  CONTEXT_F0+0x28($5)
    ldc1    $f6,  CONTEXT_F0+0x30($5)
    ldc1    $f7,  CONTEXT_F0+0x38($5)
    ldc1    $f8,  CONTEXT_F0+0x40($5)
    ldc1    $f9,  CONTEXT_F0+0x48($5)
    ldc1    $f10, CONTEXT_F0+0x50($5)
    ldc1    $f11, CONTEXT_F0+0x58($5)
    ldc1    $f12, CONTEXT_F0+0x60($5)
    ldc1    $f13, CONTEXT_F0+0x68($5)
    ldc1    $f14, CONTEXT_F0+0x70($5)
    ldc1    $f15, CONTEXT_F0+0x78($5)
    ldc1    $f16, CONTEXT_F0+0x80($5)
    ldc1    $f17, CONTEXT_F0+0x88($5)
    ldc1    $f18, CONTEXT_F0+0x90($5)
    ldc1    $f19, CONTEXT_F0+0x98($5)
    ldc1    $f20, CONTEXT_F0+0xa0($5)
    ldc1    $f21, CONTEXT_F0+0xa8($5)
    ldc1    $f22, CONTEXT_F0+0xb0($5)
    ldc1    $f23, CONTEXT_F0+0xb8($5)
    ldc1    $f24, CONTEXT_F0+0xc0($5)
    ldc1    $f25, CONTEXT_F0+0xc8($5)
    ldc1    $f26, CONTEXT_F0+0xd0($5)
    ldc1    $f27, CONTEXT_F0+0xd8($5)
    ldc1    $f28, CONTEXT_F0+0xe0($5)
    ldc1    $f29, CONTEXT_F0+0xe8($5)
    ldc1    $f30, CONTEXT_F0+0xf0($5)
    ldc1    $f31, CONTEXT_F0+0xf8($5)
    lw      $8, CONTEXT_FCSR($5)
    ctc1    $8, $31
    ehb
    .set softfloat
2:
    ld      $8, CONTEXT_STATUS($5)
    mtc0    $8, $12
    ld      $8, CONTEXT_HI($5)
    mthi    $8
    ld      $8, CONTEXT_LO($5)
    mtlo    $8
    ld      $8, CONTEXT_USERLOCAL($5)
    mtc0    $8, $4, 2
    ld      $8, CONTEXT_EPC($5)
    dmtc0   $8, $14
    ld      $8, CONTEXT_CAUSE($5)
    mtc0    $8, $13
    ld      $8, CONTEXT_ERROREPC($5)
    dmtc0   $8, $30
    ld      $28, CONTEXT_GP($5)

    ld      $9, CONTEXT_TRAP_DEPTH($5)
    dla     $8, astia_mips64_trap_depth
    sd      $9, 0($8)

    jr      $31
    nop
    .size context_switch, . - context_switch

/*
 * Snapshot the live CP1 register file into a context.  Used by fork, where
 * the parent is running and its FP state has not been switched out yet.
 */
    .balign 16
    .globl context_save_fp
    .type context_save_fp, @function
context_save_fp:
    dla     $10, astia_mips64_fpu_present
    lw      $10, 0($10)
    beqz    $10, 9f
    nop
    mfc0    $9, $12
    lui     $10, 0x2000
    or      $8, $9, $10
    mtc0    $8, $12
    ehb
    .set hardfloat
    .set fp=64
    sdc1    $f0,  CONTEXT_F0+0x00($4)
    sdc1    $f1,  CONTEXT_F0+0x08($4)
    sdc1    $f2,  CONTEXT_F0+0x10($4)
    sdc1    $f3,  CONTEXT_F0+0x18($4)
    sdc1    $f4,  CONTEXT_F0+0x20($4)
    sdc1    $f5,  CONTEXT_F0+0x28($4)
    sdc1    $f6,  CONTEXT_F0+0x30($4)
    sdc1    $f7,  CONTEXT_F0+0x38($4)
    sdc1    $f8,  CONTEXT_F0+0x40($4)
    sdc1    $f9,  CONTEXT_F0+0x48($4)
    sdc1    $f10, CONTEXT_F0+0x50($4)
    sdc1    $f11, CONTEXT_F0+0x58($4)
    sdc1    $f12, CONTEXT_F0+0x60($4)
    sdc1    $f13, CONTEXT_F0+0x68($4)
    sdc1    $f14, CONTEXT_F0+0x70($4)
    sdc1    $f15, CONTEXT_F0+0x78($4)
    sdc1    $f16, CONTEXT_F0+0x80($4)
    sdc1    $f17, CONTEXT_F0+0x88($4)
    sdc1    $f18, CONTEXT_F0+0x90($4)
    sdc1    $f19, CONTEXT_F0+0x98($4)
    sdc1    $f20, CONTEXT_F0+0xa0($4)
    sdc1    $f21, CONTEXT_F0+0xa8($4)
    sdc1    $f22, CONTEXT_F0+0xb0($4)
    sdc1    $f23, CONTEXT_F0+0xb8($4)
    sdc1    $f24, CONTEXT_F0+0xc0($4)
    sdc1    $f25, CONTEXT_F0+0xc8($4)
    sdc1    $f26, CONTEXT_F0+0xd0($4)
    sdc1    $f27, CONTEXT_F0+0xd8($4)
    sdc1    $f28, CONTEXT_F0+0xe0($4)
    sdc1    $f29, CONTEXT_F0+0xe8($4)
    sdc1    $f30, CONTEXT_F0+0xf0($4)
    sdc1    $f31, CONTEXT_F0+0xf8($4)
    cfc1    $8, $31
    sw      $8, CONTEXT_FCSR($4)
    .set softfloat
    mtc0    $9, $12
    ehb
9:
    jr      $31
    nop
    .size context_save_fp, . - context_save_fp

/*
 * First entry of a fresh kernel context.  context_prepare_kernel_entry stores
 * the entry point in s0 and its argument in s1; the bootstrap calls
 * entry(argument) and retires the context when it returns.
 */
    .balign 16
    .globl astia_mips64_context_bootstrap
    .type astia_mips64_context_bootstrap, @function
astia_mips64_context_bootstrap:
    move    $4, $17
    jalr    $16
    nop
    jal     astia_mips64_context_returned
    nop
1:
    b       1b
    nop
    .size astia_mips64_context_bootstrap, . - astia_mips64_context_bootstrap

/*
 * First entry of a fresh user context.  Staged in the callee-saved registers
 * by context_prepare_user_start:
 *   s0 = user entry   s1 = user stack   s2 = UserLocal (TLS)
 *   s3 = argument0    s4 = argument1
 * The bootstrap runs in kernel mode on the thread's kernel stack.  Status is
 * written with EXL set and KSU=user, so the CPU stays in kernel mode until
 * ERET clears EXL; SP is switched last, immediately before ERET.
 */
    .balign 16
    .globl astia_mips64_user_bootstrap
    .type astia_mips64_user_bootstrap, @function
astia_mips64_user_bootstrap:
    move    $4, $19                 /* a0 = argument0 */
    move    $5, $20                 /* a1 = argument1 */
    mtc0    $18, $4, 2              /* UserLocal = TLS base */
    mfc0    $8, $7                 /* HWRena */
    lui     $9, 0x2000             /* bit 29: UserLocal */
    or      $8, $8, $9
    mtc0    $8, $7
    ehb
    mtc0    $16, $14                /* EPC = user entry */
    move    $25, $16                /* t9 = entry: PIC prologue needs it for gp */
    li      $8, 0x20000033        /* EXL | CU1 (userspace FPU) | UX | KSU=user
                                    | IE: n64 needs 64-bit user instructions */
    mtc0    $8, $12
    ehb
    move    $29, $17               /* user stack, last */
    eret
    .size astia_mips64_user_bootstrap, . - astia_mips64_user_bootstrap

/*
 * First entry of a forked user context.  s0 points at the parent's n64 image
 * staged on this kernel stack by context_prepare_fork:
 *   0 mode  1 v0  2 v1  3 a0  4 a1  5 a2  6 a3  7 a4  8 a5
 *   9 epc  10 status  11 sp  12..19 s0-s7  20 fp  21 ra  22 hi  23 lo
 *   24 userlocal  25 t9
 * The child resumes exactly where the parent sat in the syscall, with
 * fork() returning 0.
 */
    .balign 16
    .globl astia_mips64_user_fork_bootstrap
    .type astia_mips64_user_fork_bootstrap, @function
astia_mips64_user_fork_bootstrap:
    move    $26, $16                /* k0 = staged image */
    ld      $8, 72($26)              /* EPC */
    mtc0    $8, $14
    ld      $8, 80($26)              /* Status */
    mtc0    $8, $12
    ld      $8, 176($26)             /* HI */
    mthi    $8
    ld      $8, 184($26)             /* LO */
    mtlo    $8
    ld      $8, 192($26)             /* UserLocal */
    mtc0    $8, $4, 2
    ld      $3, 16($26)              /* v1 */
    ld      $4, 24($26)
    ld      $5, 32($26)
    ld      $6, 40($26)
    ld      $7, 48($26)
    ld      $8, 56($26)
    ld      $9, 64($26)
    move    $2, $0                  /* fork() == 0 in the child */
    ld      $16, 96($26)
    ld      $17, 104($26)
    ld      $18, 112($26)
    ld      $19, 120($26)
    ld      $20, 128($26)
    ld      $21, 136($26)
    ld      $22, 144($26)
    ld      $23, 152($26)
    ld      $30, 160($26)
    ld      $31, 168($26)
    ld      $25, 200($26)            /* t9: PIC anchor of the resumed code */
    ld      $29, 88($26)             /* user SP last */
    eret
    .size astia_mips64_user_fork_bootstrap, . - astia_mips64_user_fork_bootstrap
