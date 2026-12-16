/*
 * QEMU `malta`, big-endian MIPS32.
 *
 * The CPU starts in the KSEG0 window at 0x80100000, and QEMU's malta ELF
 * loader translates KSEG0 segment addresses to physical memory, so the image
 * is both linked and loaded at 0x80100000.
 *
 * KERNEL_LMA and the vector region are declared for the shared-layout delta
 * that teaches port-common.ld about an LMA split and a separate vector
 * segment.  The canonical port-common.ld currently consumes only KERNEL_BASE,
 * STACK_SIZE and VECTOR_ALIGN.
 */
OUTPUT_ARCH(mips)
ENTRY(_start)

KERNEL_BASE = 0x80100000;
KERNEL_LMA = 0x00100000;

VECTOR_BASE = 0x80000000;
VECTOR_LMA = 0x00000000;

STACK_SIZE = 0x10000;
VECTOR_ALIGN = 0x200;

__global_pointer = 0;

INCLUDE port-common.ld
