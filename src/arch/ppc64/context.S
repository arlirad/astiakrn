/*
 * ppc64 context switch for the generic kernel graph.
 *
 * context layout (see context.hpp):
 *   0 r1, 8 r2, 16 r13, 24..168 r14..r31, 168 lr, 176 cr.
 */

    .section .text
    .align 2

    .globl context_switch
    .type context_switch, @function
context_switch:
    std 1, 0(3)
    std 2, 8(3)
    std 13, 16(3)
    std 14, 24(3)
    std 15, 32(3)
    std 16, 40(3)
    std 17, 48(3)
    std 18, 56(3)
    std 19, 64(3)
    std 20, 72(3)
    std 21, 80(3)
    std 22, 88(3)
    std 23, 96(3)
    std 24, 104(3)
    std 25, 112(3)
    std 26, 120(3)
    std 27, 128(3)
    std 28, 136(3)
    std 29, 144(3)
    std 30, 152(3)
    std 31, 160(3)
    mflr 0
    std 0, 168(3)
    mfcr 0
    std 0, 176(3)

    ld 1, 0(4)
    ld 2, 8(4)
    ld 13, 16(4)
    ld 14, 24(4)
    ld 15, 32(4)
    ld 16, 40(4)
    ld 17, 48(4)
    ld 18, 56(4)
    ld 19, 64(4)
    ld 20, 72(4)
    ld 21, 80(4)
    ld 22, 88(4)
    ld 23, 96(4)
    ld 24, 104(4)
    ld 25, 112(4)
    ld 26, 120(4)
    ld 27, 128(4)
    ld 28, 136(4)
    ld 29, 144(4)
    ld 30, 152(4)
    ld 31, 160(4)
    ld 0, 168(4)
    mtlr 0
    ld 0, 176(4)
    mtcrf 0xff, 0
    blr
    .size context_switch, . - context_switch

/*
 * First entry of a fresh context: r14 carries the entry point.
 * context_switch has already restored the new stack and TOC.
 */
    .globl astia_ppc64_context_start
    .type astia_ppc64_context_start, @function
astia_ppc64_context_start:
    mtctr 14
    bctr
    .size astia_ppc64_context_start, . - astia_ppc64_context_start
