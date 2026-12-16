/*
 * QEMU `malta`, big-endian MIPS32.
 *
 * The CPU starts in the KSEG0 window at 0x80100000, and QEMU's malta ELF
 * loader translates KSEG0 segment addresses to physical memory, so the image
 * is both linked and loaded at 0x80100000.  CP0 EBase points at KERNEL_BASE,
 * and the general exception vector sits at EBase + 0x180.
 */
OUTPUT_ARCH(mips)
ENTRY(_start)

KERNEL_BASE = 0x80100000;
STACK_SIZE = 0x10000;
VECTOR_ALIGN = 0x80;

__global_pointer = 0;

INCLUDE port-common.ld

/* The fixed MIPS vector slots at EBase+0x200 (cache error) and EBase+0x280
   (IV) must stay clear of the frame handler in .text.handler. */
ASSERT(__mips_exception_handler >= 0x80100300,
       "MIPS exception handler overlaps the fixed vector slots")
