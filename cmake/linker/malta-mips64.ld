/*
 * QEMU Malta MIPS64 bring-up image.
 *
 * The kernel runs in KSEG0, so every address is the sign-extended 64-bit form
 * (0xffffffff8...).  QEMU's -kernel loader translates the KSEG0 virtual
 * addresses of the ELF segments to physical memory while loading them, and
 * the Malta bootloader jumps to the ELF entry point.
 *
 * OUTPUT_FORMAT is deliberately omitted: ld.lld derives the ELF64 MSB MIPS
 * output from the objects.
 */
OUTPUT_ARCH(mips)
ENTRY(_start)

KERNEL_BASE = 0xffffffff80100000;
STACK_SIZE  = 0x10000;

/* CP0 EBase requires the exception vector table to be 4 KiB aligned. */
VECTOR_ALIGN = 4096;

INCLUDE port-common.ld
